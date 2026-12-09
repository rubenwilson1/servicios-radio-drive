// Servicios Radio Drive: sistema de archivos virtual sobre Dokan.
// Sin cache en disco: los ficheros que se escriben se arman en memoria (límite configurable)
// y se suben al cerrarlos.
// Copyright (c) 2026 Servicios de Radio. Todos los derechos reservados.
#include <windows.h>
// Algunos SDK no declaran NTSTATUS en este contexto; una redeclaracion identica es legal.
typedef LONG NTSTATUS;
#include <ntstatus.h>
#include <winbase.h>

#include <dokan.h>

#include <algorithm>
#include <chrono>
#include <mutex>
#include <cstring>
#include <fstream>
#include <map>

#include "../core/provider.h"
#include "dokan_fs.h"

namespace srd {

namespace {

struct FileBuf {
    std::mutex mu;
    std::string data;
    bool loaded = false;
    bool dirty = false;
};

struct OpenCtx {
    std::string path;
    bool isDir = false;
    bool writing = false;
    bool deleteOnClose = false;
    std::shared_ptr<FileBuf> buf;
};

}  // namespace

struct DriveMount::Impl {
    DriveConfig cfg;
    std::unique_ptr<Provider> prov;
    DOKAN_HANDLE inst = nullptr;
    std::wstring mountPoint;
    std::mutex bufMu;
    std::map<std::string, std::weak_ptr<FileBuf>> bufs;
    DOKAN_OPERATIONS ops;
    DOKAN_OPTIONS opts;
    size_t maxWrite = 256u * 1024 * 1024;
    std::mutex spMu;
    std::chrono::steady_clock::time_point spT;
    bool spOk = false, spHave = false;
    uint64_t spTotal = 0, spFree = 0;

    std::shared_ptr<FileBuf> bufFor(const std::string& path, bool create) {
        std::lock_guard<std::mutex> g(bufMu);
        auto it = bufs.find(path);
        if (it != bufs.end()) {
            auto sp = it->second.lock();
            if (sp) return sp;
        }
        if (!create) return nullptr;
        auto sp = std::make_shared<FileBuf>();
        bufs[path] = sp;
        return sp;
    }
    void moveBuf(const std::string& from, const std::string& to) {
        std::lock_guard<std::mutex> g(bufMu);
        auto it = bufs.find(from);
        if (it == bufs.end()) return;
        bufs[to] = it->second;
        bufs.erase(it);
    }
};

namespace {

DriveMount::Impl* implOf(PDOKAN_FILE_INFO fi) {
    return (DriveMount::Impl*)(uintptr_t)fi->DokanOptions->GlobalContext;
}
OpenCtx* ctxOf(PDOKAN_FILE_INFO fi) { return (OpenCtx*)(uintptr_t)fi->Context; }

std::string toPath(LPCWSTR name) { return normalizePath(wideToUtf8(name)); }

NTSTATUS toStatus(Err e) {
    switch (e) {
        case Err::Ok: return STATUS_SUCCESS;
        case Err::NotFound: return STATUS_OBJECT_NAME_NOT_FOUND;
        case Err::Exists: return STATUS_OBJECT_NAME_COLLISION;
        case Err::Denied: return STATUS_ACCESS_DENIED;
        case Err::IO: return STATUS_UNEXPECTED_IO_ERROR;
        case Err::NotEmpty: return STATUS_DIRECTORY_NOT_EMPTY;
        case Err::Unsupported: return STATUS_NOT_SUPPORTED;
        case Err::NoSpace: return STATUS_DISK_FULL;
        case Err::Auth: return STATUS_ACCESS_DENIED;
        case Err::Offline: return STATUS_UNEXPECTED_NETWORK_ERROR;
    }
    return STATUS_UNEXPECTED_IO_ERROR;
}

FILETIME unixToFileTime(int64_t t) {
    if (t <= 0) t = 946684800;  // 2000-01-01 cuando el servidor no da fecha
    uint64_t v = ((uint64_t)t + 11644473600ULL) * 10000000ULL;
    FILETIME ft;
    ft.dwLowDateTime = (DWORD)(v & 0xffffffff);
    ft.dwHighDateTime = (DWORD)(v >> 32);
    return ft;
}

int64_t fileTimeToUnix(const FILETIME& ft) {
    uint64_t v = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return (int64_t)(v / 10000000ULL) - 11644473600LL;
}

bool badName(const std::string& n) {
    return n.find_first_of("<>:\"|?*\\") != std::string::npos;
}

// Descarga el fichero entero a la memoria para poder editarlo.
Err ensureLoaded(DriveMount::Impl* m, const std::string& path, FileBuf& b) {
    if (b.loaded) return Err::Ok;
    FileEntry fe;
    Err e = m->prov->stat(path, fe);
    if (e == Err::NotFound) { b.loaded = true; return Err::Ok; }
    if (e != Err::Ok) return e;
    if (fe.size > m->maxWrite) return Err::NoSpace;
    b.data.resize((size_t)fe.size);
    size_t done = 0;
    while (done < fe.size) {
        size_t got = 0;
        size_t chunk = (size_t)std::min<uint64_t>(fe.size - done, 4u * 1024 * 1024);
        e = m->prov->read(path, done, &b.data[done], chunk, got);
        if (e != Err::Ok) { b.data.clear(); return e; }
        if (got == 0) break;
        done += got;
    }
    b.data.resize(done);
    b.loaded = true;
    return Err::Ok;
}

Err flushBuf(DriveMount::Impl* m, const std::string& path, FileBuf& b) {
    std::lock_guard<std::mutex> g(b.mu);
    if (!b.dirty) return Err::Ok;
    Err e = m->prov->writeAll(path, b.data);
    if (e == Err::Ok) b.dirty = false;
    else logLine("Error al subir " + m->cfg.name + path + ": " + errText(e));
    return e;
}

NTSTATUS DOKAN_CALLBACK d_ZwCreateFile(LPCWSTR fileName, PDOKAN_IO_SECURITY_CONTEXT, ACCESS_MASK desiredAccess, ULONG fileAttributes,
                                       ULONG, ULONG createDisposition, ULONG createOptions, PDOKAN_FILE_INFO fi) {
    DriveMount::Impl* m = implOf(fi);
    std::string path = toPath(fileName);
    ACCESS_MASK genericAccess;
    DWORD attrsAndFlags, disposition;
    DokanMapKernelToUserCreateFileFlags(desiredAccess, fileAttributes, createOptions, createDisposition, &genericAccess,
                                        &attrsAndFlags, &disposition);
    bool wantWrite = (genericAccess & (GENERIC_WRITE | FILE_WRITE_DATA | FILE_APPEND_DATA)) != 0;
    bool wantDirOnly = (createOptions & FILE_DIRECTORY_FILE) != 0;
    bool wantFileOnly = (createOptions & FILE_NON_DIRECTORY_FILE) != 0;

    if (path != "/" && badName(baseName(path))) return STATUS_OBJECT_NAME_INVALID;

    FileEntry fe;
    Err e = m->prov->stat(path, fe);
    bool exists = e == Err::Ok;
    if (!exists && e != Err::NotFound) return toStatus(e);

    auto ctx = new OpenCtx();
    ctx->path = path;
    ctx->deleteOnClose = (createOptions & FILE_DELETE_ON_CLOSE) != 0;

    if (exists && fe.isDir) {
        if (wantFileOnly) { delete ctx; return STATUS_FILE_IS_A_DIRECTORY; }
        if (disposition == CREATE_NEW) { delete ctx; return STATUS_OBJECT_NAME_COLLISION; }
        if (disposition == TRUNCATE_EXISTING) { delete ctx; return STATUS_ACCESS_DENIED; }
        ctx->isDir = true;
        fi->IsDirectory = TRUE;
        fi->Context = (ULONG64)(uintptr_t)ctx;
        return disposition == OPEN_ALWAYS ? STATUS_OBJECT_NAME_COLLISION : STATUS_SUCCESS;
    }

    if (exists) {  // fichero
        if (wantDirOnly) { delete ctx; return STATUS_NOT_A_DIRECTORY; }
        if (disposition == CREATE_NEW) { delete ctx; return STATUS_OBJECT_NAME_COLLISION; }
        if (disposition == TRUNCATE_EXISTING || disposition == CREATE_ALWAYS) {
            ctx->writing = true;
            ctx->buf = m->bufFor(path, true);
            std::lock_guard<std::mutex> g(ctx->buf->mu);
            ctx->buf->data.clear();
            ctx->buf->loaded = true;
            ctx->buf->dirty = true;
        } else if (wantWrite) {
            ctx->writing = true;
            ctx->buf = m->bufFor(path, true);
        } else {
            ctx->buf = m->bufFor(path, false);
        }
        fi->Context = (ULONG64)(uintptr_t)ctx;
        return (disposition == OPEN_ALWAYS || disposition == CREATE_ALWAYS) ? STATUS_OBJECT_NAME_COLLISION : STATUS_SUCCESS;
    }

    // no existe
    if (disposition == OPEN_EXISTING || disposition == TRUNCATE_EXISTING) { delete ctx; return STATUS_OBJECT_NAME_NOT_FOUND; }
    FileEntry parent;
    Err pe = m->prov->stat(parentPath(path), parent);
    if (pe != Err::Ok || !parent.isDir) { delete ctx; return pe == Err::Ok ? STATUS_OBJECT_PATH_NOT_FOUND : (pe == Err::NotFound ? STATUS_OBJECT_PATH_NOT_FOUND : toStatus(pe)); }
    if (path == "/") { delete ctx; return STATUS_ACCESS_DENIED; }
    if (wantDirOnly) {
        Err me = m->prov->makeDir(path);
        if (me != Err::Ok) { delete ctx; return toStatus(me); }
        ctx->isDir = true;
        fi->IsDirectory = TRUE;
        fi->Context = (ULONG64)(uintptr_t)ctx;
        return STATUS_SUCCESS;
    }
    ctx->writing = true;
    ctx->buf = m->bufFor(path, true);
    {
        std::lock_guard<std::mutex> g(ctx->buf->mu);
        ctx->buf->data.clear();
        ctx->buf->loaded = true;
        ctx->buf->dirty = true;  // se sube al cerrar, aunque quede vacio
    }
    fi->Context = (ULONG64)(uintptr_t)ctx;
    return STATUS_SUCCESS;
}

void DOKAN_CALLBACK d_Cleanup(LPCWSTR, PDOKAN_FILE_INFO fi) {
    DriveMount::Impl* m = implOf(fi);
    OpenCtx* c = ctxOf(fi);
    if (!c) return;
    bool del = fi->DeletePending || c->deleteOnClose;
    if (del) {
        if (c->buf) {
            std::lock_guard<std::mutex> g(c->buf->mu);
            c->buf->dirty = false;
        }
        Err e = c->isDir ? m->prov->removeDir(c->path) : m->prov->removeFile(c->path);
        if (e != Err::Ok) logLine("Error al borrar " + m->cfg.name + c->path + ": " + errText(e));
        return;
    }
    if (c->buf && c->writing) flushBuf(m, c->path, *c->buf);
}

void DOKAN_CALLBACK d_CloseFile(LPCWSTR, PDOKAN_FILE_INFO fi) {
    OpenCtx* c = ctxOf(fi);
    if (c) {
        fi->Context = 0;
        delete c;
    }
}

NTSTATUS DOKAN_CALLBACK d_ReadFile(LPCWSTR, LPVOID buffer, DWORD len, LPDWORD readLen, LONGLONG offset, PDOKAN_FILE_INFO fi) {
    DriveMount::Impl* m = implOf(fi);
    OpenCtx* c = ctxOf(fi);
    if (!c) return STATUS_INVALID_HANDLE;
    if (c->isDir) return STATUS_FILE_IS_A_DIRECTORY;
    *readLen = 0;
    if (offset < 0) return STATUS_INVALID_PARAMETER;
    if (c->buf) {
        std::lock_guard<std::mutex> g(c->buf->mu);
        if (c->buf->loaded) {
            if ((uint64_t)offset >= c->buf->data.size()) return STATUS_SUCCESS;
            size_t n = std::min<size_t>(len, c->buf->data.size() - (size_t)offset);
            memcpy(buffer, c->buf->data.data() + offset, n);
            *readLen = (DWORD)n;
            return STATUS_SUCCESS;
        }
    }
    size_t got = 0;
    Err e = m->prov->read(c->path, (uint64_t)offset, buffer, len, got);
    if (e != Err::Ok) return toStatus(e);
    *readLen = (DWORD)got;
    return STATUS_SUCCESS;
}

NTSTATUS DOKAN_CALLBACK d_WriteFile(LPCWSTR, LPCVOID buffer, DWORD len, LPDWORD written, LONGLONG offset, PDOKAN_FILE_INFO fi) {
    DriveMount::Impl* m = implOf(fi);
    OpenCtx* c = ctxOf(fi);
    if (!c || !c->buf || !c->writing) return STATUS_ACCESS_DENIED;
    *written = 0;
    std::lock_guard<std::mutex> g(c->buf->mu);
    Err e = ensureLoaded(m, c->path, *c->buf);
    if (e != Err::Ok) return toStatus(e);
    uint64_t size = c->buf->data.size();
    uint64_t off = fi->WriteToEndOfFile ? size : (uint64_t)offset;
    if (fi->PagingIo) {
        if (off >= size) return STATUS_SUCCESS;
        if (off + len > size) len = (DWORD)(size - off);
    }
    if (off + len > m->maxWrite) return STATUS_DISK_FULL;
    if (off + len > c->buf->data.size()) c->buf->data.resize((size_t)(off + len), '\0');
    memcpy(&c->buf->data[(size_t)off], buffer, len);
    c->buf->dirty = true;
    *written = len;
    return STATUS_SUCCESS;
}

NTSTATUS DOKAN_CALLBACK d_FlushFileBuffers(LPCWSTR, PDOKAN_FILE_INFO fi) {
    DriveMount::Impl* m = implOf(fi);
    OpenCtx* c = ctxOf(fi);
    if (c && c->buf && c->writing) return toStatus(flushBuf(m, c->path, *c->buf));
    return STATUS_SUCCESS;
}

void fillInfo(const FileEntry& fe, uint64_t size, LPBY_HANDLE_FILE_INFORMATION out) {
    memset(out, 0, sizeof(*out));
    out->dwFileAttributes = fe.isDir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
    FILETIME ft = unixToFileTime(fe.mtime);
    out->ftCreationTime = ft;
    out->ftLastAccessTime = ft;
    out->ftLastWriteTime = ft;
    out->nFileSizeHigh = (DWORD)(size >> 32);
    out->nFileSizeLow = (DWORD)(size & 0xffffffff);
    out->nNumberOfLinks = 1;
}

NTSTATUS DOKAN_CALLBACK d_GetFileInformation(LPCWSTR fileName, LPBY_HANDLE_FILE_INFORMATION buf, PDOKAN_FILE_INFO fi) {
    DriveMount::Impl* m = implOf(fi);
    OpenCtx* c = ctxOf(fi);
    std::string path = c ? c->path : toPath(fileName);
    FileEntry fe;
    uint64_t size = 0;
    if (c && c->buf) {
        std::lock_guard<std::mutex> g(c->buf->mu);
        if (c->buf->loaded) {
            fe.isDir = false;
            fe.mtime = (int64_t)time(nullptr);
            size = c->buf->data.size();
            fillInfo(fe, size, buf);
            return STATUS_SUCCESS;
        }
    }
    Err e = m->prov->stat(path, fe);
    if (e != Err::Ok) return toStatus(e);
    size = fe.size;
    fillInfo(fe, size, buf);
    return STATUS_SUCCESS;
}

NTSTATUS DOKAN_CALLBACK d_FindFiles(LPCWSTR fileName, PFillFindData fill, PDOKAN_FILE_INFO fi) {
    DriveMount::Impl* m = implOf(fi);
    OpenCtx* c = ctxOf(fi);
    std::string path = c ? c->path : toPath(fileName);
    std::vector<FileEntry> items;
    Err e = m->prov->list(path, items);
    if (e != Err::Ok) return toStatus(e);
    for (auto& it : items) {
        if (it.name.empty() || badName(it.name)) continue;
        WIN32_FIND_DATAW fd;
        memset(&fd, 0, sizeof fd);
        std::wstring wn = utf8ToWide(it.name);
        if (wn.size() >= MAX_PATH) continue;
        wcscpy_s(fd.cFileName, wn.c_str());
        fd.dwFileAttributes = it.isDir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
        FILETIME ft = unixToFileTime(it.mtime);
        fd.ftCreationTime = fd.ftLastAccessTime = fd.ftLastWriteTime = ft;
        fd.nFileSizeHigh = (DWORD)(it.size >> 32);
        fd.nFileSizeLow = (DWORD)(it.size & 0xffffffff);
        fill(&fd, fi);
    }
    return STATUS_SUCCESS;
}

NTSTATUS DOKAN_CALLBACK d_SetFileAttributes(LPCWSTR, DWORD, PDOKAN_FILE_INFO) { return STATUS_SUCCESS; }
NTSTATUS DOKAN_CALLBACK d_SetFileTime(LPCWSTR, CONST FILETIME*, CONST FILETIME*, CONST FILETIME*, PDOKAN_FILE_INFO) { return STATUS_SUCCESS; }

NTSTATUS DOKAN_CALLBACK d_DeleteFile(LPCWSTR fileName, PDOKAN_FILE_INFO fi) {
    OpenCtx* c = ctxOf(fi);
    if (c && c->isDir) return STATUS_ACCESS_DENIED;
    (void)fileName;
    return STATUS_SUCCESS;  // el borrado real se hace al cerrar (Cleanup)
}

NTSTATUS DOKAN_CALLBACK d_DeleteDirectory(LPCWSTR fileName, PDOKAN_FILE_INFO fi) {
    DriveMount::Impl* m = implOf(fi);
    OpenCtx* c = ctxOf(fi);
    std::string path = c ? c->path : toPath(fileName);
    if (path == "/") return STATUS_ACCESS_DENIED;
    std::vector<FileEntry> items;
    Err e = m->prov->list(path, items);
    if (e != Err::Ok) return toStatus(e);
    if (!items.empty()) return STATUS_DIRECTORY_NOT_EMPTY;
    return STATUS_SUCCESS;
}

NTSTATUS DOKAN_CALLBACK d_MoveFile(LPCWSTR fileName, LPCWSTR newName, BOOL replace, PDOKAN_FILE_INFO fi) {
    DriveMount::Impl* m = implOf(fi);
    OpenCtx* c = ctxOf(fi);
    std::string from = c ? c->path : toPath(fileName);
    std::string to = toPath(newName);
    if (from == "/" || to == "/") return STATUS_ACCESS_DENIED;
    if (badName(baseName(to))) return STATUS_OBJECT_NAME_INVALID;
    // si hay datos pendientes de subir, subirlos antes de renombrar
    auto pending = m->bufFor(from, false);
    if (pending) {
        Err fe = flushBuf(m, from, *pending);
        if (fe != Err::Ok) return toStatus(fe);
    }
    FileEntry dst;
    Err se = m->prov->stat(to, dst);
    if (se == Err::Ok) {
        if (!replace) return STATUS_OBJECT_NAME_COLLISION;
        if (dst.isDir) return STATUS_ACCESS_DENIED;
        Err de = m->prov->removeFile(to);
        if (de != Err::Ok) return toStatus(de);
    }
    Err e = m->prov->rename(from, to);
    if (e != Err::Ok) return toStatus(e);
    m->moveBuf(from, to);
    if (c) c->path = to;
    return STATUS_SUCCESS;
}

NTSTATUS DOKAN_CALLBACK d_SetEndOfFile(LPCWSTR, LONGLONG offset, PDOKAN_FILE_INFO fi) {
    DriveMount::Impl* m = implOf(fi);
    OpenCtx* c = ctxOf(fi);
    if (!c || !c->buf || !c->writing) return STATUS_ACCESS_DENIED;
    if (offset < 0 || (uint64_t)offset > m->maxWrite) return STATUS_DISK_FULL;
    std::lock_guard<std::mutex> g(c->buf->mu);
    Err e = ensureLoaded(m, c->path, *c->buf);
    if (e != Err::Ok) return toStatus(e);
    c->buf->data.resize((size_t)offset, '\0');
    c->buf->dirty = true;
    return STATUS_SUCCESS;
}

NTSTATUS DOKAN_CALLBACK d_SetAllocationSize(LPCWSTR, LONGLONG alloc, PDOKAN_FILE_INFO fi) {
    DriveMount::Impl* m = implOf(fi);
    OpenCtx* c = ctxOf(fi);
    if (!c || !c->buf || !c->writing) return STATUS_SUCCESS;
    std::lock_guard<std::mutex> g(c->buf->mu);
    if (!c->buf->loaded) {
        FileEntry fe;
        if (m->prov->stat(c->path, fe) == Err::Ok && (uint64_t)alloc >= fe.size) return STATUS_SUCCESS;
    } else if ((uint64_t)alloc >= c->buf->data.size()) {
        return STATUS_SUCCESS;
    }
    Err e = ensureLoaded(m, c->path, *c->buf);
    if (e != Err::Ok) return toStatus(e);
    c->buf->data.resize((size_t)alloc, '\0');
    c->buf->dirty = true;
    return STATUS_SUCCESS;
}

NTSTATUS DOKAN_CALLBACK d_LockFile(LPCWSTR, LONGLONG, LONGLONG, PDOKAN_FILE_INFO) { return STATUS_SUCCESS; }
NTSTATUS DOKAN_CALLBACK d_UnlockFile(LPCWSTR, LONGLONG, LONGLONG, PDOKAN_FILE_INFO) { return STATUS_SUCCESS; }

NTSTATUS DOKAN_CALLBACK d_GetDiskFreeSpace(PULONGLONG avail, PULONGLONG total, PULONGLONG totalFree, PDOKAN_FILE_INFO fi) {
    // Tamaño real si el servidor lo informa (cuota de Google Drive, Dropbox, WebDAV); si no, 1 TB fijo para no bloquear las copias.
    const ULONGLONG tb = 1024ULL * 1024ULL * 1024ULL * 1024ULL;
    uint64_t t = 0, f = 0;
    bool ok = false;
    DriveMount::Impl* m = implOf(fi);
    if (m && m->prov) {
        auto now = std::chrono::steady_clock::now();
        bool stale;
        {
            std::lock_guard<std::mutex> g(m->spMu);
            stale = !m->spHave || now - m->spT > std::chrono::seconds(60);
            if (!stale) { ok = m->spOk; t = m->spTotal; f = m->spFree; }
        }
        if (stale) {
            uint64_t t2 = 0, f2 = 0;
            bool ok2 = m->prov->space(t2, f2);
            std::lock_guard<std::mutex> g(m->spMu);
            m->spHave = true;
            m->spT = std::chrono::steady_clock::now();
            m->spOk = ok2;
            m->spTotal = t2;
            m->spFree = f2;
            ok = ok2; t = t2; f = f2;
        }
    }
    if (!ok) { t = tb; f = tb; }
    *total = t;
    *avail = f;
    *totalFree = f;
    return STATUS_SUCCESS;
}

NTSTATUS DOKAN_CALLBACK d_GetVolumeInformation(LPWSTR volName, DWORD volNameSize, LPDWORD serial, LPDWORD maxComp, LPDWORD flags,
                                               LPWSTR fsName, DWORD fsNameSize, PDOKAN_FILE_INFO fi) {
    DriveMount::Impl* m = implOf(fi);
    std::wstring name = utf8ToWide(m->cfg.name);
    if (name.size() > 30) name.resize(30);
    wcsncpy_s(volName, volNameSize, name.c_str(), _TRUNCATE);
    *serial = (DWORD)std::hash<std::string>()(m->cfg.id);
    *maxComp = 255;
    *flags = FILE_CASE_SENSITIVE_SEARCH | FILE_CASE_PRESERVED_NAMES | FILE_UNICODE_ON_DISK;
    wcsncpy_s(fsName, fsNameSize, L"SRDrive", _TRUNCATE);
    return STATUS_SUCCESS;
}

NTSTATUS DOKAN_CALLBACK d_Mounted(LPCWSTR, PDOKAN_FILE_INFO) { return STATUS_SUCCESS; }
NTSTATUS DOKAN_CALLBACK d_Unmounted(PDOKAN_FILE_INFO) { return STATUS_SUCCESS; }

}  // namespace

DriveMount::DriveMount(const DriveConfig& cfg) : cfg_(cfg), impl_(new Impl()) {
    impl_->cfg = cfg;
    impl_->maxWrite = (size_t)std::max(1, cfg.writeBufferMB) * 1024u * 1024u;
}

DriveMount::~DriveMount() { stop(); }

bool DriveMount::start(std::string& error) {
    std::lock_guard<std::mutex> g(mu_);
    if (impl_->inst) return true;
    std::string perr;
    impl_->prov = makeProvider(cfg_, perr);
    if (!impl_->prov) {
        error = perr;
        st_ = MountStatus{false, perr};
        return false;
    }
    if (cfg_.letter.empty()) {
        error = "La unidad no tiene letra asignada.";
        st_ = MountStatus{false, error};
        return false;
    }
    impl_->mountPoint = utf8ToWide(cfg_.letter + ":\\");
    memset(&impl_->opts, 0, sizeof impl_->opts);
    impl_->opts.Version = DOKAN_VERSION;
    impl_->opts.SingleThread = FALSE;
    impl_->opts.Options = DOKAN_OPTION_MOUNT_MANAGER;
    impl_->opts.GlobalContext = (ULONG64)(uintptr_t)impl_.get();
    impl_->opts.MountPoint = impl_->mountPoint.c_str();
    impl_->opts.Timeout = 60000;

    memset(&impl_->ops, 0, sizeof impl_->ops);
    impl_->ops.ZwCreateFile = d_ZwCreateFile;
    impl_->ops.Cleanup = d_Cleanup;
    impl_->ops.CloseFile = d_CloseFile;
    impl_->ops.ReadFile = d_ReadFile;
    impl_->ops.WriteFile = d_WriteFile;
    impl_->ops.FlushFileBuffers = d_FlushFileBuffers;
    impl_->ops.GetFileInformation = d_GetFileInformation;
    impl_->ops.FindFiles = d_FindFiles;
    impl_->ops.SetFileAttributes = d_SetFileAttributes;
    impl_->ops.SetFileTime = d_SetFileTime;
    impl_->ops.DeleteFile = d_DeleteFile;
    impl_->ops.DeleteDirectory = d_DeleteDirectory;
    impl_->ops.MoveFile = d_MoveFile;
    impl_->ops.SetEndOfFile = d_SetEndOfFile;
    impl_->ops.SetAllocationSize = d_SetAllocationSize;
    impl_->ops.LockFile = d_LockFile;
    impl_->ops.UnlockFile = d_UnlockFile;
    impl_->ops.GetDiskFreeSpace = d_GetDiskFreeSpace;
    impl_->ops.GetVolumeInformation = d_GetVolumeInformation;
    impl_->ops.Mounted = d_Mounted;
    impl_->ops.Unmounted = d_Unmounted;

    int rc = DokanCreateFileSystem(&impl_->opts, &impl_->ops, &impl_->inst);
    if (rc != DOKAN_SUCCESS) {
        impl_->inst = nullptr;
        const char* why = "error desconocido";
        switch (rc) {
            case DOKAN_DRIVE_LETTER_ERROR: why = "letra de unidad no válida"; break;
            case DOKAN_DRIVER_INSTALL_ERROR: why = "el controlador Dokan no está instalado"; break;
            case DOKAN_START_ERROR: why = "no se pudo iniciar el controlador"; break;
            case DOKAN_MOUNT_ERROR: why = "la letra ya esta en uso o no se pudo montar"; break;
            case DOKAN_MOUNT_POINT_ERROR: why = "punto de montaje no valido"; break;
            case DOKAN_VERSION_ERROR: why = "versión de Dokan incompatible"; break;
        }
        error = std::string("No se pudo montar ") + cfg_.letter + ": " + why + " (código " + std::to_string(rc) + ").";
        st_ = MountStatus{false, error};
        logLine(error);
        return false;
    }
    st_ = MountStatus{true, "Montada"};
    logLine("Montada " + cfg_.name + " en " + cfg_.letter + ":");
    return true;
}

void DriveMount::stop() {
    std::lock_guard<std::mutex> g(mu_);
    if (!impl_->inst) return;
    DOKAN_HANDLE h = impl_->inst;
    impl_->inst = nullptr;
    DokanRemoveMountPoint(impl_->mountPoint.c_str());
    DokanWaitForFileSystemClosed(h, 10000);
    DokanCloseHandle(h);
    st_ = MountStatus{false, "Desmontada"};
    logLine("Desmontada " + cfg_.name);
}

MountStatus DriveMount::status() {
    std::lock_guard<std::mutex> g(mu_);
    if (impl_->inst && !DokanIsFileSystemRunning(impl_->inst)) {
        st_ = MountStatus{false, "La unidad se desmonto (el controlador la cerro)."};
    }
    return st_;
}

static bool g_dokanInit = false;
void dokanGlobalInit() {
    if (!g_dokanInit) { DokanInit(); g_dokanInit = true; }
}
void dokanGlobalShutdown() {
    if (g_dokanInit) { DokanShutdown(); g_dokanInit = false; }
}
bool dokanDriverPresent(std::string& version) {
    ULONG v = DokanDriverVersion();
    if (v == 0) return false;
    version = std::to_string(v);
    return true;
}

}  // namespace srd

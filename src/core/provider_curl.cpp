// Proveedores FTP / FTPS / SFTP / WebDAV sobre libcurl.
// Sin cache en disco: solo memoria RAM acotada (lectura anticipada y listados).
// Copyright (c) 2026 Servicios de Radio. Todos los derechos reservados.
#include <algorithm>
#include <chrono>
#include <cstring>
#include <list>
#include <map>
#include <mutex>
#include <unordered_map>

#include <curl/curl.h>

#include "parse.h"
#include "provider.h"
#include "cloud.h"

namespace srd {

namespace {

using Clock = std::chrono::steady_clock;
constexpr size_t kBlock = 1024 * 1024;       // 1 MiB por bloque de lectura
constexpr int kDirTtlSec = 8;
constexpr int kMaxHandles = 6;

enum class Proto { Ftp, Sftp, Dav };

struct WriteSink {
    std::string* out = nullptr;
    size_t limit = (size_t)-1;     // maximo de bytes a aceptar
    uint64_t skip = 0;             // bytes a descartar al principio (servidor que ignora Range)
    bool checkedStatus = false;
    bool rangeIgnored = false;
    CURL* h = nullptr;
    bool wantRangeCheck = false;
    uint64_t offset = 0;
};

size_t writeCb(char* ptr, size_t sz, size_t n, void* ud) {
    WriteSink* s = (WriteSink*)ud;
    size_t len = sz * n;
    if (s->wantRangeCheck && !s->checkedStatus) {
        s->checkedStatus = true;
        long code = 0;
        curl_easy_getinfo(s->h, CURLINFO_RESPONSE_CODE, &code);
        if (code == 200 && s->offset > 0) s->skip = s->offset;
    }
    size_t used = 0;
    if (s->skip > 0) {
        size_t d = (size_t)std::min<uint64_t>(s->skip, len);
        s->skip -= d;
        used += d;
    }
    size_t rest = len - used;
    if (rest > 0) {
        size_t room = s->limit > s->out->size() ? s->limit - s->out->size() : 0;
        size_t take = std::min(rest, room);
        s->out->append(ptr + used, take);
        if (take < rest) return 0;  // ya tenemos lo pedido: cortar la transferencia
    }
    if (s->out->size() >= s->limit) return len > 0 ? len : 0;
    return len;
}

struct ReadSrc {
    const std::string* data;
    size_t pos = 0;
};
int seekCb(void* ud, curl_off_t offset, int origin) {
    if (origin != SEEK_SET) return CURL_SEEKFUNC_FAIL;
    ReadSrc* s = (ReadSrc*)ud;
    if ((uint64_t)offset > s->data->size()) return CURL_SEEKFUNC_FAIL;
    s->pos = (size_t)offset;
    return CURL_SEEKFUNC_OK;
}
size_t readCb(char* buf, size_t sz, size_t n, void* ud) {
    ReadSrc* r = (ReadSrc*)ud;
    size_t want = sz * n;
    size_t left = r->data->size() - r->pos;
    size_t take = std::min(want, left);
    if (take) memcpy(buf, r->data->data() + r->pos, take);
    r->pos += take;
    return take;
}

struct HeaderSink { };
size_t discardCb(char*, size_t sz, size_t n, void*) { return sz * n; }

struct DirCacheEntry {
    Clock::time_point t;
    std::vector<FileEntry> items;
};

struct BlockKey {
    std::string path;
    uint64_t idx;
    bool operator<(const BlockKey& o) const { return idx != o.idx ? idx < o.idx : path < o.path; }
};
struct BlockVal {
    std::string data;
    uint64_t size = 0;
    int64_t mtime = 0;
    std::list<BlockKey>::iterator lru;
};

class CurlProvider : public Provider {
public:
    CurlProvider(const DriveConfig& c, Proto p) : cfg_(c), proto_(p) {
        root_ = normalizePath(c.remotePath.empty() ? "/" : c.remotePath);
        cacheLimit_ = (size_t)std::max(0, c.readCacheMB) * 1024 * 1024;
        if (proto_ == Proto::Dav) {
            std::string u = c.host;
            size_t sch = u.find("://");
            size_t sl = sch == std::string::npos ? u.find('/') : u.find('/', sch + 3);
            if (sch == std::string::npos) { u = "https://" + u; sl = u.find('/', 8); }
            origin_ = sl == std::string::npos ? u : u.substr(0, sl);
            std::string basePath = sl == std::string::npos ? "/" : u.substr(sl);
            basePath_ = urlDecode(basePath);
            while (basePath_.size() > 1 && basePath_.back() == '/') basePath_.pop_back();
            if (c.port > 0) {
                // puerto explicito: sustituye al de la URL
                size_t hs = origin_.find("://") + 3;
                size_t colon = origin_.find(':', hs);
                if (colon != std::string::npos) origin_ = origin_.substr(0, colon);
                origin_ += ":" + std::to_string(c.port);
            }
        }
    }

    ~CurlProvider() override {
        for (CURL* h : idle_) curl_easy_cleanup(h);
    }

    // ---------- API ----------
    Err stat(const std::string& path, FileEntry& out) override {
        std::string p = normalizePath(path);
        if (p == "/") { out = FileEntry(); out.isDir = true; return Err::Ok; }
        if (proto_ == Proto::Dav) {
            // Primero la cache del padre, si es reciente
            if (cachedLookup(p, out)) return Err::Ok;
            std::string body;
            long code = 0;
            std::string resp;
            Err e = davPropfind(p, 0, resp, code);
            if (e != Err::Ok) return e;
            auto items = parsePropfind(resp);
            if (items.empty()) return Err::NotFound;
            out = items[0].entry;
            out.name = baseName(p);
            return Err::Ok;
        }
        std::vector<FileEntry> items;
        Err e = list(parentPath(p), items);
        if (e != Err::Ok) return e == Err::NotFound ? Err::NotFound : e;
        std::string name = baseName(p);
        for (auto& it : items) {
            if (it.name == name) { out = it; return Err::Ok; }
        }
        return Err::NotFound;
    }

    Err list(const std::string& path, std::vector<FileEntry>& out) override {
        std::string p = normalizePath(path);
        {
            std::lock_guard<std::mutex> g(mu_);
            auto it = dirCache_.find(p);
            if (it != dirCache_.end() && std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - it->second.t).count() < kDirTtlSec) {
                out = it->second.items;
                return Err::Ok;
            }
        }
        Err e = Err::Unsupported;
        std::vector<FileEntry> items;
        if (proto_ == Proto::Dav) {
            std::string resp;
            long code = 0;
            e = davPropfind(p, 1, resp, code);
            if (e == Err::Ok) {
                auto parsed = parsePropfind(resp);
                std::string self = davPath(p);
                while (self.size() > 1 && self.back() == '/') self.pop_back();
                for (auto& d : parsed) {
                    std::string h = d.href;
                    while (h.size() > 1 && h.back() == '/') h.pop_back();
                    if (h == self) continue;
                    if (d.entry.name.empty()) continue;
                    items.push_back(d.entry);
                }
            }
        } else {
            std::string text;
            if (proto_ == Proto::Ftp) {
                e = ftpList(p, true, text);
                if (e == Err::Ok) {
                    items = parseMlsd(text);
                    if (items.empty() && !text.empty()) items = parseLongList(text, nowUnix());
                }
                if (e != Err::Ok && e != Err::Auth && e != Err::Offline) {
                    // Muchos servidores no entienden MLSD y responden con un error que parece "no existe": se prueba LIST.
                    std::string t2;
                    Err e2 = ftpList(p, false, t2);
                    if (e2 == Err::Ok) { e = Err::Ok; items = parseLongList(t2, nowUnix()); }
                    else if (e2 != Err::NotFound) e = e2;
                }
            } else {
                e = sftpList(p, text);
                if (e == Err::Ok) items = parseLongList(text, nowUnix());
            }
        }
        if (e != Err::Ok) return e;
        {
            std::lock_guard<std::mutex> g(mu_);
            dirCache_[p] = DirCacheEntry{Clock::now(), items};
        }
        out = std::move(items);
        return Err::Ok;
    }

    // WebDAV: cuota según RFC 4331. Otros protocolos no la informan.
    bool space(uint64_t& total, uint64_t& fr) override {
        if (proto_ != Proto::Dav) return false;
        CURL* h = acquire();
        std::string url = davUrl("/");
        static const char body[] =
            "<?xml version=\"1.0\" encoding=\"utf-8\"?><d:propfind xmlns:d=\"DAV:\"><d:prop>"
            "<d:quota-available-bytes/><d:quota-used-bytes/></d:prop></d:propfind>";
        struct curl_slist* hs = nullptr;
        hs = curl_slist_append(hs, "Depth: 0");
        hs = curl_slist_append(hs, "Content-Type: application/xml; charset=utf-8");
        std::string resp;
        WriteSink sink;
        sink.out = &resp;
        curl_easy_setopt(h, CURLOPT_URL, url.c_str());
        curl_easy_setopt(h, CURLOPT_CUSTOMREQUEST, "PROPFIND");
        curl_easy_setopt(h, CURLOPT_POSTFIELDS, body);
        curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE, (long)(sizeof(body) - 1));
        curl_easy_setopt(h, CURLOPT_HTTPHEADER, hs);
        curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, writeCb);
        curl_easy_setopt(h, CURLOPT_WRITEDATA, &sink);
        CURLcode rc = curl_easy_perform(h);
        long code = 0;
        curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &code);
        curl_slist_free_all(hs);
        release(h);
        if (rc != CURLE_OK || code != 207) return false;
        auto grab = [&](const char* tag, uint64_t& v) {
            size_t p = resp.find(tag);
            if (p == std::string::npos) return false;
            p = resp.find('>', p);
            if (p == std::string::npos) return false;
            p++;
            size_t e = resp.find('<', p);
            std::string t = resp.substr(p, e == std::string::npos ? std::string::npos : e - p);
            if (t.empty() || !isdigit((unsigned char)t[0])) return false;
            v = strtoull(t.c_str(), nullptr, 10);
            return true;
        };
        uint64_t avail = 0, used = 0;
        if (!grab("quota-available-bytes", avail)) return false;
        grab("quota-used-bytes", used);
        total = used + avail;
        fr = avail;
        return total > 0;
    }

    Err read(const std::string& path, uint64_t offset, void* buf, size_t len, size_t& got) override {
        got = 0;
        if (len == 0) return Err::Ok;
        std::string p = normalizePath(path);
        FileEntry fe;
        Err e = stat(p, fe);
        if (e != Err::Ok) return e;
        if (fe.isDir) return Err::Unsupported;
        if (offset >= fe.size) return Err::Ok;
        if (offset + len > fe.size) len = (size_t)(fe.size - offset);

        if (cacheLimit_ == 0) {
            std::string data;
            e = fetchRange(p, offset, len, data);
            if (e != Err::Ok) return e;
            got = std::min(len, data.size());
            memcpy(buf, data.data(), got);
            return Err::Ok;
        }
        uint8_t* dst = (uint8_t*)buf;
        uint64_t pos = offset;
        size_t remaining = len;
        while (remaining > 0) {
            uint64_t idx = pos / kBlock;
            std::string block;
            e = getBlock(p, idx, fe, block);
            if (e != Err::Ok) return got > 0 ? Err::Ok : e;
            size_t inBlock = (size_t)(pos - idx * kBlock);
            if (inBlock >= block.size()) break;
            size_t take = std::min(remaining, block.size() - inBlock);
            memcpy(dst, block.data() + inBlock, take);
            dst += take;
            pos += take;
            remaining -= take;
            got += take;
        }
        return Err::Ok;
    }

    Err writeAll(const std::string& path, const std::string& data) override {
        std::string p = normalizePath(path);
        Err e = Err::Unsupported;
        if (proto_ == Proto::Dav) {
            CURL* h = acquire();
            ReadSrc src{&data, 0};
            std::string url = davUrl(p);
            curl_easy_setopt(h, CURLOPT_URL, url.c_str());
            curl_easy_setopt(h, CURLOPT_UPLOAD, 1L);
            curl_easy_setopt(h, CURLOPT_READFUNCTION, readCb);
            curl_easy_setopt(h, CURLOPT_READDATA, &src);
            curl_easy_setopt(h, CURLOPT_SEEKFUNCTION, seekCb);
            curl_easy_setopt(h, CURLOPT_SEEKDATA, &src);
            curl_easy_setopt(h, CURLOPT_INFILESIZE_LARGE, (curl_off_t)data.size());
            curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, discardCb);
            e = perform(h, true);
            release(h);
        } else {
            CURL* h = acquire();
            ReadSrc src{&data, 0};
            std::string url = fileUrl(p);
            curl_easy_setopt(h, CURLOPT_URL, url.c_str());
            curl_easy_setopt(h, CURLOPT_UPLOAD, 1L);
            curl_easy_setopt(h, CURLOPT_READFUNCTION, readCb);
            curl_easy_setopt(h, CURLOPT_READDATA, &src);
            curl_easy_setopt(h, CURLOPT_SEEKFUNCTION, seekCb);
            curl_easy_setopt(h, CURLOPT_SEEKDATA, &src);
            curl_easy_setopt(h, CURLOPT_INFILESIZE_LARGE, (curl_off_t)data.size());
            curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, discardCb);
            e = perform(h, false);
            release(h);
        }
        touch(p);
        return e;
    }

    Err makeDir(const std::string& path) override {
        std::string p = normalizePath(path);
        Err e;
        if (proto_ == Proto::Dav) e = davSimple("MKCOL", p, "");
        else if (proto_ == Proto::Ftp) e = ftpQuote({"MKD " + absPath(p)});
        else e = ftpQuote({"mkdir " + sftpArg(absPath(p))});
        touch(p);
        return e;
    }

    Err removeFile(const std::string& path) override {
        std::string p = normalizePath(path);
        Err e;
        if (proto_ == Proto::Dav) e = davSimple("DELETE", p, "");
        else if (proto_ == Proto::Ftp) e = ftpQuote({"DELE " + absPath(p)});
        else e = ftpQuote({"rm " + sftpArg(absPath(p))});
        touch(p);
        return e;
    }

    Err removeDir(const std::string& path) override {
        std::string p = normalizePath(path);
        Err e;
        if (proto_ == Proto::Dav) {
            std::vector<FileEntry> items;
            if (list(p, items) == Err::Ok && !items.empty()) return Err::NotEmpty;
            e = davSimple("DELETE", p, "");
        } else {
            if (proto_ == Proto::Ftp) e = ftpQuote({"RMD " + absPath(p)});
            else e = ftpQuote({"rmdir " + sftpArg(absPath(p))});
            if (e != Err::Ok) {
                invalidate();
                std::vector<FileEntry> items;
                if (list(p, items) == Err::Ok && !items.empty()) e = Err::NotEmpty;
            }
        }
        touch(p);
        return e;
    }

    Err rename(const std::string& from, const std::string& to) override {
        std::string a = normalizePath(from), b = normalizePath(to);
        Err e;
        if (proto_ == Proto::Dav) {
            CURL* h = acquire();
            std::string url = davUrl(a);
            std::string dest = "Destination: " + origin_ + urlEncodePath(davPath(b));
            struct curl_slist* hs = nullptr;
            hs = curl_slist_append(hs, dest.c_str());
            hs = curl_slist_append(hs, "Overwrite: T");
            curl_easy_setopt(h, CURLOPT_URL, url.c_str());
            curl_easy_setopt(h, CURLOPT_CUSTOMREQUEST, "MOVE");
            curl_easy_setopt(h, CURLOPT_HTTPHEADER, hs);
            curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, discardCb);
            e = perform(h, true);
            curl_slist_free_all(hs);
            release(h);
        } else if (proto_ == Proto::Ftp) {
            e = ftpQuote({"RNFR " + absPath(a), "RNTO " + absPath(b)});
        } else {
            e = ftpQuote({"rename " + sftpArg(absPath(a)) + " " + sftpArg(absPath(b))});
        }
        touch(a);
        touch(b);
        return e;
    }

    bool test(std::string& message) override {
        invalidate();
        std::vector<FileEntry> items;
        Err e = list("/", items);
        if (e == Err::Ok) {
            message = "Conexión correcta. Elementos en la carpeta raíz: " + std::to_string(items.size()) + ".";
            return true;
        }
        message = std::string("No se pudo conectar: ") + errText(e);
        if (!lastError_.empty()) message += " (" + lastError_ + ")";
        return false;
    }

    void invalidate() override {
        std::lock_guard<std::mutex> g(mu_);
        dirCache_.clear();
        blocks_.clear();
        lru_.clear();
        cacheBytes_ = 0;
    }

private:
    // ---------- utilidades ----------
    static int64_t nowUnix() {
        return (int64_t)std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    }

    std::string absPath(const std::string& p) const {  // ruta absoluta en el servidor
        return root_ == "/" ? p : (p == "/" ? root_ : root_ + p);
    }
    std::string relCmd(const std::string& p) const {  // FTP: relativa al directorio raíz de la unidad
        std::string a = p.size() > 1 ? p.substr(1) : std::string();
        return a;
    }
    static std::string sftpArg(const std::string& s) { return "\"" + s + "\""; }

    std::string hostPart() const {
        std::string h = cfg_.host;
        size_t sch = h.find("://");
        if (sch != std::string::npos) h = h.substr(sch + 3);
        while (!h.empty() && h.back() == '/') h.pop_back();
        if (cfg_.port > 0 && h.find(':') == std::string::npos) h += ":" + std::to_string(cfg_.port);
        return h;
    }

    std::string fileUrl(const std::string& p) const {
        std::string full = absPath(p);
        if (proto_ == Proto::Ftp) {
            std::string rel = full.size() > 1 ? full.substr(1) : std::string();
            return std::string(cfg_.tls && cfg_.port == 990 ? "ftps://" : "ftp://") + hostPart() + "/" + urlEncodePath(rel);
        }
        return std::string("sftp://") + hostPart() + urlEncodePath(full);
    }
    std::string dirUrl(const std::string& p) const {
        std::string u = fileUrl(p);
        if (u.empty() || u.back() != '/') u += "/";
        return u;
    }
    std::string davPath(const std::string& p) const {
        std::string base = basePath_ == "/" ? "" : basePath_;
        std::string full = root_ == "/" ? p : (p == "/" ? root_ : root_ + p);
        return normalizePath(base + full);
    }
    std::string davUrl(const std::string& p) const {
        std::string path = davPath(p);
        return origin_ + urlEncodePath(path);
    }

    CURL* acquire() {
        CURL* h = nullptr;
        {
            std::lock_guard<std::mutex> g(poolMu_);
            if (!idle_.empty()) { h = idle_.back(); idle_.pop_back(); }
        }
        if (!h) h = curl_easy_init();
        curl_easy_reset(h);
        curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 15L);
        curl_easy_setopt(h, CURLOPT_LOW_SPEED_LIMIT, 1L);
        curl_easy_setopt(h, CURLOPT_LOW_SPEED_TIME, 45L);
        curl_easy_setopt(h, CURLOPT_ERRORBUFFER, errbuf());
        errbuf()[0] = 0;
        if (!cfg_.user.empty()) curl_easy_setopt(h, CURLOPT_USERNAME, cfg_.user.c_str());
        if (!cfg_.password.empty()) curl_easy_setopt(h, CURLOPT_PASSWORD, cfg_.password.c_str());
        if (proto_ == Proto::Ftp) {
            curl_easy_setopt(h, CURLOPT_FTP_SKIP_PASV_IP, 1L);
            curl_easy_setopt(h, CURLOPT_FTP_FILEMETHOD, (long)CURLFTPMETHOD_SINGLECWD);
            if (cfg_.tls) {
                curl_easy_setopt(h, CURLOPT_USE_SSL, (long)CURLUSESSL_ALL);
                curl_easy_setopt(h, CURLOPT_SSL_VERIFYPEER, cfg_.verifyCert ? 1L : 0L);
                curl_easy_setopt(h, CURLOPT_SSL_VERIFYHOST, cfg_.verifyCert ? 2L : 0L);
                curl_easy_setopt(h, CURLOPT_SSL_OPTIONS, (long)(CURLSSLOPT_REVOKE_BEST_EFFORT | CURLSSLOPT_NATIVE_CA));
            }
        } else if (proto_ == Proto::Sftp) {
            if (!cfg_.sshKeyFile.empty()) {
                curl_easy_setopt(h, CURLOPT_SSH_PRIVATE_KEYFILE, cfg_.sshKeyFile.c_str());
                curl_easy_setopt(h, CURLOPT_KEYPASSWD, cfg_.password.c_str());
                curl_easy_setopt(h, CURLOPT_SSH_AUTH_TYPES, (long)(CURLSSH_AUTH_PUBLICKEY | CURLSSH_AUTH_PASSWORD | CURLSSH_AUTH_KEYBOARD));
            }
            if (!cfg_.sshFingerprint.empty()) {
                std::string f = cfg_.sshFingerprint;
                if (f.compare(0, 7, "SHA256:") == 0) f = f.substr(7);
                while (!f.empty() && f.back() == '=') f.pop_back();
                curl_easy_setopt(h, CURLOPT_SSH_HOST_PUBLIC_KEY_SHA256, f.c_str());
            }
        } else {
            curl_easy_setopt(h, CURLOPT_HTTPAUTH, (long)CURLAUTH_ANY);
            curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 1L);
            curl_easy_setopt(h, CURLOPT_SSL_VERIFYPEER, cfg_.verifyCert ? 1L : 0L);
            curl_easy_setopt(h, CURLOPT_SSL_VERIFYHOST, cfg_.verifyCert ? 2L : 0L);
            curl_easy_setopt(h, CURLOPT_SSL_OPTIONS, (long)(CURLSSLOPT_REVOKE_BEST_EFFORT | CURLSSLOPT_NATIVE_CA));
            curl_easy_setopt(h, CURLOPT_USERAGENT, "ServiciosRadioDrive");
        }
        return h;
    }

    void release(CURL* h) {
        std::lock_guard<std::mutex> g(poolMu_);
        if ((int)idle_.size() < kMaxHandles) idle_.push_back(h);
        else curl_easy_cleanup(h);
    }

    char* errbuf() {
        thread_local char buf[CURL_ERROR_SIZE];
        return buf;
    }

    Err mapCurl(CURLcode rc, long http, bool isHttp) {
        if (rc == CURLE_OK) {
            if (!isHttp) return Err::Ok;
            if (http >= 200 && http < 300) return Err::Ok;
            switch (http) {
                case 401: return Err::Auth;
                case 403: return Err::Denied;
                case 404: case 410: return Err::NotFound;
                case 405: return Err::Exists;
                case 409: return Err::NotFound;
                case 412: return Err::Exists;
                case 423: return Err::Denied;
                case 507: return Err::NoSpace;
                default: return Err::IO;
            }
        }
        lastError_ = errbuf()[0] ? errbuf() : curl_easy_strerror(rc);
        switch (rc) {
            case CURLE_COULDNT_RESOLVE_HOST:
            case CURLE_COULDNT_CONNECT:
            case CURLE_OPERATION_TIMEDOUT:
            case CURLE_SEND_ERROR:
            case CURLE_RECV_ERROR:
            case CURLE_GOT_NOTHING:
            case CURLE_SSL_CONNECT_ERROR:
                return Err::Offline;
            case CURLE_LOGIN_DENIED:
            case CURLE_AUTH_ERROR:
                return Err::Auth;
            case CURLE_REMOTE_ACCESS_DENIED:
                return Err::NotFound;  // CWD fallido en FTP/SFTP: la ruta no existe o no es accesible
            case CURLE_FTP_COULDNT_RETR_FILE:
            case CURLE_REMOTE_FILE_NOT_FOUND:
                return Err::NotFound;
            case CURLE_UPLOAD_FAILED:
                return Err::Denied;
            case CURLE_QUOTE_ERROR:
                return Err::IO;
            case CURLE_HTTP_RETURNED_ERROR:
                return http == 404 ? Err::NotFound : (http == 401 ? Err::Auth : Err::IO);
            default:
                return Err::IO;
        }
    }

    Err perform(CURL* h, bool isHttp) {
        CURLcode rc = curl_easy_perform(h);
        long http = 0;
        if (isHttp) curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &http);
        return mapCurl(rc, http, isHttp);
    }

    void touch(const std::string& p) {
        std::lock_guard<std::mutex> g(mu_);
        dirCache_.erase(parentPath(p));
        dirCache_.erase(p);
        // fuera los bloques de ese fichero
        for (auto it = blocks_.begin(); it != blocks_.end();) {
            if (it->first.path == p) {
                cacheBytes_ -= it->second.data.size();
                lru_.erase(it->second.lru);
                it = blocks_.erase(it);
            } else ++it;
        }
    }

    bool cachedLookup(const std::string& p, FileEntry& out) {
        std::lock_guard<std::mutex> g(mu_);
        auto it = dirCache_.find(parentPath(p));
        if (it == dirCache_.end()) return false;
        if (std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - it->second.t).count() >= kDirTtlSec) return false;
        std::string name = baseName(p);
        for (auto& e : it->second.items)
            if (e.name == name) { out = e; return true; }
        return false;
    }

    // ---------- FTP / SFTP ----------
    Err ftpList(const std::string& p, bool mlsd, std::string& text) {
        CURL* h = acquire();
        std::string url = dirUrl(p);
        WriteSink sink;
        sink.out = &text;
        curl_easy_setopt(h, CURLOPT_URL, url.c_str());
        curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, writeCb);
        curl_easy_setopt(h, CURLOPT_WRITEDATA, &sink);
        if (mlsd) curl_easy_setopt(h, CURLOPT_CUSTOMREQUEST, "MLSD");
        Err e = perform(h, false);
        release(h);
        return e;
    }

    Err sftpList(const std::string& p, std::string& text) {
        CURL* h = acquire();
        std::string url = dirUrl(p);
        WriteSink sink;
        sink.out = &text;
        curl_easy_setopt(h, CURLOPT_URL, url.c_str());
        curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, writeCb);
        curl_easy_setopt(h, CURLOPT_WRITEDATA, &sink);
        Err e = perform(h, false);
        release(h);
        return e;
    }

    Err ftpQuote(const std::vector<std::string>& cmds) {
        for (auto& c : cmds)
            if (c.find('\r') != std::string::npos || c.find('\n') != std::string::npos) return Err::Denied;
        CURL* h = acquire();
        struct curl_slist* q = nullptr;
        for (auto& c : cmds) q = curl_slist_append(q, c.c_str());
        std::string url = dirUrl("/");
        curl_easy_setopt(h, CURLOPT_URL, url.c_str());
        curl_easy_setopt(h, CURLOPT_QUOTE, q);
        curl_easy_setopt(h, CURLOPT_NOBODY, 1L);
        Err e = perform(h, false);
        curl_slist_free_all(q);
        release(h);
        return e;
    }

    // ---------- lectura ----------
    Err fetchRange(const std::string& p, uint64_t off, size_t len, std::string& out) {
        CURL* h = acquire();
        std::string url = proto_ == Proto::Dav ? davUrl(p) : fileUrl(p);
        char range[64];
        snprintf(range, sizeof range, "%llu-%llu", (unsigned long long)off, (unsigned long long)(off + len - 1));
        WriteSink sink;
        out.clear();
        out.reserve(len);
        sink.out = &out;
        sink.limit = len;
        sink.h = h;
        sink.offset = off;
        sink.wantRangeCheck = proto_ == Proto::Dav;
        curl_easy_setopt(h, CURLOPT_URL, url.c_str());
        curl_easy_setopt(h, CURLOPT_RANGE, range);
        curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, writeCb);
        curl_easy_setopt(h, CURLOPT_WRITEDATA, &sink);
        CURLcode rc = curl_easy_perform(h);
        long http = 0;
        if (proto_ == Proto::Dav) curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &http);
        Err e;
        if (rc == CURLE_WRITE_ERROR && out.size() >= len) e = Err::Ok;  // corte voluntario al tener lo pedido
        else e = mapCurl(rc, http, proto_ == Proto::Dav);
        release(h);
        if (e == Err::Ok && out.size() > len) out.resize(len);
        return e;
    }

    Err getBlock(const std::string& p, uint64_t idx, const FileEntry& fe, std::string& out) {
        BlockKey key{p, idx};
        bool sequential = false;
        {
            std::lock_guard<std::mutex> g(mu_);
            auto it = blocks_.find(key);
            if (it != blocks_.end()) {
                if (it->second.size == fe.size && it->second.mtime == fe.mtime) {
                    lru_.splice(lru_.begin(), lru_, it->second.lru);
                    out = it->second.data;
                    lastIdx_[p] = idx;
                    return Err::Ok;
                }
                cacheBytes_ -= it->second.data.size();
                lru_.erase(it->second.lru);
                blocks_.erase(it);
            }
            auto li = lastIdx_.find(p);
            sequential = li != lastIdx_.end() && li->second + 1 == idx;
            lastIdx_[p] = idx;
        }
        uint64_t blockStart = idx * kBlock;
        uint64_t nBlocks = sequential ? 4 : 1;
        // no pasar de lo que cabe en la cache ni del final del fichero
        uint64_t maxBlocks = std::max<uint64_t>(1, cacheLimit_ / kBlock / 2);
        nBlocks = std::min(nBlocks, maxBlocks);
        uint64_t want = std::min<uint64_t>(nBlocks * kBlock, fe.size - blockStart);
        std::string data;
        Err e = fetchRange(p, blockStart, (size_t)want, data);
        if (e != Err::Ok) return e;
        std::lock_guard<std::mutex> g(mu_);
        for (uint64_t b = 0; b * kBlock < data.size(); b++) {
            BlockKey k{p, idx + b};
            std::string piece = data.substr((size_t)(b * kBlock), kBlock);
            if (b == 0) out = piece;
            auto ex = blocks_.find(k);
            if (ex != blocks_.end()) continue;
            lru_.push_front(k);
            BlockVal v;
            v.size = fe.size;
            v.mtime = fe.mtime;
            v.lru = lru_.begin();
            cacheBytes_ += piece.size();
            v.data = std::move(piece);
            blocks_[k] = std::move(v);
        }
        while (cacheBytes_ > cacheLimit_ && !lru_.empty()) {
            BlockKey victim = lru_.back();
            auto it = blocks_.find(victim);
            if (it != blocks_.end()) {
                cacheBytes_ -= it->second.data.size();
                blocks_.erase(it);
            }
            lru_.pop_back();
        }
        return Err::Ok;
    }

    // ---------- WebDAV ----------
    Err davPropfind(const std::string& p, int depth, std::string& resp, long& code) {
        CURL* h = acquire();
        std::string url = davUrl(p);
        if (depth == 1 && (url.empty() || url.back() != '/')) url += "/";
        static const char body[] =
            "<?xml version=\"1.0\" encoding=\"utf-8\"?><d:propfind xmlns:d=\"DAV:\"><d:prop>"
            "<d:resourcetype/><d:getcontentlength/><d:getlastmodified/></d:prop></d:propfind>";
        struct curl_slist* hs = nullptr;
        hs = curl_slist_append(hs, depth == 0 ? "Depth: 0" : "Depth: 1");
        hs = curl_slist_append(hs, "Content-Type: application/xml; charset=utf-8");
        WriteSink sink;
        resp.clear();
        sink.out = &resp;
        curl_easy_setopt(h, CURLOPT_URL, url.c_str());
        curl_easy_setopt(h, CURLOPT_CUSTOMREQUEST, "PROPFIND");
        curl_easy_setopt(h, CURLOPT_POSTFIELDS, body);
        curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE, (long)(sizeof(body) - 1));
        curl_easy_setopt(h, CURLOPT_HTTPHEADER, hs);
        curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, writeCb);
        curl_easy_setopt(h, CURLOPT_WRITEDATA, &sink);
        CURLcode rc = curl_easy_perform(h);
        curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &code);
        Err e = mapCurl(rc, code, true);
        if (rc == CURLE_OK && code == 207) e = Err::Ok;
        curl_slist_free_all(hs);
        release(h);
        return e;
    }

    Err davSimple(const char* method, const std::string& p, const std::string&) {
        CURL* h = acquire();
        std::string url = davUrl(p);
        curl_easy_setopt(h, CURLOPT_URL, url.c_str());
        curl_easy_setopt(h, CURLOPT_CUSTOMREQUEST, method);
        curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, discardCb);
        Err e = perform(h, true);
        release(h);
        return e;
    }

    DriveConfig cfg_;
    Proto proto_;
    std::string root_;
    std::string origin_, basePath_;
    std::string lastError_;

    std::mutex poolMu_;
    std::vector<CURL*> idle_;

    std::mutex mu_;
    std::map<std::string, DirCacheEntry> dirCache_;
    std::map<BlockKey, BlockVal> blocks_;
    std::list<BlockKey> lru_;
    std::map<std::string, uint64_t> lastIdx_;
    size_t cacheBytes_ = 0;
    size_t cacheLimit_ = 0;
};

}  // namespace

std::vector<std::pair<std::string, std::string>> supportedTypes() {
    return {
        {"ftp", "FTP / FTPS"},
        {"sftp", "SFTP (SSH)"},
        {"webdav", "WebDAV"},
        {"dropbox", "Dropbox"},
        {"gdrive", "Google Drive"},
    };
}

std::unique_ptr<Provider> makeProvider(const DriveConfig& cfg, std::string& error) {
    static std::once_flag once;
    std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
    if (cfg.type == "ftp") return std::unique_ptr<Provider>(new CurlProvider(cfg, Proto::Ftp));
    if (cfg.type == "sftp") return std::unique_ptr<Provider>(new CurlProvider(cfg, Proto::Sftp));
    if (cfg.type == "webdav") return std::unique_ptr<Provider>(new CurlProvider(cfg, Proto::Dav));
    if (auto c = makeCloudProvider(cfg, error)) return c;
    error = "Tipo de unidad no admitido todavia: " + cfg.type;
    return nullptr;
}

}  // namespace srd

// Copyright (c) 2026 Servicios de Radio. Todos los derechos reservados.
#include <windows.h>
#include <algorithm>
#include <cwchar>
#include <memory>
#include <string>
#include <vector>
#include "rclone_mount.h"

namespace srd {
namespace {
std::wstring installedExe() {
    // A privileged service never searches the interactive user's PATH.
    wchar_t path[32768]{};
    UINT n = GetSystemWindowsDirectoryW(path, 32768);
    if (!n || n >= 32768) return {};
    std::wstring volume(path, n);
    if (volume.size() < 3 || volume[1] != L':') return {};
    // Test dependency, installed separately by an administrator in a trusted folder.
    return volume.substr(0, 3) + L"Program Files\\rclone\\rclone.exe";
}

bool present(const std::wstring& path) {
    if (path.empty()) return false;
    const DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
}

bool winFspRegistered() {
    HKEY key = nullptr;
    auto err = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\WinFsp", 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key);
    if (err != ERROR_SUCCESS) err = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WinFsp", 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key);
    if (err != ERROR_SUCCESS) return false;
    RegCloseKey(key);
    return true;
}

std::wstring quote(const std::wstring& text) {
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (wchar_t c : text) {
        if (c == L'\\') { ++slashes; continue; }
        out.append(c == L'\"' ? 2 * slashes + 1 : slashes, L'\\');
        slashes = 0;
        out += c;
    }
    out.append(2 * slashes, L'\\');
    return out + L'\"';
}

struct ChildEnv {
    std::vector<wchar_t> data;
    ~ChildEnv() { if (!data.empty()) SecureZeroMemory(data.data(), data.size() * sizeof(wchar_t)); }
    void append(const std::wstring& line) { data.insert(data.end(), line.begin(), line.end()); data.push_back(L'\0'); }
};

bool webdavEnv(const DriveConfig& cfg, ChildEnv& env) {
    LPWCH inherited = GetEnvironmentStringsW();
    if (!inherited) return false;
    std::vector<std::wstring> vars;
    for (const wchar_t* p = inherited; *p; p += wcslen(p) + 1) {
        if (_wcsnicmp(p, L"RCLONE_", 7) != 0) vars.emplace_back(p);
    }
    FreeEnvironmentStringsW(inherited);
    vars.emplace_back(L"RCLONE_CONFIG_PRUEBA_TYPE=webdav");
    vars.emplace_back(L"RCLONE_CONFIG_PRUEBA_VENDOR=other");
    vars.emplace_back(L"RCLONE_CONFIG_PRUEBA_URL=" + utf8ToWide(cfg.host));
    vars.emplace_back(L"RCLONE_CONFIG_PRUEBA_USER=" + utf8ToWide(cfg.user));
    // Prototype mounts only a loopback WebDAV endpoint. The delegated provider/OAuth
    // credential path is deliberately not implemented or accepted here yet.
    if (!cfg.password.empty()) return false;
    std::sort(vars.begin(), vars.end(), [](const auto& a, const auto& b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; });
    for (const auto& s : vars) env.append(s);
    env.data.push_back(L'\0');
    return true;
}

bool loopbackWebdav(const DriveConfig& cfg) {
    // No production remote, no credentials, no TLS downgrade. Config path is isolated.
    return cfg.type == "webdav" && cfg.password.empty() && cfg.user.empty()
        && cfg.host == "http://127.0.0.1:39167/" && cfg.remotePath == "/";
}
}

bool prototypeAcceptsDrive(const DriveConfig& cfg) { return loopbackWebdav(cfg); }
struct DriveMount::Impl {
    HANDLE process = nullptr;
    HANDLE job = nullptr;
    std::wstring target;
};

DriveMount::DriveMount(const DriveConfig& cfg) : cfg_(cfg), impl_(new Impl) {}
DriveMount::~DriveMount() { stop(); }

bool DriveMount::start(std::string& error) {
    std::lock_guard<std::mutex> lock(mu_);
    auto fail = [&](std::string msg) { error = std::move(msg); st_ = {false, error}; return false; };
    if (impl_->process) return true;
    if (!prototypeAcceptsDrive(cfg_)) return fail("Esta compilación de prueba solo monta WebDAV local sin credenciales.");
    if (cfg_.letter.size() != 1 || cfg_.letter[0] < 'D' || cfg_.letter[0] > 'Z') return fail("La letra de unidad no es válida.");
    if (GetLogicalDrives() & (1u << (cfg_.letter[0] - 'A'))) return fail("La letra ya está en uso.");
    const auto exe = installedExe();
    if (!present(exe)) return fail("No se encuentra rclone en Program Files\\rclone.");
    if (!winFspRegistered()) return fail("WinFsp no está instalado.");
    ChildEnv env;
    if (!webdavEnv(cfg_, env)) return fail("No se pudo preparar el entorno de rclone.");
    impl_->target = utf8ToWide(cfg_.letter + ":");
    auto remote = cfg_.remotePath;
    while (!remote.empty() && remote.front() == '/') remote.erase(0, 1);
    const std::wstring cmd = quote(exe) + L" mount " + quote(L"prueba:" + utf8ToWide(remote)) + L" " + quote(impl_->target) +
        L" --config NUL --vfs-cache-mode off --read-only --buffer-size " + std::to_wstring(std::clamp(cfg_.readCacheMB, 0, 1024)) +
        L"M --volname " + quote(utf8ToWide(cfg_.name));
    std::vector<wchar_t> writable(cmd.begin(), cmd.end());
    writable.push_back(L'\0');
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job) return fail("No se pudo preparar la supervisión del montaje.");
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
    info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &info, sizeof info)) {
        CloseHandle(job);
        return fail("No se pudo configurar la supervisión del montaje.");
    }
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), writable.data(), nullptr, nullptr, FALSE,
                        CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                        env.data.data(), nullptr, &si, &pi)) {
        CloseHandle(job);
        return fail("No se pudo ejecutar rclone.");
    }
    if (!AssignProcessToJobObject(job, pi.hProcess) || ResumeThread(pi.hThread) == static_cast<DWORD>(-1)) {
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess); CloseHandle(job);
        return fail("No se pudo iniciar rclone bajo supervisión.");
    }
    CloseHandle(pi.hThread);
    impl_->job = job;
    impl_->process = pi.hProcess;
    st_ = {false, "Iniciando montaje de prueba"};
    error.clear();
    return true;
}

void DriveMount::stop() {
    std::lock_guard<std::mutex> lock(mu_);
    // Test fixtures only. A production integration must request a clean unmount
    // and verify pending uploads before replacing this hard stop.
    if (impl_->job) { CloseHandle(impl_->job); impl_->job = nullptr; }
    if (impl_->process) { WaitForSingleObject(impl_->process, 4000); CloseHandle(impl_->process); impl_->process = nullptr; }
    st_ = {false, "Desmontada"};
}

MountStatus DriveMount::status() {
    std::lock_guard<std::mutex> lock(mu_);
    if (!impl_->process) return st_;
    DWORD code = 0;
    if (!GetExitCodeProcess(impl_->process, &code) || code != STILL_ACTIVE) return {false, "rclone se detuvo. Código: " + std::to_string(code)};
    wchar_t label[MAX_PATH + 1]{};
    const bool available = GetVolumeInformationW((impl_->target + L"\\").c_str(), label, MAX_PATH + 1, nullptr, nullptr, nullptr, nullptr, 0)
        && utf8ToWide(cfg_.name) == label;
    return available ? MountStatus{true, "Montada con rclone y WinFsp"} : st_;
}

void mountBackendInit() {}
void mountBackendShutdown() {}
bool mountBackendPresent() { return present(installedExe()) && winFspRegistered(); }
}  // namespace srd

// Servicio de Windows "Servicios Radio Drive": monta las unidades al arrancar el sistema.
// Copyright (c) 2026 Servicios de Radio. Todos los derechos reservados.
#include <windows.h>
#include <sddl.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>

#include "../core/config.h"
#include "../core/ipc.h"
#include "../core/provider.h"
#include "dokan_fs.h"

#ifndef SRD_VERSION
#define SRD_VERSION "0.0.0"
#endif

namespace srd {

static std::mutex g_logMu;
void logLine(const std::string& s) {
    std::lock_guard<std::mutex> g(g_logMu);
    std::string path = configDir() + "\\service.log";
    WIN32_FILE_ATTRIBUTE_DATA fa;
    std::wstring wp = utf8ToWide(path);
    if (GetFileAttributesExW(wp.c_str(), GetFileExInfoStandard, &fa) && fa.nFileSizeLow > 1024 * 1024)
        DeleteFileW((wp + L".old").c_str()), MoveFileW(wp.c_str(), (wp + L".old").c_str());
    std::ofstream f(path, std::ios::app | std::ios::binary);
    SYSTEMTIME t;
    GetLocalTime(&t);
    char ts[64];
    snprintf(ts, sizeof ts, "%04d-%02d-%02d %02d:%02d:%02d ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    f << ts << s << "\r\n";
}

namespace {

using nlohmann::json;

std::mutex g_mu;  // protege drives y mounts
std::vector<DriveConfig> g_drives;
std::map<std::string, std::shared_ptr<DriveMount>> g_mounts;
std::atomic<bool> g_stop{false};
HANDLE g_stopEvent = nullptr;
SERVICE_STATUS_HANDLE g_statusHandle = nullptr;
SERVICE_STATUS g_status;

std::string usedLettersCsv() {
    std::string out;
    DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; i++)
        if (mask & (1u << i)) { out.push_back((char)('A' + i)); }
    return out;
}

DriveConfig* findDrive(const std::string& id) {
    for (auto& d : g_drives)
        if (d.id == id) return &d;
    return nullptr;
}

void mountOne(const DriveConfig& d) {
    if (!d.enabled) return;
    auto m = std::make_shared<DriveMount>(d);
    std::string err;
    m->start(err);  // si falla, queda el estado con el error; el vigilante reintenta
    g_mounts[d.id] = m;
}

void unmountOne(const std::string& id) {
    auto it = g_mounts.find(id);
    if (it == g_mounts.end()) return;
    it->second->stop();
    g_mounts.erase(it);
}

json driveJson(const DriveConfig& d) {
    json j = toJson(d, false);
    j["hasPassword"] = !d.password.empty();
    auto it = g_mounts.find(d.id);
    if (it != g_mounts.end()) {
        MountStatus s = it->second->status();
        j["mounted"] = s.mounted;
        j["status"] = s.message;
    } else {
        j["mounted"] = false;
        j["status"] = d.enabled ? "Sin montar" : "Desactivada";
    }
    return j;
}

std::string validate(const DriveConfig& d, const std::string& selfId) {
    if (d.name.empty()) return "Falta el nombre de la unidad.";
    bool typeOk = false;
    for (auto& t : supportedTypes()) typeOk |= t.first == d.type;
    if (!typeOk) return "Tipo de unidad no admitido.";
    bool cloudType = d.type == "dropbox" || d.type == "gdrive";
    if (d.host.empty() && !cloudType) return "Falta el servidor o la dirección.";
    if (d.letter.size() != 1 || d.letter[0] < 'A' || d.letter[0] > 'Z') return "Elige una letra de unidad (de la A a la Z).";
    if (d.letter == "A" || d.letter == "B" || d.letter == "C") return "Esa letra está reservada por Windows. Elige otra.";
    for (auto& o : g_drives) {
        if (o.id == selfId) continue;
        if (o.letter == d.letter) return "La letra " + d.letter + " ya la usa la unidad \"" + o.name + "\".";
        if (o.name == d.name) return "Ya existe una unidad con ese nombre.";
    }
    return "";
}

json handle(const json& req) {
    json resp;
    std::string cmd = req.value("cmd", "");
    if (cmd == "list") {
        std::lock_guard<std::mutex> g(g_mu);
        resp["ok"] = true;
        resp["drives"] = json::array();
        for (auto& d : g_drives) resp["drives"].push_back(driveJson(d));
        resp["usedLetters"] = usedLettersCsv();
        std::string ver;
        resp["dokan"] = dokanDriverPresent(ver);
        resp["version"] = SRD_VERSION;
        json types = json::array();
        for (auto& t : supportedTypes()) types.push_back({{"id", t.first}, {"name", t.second}});
        resp["types"] = types;
        return resp;
    }
    if (cmd == "add" || cmd == "update") {
        DriveConfig d = fromJson(req.value("drive", json::object()));
        std::lock_guard<std::mutex> g(g_mu);
        bool isUpdate = cmd == "update";
        DriveConfig* existing = isUpdate ? findDrive(d.id) : nullptr;
        if (isUpdate && !existing) { resp["ok"] = false; resp["error"] = "La unidad ya no existe."; return resp; }
        if (isUpdate && !req["drive"].contains("password") ) d.password = existing->password;
        if (isUpdate && req["drive"].value("keepPassword", false)) d.password = existing->password;
        if (!isUpdate) d.id = newId();
        std::string v = validate(d, isUpdate ? d.id : "");
        if (!v.empty()) { resp["ok"] = false; resp["error"] = v; return resp; }
        std::vector<DriveConfig> next = g_drives;
        if (isUpdate) { for (auto& x : next) if (x.id == d.id) x = d; }
        else next.push_back(d);
        std::string err;
        if (!saveConfig(next, err)) { resp["ok"] = false; resp["error"] = err; return resp; }
        if (isUpdate) unmountOne(d.id);
        g_drives = next;
        mountOne(d);
        resp["ok"] = true;
        resp["drive"] = driveJson(d);
        auto it = g_mounts.find(d.id);
        if (it != g_mounts.end() && !it->second->status().mounted) resp["warning"] = it->second->status().message;
        return resp;
    }
    if (cmd == "delete") {
        std::string id = req.value("id", "");
        std::lock_guard<std::mutex> g(g_mu);
        if (!findDrive(id)) { resp["ok"] = false; resp["error"] = "La unidad ya no existe."; return resp; }
        std::vector<DriveConfig> next;
        for (auto& x : g_drives) if (x.id != id) next.push_back(x);
        std::string err;
        if (!saveConfig(next, err)) { resp["ok"] = false; resp["error"] = err; return resp; }
        unmountOne(id);
        g_drives = next;
        resp["ok"] = true;
        return resp;
    }
    if (cmd == "test") {
        DriveConfig d = fromJson(req.value("drive", json::object()));
        {
            std::lock_guard<std::mutex> g(g_mu);
            DriveConfig* ex = d.id.empty() ? nullptr : findDrive(d.id);
            if (ex && (!req["drive"].contains("password") || req["drive"].value("keepPassword", false))) d.password = ex->password;
        }
        std::string perr;
        auto prov = makeProvider(d, perr);
        if (!prov) { resp["ok"] = false; resp["error"] = perr; return resp; }
        std::string msg;
        bool ok = prov->test(msg);
        resp["ok"] = true;
        resp["success"] = ok;
        resp["message"] = msg;
        return resp;
    }
    if (cmd == "remount") {
        std::string id = req.value("id", "");
        std::lock_guard<std::mutex> g(g_mu);
        DriveConfig* d = findDrive(id);
        if (!d) { resp["ok"] = false; resp["error"] = "La unidad ya no existe."; return resp; }
        unmountOne(id);
        mountOne(*d);
        resp["ok"] = true;
        resp["drive"] = driveJson(*d);
        return resp;
    }
    resp["ok"] = false;
    resp["error"] = "Orden desconocida.";
    return resp;
}

// Orden de compartir desde el menú del Explorador (cualquier usuario interactivo).
json handleShare(const json& req) {
    json resp;
    std::string cmd = req.value("cmd", "");
    std::string path = req.value("path", "");
    if ((cmd != "sharelink" && cmd != "invite") || path.size() < 3 || path[1] != ':') {
        resp["ok"] = false;
        resp["error"] = "Petición no válida.";
        return resp;
    }
    std::string letter(1, (char)toupper((unsigned char)path[0]));
    DriveConfig cfg;
    bool found = false;
    {
        std::lock_guard<std::mutex> g(g_mu);
        for (auto& d : g_drives)
            if (d.letter == letter) { cfg = d; found = true; }
    }
    if (!found) {
        resp["ok"] = false;
        resp["error"] = "Este elemento no está en una unidad de Servicios Radio Drive.";
        return resp;
    }
    std::string rel = path.substr(2);
    for (auto& c : rel) if (c == '\\') c = '/';
    if (rel.empty() || rel[0] != '/') rel = "/" + rel;
    std::string err;
    auto prov = makeProvider(cfg, err);
    if (!prov) { resp["ok"] = false; resp["error"] = err.empty() ? "No se pudo preparar la unidad." : err; return resp; }
    std::string msg, url;
    Err e;
    if (cmd == "sharelink") e = prov->shareLink(rel, url, msg);
    else {
        std::string email = req.value("email", "");
        if (email.find('@') == std::string::npos || email.find_first_of(" \r\n\t") != std::string::npos) { resp["ok"] = false; resp["error"] = "El correo no es válido."; return resp; }
        e = prov->invite(rel, email, req.value("edit", false), msg);
    }
    resp["ok"] = e == Err::Ok;
    if (e == Err::Ok) resp["url"] = url;
    else resp["error"] = msg.empty() ? std::string(errText(e)) : msg;
    return resp;
}

void serveClient(HANDLE pipe, json (*handler)(const json&)) {
    std::string in;
    char buf[65536];
    for (;;) {
        DWORD got = 0;
        BOOL ok = ReadFile(pipe, buf, sizeof buf, &got, nullptr);
        in.append(buf, got);
        if (ok) break;
        if (GetLastError() != ERROR_MORE_DATA) { in.clear(); break; }
        if (in.size() > 4 * 1024 * 1024) { in.clear(); break; }
    }
    if (!in.empty()) {
        json req = json::parse(in, nullptr, false);
        json resp;
        if (req.is_discarded() || !req.is_object()) { resp["ok"] = false; resp["error"] = "Petición no válida."; }
        else {
            try { resp = handler(req); }
            catch (const std::exception& e) { resp["ok"] = false; resp["error"] = std::string("Error interno: ") + e.what(); }
        }
        std::string out = resp.dump();
        DWORD w = 0;
        WriteFile(pipe, out.data(), (DWORD)out.size(), &w, nullptr);
        FlushFileBuffers(pipe);
    }
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
}

void pipeLoop(const wchar_t* name, const wchar_t* sddl, json (*handler)(const json&)) {
    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof sa;
    sa.bInheritHandle = FALSE;
    sa.lpSecurityDescriptor = nullptr;
    ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sa.lpSecurityDescriptor, nullptr);
    while (!g_stop) {
        HANDLE p = CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX, PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                    PIPE_UNLIMITED_INSTANCES, 2 * 1024 * 1024, 64 * 1024, 0, &sa);
        if (p == INVALID_HANDLE_VALUE) {
            logLine("No se pudo crear la tubería: " + std::to_string(GetLastError()));
            Sleep(2000);
            continue;
        }
        BOOL c = ConnectNamedPipe(p, nullptr) ? TRUE : (GetLastError() == ERROR_PIPE_CONNECTED);
        if (!c || g_stop) { CloseHandle(p); continue; }
        std::thread(serveClient, p, handler).detach();
    }
    if (sa.lpSecurityDescriptor) LocalFree(sa.lpSecurityDescriptor);
}

void watcherLoop() {
    // Reintenta montar las unidades que fallaron (por ejemplo, la letra estaba ocupada al arrancar).
    while (!g_stop) {
        for (int i = 0; i < 30 && !g_stop; i++) Sleep(1000);
        if (g_stop) break;
        std::lock_guard<std::mutex> g(g_mu);
        for (auto& d : g_drives) {
            if (!d.enabled) continue;
            auto it = g_mounts.find(d.id);
            if (it == g_mounts.end() || !it->second->status().mounted) {
                unmountOne(d.id);
                mountOne(d);
            }
        }
    }
}

void runService() {
    logLine(std::string("Servicio iniciado, versión ") + SRD_VERSION);
    dokanGlobalInit();
    {
        std::lock_guard<std::mutex> g(g_mu);
        std::string err;
        if (!loadConfig(g_drives, err)) logLine("Configuración: " + err);
        for (auto& d : g_drives) mountOne(d);
    }
    // Panel: solo SYSTEM y Administradores. Compartir: además los usuarios interactivos.
    std::thread pipe(pipeLoop, kPipeName, L"D:(A;;GA;;;SY)(A;;GA;;;BA)", &handle);
    std::thread pipe2(pipeLoop, kSharePipeName, L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;IU)", &handleShare);
    std::thread watcher(watcherLoop);
    WaitForSingleObject(g_stopEvent, INFINITE);
    g_stop = true;
    // despierta la tubería para que salga
    HANDLE c = CreateFileW(kPipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (c != INVALID_HANDLE_VALUE) CloseHandle(c);
    HANDLE c2 = CreateFileW(kSharePipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (c2 != INVALID_HANDLE_VALUE) CloseHandle(c2);
    pipe.join();
    pipe2.join();
    watcher.join();
    {
        std::lock_guard<std::mutex> g(g_mu);
        for (auto& kv : g_mounts) kv.second->stop();
        g_mounts.clear();
    }
    dokanGlobalShutdown();
    logLine("Servicio detenido");
}

void setState(DWORD state, DWORD waitHint = 0) {
    g_status.dwCurrentState = state;
    g_status.dwWaitHint = waitHint;
    g_status.dwControlsAccepted = state == SERVICE_START_PENDING ? 0 : (SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN);
    if (g_statusHandle) SetServiceStatus(g_statusHandle, &g_status);
}

DWORD WINAPI ctrlHandler(DWORD ctrl, DWORD, LPVOID, LPVOID) {
    if (ctrl == SERVICE_CONTROL_STOP || ctrl == SERVICE_CONTROL_SHUTDOWN) {
        setState(SERVICE_STOP_PENDING, 30000);
        SetEvent(g_stopEvent);
        return NO_ERROR;
    }
    return ctrl == SERVICE_CONTROL_INTERROGATE ? NO_ERROR : ERROR_CALL_NOT_IMPLEMENTED;
}

void WINAPI serviceMain(DWORD, LPWSTR*) {
    g_statusHandle = RegisterServiceCtrlHandlerExW(kServiceName, ctrlHandler, nullptr);
    memset(&g_status, 0, sizeof g_status);
    g_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    setState(SERVICE_START_PENDING, 10000);
    g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    setState(SERVICE_RUNNING);
    runService();
    setState(SERVICE_STOPPED);
}

}  // namespace
}  // namespace srd

int wmain(int argc, wchar_t** argv) {
    using namespace srd;
    if (argc > 1 && wcscmp(argv[1], L"--console") == 0) {
        g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        SetConsoleCtrlHandler([](DWORD) -> BOOL { SetEvent(g_stopEvent); return TRUE; }, TRUE);
        runService();
        return 0;
    }
    SERVICE_TABLE_ENTRYW table[] = {{(LPWSTR)kServiceName, serviceMain}, {nullptr, nullptr}};
    if (!StartServiceCtrlDispatcherW(table)) return 1;
    return 0;
}

// Copyright (c) 2026 Servicios de Radio. Todos los derechos reservados.
#include "config.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <sstream>

#ifdef _WIN32
#include <windows.h>
#include <wincrypt.h>
#include <shlobj.h>
#endif

namespace srd {

static const char* B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64Encode(const std::string& in) {
    std::string out;
    size_t i = 0;
    while (i + 2 < in.size()) {
        unsigned v = ((unsigned char)in[i] << 16) | ((unsigned char)in[i + 1] << 8) | (unsigned char)in[i + 2];
        out.push_back(B64[v >> 18]); out.push_back(B64[(v >> 12) & 63]);
        out.push_back(B64[(v >> 6) & 63]); out.push_back(B64[v & 63]);
        i += 3;
    }
    if (i + 1 == in.size()) {
        unsigned v = (unsigned char)in[i] << 16;
        out.push_back(B64[v >> 18]); out.push_back(B64[(v >> 12) & 63]); out += "==";
    } else if (i + 2 == in.size()) {
        unsigned v = ((unsigned char)in[i] << 16) | ((unsigned char)in[i + 1] << 8);
        out.push_back(B64[v >> 18]); out.push_back(B64[(v >> 12) & 63]);
        out.push_back(B64[(v >> 6) & 63]); out.push_back('=');
    }
    return out;
}

std::string base64Decode(const std::string& in) {
    std::string out;
    unsigned v = 0;
    int bits = 0;
    for (char c : in) {
        const char* p = nullptr;
        if (c == '=') break;
        for (int k = 0; k < 64; k++) if (B64[k] == c) { p = B64 + k; break; }
        if (!p) continue;
        v = (v << 6) | (unsigned)(p - B64);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back((char)((v >> bits) & 0xff));
        }
    }
    return out;
}

#ifdef _WIN32
std::string protectSecret(const std::string& plain) {
    DATA_BLOB in;
    in.pbData = (BYTE*)plain.data();
    in.cbData = (DWORD)plain.size();
    DATA_BLOB entropy;
    static const char ent[] = "ServiciosRadioDrive.v1";
    entropy.pbData = (BYTE*)ent;
    entropy.cbData = (DWORD)(sizeof(ent) - 1);
    DATA_BLOB out;
    if (!CryptProtectData(&in, L"ServiciosRadioDrive", &entropy, nullptr, nullptr, CRYPTPROTECT_LOCAL_MACHINE | CRYPTPROTECT_UI_FORBIDDEN, &out)) return std::string();
    std::string blob((char*)out.pbData, out.cbData);
    LocalFree(out.pbData);
    return "dpapi:" + base64Encode(blob);
}

bool unprotectSecret(const std::string& blob, std::string& plain) {
    if (blob.compare(0, 6, "dpapi:") != 0) return false;
    std::string raw = base64Decode(blob.substr(6));
    DATA_BLOB in;
    in.pbData = (BYTE*)raw.data();
    in.cbData = (DWORD)raw.size();
    DATA_BLOB entropy;
    static const char ent[] = "ServiciosRadioDrive.v1";
    entropy.pbData = (BYTE*)ent;
    entropy.cbData = (DWORD)(sizeof(ent) - 1);
    DATA_BLOB out;
    if (!CryptUnprotectData(&in, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return false;
    plain.assign((char*)out.pbData, out.cbData);
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return true;
}

std::string configDir() {
    wchar_t buf[MAX_PATH] = {0};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_COMMON_APPDATA, nullptr, 0, buf))) wcscpy_s(buf, L"C:\\ProgramData");
    std::wstring w = std::wstring(buf) + L"\\ServiciosRadioDriveRclonePrueba";
    CreateDirectoryW(w.c_str(), nullptr);
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], n, nullptr, nullptr);
    return s;
}
#else
#include <sys/stat.h>
#include <sys/types.h>
std::string protectSecret(const std::string& plain) {
    std::string x = plain;
    for (auto& c : x) c ^= 0x5a;
    return "dpapi:" + base64Encode(x);  // solo para pruebas fuera de Windows
}
bool unprotectSecret(const std::string& blob, std::string& plain) {
    if (blob.compare(0, 6, "dpapi:") != 0) return false;
    plain = base64Decode(blob.substr(6));
    for (auto& c : plain) c ^= 0x5a;
    return true;
}
std::string configDir() {
    const char* d = getenv("SRD_CONFIG_DIR");
    std::string dir = d ? d : "/tmp/srd-config";
    mkdir(dir.c_str(), 0700);
    return dir;
}
#endif

std::string configFile() {
#ifdef _WIN32
    return configDir() + "\\drives.json";
#else
    return configDir() + "/drives.json";
#endif
}

std::string newId() {
    static std::mt19937_64 rng(std::random_device{}() ^ (uint64_t)std::chrono::steady_clock::now().time_since_epoch().count());
    char buf[32];
    snprintf(buf, sizeof buf, "d%012llx", (unsigned long long)(rng() & 0xffffffffffffULL));
    return buf;
}

nlohmann::json toJson(const DriveConfig& d, bool withPassword) {
    nlohmann::json j;
    j["id"] = d.id;
    j["name"] = d.name;
    j["type"] = d.type;
    j["host"] = d.host;
    j["port"] = d.port;
    j["user"] = d.user;
    if (withPassword) j["password"] = d.password;
    j["remotePath"] = d.remotePath;
    j["letter"] = d.letter;
    j["tls"] = d.tls;
    j["verifyCert"] = d.verifyCert;
    j["sshKeyFile"] = d.sshKeyFile;
    j["sshFingerprint"] = d.sshFingerprint;
    j["readCacheMB"] = d.readCacheMB;
    j["writeBufferMB"] = d.writeBufferMB;
    j["enabled"] = d.enabled;
    return j;
}

DriveConfig fromJson(const nlohmann::json& j) {
    DriveConfig d;
    auto s = [&](const char* k, std::string& dst) { if (j.contains(k) && j[k].is_string()) dst = j[k].get<std::string>(); };
    auto i = [&](const char* k, int& dst) { if (j.contains(k) && j[k].is_number()) dst = j[k].get<int>(); };
    auto b = [&](const char* k, bool& dst) { if (j.contains(k) && j[k].is_boolean()) dst = j[k].get<bool>(); };
    s("id", d.id); s("name", d.name); s("type", d.type); s("host", d.host);
    i("port", d.port); s("user", d.user); s("password", d.password);
    s("remotePath", d.remotePath); s("letter", d.letter);
    b("tls", d.tls); b("verifyCert", d.verifyCert);
    s("sshKeyFile", d.sshKeyFile); s("sshFingerprint", d.sshFingerprint);
    i("readCacheMB", d.readCacheMB); i("writeBufferMB", d.writeBufferMB);
    b("enabled", d.enabled);
    if (d.remotePath.empty()) d.remotePath = "/";
    // letra: solo la letra, en mayuscula
    if (!d.letter.empty()) {
        char c = d.letter[0];
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        d.letter = std::string(1, c);
    }
    return d;
}

bool loadConfig(std::vector<DriveConfig>& out, std::string& error) {
    out.clear();
    std::ifstream f(configFile(), std::ios::binary);
    if (!f) return true;  // sin fichero = sin unidades
    std::stringstream ss;
    ss << f.rdbuf();
    nlohmann::json j = nlohmann::json::parse(ss.str(), nullptr, false);
    if (j.is_discarded() || !j.contains("drives") || !j["drives"].is_array()) {
        error = "El fichero de configuración está dañado.";
        return false;
    }
    for (auto& e : j["drives"]) {
        DriveConfig d = fromJson(e);
        if (e.contains("password_enc") && e["password_enc"].is_string()) {
            std::string plain;
            if (unprotectSecret(e["password_enc"].get<std::string>(), plain)) d.password = plain;
        }
        if (d.id.empty()) d.id = newId();
        out.push_back(d);
    }
    return true;
}

bool saveConfig(const std::vector<DriveConfig>& drives, std::string& error) {
    nlohmann::json j;
    j["version"] = 1;
    j["drives"] = nlohmann::json::array();
    for (const auto& d : drives) {
        nlohmann::json e = toJson(d, false);
        std::string enc = protectSecret(d.password);
        if (enc.empty() && !d.password.empty()) { error = "No se pudo cifrar la clave."; return false; }
        e["password_enc"] = enc;
        j["drives"].push_back(e);
    }
    std::string path = configFile();
    std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) { error = "No se pudo escribir la configuración."; return false; }
        f << j.dump(2);
        if (!f) { error = "No se pudo escribir la configuración."; return false; }
    }
#ifdef _WIN32
    int wn = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
    std::wstring wp(wn, L'\0'); MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, &wp[0], wn);
    int tn = MultiByteToWideChar(CP_UTF8, 0, tmp.c_str(), -1, nullptr, 0);
    std::wstring wt(tn, L'\0'); MultiByteToWideChar(CP_UTF8, 0, tmp.c_str(), -1, &wt[0], tn);
    if (!MoveFileExW(wt.c_str(), wp.c_str(), MOVEFILE_REPLACE_EXISTING)) { error = "No se pudo guardar la configuración."; return false; }
#else
    if (std::rename(tmp.c_str(), path.c_str()) != 0) { error = "No se pudo guardar la configuración."; return false; }
#endif
    return true;
}

}  // namespace srd

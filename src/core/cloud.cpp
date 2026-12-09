// Servicios Radio Drive - proveedores de nube con API HTTP (Dropbox, Google Drive).
// Copyright (c) 2026 Servicios de Radio. Todos los derechos reservados.
#include "cloud.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <ctime>
#include <list>
#include <map>
#include <mutex>
#include <random>
#include <thread>

#include <curl/curl.h>
#include <nlohmann/json.hpp>

#include "config.h"

#include "keys.h"
#define SRD_DROPBOX_APPKEY (srd_keys::dropboxKey())
#define SRD_GOOGLE_CLIENT_ID (srd_keys::googleId())
#define SRD_GOOGLE_CLIENT_SECRET (srd_keys::googleSecret())

using nlohmann::json;

namespace srd {

// ---------------------------------------------------------------- SHA-256 y base64 url
std::string sha256Raw(const std::string& data) {
    static const uint32_t K[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::string m = data;
    uint64_t bits = (uint64_t)data.size() * 8;
    m.push_back((char)0x80);
    while (m.size() % 64 != 56) m.push_back(0);
    for (int i = 7; i >= 0; i--) m.push_back((char)((bits >> (i * 8)) & 0xff));
    auto rotr = [](uint32_t x, int n) { return (x >> n) | (x << (32 - n)); };
    for (size_t off = 0; off < m.size(); off += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; i++)
            w[i] = ((uint32_t)(unsigned char)m[off + i * 4] << 24) | ((uint32_t)(unsigned char)m[off + i * 4 + 1] << 16) |
                   ((uint32_t)(unsigned char)m[off + i * 4 + 2] << 8) | (uint32_t)(unsigned char)m[off + i * 4 + 3];
        for (int i = 16; i < 64; i++) {
            uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; i++) {
            uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            uint32_t ch = (e & f) ^ (~e & g);
            uint32_t t1 = hh + S1 + ch + K[i] + w[i];
            uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = S0 + mj;
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    std::string out;
    for (int i = 0; i < 8; i++)
        for (int k = 3; k >= 0; k--) out.push_back((char)((h[i] >> (k * 8)) & 0xff));
    return out;
}

std::string base64UrlEncode(const std::string& raw) {
    std::string s = base64Encode(raw);
    for (auto& c : s) { if (c == '+') c = '-'; else if (c == '/') c = '_'; }
    while (!s.empty() && s.back() == '=') s.pop_back();
    return s;
}

namespace {

std::string randomVerifier() {
    static const char* al = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~";
    std::random_device rd;
    std::string v;
    for (int i = 0; i < 64; i++) v.push_back(al[rd() % 66]);
    return v;
}

std::string urlEnc(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string o;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o.push_back((char)c);
        else { o.push_back('%'); o.push_back(hex[c >> 4]); o.push_back(hex[c & 15]); }
    }
    return o;
}

int64_t parseIso(const std::string& s) {
    int Y, M, D, h = 0, m = 0, sec = 0;
    if (sscanf(s.c_str(), "%d-%d-%dT%d:%d:%d", &Y, &M, &D, &h, &m, &sec) < 3) return 0;
    Y -= M <= 2;
    int era = (Y >= 0 ? Y : Y - 399) / 400;
    unsigned yoe = (unsigned)(Y - era * 400);
    unsigned doy = (153 * (M + (M > 2 ? -3 : 9)) + 2) / 5 + D - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = (int64_t)era * 146097 + (int64_t)doe - 719468;
    return days * 86400 + h * 3600 + m * 60 + sec;
}

// ---------------------------------------------------------------- HTTP
struct Resp {
    long code = 0;
    std::string body, location;
    CURLcode rc = CURLE_OK;
    std::string cerr;
};

struct Req {
    std::string method = "GET", url;
    std::vector<std::string> headers;
    const char* body = nullptr;
    size_t bodyLen = 0;
    bool hasBody = false;
    std::string range;
};

size_t wcb(char* p, size_t s, size_t n, void* u) { ((std::string*)u)->append(p, s * n); return s * n; }
size_t hcb(char* p, size_t s, size_t n, void* u) {
    std::string line(p, s * n);
    bool isLoc = line.size() > 9;
    for (size_t i = 0; isLoc && i < 9; i++) isLoc = tolower((unsigned char)line[i]) == "location:"[i];
    if (isLoc) {
        std::string v = line.substr(9);
        while (!v.empty() && (v.back() == '\r' || v.back() == '\n' || v.back() == ' ')) v.pop_back();
        size_t i = 0;
        while (i < v.size() && v[i] == ' ') i++;
        *(std::string*)u = v.substr(i);
    }
    return s * n;
}

Resp httpDo(const Req& r) {
    static std::once_flag once;
    std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
    thread_local CURL* h = nullptr;
    if (!h) h = curl_easy_init();
    Resp out;
    curl_easy_reset(h);
    char eb[CURL_ERROR_SIZE];
    eb[0] = 0;
    struct curl_slist* hs = nullptr;
    for (auto& x : r.headers) hs = curl_slist_append(hs, x.c_str());
    hs = curl_slist_append(hs, "Expect:");
    curl_easy_setopt(h, CURLOPT_URL, r.url.c_str());
    curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(h, CURLOPT_USERAGENT, "ServiciosRadioDrive");
    curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(h, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(h, CURLOPT_LOW_SPEED_TIME, 60L);
    curl_easy_setopt(h, CURLOPT_ERRORBUFFER, eb);
    curl_easy_setopt(h, CURLOPT_SSL_OPTIONS, (long)(CURLSSLOPT_REVOKE_BEST_EFFORT | CURLSSLOPT_NATIVE_CA));
    curl_easy_setopt(h, CURLOPT_HTTPHEADER, hs);
    curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, wcb);
    curl_easy_setopt(h, CURLOPT_WRITEDATA, &out.body);
    curl_easy_setopt(h, CURLOPT_HEADERFUNCTION, hcb);
    curl_easy_setopt(h, CURLOPT_HEADERDATA, &out.location);
    if (r.method != "GET") curl_easy_setopt(h, CURLOPT_CUSTOMREQUEST, r.method.c_str());
    if (r.hasBody) {
        curl_easy_setopt(h, CURLOPT_POSTFIELDS, r.body ? r.body : "");
        curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)r.bodyLen);
    }
    if (!r.range.empty()) curl_easy_setopt(h, CURLOPT_RANGE, r.range.c_str());
    out.rc = curl_easy_perform(h);
    curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &out.code);
    out.cerr = eb[0] ? eb : curl_easy_strerror(out.rc);
    curl_slist_free_all(hs);
    return out;
}

Req jsonReq(const std::string& method, const std::string& url, const json& j) {
    Req r;
    r.method = method;
    r.url = url;
    r.headers.push_back("Content-Type: application/json");
    r.hasBody = true;
    return r;
}

using Clock = std::chrono::steady_clock;
constexpr int kDirTtlSec = 5;
constexpr size_t kBlock = 1024 * 1024;

// ---------------------------------------------------------------- base comun
class CloudBase : public Provider {
public:
    explicit CloudBase(const DriveConfig& c) : cfg_(c) {
        cacheLimit_ = (size_t)std::max(0, c.readCacheMB) * 1024 * 1024;
        root_ = normalizePath(c.remotePath.empty() ? "/" : c.remotePath);
    }

    void invalidate() override {
        std::lock_guard<std::mutex> g(mu_);
        dirCache_.clear();
    }

protected:
    virtual bool refresh(std::string& err) = 0;
    virtual Err fetchRange(const std::string& path, uint64_t off, size_t len, std::string& out) = 0;

    // Peticion con token; reintenta una vez si el token caduca y varias veces en errores temporales.
    Resp api(Req r) {
        Resp resp;
        for (int attempt = 0; attempt < 4; attempt++) {
            std::string tok = token();
            Req q = r;
            q.headers.push_back("Authorization: Bearer " + tok);
            resp = httpDo(q);
            if (resp.rc != CURLE_OK) {
                lastError_ = resp.cerr;
                std::this_thread::sleep_for(std::chrono::milliseconds(500 * (attempt + 1)));
                continue;
            }
            if (resp.code == 401) {
                std::lock_guard<std::mutex> g(tokMu_);
                tokExpiry_ = Clock::time_point();
                if (attempt >= 1) break;
                continue;
            }
            if (resp.code == 429 || resp.code >= 500) {
                std::this_thread::sleep_for(std::chrono::seconds(1 << attempt));
                continue;
            }
            break;
        }
        return resp;
    }

    Err mapTransport(const Resp& r) const {
        if (r.rc != CURLE_OK) return Err::Offline;
        if (r.code == 401) return Err::Auth;
        if (r.code == 403) return Err::Denied;
        if (r.code == 404) return Err::NotFound;
        if (r.code == 507) return Err::NoSpace;
        return Err::IO;
    }

    std::string token() {
        std::lock_guard<std::mutex> g(tokMu_);
        if (!access_.empty() && Clock::now() < tokExpiry_) return access_;
        std::string err;
        if (!refresh(err)) { lastError_ = err; access_.clear(); return std::string(); }
        return access_;
    }
    void setToken(const std::string& t, int expiresIn) {
        access_ = t;
        tokExpiry_ = Clock::now() + std::chrono::seconds(std::max(60, expiresIn - 120));
    }

    // ---- cache de listados ----
    bool cachedDir(const std::string& p, std::vector<FileEntry>& out) {
        std::lock_guard<std::mutex> g(mu_);
        auto it = dirCache_.find(p);
        if (it == dirCache_.end()) return false;
        if (std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - it->second.first).count() >= kDirTtlSec) return false;
        out = it->second.second;
        return true;
    }
    void storeDir(const std::string& p, const std::vector<FileEntry>& v) {
        std::lock_guard<std::mutex> g(mu_);
        dirCache_[p] = {Clock::now(), v};
    }
    bool lookupInParent(const std::string& p, FileEntry& out) {
        std::vector<FileEntry> v;
        if (!cachedDir(parentPath(p), v)) return false;
        std::string n = baseName(p);
        for (auto& e : v) if (e.name == n) { out = e; return true; }
        return false;
    }
    void touch(const std::string& p) {
        std::lock_guard<std::mutex> g(mu_);
        dirCache_.erase(parentPath(p));
        dirCache_.erase(p);
        for (auto it = blocks_.begin(); it != blocks_.end();) {
            if (it->first.first == p) {
                cacheBytes_ -= it->second.data.size();
                lru_.erase(it->second.lru);
                it = blocks_.erase(it);
            } else ++it;
        }
    }

    // ---- lectura con bloques en RAM (sin disco) ----
    Err readImpl(const std::string& path, uint64_t offset, void* buf, size_t len, size_t& got) {
        got = 0;
        if (len == 0) return Err::Ok;
        char* dst = (char*)buf;
        if (cacheLimit_ == 0) {
            std::string out;
            Err e = fetchRange(path, offset, len, out);
            if (e != Err::Ok) return e;
            got = std::min(len, out.size());
            memcpy(dst, out.data(), got);
            return Err::Ok;
        }
        uint64_t pos = offset;
        while (got < len) {
            uint64_t idx = pos / kBlock;
            std::string data;
            if (!getBlock(path, idx, data)) {
                Err e = fetchRange(path, idx * kBlock, kBlock, data);
                if (e != Err::Ok) return got ? Err::Ok : e;
                putBlock(path, idx, data);
            }
            uint64_t inBlock = pos - idx * kBlock;
            if (inBlock >= data.size()) break;
            size_t take = (size_t)std::min<uint64_t>(len - got, data.size() - inBlock);
            memcpy(dst + got, data.data() + inBlock, take);
            got += take;
            pos += take;
            if (data.size() < kBlock) break;
        }
        return Err::Ok;
    }
    bool getBlock(const std::string& p, uint64_t idx, std::string& out) {
        std::lock_guard<std::mutex> g(mu_);
        auto it = blocks_.find({p, idx});
        if (it == blocks_.end()) return false;
        out = it->second.data;
        lru_.splice(lru_.begin(), lru_, it->second.lru);
        return true;
    }
    void putBlock(const std::string& p, uint64_t idx, const std::string& d) {
        std::lock_guard<std::mutex> g(mu_);
        auto key = std::make_pair(p, idx);
        if (blocks_.count(key)) return;
        lru_.push_front(key);
        blocks_[key] = {d, lru_.begin()};
        cacheBytes_ += d.size();
        while (cacheBytes_ > cacheLimit_ && !lru_.empty()) {
            auto k = lru_.back();
            lru_.pop_back();
            auto it = blocks_.find(k);
            if (it != blocks_.end()) { cacheBytes_ -= it->second.data.size(); blocks_.erase(it); }
        }
    }

    DriveConfig cfg_;
    std::string root_;
    std::string lastError_;
    std::mutex mu_, tokMu_;
    std::string access_;
    Clock::time_point tokExpiry_;
    std::map<std::string, std::pair<Clock::time_point, std::vector<FileEntry>>> dirCache_;
    struct Block { std::string data; std::list<std::pair<std::string, uint64_t>>::iterator lru; };
    std::map<std::pair<std::string, uint64_t>, Block> blocks_;
    std::list<std::pair<std::string, uint64_t>> lru_;
    size_t cacheBytes_ = 0, cacheLimit_ = 0;
};

// ---------------------------------------------------------------- Dropbox
std::string dropboxKey(const DriveConfig& c) {
    return c.host.empty() ? std::string(SRD_DROPBOX_APPKEY) : c.host;
}

class DropboxProvider : public CloudBase {
public:
    using CloudBase::CloudBase;

    Err stat(const std::string& path, FileEntry& out) override {
        std::string p = normalizePath(path);
        if (p == "/") { out = FileEntry(); out.isDir = true; return Err::Ok; }
        if (lookupInParent(p, out)) return Err::Ok;
        json j = {{"path", dbPath(p)}};
        Resp r;
        Err e = rpc("files/get_metadata", j, r);
        if (e != Err::Ok) return e;
        out = toEntry(json::parse(r.body, nullptr, false));
        out.name = baseName(p);
        return Err::Ok;
    }

    Err list(const std::string& path, std::vector<FileEntry>& out) override {
        std::string p = normalizePath(path);
        if (cachedDir(p, out)) return Err::Ok;
        out.clear();
        json j = {{"path", dbPath(p)}, {"limit", 2000}};
        std::string ep = "files/list_folder";
        for (;;) {
            Resp r;
            Err e = rpc(ep, j, r);
            if (e != Err::Ok) return e;
            json d = json::parse(r.body, nullptr, false);
            if (!d.is_object()) return Err::IO;
            for (auto& x : d["entries"]) out.push_back(toEntry(x));
            if (!d.value("has_more", false)) break;
            j = {{"cursor", d.value("cursor", "")}};
            ep = "files/list_folder/continue";
        }
        storeDir(p, out);
        return Err::Ok;
    }

    Err read(const std::string& path, uint64_t offset, void* buf, size_t len, size_t& got) override {
        return readImpl(normalizePath(path), offset, buf, len, got);
    }

    Err writeAll(const std::string& path, const std::string& data) override {
        std::string p = normalizePath(path);
        std::string dp = dbPath(p);
        Err e;
        if (data.size() <= kSingle) {
            e = upload("https://content.dropboxapi.com/2/files/upload",
                       {{"path", dp}, {"mode", "overwrite"}, {"mute", true}}, data.data(), data.size());
        } else {
            std::string sid;
            size_t off = 0;
            e = Err::Ok;
            {
                Resp r;
                e = uploadResp("https://content.dropboxapi.com/2/files/upload_session/start", {{"close", false}}, data.data(), kChunk, r);
                if (e == Err::Ok) {
                    json d = json::parse(r.body, nullptr, false);
                    sid = d.is_object() ? d.value("session_id", "") : "";
                    if (sid.empty()) e = Err::IO;
                    off = kChunk;
                }
            }
            while (e == Err::Ok && data.size() - off > kChunk) {
                json a = {{"cursor", {{"session_id", sid}, {"offset", off}}}, {"close", false}};
                Resp r;
                e = uploadResp("https://content.dropboxapi.com/2/files/upload_session/append_v2", a, data.data() + off, kChunk, r);
                off += kChunk;
            }
            if (e == Err::Ok) {
                json a = {{"cursor", {{"session_id", sid}, {"offset", off}}},
                          {"commit", {{"path", dp}, {"mode", "overwrite"}, {"mute", true}}}};
                Resp r;
                e = uploadResp("https://content.dropboxapi.com/2/files/upload_session/finish", a, data.data() + off, data.size() - off, r);
            }
        }
        touch(p);
        return e;
    }

    Err makeDir(const std::string& path) override {
        std::string p = normalizePath(path);
        Resp r;
        Err e = rpc("files/create_folder_v2", {{"path", dbPath(p)}, {"autorename", false}}, r);
        touch(p);
        return e;
    }

    Err removeFile(const std::string& path) override {
        std::string p = normalizePath(path);
        Resp r;
        Err e = rpc("files/delete_v2", {{"path", dbPath(p)}}, r);
        touch(p);
        return e;
    }

    Err removeDir(const std::string& path) override {
        std::string p = normalizePath(path);
        std::vector<FileEntry> items;
        invalidate();
        if (list(p, items) == Err::Ok && !items.empty()) return Err::NotEmpty;
        Resp r;
        Err e = rpc("files/delete_v2", {{"path", dbPath(p)}}, r);
        touch(p);
        return e;
    }

    Err rename(const std::string& from, const std::string& to) override {
        std::string a = normalizePath(from), b = normalizePath(to);
        // Dropbox no reemplaza al mover: si existe el destino, se borra antes (semantica de Windows con reemplazo)
        Resp r;
        Err e = rpc("files/move_v2", {{"from_path", dbPath(a)}, {"to_path", dbPath(b)}, {"autorename", false}}, r);
        touch(a);
        touch(b);
        return e;
    }

    bool test(std::string& message) override {
        Resp r = api(postNoArg("https://api.dropboxapi.com/2/users/get_current_account"));
        if (r.rc != CURLE_OK) { message = "No se pudo conectar con Dropbox: " + r.cerr; return false; }
        if (r.code != 200) { message = r.code == 401 ? "Dropbox no acepta la autorización. Vuelve a conectar la cuenta." : "Dropbox respondió con un error (" + std::to_string(r.code) + ")."; return false; }
        json d = json::parse(r.body, nullptr, false);
        std::string who = d.is_object() ? d.value("email", "") : "";
        message = "Conexión correcta con Dropbox" + (who.empty() ? std::string() : " (cuenta " + who + ")") + ".";
        return true;
    }

    bool space(uint64_t& total, uint64_t& fr) override {
        Req r = postNoArg("https://api.dropboxapi.com/2/users/get_space_usage");
        Resp resp = api(r);
        if (resp.code != 200) return false;
        json d = json::parse(resp.body, nullptr, false);
        if (!d.is_object() || !d.contains("allocation") || !d["allocation"].is_object()) return false;
        uint64_t used = d.value("used", (uint64_t)0);
        const json& al = d["allocation"];
        uint64_t allocated = al.value("allocated", (uint64_t)0);
        if (al.value(".tag", "") == "team") used = al.value("used", used);
        if (allocated == 0) return false;
        total = allocated;
        fr = allocated > used ? allocated - used : 0;
        return true;
    }

    static std::string dbMsg(const Resp& r) {
        if (r.rc != CURLE_OK) return "Sin conexión con Dropbox.";
        json d = json::parse(r.body, nullptr, false);
        std::string m = d.is_object() ? d.value("error_summary", "") : std::string();
        if (r.code == 401) return "Dropbox no acepta la autorización. Vuelve a conectar la cuenta en el panel.";
        if (m.find("missing_scope") != std::string::npos) return "Falta un permiso de Dropbox para compartir. Vuelve a conectar la cuenta.";
        return m.empty() ? "Dropbox respondió con un error (" + std::to_string(r.code) + ")." : "Dropbox: " + m;
    }

    Err shareLink(const std::string& path, std::string& url, std::string& msg) override {
        std::string p = normalizePath(path);
        if (p == "/") { msg = "No se puede compartir la raíz de la unidad."; return Err::Denied; }
        Resp r;
        Err e = rpc("sharing/create_shared_link_with_settings", {{"path", dbPath(p)}}, r);
        if (e == Err::Ok) {
            json d = json::parse(r.body, nullptr, false);
            url = d.is_object() ? d.value("url", "") : std::string();
            if (!url.empty()) return Err::Ok;
        } else if (r.code == 409 && r.body.find("shared_link_already_exists") != std::string::npos) {
            Resp r2;
            if (rpc("sharing/list_shared_links", {{"path", dbPath(p)}, {"direct_only", true}}, r2) == Err::Ok) {
                json d = json::parse(r2.body, nullptr, false);
                if (d.is_object() && d.contains("links") && d["links"].is_array() && !d["links"].empty()) {
                    url = d["links"][0].value("url", "");
                    if (!url.empty()) return Err::Ok;
                }
            }
        }
        msg = dbMsg(r);
        return e == Err::Ok ? Err::IO : e;
    }

    Err invite(const std::string& path, const std::string& email, bool canEdit, std::string& msg) override {
        std::string p = normalizePath(path);
        if (p == "/") { msg = "No se puede compartir la raíz de la unidad."; return Err::Denied; }
        FileEntry fe;
        Err se = stat(p, fe);
        if (se != Err::Ok) { msg = "No se encontró el elemento en Dropbox."; return se; }
        json member = {{".tag", "email"}, {"email", email}};
        Resp r;
        if (!fe.isDir) {
            Err e = rpc("sharing/add_file_member", {{"file", dbPath(p)}, {"members", json::array({member})}, {"access_level", {{".tag", canEdit ? "editor" : "viewer"}}}, {"quiet", false}}, r);
            if (e != Err::Ok) msg = dbMsg(r);
            return e;
        }
        Err e = rpc("sharing/share_folder", {{"path", dbPath(p)}}, r);
        if (e != Err::Ok) { msg = dbMsg(r); return e; }
        json d = json::parse(r.body, nullptr, false);
        std::string fid = d.is_object() ? d.value("shared_folder_id", "") : std::string();
        if (fid.empty() && d.is_object() && d.contains("async_job_id")) {
            std::string job = d.value("async_job_id", "");
            for (int i = 0; i < 20 && fid.empty(); i++) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1000));
                Resp jr;
                if (rpc("sharing/check_share_job_status", {{"async_job_id", job}}, jr) != Err::Ok) { msg = dbMsg(jr); return Err::IO; }
                json jd = json::parse(jr.body, nullptr, false);
                if (jd.is_object() && jd.value(".tag", "") == "complete") fid = jd.value("shared_folder_id", "");
                else if (jd.is_object() && jd.value(".tag", "") == "failed") { msg = "Dropbox no pudo compartir la carpeta."; return Err::IO; }
            }
        }
        if (fid.empty()) { msg = "Dropbox no devolvió la carpeta compartida."; return Err::IO; }
        json mem = {{"member", member}, {"access_level", {{".tag", canEdit ? "editor" : "viewer"}}}};
        Resp r3;
        e = rpc("sharing/add_folder_member", {{"shared_folder_id", fid}, {"members", json::array({mem})}, {"quiet", false}}, r3);
        if (e != Err::Ok) msg = dbMsg(r3);
        return e;
    }

protected:
    static constexpr size_t kSingle = 140u * 1024 * 1024;
    static constexpr size_t kChunk = 64u * 1024 * 1024;

    std::string dbPath(const std::string& p) const {
        std::string full = root_ == "/" ? p : (p == "/" ? root_ : root_ + p);
        return full == "/" ? std::string() : full;
    }

    FileEntry toEntry(const json& x) const {
        FileEntry e;
        if (!x.is_object()) return e;
        e.name = x.value("name", "");
        e.isDir = x.value(".tag", "") == "folder";
        e.size = e.isDir ? 0 : x.value("size", (uint64_t)0);
        e.mtime = parseIso(x.value("server_modified", ""));
        return e;
    }

    Req postNoArg(const std::string& url) {
        Req r;
        r.method = "POST";
        r.url = url;
        r.hasBody = true;
        return r;
    }

    Err mapDropbox(const Resp& r) {
        if (r.rc != CURLE_OK) return Err::Offline;
        if (r.code >= 200 && r.code < 300) return Err::Ok;
        if (r.code == 409) {
            const std::string& b = r.body;
            if (b.find("not_found") != std::string::npos) return Err::NotFound;
            if (b.find("conflict") != std::string::npos || b.find("to/") != std::string::npos) return Err::Exists;
            if (b.find("insufficient_space") != std::string::npos) return Err::NoSpace;
            if (b.find("not_empty") != std::string::npos) return Err::NotEmpty;
            if (b.find("no_write_permission") != std::string::npos || b.find("restricted") != std::string::npos) return Err::Denied;
            return Err::IO;
        }
        return mapTransport(r);
    }

    Err rpc(const std::string& ep, const json& j, Resp& out) {
        std::string body = j.dump();
        Req r = jsonReq("POST", "https://api.dropboxapi.com/2/" + ep, j);
        r.body = body.data();
        r.bodyLen = body.size();
        out = api(r);
        return mapDropbox(out);
    }

    Err uploadResp(const std::string& url, const json& arg, const char* data, size_t len, Resp& out) {
        Req r;
        r.method = "POST";
        r.url = url;
        r.headers.push_back("Dropbox-API-Arg: " + arg.dump(-1, ' ', true));
        r.headers.push_back("Content-Type: application/octet-stream");
        r.hasBody = true;
        r.body = data;
        r.bodyLen = len;
        out = api(r);
        return mapDropbox(out);
    }
    Err upload(const std::string& url, const json& arg, const char* data, size_t len) {
        Resp r;
        return uploadResp(url, arg, data, len, r);
    }

    Err fetchRange(const std::string& path, uint64_t off, size_t len, std::string& out) override {
        Req r;
        r.method = "POST";
        r.url = "https://content.dropboxapi.com/2/files/download";
        r.headers.push_back("Dropbox-API-Arg: " + json({{"path", dbPath(path)}}).dump(-1, ' ', true));
        r.hasBody = true;
        r.range = std::to_string(off) + "-" + std::to_string(off + len - 1);
        Resp resp = api(r);
        if (resp.rc == CURLE_OK && resp.code == 416) { out.clear(); return Err::Ok; }
        if (resp.rc == CURLE_OK && (resp.code == 200 || resp.code == 206)) {
            if (resp.code == 200 && resp.body.size() > len) {  // el servidor ignoro el rango
                if (off >= resp.body.size()) out.clear();
                else out = resp.body.substr((size_t)off, len);
            } else out = resp.body;
            return Err::Ok;
        }
        return mapDropbox(resp) == Err::Ok ? Err::IO : mapDropbox(resp);
    }

    bool refresh(std::string& err) override {
        std::string key = dropboxKey(cfg_);
        if (key.empty()) { err = "Falta la clave de aplicación de Dropbox."; return false; }
        if (cfg_.password.empty()) { err = "La cuenta de Dropbox no está conectada."; return false; }
        Req r;
        r.method = "POST";
        r.url = "https://api.dropboxapi.com/oauth2/token";
        r.headers.push_back("Content-Type: application/x-www-form-urlencoded");
        std::string body = "grant_type=refresh_token&refresh_token=" + urlEnc(cfg_.password) + "&client_id=" + urlEnc(key);
        r.hasBody = true;
        r.body = body.data();
        r.bodyLen = body.size();
        Resp resp = httpDo(r);
        if (resp.rc != CURLE_OK) { err = "Sin conexión con Dropbox: " + resp.cerr; return false; }
        json d = json::parse(resp.body, nullptr, false);
        if (resp.code != 200 || !d.is_object() || !d.contains("access_token")) { err = "Dropbox rechazó la autorización. Vuelve a conectar la cuenta."; return false; }
        setToken(d["access_token"].get<std::string>(), d.value("expires_in", 14400));
        return true;
    }
};

// ---------------------------------------------------------------- Google Drive
void googleCreds(const DriveConfig& c, std::string& id, std::string& secret) {
    id = SRD_GOOGLE_CLIENT_ID;
    secret = SRD_GOOGLE_CLIENT_SECRET;
    if (!c.host.empty()) {
        size_t colon = c.host.find(':');
        if (colon == std::string::npos) { id = c.host; secret.clear(); }
        else { id = c.host.substr(0, colon); secret = c.host.substr(colon + 1); }
    }
}

const char* kFolderMime = "application/vnd.google-apps.folder";
const char* kApi = "https://www.googleapis.com/drive/v3/";

class GDriveProvider : public CloudBase {
public:
    using CloudBase::CloudBase;

    Err stat(const std::string& path, FileEntry& out) override {
        std::string p = normalizePath(path);
        if (p == "/") { out = FileEntry(); out.isDir = true; return Err::Ok; }
        if (lookupInParent(p, out)) return Err::Ok;
        Node n;
        Err e = resolve(p, n);
        if (e != Err::Ok) return e;
        out = n.entry;
        out.name = baseName(p);
        return Err::Ok;
    }

    Err list(const std::string& path, std::vector<FileEntry>& out) override {
        std::string p = normalizePath(path);
        if (cachedDir(p, out)) return Err::Ok;
        Node dir;
        Err e = resolve(p, dir);
        if (e != Err::Ok) return e;
        if (!dir.entry.isDir) return Err::NotFound;
        out.clear();
        if (dir.id == "@v") {
            const char* names[] = {"Mi unidad", "Compartido conmigo", "Unidades compartidas"};
            for (const char* nm : names) {
                Node n;
                n.entry.name = nm;
                n.entry.isDir = true;
                n.id = std::string(nm) == "Mi unidad" ? myRootId() : (std::string(nm) == "Compartido conmigo" ? "@s" : "@d");
                n.t = Clock::now();
                out.push_back(n.entry);
                rememberId(joinPath(p, nm), n);
            }
            storeDir(p, out);
            return Err::Ok;
        }
        if (dir.id == "@d") {
            std::string tok;
            do {
                std::string url = std::string(kApi) + "drives?pageSize=100&fields=" + urlEnc("nextPageToken,drives(id,name)");
                if (!tok.empty()) url += "&pageToken=" + urlEnc(tok);
                Req r;
                r.url = url;
                Resp resp = api(r);
                if (resp.code != 200) return mapGoogle(resp);
                json d = json::parse(resp.body, nullptr, false);
                if (!d.is_object()) return Err::IO;
                for (auto& f : d["drives"]) {
                    Node n;
                    n.id = f.value("id", "");
                    n.entry.name = f.value("name", "");
                    n.entry.isDir = true;
                    n.t = Clock::now();
                    out.push_back(n.entry);
                    rememberId(joinPath(p, n.entry.name), n);
                }
                tok = d.value("nextPageToken", "");
            } while (!tok.empty());
            storeDir(p, out);
            return Err::Ok;
        }
        std::string pageToken;
        do {
            std::string q = dir.id == "@s" ? std::string("sharedWithMe=true and trashed=false") : "'" + dir.id + "' in parents and trashed=false";
            std::string url = std::string(kApi) + "files?q=" + urlEnc(q) +
                              "&fields=" + urlEnc("nextPageToken,files(id,name,mimeType,size,modifiedTime)") +
                              "&pageSize=1000&supportsAllDrives=true&includeItemsFromAllDrives=true&corpora=allDrives";
            if (!pageToken.empty()) url += "&pageToken=" + urlEnc(pageToken);
            Req r;
            r.url = url;
            Resp resp = api(r);
            if (resp.code != 200) return mapGoogle(resp);
            json d = json::parse(resp.body, nullptr, false);
            if (!d.is_object()) return Err::IO;
            for (auto& f : d["files"]) {
                Node n = toNode(f);
                out.push_back(n.entry);
                rememberId(joinPath(p, n.entry.name), n);
            }
            pageToken = d.value("nextPageToken", "");
        } while (!pageToken.empty());
        storeDir(p, out);
        return Err::Ok;
    }

    Err read(const std::string& path, uint64_t offset, void* buf, size_t len, size_t& got) override {
        return readImpl(normalizePath(path), offset, buf, len, got);
    }

    Err writeAll(const std::string& path, const std::string& data) override {
        std::string p = normalizePath(path);
        Node existing, parent;
        Err pe = resolve(parentPath(p), parent);
        if (pe != Err::Ok) return pe;
        if (parent.id[0] == '@') return Err::Denied;
        bool exists = resolve(p, existing) == Err::Ok;
        if (exists && existing.entry.isDir) return Err::Exists;
        Err e;
        if (data.empty()) {
            if (exists) e = uploadMedia(existing.id, data);
            else {
                json m = {{"name", baseName(p)}, {"parents", json::array({parent.id})}};
                std::string body = m.dump();
                Req r = jsonReq("POST", std::string(kApi) + "files?supportsAllDrives=true", m);
                r.body = body.data();
                r.bodyLen = body.size();
                Resp resp = api(r);
                e = resp.code == 200 ? Err::Ok : mapGoogle(resp);
            }
        } else {
            json m = exists ? json::object() : json({{"name", baseName(p)}, {"parents", json::array({parent.id})}});
            std::string body = m.dump();
            Req init = jsonReq(exists ? "PATCH" : "POST",
                               exists ? "https://www.googleapis.com/upload/drive/v3/files/" + existing.id + "?uploadType=resumable&supportsAllDrives=true"
                                      : "https://www.googleapis.com/upload/drive/v3/files?uploadType=resumable&supportsAllDrives=true",
                               m);
            init.headers.push_back("X-Upload-Content-Length: " + std::to_string(data.size()));
            init.body = body.data();
            init.bodyLen = body.size();
            Resp ir = api(init);
            if (ir.code != 200 || ir.location.empty()) e = mapGoogle(ir);
            else {
                Req put;
                put.method = "PUT";
                put.url = ir.location;
                put.headers.push_back("Content-Type: application/octet-stream");
                put.hasBody = true;
                put.body = data.data();
                put.bodyLen = data.size();
                Resp pr = api(put);
                e = (pr.code == 200 || pr.code == 201) ? Err::Ok : mapGoogle(pr);
            }
        }
        forget(p);
        touch(p);
        return e;
    }

    Err makeDir(const std::string& path) override {
        std::string p = normalizePath(path);
        Node parent, ex;
        Err e = resolve(parentPath(p), parent);
        if (e != Err::Ok) return e;
        if (resolve(p, ex) == Err::Ok) return Err::Exists;
        if (parent.id[0] == '@') return Err::Denied;
        json m = {{"name", baseName(p)}, {"mimeType", kFolderMime}, {"parents", json::array({parent.id})}};
        std::string body = m.dump();
        Req r = jsonReq("POST", std::string(kApi) + "files?supportsAllDrives=true", m);
        r.body = body.data();
        r.bodyLen = body.size();
        Resp resp = api(r);
        forget(p);
        touch(p);
        return resp.code == 200 ? Err::Ok : mapGoogle(resp);
    }

    Err removeFile(const std::string& path) override {
        std::string p = normalizePath(path);
        Node n;
        Err e = resolve(p, n);
        if (e != Err::Ok) return e;
        if (n.id[0] == '@') return Err::Denied;
        e = trash(n.id);
        forget(p);
        touch(p);
        return e;
    }

    Err removeDir(const std::string& path) override {
        std::string p = normalizePath(path);
        Node n;
        Err e = resolve(p, n);
        if (e != Err::Ok) return e;
        if (n.id[0] == '@') return Err::Denied;
        invalidate();
        std::vector<FileEntry> items;
        if (list(p, items) == Err::Ok && !items.empty()) return Err::NotEmpty;
        e = trash(n.id);
        forget(p);
        touch(p);
        return e;
    }

    Err rename(const std::string& from, const std::string& to) override {
        std::string a = normalizePath(from), b = normalizePath(to);
        Node src, dstParent, srcParent, dst;
        Err e = resolve(a, src);
        if (e != Err::Ok) return e;
        e = resolve(parentPath(b), dstParent);
        if (e != Err::Ok) return e;
        e = resolve(parentPath(a), srcParent);
        if (e != Err::Ok) return e;
        if (src.id[0] == '@' || dstParent.id[0] == '@' || srcParent.id[0] == '@') return Err::Denied;
        if (resolve(b, dst) == Err::Ok && dst.id != src.id) {
            if (dst.entry.isDir) return Err::Exists;
            trash(dst.id);  // reemplazo, como en Windows
        }
        json m = {{"name", baseName(b)}};
        std::string body = m.dump();
        std::string url = std::string(kApi) + "files/" + src.id + "?supportsAllDrives=true";
        if (dstParent.id != srcParent.id) url += "&addParents=" + urlEnc(dstParent.id) + "&removeParents=" + urlEnc(srcParent.id);
        Req r = jsonReq("PATCH", url, m);
        r.body = body.data();
        r.bodyLen = body.size();
        Resp resp = api(r);
        forget(a);
        forget(b);
        touch(a);
        touch(b);
        return resp.code == 200 ? Err::Ok : mapGoogle(resp);
    }

    bool test(std::string& message) override {
        Req r;
        r.url = std::string(kApi) + "about?fields=" + urlEnc("user(emailAddress)");
        Resp resp = api(r);
        if (resp.rc != CURLE_OK) { message = "No se pudo conectar con Google Drive: " + resp.cerr; return false; }
        if (resp.code != 200) { message = resp.code == 401 ? "Google no acepta la autorización. Vuelve a conectar la cuenta." : "Google Drive respondió con un error (" + std::to_string(resp.code) + ")."; return false; }
        json d = json::parse(resp.body, nullptr, false);
        std::string who = d.is_object() && d.contains("user") ? d["user"].value("emailAddress", "") : "";
        message = "Conexión correcta con Google Drive" + (who.empty() ? std::string() : " (cuenta " + who + ")") + ".";
        return true;
    }

    bool space(uint64_t& total, uint64_t& fr) override {
        Req r;
        r.url = std::string(kApi) + "about?fields=" + urlEnc("storageQuota(limit,usage)");
        Resp resp = api(r);
        if (resp.code != 200) return false;
        json d = json::parse(resp.body, nullptr, false);
        if (!d.is_object() || !d.contains("storageQuota") || !d["storageQuota"].is_object()) return false;
        const json& q = d["storageQuota"];
        if (!q.contains("limit")) return false;  // cuentas sin límite: no hay un total que mostrar
        try {
            uint64_t limit = std::stoull(q["limit"].get<std::string>());
            uint64_t usage = std::stoull(q.value("usage", std::string("0")));
            if (limit == 0) return false;
            total = limit;
            fr = limit > usage ? limit - usage : 0;
            return true;
        } catch (...) { return false; }
    }

    static std::string gMsg(const Resp& r) {
        if (r.rc != CURLE_OK) return "Sin conexión con Google Drive.";
        json d = json::parse(r.body, nullptr, false);
        std::string m = d.is_object() && d.contains("error") && d["error"].is_object() ? d["error"].value("message", "") : std::string();
        if (r.code == 401) return "Google no acepta la autorización. Vuelve a conectar la cuenta en el panel.";
        return m.empty() ? "Google Drive respondió con un error (" + std::to_string(r.code) + ")." : "Google Drive: " + m;
    }

    Err shareLink(const std::string& path, std::string& url, std::string& msg) override {
        std::string p = normalizePath(path);
        Node n;
        Err e = resolve(p, n);
        if (e != Err::Ok) { msg = "No se encontró el elemento en Google Drive."; return e; }
        if (n.id[0] == '@' || n.id.empty()) { msg = "Esta carpeta es un grupo de Servicios Radio Drive y no se puede compartir. Entra en ella y comparte un elemento."; return Err::Denied; }
        json m = {{"role", "reader"}, {"type", "anyone"}};
        std::string body = m.dump();
        Req r = jsonReq("POST", std::string(kApi) + "files/" + n.id + "/permissions?supportsAllDrives=true", m);
        r.body = body.data();
        r.bodyLen = body.size();
        Resp resp = api(r);
        if (resp.code != 200) { msg = gMsg(resp); return mapGoogle(resp) == Err::Ok ? Err::IO : mapGoogle(resp); }
        Req g;
        g.url = std::string(kApi) + "files/" + n.id + "?supportsAllDrives=true&fields=webViewLink";
        Resp gr = api(g);
        json d = json::parse(gr.body, nullptr, false);
        url = gr.code == 200 && d.is_object() ? d.value("webViewLink", "") : std::string();
        if (url.empty()) { msg = gMsg(gr); return Err::IO; }
        return Err::Ok;
    }

    Err invite(const std::string& path, const std::string& email, bool canEdit, std::string& msg) override {
        std::string p = normalizePath(path);
        Node n;
        Err e = resolve(p, n);
        if (e != Err::Ok) { msg = "No se encontró el elemento en Google Drive."; return e; }
        if (n.id[0] == '@' || n.id.empty()) { msg = "Esta carpeta es un grupo de Servicios Radio Drive y no se puede compartir. Entra en ella y comparte un elemento."; return Err::Denied; }
        json m = {{"role", canEdit ? "writer" : "reader"}, {"type", "user"}, {"emailAddress", email}};
        std::string body = m.dump();
        Req r = jsonReq("POST", std::string(kApi) + "files/" + n.id + "/permissions?supportsAllDrives=true&sendNotificationEmail=true", m);
        r.body = body.data();
        r.bodyLen = body.size();
        Resp resp = api(r);
        if (resp.code != 200) { msg = gMsg(resp); return mapGoogle(resp) == Err::Ok ? Err::IO : mapGoogle(resp); }
        return Err::Ok;
    }

protected:
    struct Node {
        std::string id;
        FileEntry entry;
        Clock::time_point t;
    };

    Node toNode(const json& f) const {
        Node n;
        n.id = f.value("id", "");
        n.entry.name = f.value("name", "");
        n.entry.isDir = f.value("mimeType", "") == kFolderMime;
        if (!n.entry.isDir && f.contains("size")) {
            try { n.entry.size = std::stoull(f["size"].get<std::string>()); } catch (...) {}
        }
        n.entry.mtime = parseIso(f.value("modifiedTime", ""));
        n.t = Clock::now();
        return n;
    }

    void rememberId(const std::string& p, const Node& n) {
        std::lock_guard<std::mutex> g(mu_);
        ids_[p] = n;
    }
    void forget(const std::string& p) {
        std::lock_guard<std::mutex> g(mu_);
        for (auto it = ids_.begin(); it != ids_.end();) {
            if (it->first == p || it->first.compare(0, p.size() + 1, p + "/") == 0) it = ids_.erase(it);
            else ++it;
        }
    }

    std::string esc(const std::string& s) const {
        std::string o;
        for (char c : s) { if (c == '\\' || c == '\'') o.push_back('\\'); o.push_back(c); }
        return o;
    }

    Err mapGoogle(const Resp& r) {
        if (r.rc != CURLE_OK) return Err::Offline;
        if (r.code >= 200 && r.code < 300) return Err::Ok;
        if (r.code == 403 && r.body.find("storageQuotaExceeded") != std::string::npos) return Err::NoSpace;
        return mapTransport(r);
    }

    // Convierte una ruta (relativa a la carpeta remota inicial) en el id de Google.
    Err resolve(const std::string& p, Node& out) {
        if (p == "/" && root_ == "/") {
            out = Node();
            out.id = "@v";
            out.entry.isDir = true;
            return Err::Ok;
        }
        if (p == "/") {
            Node r;
            Err e = rootNode(r);
            out = r;
            return e;
        }
        {
            std::lock_guard<std::mutex> g(mu_);
            auto it = ids_.find(p);
            if (it != ids_.end() && std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - it->second.t).count() < 20) {
                out = it->second;
                return Err::Ok;
            }
        }
        Node parent;
        Err e = resolve(parentPath(p), parent);
        if (e != Err::Ok) return e;
        e = findChild(parent.id, baseName(p), out);
        if (e == Err::Ok) rememberId(p, out);
        return e;
    }

    Err rootNode(Node& out) {
        {
            std::lock_guard<std::mutex> g(mu_);
            if (!rootId_.empty()) { out.id = rootId_; out.entry.isDir = true; return Err::Ok; }
        }
        Node cur;
        cur.id = "root";
        cur.entry.isDir = true;
        std::string path = root_;
        size_t i = 1;
        while (i < path.size()) {
            size_t j = path.find('/', i);
            std::string part = path.substr(i, j == std::string::npos ? std::string::npos : j - i);
            Node next;
            Err e = findChild(cur.id, part, next);
            if (e != Err::Ok) return e;
            cur = next;
            if (j == std::string::npos) break;
            i = j + 1;
        }
        if (cur.id == "root") {
            // id real de la raiz, para poder comparar padres al mover
            Req r;
            r.url = std::string(kApi) + "files/root?fields=id";
            Resp resp = api(r);
            if (resp.code == 200) { json d = json::parse(resp.body, nullptr, false); if (d.is_object()) cur.id = d.value("id", "root"); }
        }
        std::lock_guard<std::mutex> g(mu_);
        rootId_ = cur.id;
        out = cur;
        out.entry.isDir = true;
        return Err::Ok;
    }

    std::string myRootId() {
        {
            std::lock_guard<std::mutex> g(mu_);
            if (!myRoot_.empty()) return myRoot_;
        }
        Req r;
        r.url = std::string(kApi) + "files/root?fields=id";
        Resp resp = api(r);
        std::string id = "root";
        if (resp.code == 200) { json d = json::parse(resp.body, nullptr, false); if (d.is_object()) id = d.value("id", "root"); }
        std::lock_guard<std::mutex> g(mu_);
        myRoot_ = id;
        return id;
    }

    Err findChild(const std::string& parentId, const std::string& name, Node& out) {
        if (parentId == "@v") {
            out = Node();
            out.entry.isDir = true;
            out.entry.name = name;
            out.t = Clock::now();
            if (name == "Mi unidad") out.id = myRootId();
            else if (name == "Compartido conmigo") out.id = "@s";
            else if (name == "Unidades compartidas") out.id = "@d";
            else return Err::NotFound;
            return Err::Ok;
        }
        if (parentId == "@d") {
            std::string tok;
            do {
                std::string url = std::string(kApi) + "drives?pageSize=100&fields=" + urlEnc("nextPageToken,drives(id,name)");
                if (!tok.empty()) url += "&pageToken=" + urlEnc(tok);
                Req r;
                r.url = url;
                Resp resp = api(r);
                if (resp.code != 200) return mapGoogle(resp);
                json d = json::parse(resp.body, nullptr, false);
                if (!d.is_object()) return Err::IO;
                for (auto& f : d["drives"])
                    if (f.value("name", "") == name) {
                        out = Node();
                        out.id = f.value("id", "");
                        out.entry.name = name;
                        out.entry.isDir = true;
                        out.t = Clock::now();
                        return Err::Ok;
                    }
                tok = d.value("nextPageToken", "");
            } while (!tok.empty());
            return Err::NotFound;
        }
        std::string cond = parentId == "@s" ? std::string("sharedWithMe=true") : "'" + esc(parentId) + "' in parents";
        std::string url = std::string(kApi) + "files?q=" + urlEnc(cond + " and name='" + esc(name) + "' and trashed=false") +
                          "&fields=" + urlEnc("files(id,name,mimeType,size,modifiedTime)") + "&pageSize=10&supportsAllDrives=true&includeItemsFromAllDrives=true&corpora=allDrives";
        Req r;
        r.url = url;
        Resp resp = api(r);
        if (resp.code != 200) return mapGoogle(resp);
        json d = json::parse(resp.body, nullptr, false);
        if (!d.is_object() || !d.contains("files") || d["files"].empty()) return Err::NotFound;
        out = toNode(d["files"][0]);
        return Err::Ok;
    }

    Err trash(const std::string& id) {
        std::string body = "{\"trashed\":true}";
        Req r = jsonReq("PATCH", std::string(kApi) + "files/" + id + "?supportsAllDrives=true", json::object());
        r.body = body.data();
        r.bodyLen = body.size();
        Resp resp = api(r);
        return resp.code == 200 ? Err::Ok : mapGoogle(resp);
    }

    Err uploadMedia(const std::string& id, const std::string& data) {
        Req r;
        r.method = "PATCH";
        r.url = "https://www.googleapis.com/upload/drive/v3/files/" + id + "?uploadType=media&supportsAllDrives=true";
        r.headers.push_back("Content-Type: application/octet-stream");
        r.hasBody = true;
        r.body = data.data();
        r.bodyLen = data.size();
        Resp resp = api(r);
        return resp.code == 200 ? Err::Ok : mapGoogle(resp);
    }

    Err fetchRange(const std::string& path, uint64_t off, size_t len, std::string& out) override {
        Node n;
        Err e = resolve(path, n);
        if (e != Err::Ok) return e;
        Req r;
        r.url = std::string(kApi) + "files/" + n.id + "?alt=media&supportsAllDrives=true";
        r.range = std::to_string(off) + "-" + std::to_string(off + len - 1);
        Resp resp = api(r);
        if (resp.rc == CURLE_OK && resp.code == 416) { out.clear(); return Err::Ok; }
        if (resp.rc == CURLE_OK && (resp.code == 200 || resp.code == 206)) {
            if (resp.code == 200 && resp.body.size() > len) {
                if (off >= resp.body.size()) out.clear();
                else out = resp.body.substr((size_t)off, len);
            } else out = resp.body;
            return Err::Ok;
        }
        Err m = mapGoogle(resp);
        return m == Err::Ok ? Err::IO : m;
    }

    bool refresh(std::string& err) override {
        std::string id, secret;
        googleCreds(cfg_, id, secret);
        if (id.empty()) { err = "Falta el identificador de cliente de Google."; return false; }
        if (cfg_.password.empty()) { err = "La cuenta de Google no está conectada."; return false; }
        std::string body = "grant_type=refresh_token&refresh_token=" + urlEnc(cfg_.password) + "&client_id=" + urlEnc(id);
        if (!secret.empty()) body += "&client_secret=" + urlEnc(secret);
        Req r;
        r.method = "POST";
        r.url = "https://oauth2.googleapis.com/token";
        r.headers.push_back("Content-Type: application/x-www-form-urlencoded");
        r.hasBody = true;
        r.body = body.data();
        r.bodyLen = body.size();
        Resp resp = httpDo(r);
        if (resp.rc != CURLE_OK) { err = "Sin conexión con Google: " + resp.cerr; return false; }
        json d = json::parse(resp.body, nullptr, false);
        if (resp.code != 200 || !d.is_object() || !d.contains("access_token")) { err = "Google rechazó la autorización. Vuelve a conectar la cuenta."; return false; }
        setToken(d["access_token"].get<std::string>(), d.value("expires_in", 3600));
        return true;
    }

    std::map<std::string, Node> ids_;
    std::string rootId_;
    std::string myRoot_;
};

// ---------------------------------------------------------------- OAuth (panel)
bool tokenPost(const std::string& url, const std::string& body, json& out, std::string& error) {
    Req r;
    r.method = "POST";
    r.url = url;
    r.headers.push_back("Content-Type: application/x-www-form-urlencoded");
    r.hasBody = true;
    r.body = body.data();
    r.bodyLen = body.size();
    Resp resp = httpDo(r);
    if (resp.rc != CURLE_OK) { error = "Sin conexión: " + resp.cerr; return false; }
    out = json::parse(resp.body, nullptr, false);
    if (resp.code != 200 || !out.is_object() || !out.contains("access_token")) {
        error = "El servicio rechazó el código. Comprueba que lo has copiado entero y que no ha caducado.";
        return false;
    }
    return true;
}

}  // namespace

bool dropboxBuiltIn() { return std::string(SRD_DROPBOX_APPKEY).size() > 0; }
bool googleBuiltIn() { return std::string(SRD_GOOGLE_CLIENT_ID).size() > 0; }

OAuthStart dropboxAuthStart(const std::string& clientId) {
    OAuthStart s;
    std::string key = clientId.empty() ? std::string(SRD_DROPBOX_APPKEY) : clientId;
    s.verifier = randomVerifier();
    s.url = "https://www.dropbox.com/oauth2/authorize?client_id=" + urlEnc(key) + "&response_type=code&token_access_type=offline&code_challenge_method=S256&code_challenge=" +
            base64UrlEncode(sha256Raw(s.verifier));
    return s;
}

OAuthStart googleAuthStart(const std::string& clientId, int port) {
    OAuthStart s;
    std::string id, secret;
    DriveConfig tmp;
    tmp.host = clientId;
    googleCreds(tmp, id, secret);
    s.verifier = randomVerifier();
    s.redirect = "http://127.0.0.1:" + std::to_string(port);
    s.url = "https://accounts.google.com/o/oauth2/v2/auth?client_id=" + urlEnc(id) + "&redirect_uri=" + urlEnc(s.redirect) +
            "&response_type=code&scope=" + urlEnc("https://www.googleapis.com/auth/drive") + "&access_type=offline&prompt=consent&code_challenge_method=S256&code_challenge=" +
            base64UrlEncode(sha256Raw(s.verifier));
    return s;
}

bool dropboxExchange(const std::string& clientId, const std::string& code, const std::string& verifier, std::string& refreshToken, std::string& account, std::string& error) {
    std::string key = clientId.empty() ? std::string(SRD_DROPBOX_APPKEY) : clientId;
    json d;
    if (!tokenPost("https://api.dropboxapi.com/oauth2/token",
                   "grant_type=authorization_code&code=" + urlEnc(code) + "&code_verifier=" + urlEnc(verifier) + "&client_id=" + urlEnc(key), d, error))
        return false;
    refreshToken = d.value("refresh_token", "");
    if (refreshToken.empty()) { error = "Dropbox no entregó un permiso duradero."; return false; }
    Req r;
    r.method = "POST";
    r.url = "https://api.dropboxapi.com/2/users/get_current_account";
    r.headers.push_back("Authorization: Bearer " + d["access_token"].get<std::string>());
    r.hasBody = true;
    Resp resp = httpDo(r);
    json a = json::parse(resp.body, nullptr, false);
    account = a.is_object() ? a.value("email", "") : "";
    return true;
}

bool googleExchange(const std::string& clientId, const std::string& code, const std::string& verifier, const std::string& redirect, std::string& refreshToken, std::string& account, std::string& error) {
    std::string id, secret;
    DriveConfig tmp;
    tmp.host = clientId;
    googleCreds(tmp, id, secret);
    std::string body = "grant_type=authorization_code&code=" + urlEnc(code) + "&code_verifier=" + urlEnc(verifier) + "&client_id=" + urlEnc(id) + "&redirect_uri=" + urlEnc(redirect);
    if (!secret.empty()) body += "&client_secret=" + urlEnc(secret);
    json d;
    if (!tokenPost("https://oauth2.googleapis.com/token", body, d, error)) return false;
    refreshToken = d.value("refresh_token", "");
    if (refreshToken.empty()) { error = "Google no entregó un permiso duradero."; return false; }
    Req r;
    r.url = std::string(kApi) + "about?fields=" + urlEnc("user(emailAddress)");
    r.headers.push_back("Authorization: Bearer " + d["access_token"].get<std::string>());
    Resp resp = httpDo(r);
    json a = json::parse(resp.body, nullptr, false);
    account = a.is_object() && a.contains("user") ? a["user"].value("emailAddress", "") : "";
    return true;
}

std::unique_ptr<Provider> makeCloudProvider(const DriveConfig& cfg, std::string&) {
    if (cfg.type == "dropbox") return std::unique_ptr<Provider>(new DropboxProvider(cfg));
    if (cfg.type == "gdrive") return std::unique_ptr<Provider>(new GDriveProvider(cfg));
    return nullptr;
}

}  // namespace srd

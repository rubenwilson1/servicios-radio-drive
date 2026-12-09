// Copyright (c) 2026 Servicios de Radio. Todos los derechos reservados.
#include "vfs.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace srd {

const char* errText(Err e) {
    switch (e) {
        case Err::Ok: return "correcto";
        case Err::NotFound: return "no existe";
        case Err::Exists: return "ya existe";
        case Err::Denied: return "acceso denegado";
        case Err::IO: return "error de entrada/salida";
        case Err::NotEmpty: return "la carpeta no esta vacia";
        case Err::Unsupported: return "operación no admitida por este servicio";
        case Err::NoSpace: return "sin espacio o límite de memoria alcanzado";
        case Err::Auth: return "usuario o clave incorrectos";
        case Err::Offline: return "sin conexión con el servidor";
    }
    return "error";
}

std::string normalizePath(const std::string& p) {
    std::string out;
    out.reserve(p.size() + 1);
    out.push_back('/');
    std::string seg;
    std::vector<std::string> parts;
    auto flush = [&]() {
        if (seg.empty() || seg == ".") {
        } else if (seg == "..") {
            if (!parts.empty()) parts.pop_back();
        } else {
            parts.push_back(seg);
        }
        seg.clear();
    };
    for (char c : p) {
        if (c == '/' || c == '\\') flush();
        else seg.push_back(c);
    }
    flush();
    for (size_t i = 0; i < parts.size(); i++) {
        if (i) out.push_back('/');
        out += parts[i];
    }
    return out;
}

std::string parentPath(const std::string& p) {
    std::string n = normalizePath(p);
    if (n == "/") return "/";
    size_t i = n.find_last_of('/');
    if (i == 0) return "/";
    return n.substr(0, i);
}

std::string baseName(const std::string& p) {
    std::string n = normalizePath(p);
    if (n == "/") return "";
    return n.substr(n.find_last_of('/') + 1);
}

std::string joinPath(const std::string& dir, const std::string& name) {
    if (dir.empty() || dir == "/") return normalizePath("/" + name);
    return normalizePath(dir + "/" + name);
}

#ifdef _WIN32
std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}
std::string wideToUtf8(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}
#else
// Conversion minima para pruebas fuera de Windows (solo ASCII y UTF-8 BMP).
std::wstring utf8ToWide(const std::string& s) {
    std::wstring w;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80) { w.push_back(c); i++; }
        else if ((c >> 5) == 6 && i + 1 < s.size()) { w.push_back(((c & 0x1f) << 6) | (s[i + 1] & 0x3f)); i += 2; }
        else if ((c >> 4) == 14 && i + 2 < s.size()) { w.push_back(((c & 0x0f) << 12) | ((s[i + 1] & 0x3f) << 6) | (s[i + 2] & 0x3f)); i += 3; }
        else { w.push_back(L'?'); i++; }
    }
    return w;
}
std::string wideToUtf8(const std::wstring& w) {
    std::string s;
    for (wchar_t c : w) {
        if (c < 0x80) s.push_back((char)c);
        else if (c < 0x800) { s.push_back((char)(0xc0 | (c >> 6))); s.push_back((char)(0x80 | (c & 0x3f))); }
        else { s.push_back((char)(0xe0 | (c >> 12))); s.push_back((char)(0x80 | ((c >> 6) & 0x3f))); s.push_back((char)(0x80 | (c & 0x3f))); }
    }
    return s;
}
#endif

}  // namespace srd

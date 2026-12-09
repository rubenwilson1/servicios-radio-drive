// Servicios Radio Drive - interfaz comun de los proveedores de nube.
// Copyright (c) 2026 Servicios de Radio. Todos los derechos reservados.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace srd {

struct FileEntry {
    std::string name;      // solo el nombre, UTF-8
    bool isDir = false;
    uint64_t size = 0;
    int64_t mtime = 0;     // segundos unix UTC, 0 = desconocido
};

enum class Err {
    Ok = 0,
    NotFound,
    Exists,
    Denied,
    IO,
    NotEmpty,
    Unsupported,
    NoSpace,
    Auth,
    Offline,
};

const char* errText(Err e);

// Todas las rutas son UTF-8, separador '/', empiezan por '/'. "/" es la raíz.
class Provider {
public:
    virtual ~Provider() = default;
    virtual Err stat(const std::string& path, FileEntry& out) = 0;
    virtual Err list(const std::string& path, std::vector<FileEntry>& out) = 0;
    // Lee hasta len bytes desde offset. got = bytes leidos (0 al final).
    virtual Err read(const std::string& path, uint64_t offset, void* buf, size_t len, size_t& got) = 0;
    // Sube el fichero completo (crea o reemplaza).
    virtual Err writeAll(const std::string& path, const std::string& data) = 0;
    virtual Err makeDir(const std::string& path) = 0;
    virtual Err removeFile(const std::string& path) = 0;
    virtual Err removeDir(const std::string& path) = 0;
    virtual Err rename(const std::string& from, const std::string& to) = 0;
    // Comprobacion de conexión para el panel. Devuelve true si funciona.
    virtual bool test(std::string& message) = 0;
    // Invalida la cache de listados en memoria.
    virtual void invalidate() {}
    // Tamaño total y espacio libre reales. false = el servidor no lo informa.
    virtual bool space(uint64_t&, uint64_t&) { return false; }
    // Compartir (solo nubes con cuenta): enlace público de lectura e invitación por correo.
    virtual Err shareLink(const std::string&, std::string&, std::string& msg) { msg = "Esta unidad no admite compartir desde Servicios Radio Drive."; return Err::Unsupported; }
    virtual Err invite(const std::string&, const std::string&, bool, std::string& msg) { msg = "Esta unidad no admite compartir desde Servicios Radio Drive."; return Err::Unsupported; }
};

// Utilidades de rutas
std::string parentPath(const std::string& p);
std::string baseName(const std::string& p);
std::string joinPath(const std::string& dir, const std::string& name);
std::string normalizePath(const std::string& p);

// UTF-8 <-> UTF-16 (solo Windows; en otros sistemas, conversion basica)
std::wstring utf8ToWide(const std::string& s);
std::string wideToUtf8(const std::wstring& s);

}  // namespace srd

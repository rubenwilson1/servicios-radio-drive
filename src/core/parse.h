// Analizadores de listados remotos (sin dependencias de red; se prueban aparte).
// Copyright (c) 2026 Servicios de Radio. Todos los derechos reservados.
#pragma once
#include <string>
#include <vector>

#include "vfs.h"

namespace srd {

// Listado MLSD (FTP): "type=file;size=12;modify=20260101120000; nombre"
std::vector<FileEntry> parseMlsd(const std::string& text);

// Listado estilo "ls -l" (FTP LIST, SFTP) o estilo DOS/IIS.
std::vector<FileEntry> parseLongList(const std::string& text, int64_t nowUnix);

// Respuesta PROPFIND de WebDAV. Devuelve las entradas con href decodificado
// (ruta completa tal como llega). selfHref se usa para separar la propia carpeta.
struct DavEntry {
    std::string href;  // decodificado, sin esquema ni host
    FileEntry entry;
};
std::vector<DavEntry> parsePropfind(const std::string& xml);

// Fechas
int64_t parseHttpDate(const std::string& s);     // "Tue, 15 Nov 1994 08:12:31 GMT"
int64_t parseIso8601(const std::string& s);      // "2026-12-09T10:00:00Z"
int64_t parseMlsdTime(const std::string& s);     // "20261209100000"
int64_t daysFromCivil(int y, unsigned m, unsigned d);

// Porcentaje
std::string urlDecode(const std::string& s);
std::string urlEncodePath(const std::string& path);  // codifica cada segmento, conserva '/'

}  // namespace srd

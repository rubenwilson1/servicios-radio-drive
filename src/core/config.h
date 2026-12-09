// Configuración de unidades (guardada en ProgramData, claves cifradas con DPAPI).
// Copyright (c) 2026 Servicios de Radio. Todos los derechos reservados.
#pragma once
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace srd {

struct DriveConfig {
    std::string id;            // identificador interno estable
    std::string name;          // nombre visible
    std::string type;          // "ftp", "sftp", "webdav"
    std::string host;          // servidor (ftp/sftp) o URL completa (webdav)
    int port = 0;              // 0 = por defecto
    std::string user;
    std::string password;      // en claro solo en memoria
    std::string remotePath = "/";
    std::string letter;        // "Z" (sin dos puntos)
    bool tls = false;          // FTP: TLS explicito (FTPS)
    bool verifyCert = true;    // FTPS/WebDAV: validar certificado
    std::string sshKeyFile;    // SFTP: clave privada opcional
    std::string sshFingerprint;// SFTP: huella SHA256 base64 opcional
    int readCacheMB = 32;      // memoria RAM para lectura anticipada (0 = ninguna)
    int writeBufferMB = 256;   // maximo de un fichero que se escribe (RAM)
    bool enabled = true;
};

std::string configDir();
std::string configFile();

std::string newId();
bool loadConfig(std::vector<DriveConfig>& out, std::string& error);
bool saveConfig(const std::vector<DriveConfig>& drives, std::string& error);

// JSON <-> struct. withPassword=false oculta la clave (para el panel).
nlohmann::json toJson(const DriveConfig& d, bool withPassword);
DriveConfig fromJson(const nlohmann::json& j);

// Cifrado de claves (DPAPI en Windows; en otros sistemas solo ofuscacion para pruebas).
std::string protectSecret(const std::string& plain);
bool unprotectSecret(const std::string& blob, std::string& plain);

std::string base64Encode(const std::string& in);
std::string base64Decode(const std::string& in);

}  // namespace srd

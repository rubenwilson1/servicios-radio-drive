// Servicios Radio Drive - proveedores de nube con API HTTP (Dropbox, Google Drive).
// Copyright (c) 2026 Servicios de Radio. Todos los derechos reservados.
#pragma once
#include <memory>
#include <string>

#include "config.h"
#include "vfs.h"

namespace srd {

// Crea el proveedor si el tipo es de nube; devuelve nullptr sin tocar error si no lo es.
std::unique_ptr<Provider> makeCloudProvider(const DriveConfig& cfg, std::string& error);

// ---- Inicio de sesión OAuth (lo usa el panel) ----
struct OAuthStart {
    std::string url;        // direccion que hay que abrir en el navegador
    std::string verifier;   // se guarda hasta canjear el codigo
    std::string redirect;   // vacio en Dropbox (el usuario pega el codigo); http://127.0.0.1:puerto en Google
};
// clientId vacio = el integrado en la aplicacion.
OAuthStart dropboxAuthStart(const std::string& clientId);
OAuthStart googleAuthStart(const std::string& clientId, int loopbackPort);
// Canjea el codigo. Devuelve el refresh token en refreshToken y una etiqueta de cuenta en account.
bool dropboxExchange(const std::string& clientId, const std::string& code, const std::string& verifier, std::string& refreshToken, std::string& account, std::string& error);
bool googleExchange(const std::string& clientId, const std::string& code, const std::string& verifier, const std::string& redirect, std::string& refreshToken, std::string& account, std::string& error);

// true si la aplicacion lleva integradas las claves de ese servicio
bool dropboxBuiltIn();
bool googleBuiltIn();

// Utilidades expuestas para pruebas
std::string sha256Raw(const std::string& data);
std::string base64UrlEncode(const std::string& raw);

}  // namespace srd

// Copyright (c) 2026 Servicios de Radio. Todos los derechos reservados.
#include "ipc.h"

#include <windows.h>

#include <vector>

namespace srd {

bool ipcCall(const nlohmann::json& req, nlohmann::json& resp, std::string& error, unsigned timeoutMs, const wchar_t* pipeName) {
    std::string in = req.dump();
    std::vector<char> out(2 * 1024 * 1024);
    DWORD got = 0;
    if (!CallNamedPipeW(pipeName, (LPVOID)in.data(), (DWORD)in.size(), out.data(), (DWORD)out.size(), &got, timeoutMs)) {
        DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND) error = "El servicio Servicios Radio Drive no está en marcha.";
        else if (e == ERROR_ACCESS_DENIED) error = "Sin permiso para hablar con el servicio. Abre el panel como administrador.";
        else error = "No se pudo comunicar con el servicio (error " + std::to_string(e) + ").";
        return false;
    }
    resp = nlohmann::json::parse(std::string(out.data(), got), nullptr, false);
    if (resp.is_discarded()) {
        error = "Respuesta no válida del servicio.";
        return false;
    }
    return true;
}

}  // namespace srd

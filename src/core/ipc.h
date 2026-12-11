// Comunicación panel <-> servicio por tubería con nombre (solo administradores y SYSTEM).
// Copyright (c) 2026 Servicios de Radio. Todos los derechos reservados.
#pragma once
#include <string>

#include <nlohmann/json.hpp>

namespace srd {

constexpr const wchar_t* kPipeName = L"\\\\.\\pipe\\ServiciosRadioDriveRclonePrueba";
constexpr const wchar_t* kSharePipeName = L"\\\\.\\pipe\\ServiciosRadioDriveRclonePruebaShare";
constexpr const wchar_t* kServiceName = L"ServiciosRadioDriveRclonePrueba";

// Envia una peticion y espera la respuesta. false = no hay servicio o fallo de comunicación.
bool ipcCall(const nlohmann::json& req, nlohmann::json& resp, std::string& error, unsigned timeoutMs = 90000, const wchar_t* pipeName = kPipeName);

}  // namespace srd

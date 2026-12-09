// Copyright (c) 2026 Servicios de Radio. Todos los derechos reservados.
#pragma once
#include <memory>
#include <string>

#include "config.h"
#include "vfs.h"

namespace srd {

// Crea el proveedor para una unidad. Devuelve nullptr y rellena error si el tipo no esta admitido.
std::unique_ptr<Provider> makeProvider(const DriveConfig& cfg, std::string& error);

// Tipos admitidos (para el panel).
std::vector<std::pair<std::string, std::string>> supportedTypes();  // {id, nombre visible}

}  // namespace srd

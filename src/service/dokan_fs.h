// Montaje de una unidad con Dokan.
// Copyright (c) 2026 Servicios de Radio. Todos los derechos reservados.
#pragma once
#include <memory>
#include <mutex>
#include <string>

#include "../core/config.h"
#include "../core/vfs.h"

namespace srd {

struct MountStatus {
    bool mounted = false;
    std::string message;  // ultimo error o estado
};

class DriveMount {
public:
    explicit DriveMount(const DriveConfig& cfg);
    ~DriveMount();
    bool start(std::string& error);   // monta la unidad (no bloquea)
    void stop();                      // desmonta
    MountStatus status();
    const DriveConfig& config() const { return cfg_; }
    struct Impl;
private:
    DriveConfig cfg_;
    std::unique_ptr<Impl> impl_;
    std::mutex mu_;
    MountStatus st_;
};

void dokanGlobalInit();
void dokanGlobalShutdown();
bool dokanDriverPresent(std::string& versión);
void logLine(const std::string& s);

}  // namespace srd

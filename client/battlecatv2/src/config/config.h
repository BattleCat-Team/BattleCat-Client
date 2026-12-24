#pragma once

#include <cstdint>
#include <string>
#include "log/logger.h"

namespace bc::Config {

enum class TlsMode { Insecure, OwnCa };

struct Values {
    bool consoleLog = false;
    bool fileLog = false;
    Log::Level logLevel = Log::Level::Info;
    std::wstring logFileName;

    TlsMode tls = TlsMode::Insecure;
    std::wstring backendHost;
    uint16_t backendPort = 0;
    std::wstring proxyListHost;
    uint16_t proxyListPort = 0;
    bool collisionImprovements = false;
    bool inputFix = true;
    std::wstring allowedBuilds;
    bool anyBuild = false;

    bool HasEndpoint() const {
        return !backendHost.empty() && backendPort != 0 && !proxyListHost.empty() && proxyListPort != 0;
    }
};

void Load();
const Values& Get();

}

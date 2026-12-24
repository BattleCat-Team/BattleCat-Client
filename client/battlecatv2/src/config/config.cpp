#include "config/config.h"
#include <Windows.h>
#include "config/settings.h"

namespace bc::Config {

namespace {

Values g_values;

std::wstring ReadString(const wchar_t* name) {
    const DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
    if (needed == 0) {
        return {};
    }
    std::wstring value(needed, L'\0');
    const DWORD written = GetEnvironmentVariableW(name, value.data(), needed);
    if (written == 0 || written >= needed) {
        return {};
    }
    value.resize(written);
    return value;
}

uint16_t ReadPort(const wchar_t* name, uint16_t fallback) {
    const std::wstring text = ReadString(name);
    if (text.empty()) {
        return fallback;
    }
    wchar_t* end = nullptr;
    const unsigned long parsed = std::wcstoul(text.c_str(), &end, 10);
    if (end == text.c_str() || parsed == 0 || parsed > 0xFFFFul) {
        return fallback;
    }
    return static_cast<uint16_t>(parsed);
}

}

void Load() {
    g_values.consoleLog = Settings::kConsoleLog;
    g_values.fileLog = Settings::kFileLog;
    g_values.logLevel = Settings::kLogLevel;
    g_values.logFileName = Settings::kLogFileName;

    g_values.tls = ReadString(L"BATTLECAT_TLS") == L"own-ca" ? TlsMode::OwnCa : TlsMode::Insecure;
    g_values.backendHost = ReadString(L"BATTLECAT_BACKEND_HOST");
    g_values.backendPort = ReadPort(L"BATTLECAT_BACKEND_PORT", Settings::kDefaultBackendPort);
    g_values.proxyListHost = ReadString(L"BATTLECAT_PROXY_LIST_HOST");
    g_values.proxyListPort = ReadPort(L"BATTLECAT_PROXY_LIST_PORT", Settings::kDefaultProxyListPort);
    g_values.collisionImprovements = ReadString(L"BATTLECAT_COLLISION_IMPROVEMENTS") == L"true";
    g_values.inputFix = ReadString(L"BATTLECAT_INPUT_FIX") != L"false";
    g_values.allowedBuilds = ReadString(L"BATTLECAT_ALLOWED_BUILDS");
    g_values.anyBuild = ReadString(L"BATTLECAT_DEBUG_ANY_BUILD") == L"1";
}

const Values& Get() {
    return g_values;
}

}

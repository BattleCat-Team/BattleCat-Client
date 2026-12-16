#include "game/cert_bypass.h"
#include <Windows.h>
#include <cstdint>
#include <cstring>
#include "config/settings.h"
#include "crc/bootstrap.h"
#include "game/sites.h"
#include "hook/protected.h"
#include "hook/vmp.h"
#include "log/logger.h"
#include "str/str.h"

namespace bc::Game {

namespace {

constexpr unsigned kResolveAttempts = 120;
constexpr DWORD kResolveIntervalMs = 500;

using LoadRemoteCertFn = uint8_t(__fastcall*)(void* sslCtx, uint32_t mode, const char* certPath);
using LoadLocalCertFn = uint8_t(__fastcall*)(void* sslCtx, uint32_t mode, const char* certPath, const char* keyPath, const char* password, uint8_t flag);

LoadRemoteCertFn g_origLoadRemoteCert = nullptr;
LoadLocalCertFn g_origLoadLocalCert = nullptr;

bool FileExistsA(const char* path) {
    if (path == nullptr || *path == '\0') {
        return false;
    }
    const DWORD attrs = GetFileAttributesA(path);
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

uint8_t __fastcall DetourLoadRemoteCert(void* sslCtx, uint32_t mode, const char* certPath) {
    if (!FileExistsA(certPath)) {
        Log::Message(Log::Level::Trace, "Connection", "Skipping missing remote cert file: %s", certPath ? certPath : "(null)");
        return 0;
    }
    return g_origLoadRemoteCert(sslCtx, mode, certPath);
}

uint8_t __fastcall DetourLoadLocalCert(void* sslCtx, uint32_t mode, const char* certPath, const char* keyPath, const char* password, uint8_t flag) {
    if (!FileExistsA(certPath) || !FileExistsA(keyPath)) {
        Log::Message(Log::Level::Trace, "Connection", "Skipping missing local cert/key files: %s / %s",
            certPath ? certPath : "(null)", keyPath ? keyPath : "(null)");
        return 0;
    }
    return g_origLoadLocalCert(sslCtx, mode, certPath, keyPath, password, flag);
}

void Put32(uint8_t* at, uint32_t value) {
    std::memcpy(at, &value, sizeof(value));
}

bool InstallThunk(uintptr_t site, const uint8_t* body, size_t length) {
    void* thunk = VirtualAlloc(nullptr, length, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (thunk == nullptr) {
        return false;
    }
    std::memcpy(thunk, body, length);
    FlushInstructionCache(GetCurrentProcess(), thunk, length);
    void** trampoline = reinterpret_cast<void**>(static_cast<uint8_t*>(thunk) + length - sizeof(void*));
    if (!Hooking::InstallProtected(reinterpret_cast<void*>(site), thunk, trampoline)) {
        VirtualFree(thunk, 0, MEM_RELEASE);
        return false;
    }
    return true;
}

// mov dword ptr [rbx+mode],0 ; mov dword ptr [rbx+result],0 ; jmp qword ptr [rip+0] ; <tramp>
bool InstallVerify(uintptr_t base, const CertSites& sites) {
    uint8_t body[34] = {
        0xC7, 0x83, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0xC7, 0x83, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0x25, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    Put32(body + 2, sites.modeOffset);
    Put32(body + 12, sites.resultOffset);
    return InstallThunk(base + sites.verify, body, sizeof(body));
}

// mov byte ptr [rdx+10h],0 ; jmp qword ptr [rip+0] ; <tramp>
bool InstallEarly(uintptr_t base, const CertSites& sites) {
    uint8_t body[18] = {
        0xC6, 0x42, 0x10, 0x00,
        0xFF, 0x25, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    return InstallThunk(base + sites.early, body, sizeof(body));
}

}  // namespace

bool InstallCertBypass() {
    const uintptr_t base = Crc::g_imageBase;
    if (base == 0) {
        Log::Message(Log::Level::Error, "Connection", "%s", BC_XOR("Could not set up the secure connection").c_str());
        return false;
    }

    CertSites sites;
    bool resolved = false;
    for (unsigned attempt = 0; attempt < kResolveAttempts; ++attempt) {
        sites = {};
        if (ResolveCertSites(base, sites)) {
            resolved = true;
            break;
        }
        if (attempt % 20 == 0) {
            Log::Message(Log::Level::Trace, "Connection", "%s verify=%u early=%u; waiting", BC_XOR("looking for the certificate check:").c_str(), sites.verifyCount, sites.earlyCount);
        }
        Sleep(kResolveIntervalMs);
    }
    if (!resolved) {
        Log::Message(Log::Level::Error, "Connection", "%s", BC_XOR("This game version is probably not supported because the certificate check was not found.").c_str());
        return false;
    }

    Log::Message(Log::Level::Trace, "Connection", "%s verify=0x%zx mode=0x%x result=0x%x early=0x%zx", BC_XOR("certificate check found:").c_str(), static_cast<size_t>(sites.verify), sites.modeOffset, sites.resultOffset, static_cast<size_t>(sites.early));

    if (Settings::kDisableVmpVirtualProtect) {
        if (Hooking::DisableVmpVirtualProtect()) {
            Log::Message(Log::Level::Trace, "Protection", "%s", BC_XOR("relaxed a memory guard").c_str());
        } else {
            Log::Message(Log::Level::Trace, "Protection", "%s", BC_XOR("could not relax a memory guard; continuing").c_str());
        }
    }

    const bool verify = InstallVerify(base, sites);
    const bool early = InstallEarly(base, sites);
    bool guardedRemote = false;
    bool guardedLocal = false;
    if (sites.remoteCertFileCount == 1) {
        guardedRemote = Hooking::InstallProtected(reinterpret_cast<void*>(base + sites.remoteCertFile),
            reinterpret_cast<void*>(&DetourLoadRemoteCert), reinterpret_cast<void**>(&g_origLoadRemoteCert));
    }
    if (sites.localCertFileCount == 1) {
        guardedLocal = Hooking::InstallProtected(reinterpret_cast<void*>(base + sites.localCertFile),
            reinterpret_cast<void*>(&DetourLoadLocalCert), reinterpret_cast<void**>(&g_origLoadLocalCert));
    }
    Log::Message(Log::Level::Trace, "Connection", "missing-cert guards: remote=%d (0x%zx) local=%d (0x%zx)",
        guardedRemote ? 1 : 0, static_cast<size_t>(sites.remoteCertFile),
        guardedLocal ? 1 : 0, static_cast<size_t>(sites.localCertFile));
    if (verify && early) {
        Log::Message(Log::Level::Info, "Connection", "%s", BC_XOR("Connection to the server is set up").c_str());
        return true;
    }
    Log::Message(Log::Level::Error, "Connection", "%s verify=%d early=%d", BC_XOR("Could not set up the connection").c_str(), verify ? 1 : 0, early ? 1 : 0);
    return false;
}

}  // namespace bc::Game

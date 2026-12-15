#include <Windows.h>

#include "config/config.h"
#include "config/settings.h"
#include "crc/bootstrap.h"
#include "diag/proof_flip.h"
#include "game/cert_bypass.h"
#include "game/collision_patch.h"
#include "game/frontend_streaming.h"
#include "game/server_env.h"
#include "hook/hook.h"
#include "log/logger.h"
#include "net/routing.h"
#include "str/str.h"

namespace {

void SignalRoutingReady() {
    wchar_t name[256]{};
    const DWORD length = GetEnvironmentVariableW(L"BATTLECAT_ROUTING_READY", name, 256);
    if (length == 0 || length >= 256) {
        return;
    }
    if (const HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, name)) {
        SetEvent(ready);
        CloseHandle(ready);
    }
}

DWORD WINAPI Worker(LPVOID) {
    bc::Config::Load();
    bc::Log::Init();
	if (!bc::Hooking::Init()) {
        bc::Log::Message(bc::Log::Level::Error, "Startup", "%s", BC_XOR("Could not start BattleCat: the hook system failed. The game will not connect").c_str());
        return 1;
    }

    const bc::Config::Values& config = bc::Config::Get();
    bc::Log::Message(bc::Log::Level::Info, "Startup", "%s", BC_XOR("BattleCat core started").c_str());
    bc::Log::Message(bc::Log::Level::Trace, "Startup", "%s endpoint=%d backendPort=%u proxyPort=%u", BC_XOR("settings loaded:").c_str(), config.HasEndpoint() ? 1 : 0, config.backendPort, config.proxyListPort);

    if (!config.HasEndpoint()) {
        bc::Log::Message(bc::Log::Level::Warn, "Connection", "%s", BC_XOR("No server was selected; start the game from the BattleCat launcher").c_str());
    } else if (bc::Net::InstallRouting(config)) {
        bc::Log::Message(bc::Log::Level::Info, "Connection", "%s", BC_XOR("Game traffic goes to the chosen BattleCat server").c_str());
    } else {
        bc::Log::Message(bc::Log::Level::Error, "Connection", "%s", BC_XOR("Could not send the game's traffic to the chosen server").c_str());
    }
    SignalRoutingReady();

    if (bc::Settings::kFinishSupersededFrontendStreaming) {
        bc::Game::FrontendStreaming::Start(reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)));
    }

    if (bc::Settings::kResolveCrc) {
        const bool crcReady = bc::Crc::Bootstrap();
        if (crcReady && bc::Settings::kDiagProofFlip) {
            bc::Diag::RunProofFlip();
        }
        if (crcReady) {
            // Transport TLS mode (BATTLECAT_TLS). Verifying against our own CA is not implemented on
            // the client yet, so own-ca falls back to the insecure bypass for now; see the TLS plan.
            if (config.tls == bc::Config::TlsMode::OwnCa) {
                bc::Log::Message(bc::Log::Level::Trace, "Connection", "%s", BC_XOR("own-CA verification not implemented yet; using the insecure path").c_str());
            }
            bc::Game::InstallCertBypass();
            if (config.collisionImprovements) {
                bc::Game::InstallCollisionPatch();
            }
        }
        if (crcReady && bc::Settings::kSetServerEnv) {
            // The store getter/setter only appear once the image unpacks; retry until resolved.
            for (int attempt = 0; attempt < 24; ++attempt) {
                if (bc::Game::ApplyServerEnvironment() > 0) {
                    break;
                }
                Sleep(5000);
            }
        }
    }

    return 0;
}

}

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        const HANDLE thread = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
        if (thread != nullptr) {
            CloseHandle(thread);
        }
    } else if (reason == DLL_PROCESS_DETACH) {
        bc::Log::Shutdown();
    }
    return TRUE;
}

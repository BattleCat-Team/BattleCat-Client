#include <Windows.h>
#include "config/config.h"
#include "config/settings.h"
#include "crc/bootstrap.h"
#include "diag/crash_report.h"
#include "diag/proof_flip.h"
#include "game/build_check.h"
#include "game/cert_bypass.h"
#include "game/collision_patch.h"
#include "game/dx12_patch.h"
#include "game/world_load_patch.h"
#include "game/global_chat_patch.h"
#include "game/input_device_patch.h"
#include "game/input_patch.h"
#include "game/netcode_patch.h"
#include "game/lost_sounds.h"
#include "game/practice_area.h"
#include "game/server_env.h"
#include "hook/hook.h"
#include "hook/protected.h"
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
        bc::Log::Message(bc::Log::Level::Error, "Startup", "%s", BC_XOR("Could not start BattleCat: the hooking framework failed").c_str());
        return 1;
    }
    if (!bc::Diag::InstallCrashReport()) {
        bc::Log::Message(bc::Log::Level::Warn, "Startup", "%s", BC_XOR("Crash reports may be incomplete: the game can replace the crash handler").c_str());
    }

    const bc::Config::Values& config = bc::Config::Get();
    bc::Log::Message(bc::Log::Level::Info, "Startup", "%s", BC_XOR("BattleCat core started").c_str());
    bc::Log::Message(bc::Log::Level::Trace, "Startup", "%s endpoint=%d backendPort=%u proxyPort=%u", BC_XOR("settings loaded:").c_str(), config.HasEndpoint() ? 1 : 0, config.backendPort, config.proxyListPort);

    if (!config.HasEndpoint()) {
        bc::Log::Message(bc::Log::Level::Warn, "Connection", "%s", BC_XOR("No server was selected. Start the game from a compatible launcher").c_str());
    } else if (bc::Net::InstallRouting(config)) {
        bc::Log::Message(bc::Log::Level::Info, "Connection", "%s", BC_XOR("Game traffic goes to the chosen server").c_str());
    } else {
        bc::Log::Message(bc::Log::Level::Error, "Connection", "%s", BC_XOR("Could not send the game's traffic to the chosen server").c_str());
    }
    SignalRoutingReady();

    bc::Game::BuildCheck::Start(reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)), config.HasEndpoint());

    if (bc::Settings::kResolveCrc) {
        const bool crcReady = bc::Crc::Bootstrap();
        if (crcReady && bc::Settings::kDiagProofFlip) {
            bc::Diag::RunProofFlip();
        }
        if (crcReady) {
			// TODO: implement own CA verification
            if (config.tls == bc::Config::TlsMode::OwnCa) {
                bc::Log::Message(bc::Log::Level::Trace, "Connection", "%s", BC_XOR("own CA verification not implemented yet. Falling back to the insecure path").c_str());
            }
            bc::Hooking::BeginProtectedBatch();
            bc::Game::InstallCertBypass();
            bc::Game::InstallNetcodePatch();
            bc::Game::InstallInputPatch();
            bc::Game::InstallDx12Patch();
            bc::Game::InstallWorldLoadPatch();
            bc::Game::InstallGlobalChatPatch();
            bc::Game::InstallInputDevicePatch();
            const bool practiceArea = bc::Game::InstallPracticeAreaPatch();
            const bool lostSounds = bc::Game::LostSounds::InstallPatch();
            if (practiceArea && lostSounds) {
                bc::Log::Message(bc::Log::Level::Info, "Practice", "%s", BC_XOR("Practice zone fixes applied").c_str());
            }
            if (config.collisionImprovements) {
                bc::Game::InstallCollisionPatch();
            }
            if (bc::Hooking::FinishProtectedBatch()) {
                bc::Log::Message(bc::Log::Level::Info, "Startup", "%s", BC_XOR("All game fixes are turned on").c_str());
            }
        }
        if (crcReady && bc::Settings::kSetServerEnv) {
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

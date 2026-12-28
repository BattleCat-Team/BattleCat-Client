#include "game/world_load_patch.h"
#include "game/global_chat_patch.h"
#include <Windows.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include "crc/bootstrap.h"
#include "crc/memory.h"
#include "hook/protected.h"
#include "log/logger.h"
#include "str/str.h"

namespace bc::Game {

namespace {

using Signature = std::array<uint8_t, 12>;

// Season 3 (main_1963): WorldLoadStateMachine::Update(GameClient* ctx).
// Case 0 immediately honors ctx+0x998 (loadRequested) and unloads level_frontend even while
// FrontendStreamingManager (ctx+0x1e0, flags+0x30) still has bit 0x08 (wait_cells_mesh_streaming)
// active. Once level_frontend is unloaded before bit 0x08 clears, Manager::Update calls
// streamer->SetLoading(true) every frame forever, permanently hanging subsequent menu loads at 0%.
constexpr uint32_t kWorldLoadUpdateRva = 0x13a8dd0;
constexpr Signature kWorldLoadUpdateSig{
    0x4c, 0x8b, 0xdc, 0x55, 0x53, 0x57, 0x41, 0x57, 0x49, 0x8d, 0x6b, 0xa1
};

constexpr size_t kManagerOffset = 0x1e0;
constexpr size_t kManagerFlagsOffset = 0x30;
constexpr uint8_t kStreamingLoadingMask = 0x08;
constexpr uint8_t kStreamingCompleteMask = 0x10;
constexpr size_t kStateOffset = 0x958;
constexpr size_t kStreamerOffset = 0x990;
constexpr size_t kLoadRequestedOffset = 0x998;
constexpr size_t kStreamerWorldOffset = 0x8;
constexpr size_t kStreamerLoadedOffset = 0xa1c;
constexpr size_t kWorldMapOffset = 0x10;
constexpr uint32_t kFrontendMapRva = 0x73b1718;

// Season 3 (main_1963): FrontendStreamingManager::Stop, called when BC_WaitForModeStage ends.
// Start only sets bit 0x01; Manager::Update turns it into a level_frontend load request (ctx+0x968 = 2)
// once the game data is ready. Stop leaves both in place, so when the stage ends before the load began,
// level_frontend still loads and uses up the load request meant for the server world. That world then
// stays pending forever and the menu load hangs.
constexpr uint32_t kFrontendStopRva = 0x1513b00;
constexpr Signature kFrontendStopSig{
    0x0f, 0xb6, 0x41, 0x30, 0x0c, 0x40, 0x88, 0x41, 0x30, 0x0f, 0xb6, 0x41
};
constexpr uint8_t kStreamingStartMask = 0x01;
constexpr size_t kManagerContextOffset = 0x20;
constexpr size_t kPendingRequestOffset = 0x968;
constexpr int32_t kPendingFrontend = 2;

// Season 3 (main_1963): Streamer::SetLoading(Streamer* this, bool enable).
// When the server sends finish_spawn_loading (event 300) after the client already ended loading
// mode on its own (e.g. a late join at low ping), IsStreamingFinished writes 0.9f into +0x9f4
// and then calls SetLoading(false). Because isLoading (+0x8c8) is already 0, SetLoading returns
// early without resetting +0x9f4 / +0x9f8 to 1.0f, leaving the engine capped at 60 FPS until respawn.
constexpr uint32_t kSetLoadingRva = 0x18a93b0;
constexpr Signature kSetLoadingSig{
    0x48, 0x8b, 0xc4, 0x88, 0x50, 0x10, 0x56, 0x57, 0x48, 0x81, 0xec, 0x98
};
constexpr size_t kStreamerIsLoadingOffset = 0x8c8;
constexpr size_t kStreamerProgressOffset = 0x9f4;
constexpr size_t kStreamerProgressMirrorOffset = 0x9f8;

// Season 3 (main_1963): RClient_LevelLoader::SetStreamHintPoint(Streamer*, const int32_t* slot, const float* pos).
// Unconditionally calls Streamer::SetLoading(streamer, 1), which puts the engine into loading mode and drops
// world/character LODs. On local death, RClient_Agent::OnKillerChanged calls it with slot == 2 without clearing
// the reactive controller's streaming-done flag (+0xC48), leaving the world stuck at low LOD until respawn.
constexpr uint32_t kSetStreamHintPointRva = 0x18ab1c0;
constexpr Signature kSetStreamHintPointSig{
    0x4c, 0x89, 0x44, 0x24, 0x18, 0x48, 0x89, 0x4c, 0x24, 0x08, 0x55, 0x53
};
constexpr int32_t kDeathStreamHintSlot = 2;

using WorldLoadUpdateFn = void(__fastcall*)(uintptr_t ctx);
using FrontendStopFn = void(__fastcall*)(uintptr_t manager);
using SetLoadingFn = void(__fastcall*)(uintptr_t streamer, uint8_t enable);
using SetStreamHintPointFn = void*(__fastcall*)(uintptr_t streamer, const int32_t* slot, const void* pos);

WorldLoadUpdateFn g_origWorldLoadUpdate = nullptr;
FrontendStopFn g_origFrontendStop = nullptr;
SetLoadingFn g_origSetLoading = nullptr;
SetStreamHintPointFn g_origSetStreamHintPoint = nullptr;
uintptr_t g_imageBase = 0;
uint64_t g_deferStartTick = 0;
std::atomic<bool> g_worldLoading{false};
thread_local bool g_suppressDeathSetLoading = false;

int32_t PendingLoadToDefer(uintptr_t ctx) {
    __try {
        if (ctx == 0) {
            return 0;
        }
        const int32_t state = *reinterpret_cast<const int32_t*>(ctx + kStateOffset);
        if (state != 0) {
            return 0;
        }
        const int32_t loadRequested = *reinterpret_cast<const int32_t*>(ctx + kLoadRequestedOffset);
        if (loadRequested != 1 && loadRequested != 2) {
            return 0;
        }
        const uintptr_t manager = *reinterpret_cast<const uintptr_t*>(ctx + kManagerOffset);
        if (manager == 0) {
            return 0;
        }
        const uint8_t flags = *reinterpret_cast<const uint8_t*>(manager + kManagerFlagsOffset);
        if ((flags & kStreamingLoadingMask) == 0 || (flags & kStreamingCompleteMask) != 0) {
            return 0;
        }
        // Only defer while level_frontend is actually loaded so Manager::Update (0x1640e80)
        // is guaranteed to tick wait_cells_mesh_streaming and clear bit 0x08.
        const uintptr_t streamer = *reinterpret_cast<const uintptr_t*>(ctx + kStreamerOffset);
        if (streamer == 0 || *reinterpret_cast<const uint8_t*>(streamer + kStreamerLoadedOffset) == 0) {
            return 0;
        }
        const uintptr_t world = *reinterpret_cast<const uintptr_t*>(streamer + kStreamerWorldOffset);
        if (world == 0) {
            return 0;
        }
        if (std::memcmp(reinterpret_cast<const void*>(world + kWorldMapOffset),
                        reinterpret_cast<const void*>(g_imageBase + kFrontendMapRva), 16) != 0) {
            return 0;
        }
        return loadRequested;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

void __fastcall HookWorldLoadUpdate(uintptr_t ctx) {
    const int32_t deferred = PendingLoadToDefer(ctx);
    if (deferred != 0) {
        if (g_deferStartTick == 0) {
            g_deferStartTick = GetTickCount64();
            Log::Message(Log::Level::Info, "WorldLoad", "%s (%d)",
                         BC_XOR("Deferring world switch until level_frontend streaming completes").c_str(), deferred);
        }
        auto* const loadReq = reinterpret_cast<int32_t*>(ctx + kLoadRequestedOffset);
        *loadReq = 0;
        g_origWorldLoadUpdate(ctx);
        if (*loadReq == 0) {
            *loadReq = deferred;
        }
        return;
    }

    if (g_deferStartTick != 0) {
        const uint64_t elapsed = GetTickCount64() - g_deferStartTick;
        g_deferStartTick = 0;
        Log::Message(Log::Level::Info, "WorldLoad", "%s (%llu ms)",
                     BC_XOR("level_frontend streaming completed; resuming world switch").c_str(),
                     static_cast<unsigned long long>(elapsed));
    }
    g_origWorldLoadUpdate(ctx);
    UpdateGlobalChat(ctx);
}

void __fastcall HookFrontendStop(uintptr_t manager) {
    auto* const flags = reinterpret_cast<uint8_t*>(manager + kManagerFlagsOffset);
    const uintptr_t ctx = *reinterpret_cast<const uintptr_t*>(manager + kManagerContextOffset);
    auto* const pendingRequest = reinterpret_cast<int32_t*>(ctx + kPendingRequestOffset);
    if ((*flags & kStreamingStartMask) != 0 || *pendingRequest == kPendingFrontend) {
        *flags &= static_cast<uint8_t>(~kStreamingStartMask);
        if (*pendingRequest == kPendingFrontend) {
            *pendingRequest = 0;
        }
        Log::Message(Log::Level::Info, "WorldLoad", "%s",
                     BC_XOR("Cancelled a level_frontend load that had not begun").c_str());
    }
    g_origFrontendStop(manager);
}

void ResetStaleLoadingProgress(uintptr_t streamer) {
    __try {
        if (streamer == 0 || *reinterpret_cast<const uint8_t*>(streamer + kStreamerIsLoadingOffset) != 0) {
            return;
        }
        auto* const progress = reinterpret_cast<float*>(streamer + kStreamerProgressOffset);
        auto* const mirror = reinterpret_cast<float*>(streamer + kStreamerProgressMirrorOffset);
        if (*progress < 1.0f || *mirror < 1.0f) {
            *progress = 1.0f;
            *mirror = 1.0f;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void __fastcall HookSetLoading(uintptr_t streamer, uint8_t enable) {
    if (enable != 0 && g_suppressDeathSetLoading) {
        return;
    }
    g_worldLoading.store(enable != 0, std::memory_order_relaxed);
    if (enable == 0) {
        ResetStaleLoadingProgress(streamer);
    }
    g_origSetLoading(streamer, enable);
}

bool ShouldSuppressDeathLoading(uintptr_t streamer, const int32_t* slot) {
    __try {
        if (streamer == 0 || slot == nullptr || *slot != kDeathStreamHintSlot) {
            return false;
        }
        return *reinterpret_cast<const uint8_t*>(streamer + kStreamerLoadedOffset) != 0 &&
               *reinterpret_cast<const uint8_t*>(streamer + kStreamerIsLoadingOffset) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void* __fastcall HookSetStreamHintPoint(uintptr_t streamer, const int32_t* slot, const void* pos) {
    if (!ShouldSuppressDeathLoading(streamer, slot)) {
        return g_origSetStreamHintPoint(streamer, slot, pos);
    }
    const bool prev = g_suppressDeathSetLoading;
    g_suppressDeathSetLoading = true;
    void* const result = g_origSetStreamHintPoint(streamer, slot, pos);
    g_suppressDeathSetLoading = prev;
    return result;
}

}  // namespace

bool IsWorldLoadHookActive() {
    return g_origWorldLoadUpdate != nullptr;
}

bool IsWorldLoading() {
    return g_worldLoading.load(std::memory_order_relaxed);
}

void InstallWorldLoadPatch() {
    if (Crc::g_imageBase == 0 || Crc::g_repatch == nullptr) {
        return;
    }
    Crc::SafeMemoryAccess memory(Crc::g_imageBase);
    Signature actual{};
    if (!memory.Read(kWorldLoadUpdateRva, actual.data(), actual.size()) || actual != kWorldLoadUpdateSig) {
        Log::Message(Log::Level::Warn, "WorldLoad", "%s",
                     BC_XOR("Frontend streaming guard is not available for this game version").c_str());
    } else {
        g_imageBase = Crc::g_imageBase;
        if (Hooking::InstallProtected(
                reinterpret_cast<WorldLoadUpdateFn>(Crc::g_imageBase + kWorldLoadUpdateRva),
                &HookWorldLoadUpdate,
                &g_origWorldLoadUpdate)) {
            Log::Message(Log::Level::Info, "WorldLoad", "%s",
                         BC_XOR("Frontend streaming guard is active").c_str());
        } else {
            Log::Message(Log::Level::Warn, "WorldLoad", "%s",
                         BC_XOR("Could not turn on frontend streaming guard (hook failed)").c_str());
        }
    }

    Signature frontendStopActual{};
    if (memory.Read(kFrontendStopRva, frontendStopActual.data(), frontendStopActual.size()) &&
        frontendStopActual == kFrontendStopSig) {
        if (Hooking::InstallProtected(
                reinterpret_cast<FrontendStopFn>(Crc::g_imageBase + kFrontendStopRva),
                &HookFrontendStop,
                &g_origFrontendStop)) {
            Log::Message(Log::Level::Info, "WorldLoad", "%s",
                         BC_XOR("Menu load fix is active").c_str());
        } else {
            Log::Message(Log::Level::Warn, "WorldLoad", "%s",
                         BC_XOR("Could not turn on menu load fix (hook failed)").c_str());
        }
    }

    Signature setLoadingActual{};
    if (memory.Read(kSetLoadingRva, setLoadingActual.data(), setLoadingActual.size()) &&
        setLoadingActual == kSetLoadingSig) {
        if (Hooking::InstallProtected(
                reinterpret_cast<SetLoadingFn>(Crc::g_imageBase + kSetLoadingRva),
                &HookSetLoading,
                &g_origSetLoading)) {
            Log::Message(Log::Level::Info, "WorldLoad", "%s",
                         BC_XOR("Spawn loading progress fix is active").c_str());
        } else {
            Log::Message(Log::Level::Warn, "WorldLoad", "%s",
                         BC_XOR("Could not turn on spawn loading progress fix (hook failed)").c_str());
        }
    }

    Signature setStreamHintActual{};
    if (g_origSetLoading != nullptr &&
        memory.Read(kSetStreamHintPointRva, setStreamHintActual.data(), setStreamHintActual.size()) &&
        setStreamHintActual == kSetStreamHintPointSig) {
        if (Hooking::InstallProtected(
                reinterpret_cast<SetStreamHintPointFn>(Crc::g_imageBase + kSetStreamHintPointRva),
                &HookSetStreamHintPoint,
                &g_origSetStreamHintPoint)) {
            Log::Message(Log::Level::Info, "WorldLoad", "%s",
                         BC_XOR("Death LOD streaming fix is active").c_str());
        } else {
            Log::Message(Log::Level::Warn, "WorldLoad", "%s",
                         BC_XOR("Could not turn on death LOD streaming fix (hook failed)").c_str());
        }
    }
}

}  // namespace bc::Game

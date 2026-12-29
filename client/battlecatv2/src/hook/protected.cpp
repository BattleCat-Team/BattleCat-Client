#include "hook/protected.h"
#include <array>
#include <cstdint>
#include <cstring>
#include <vector>
#include "crc/bootstrap.h"
#include "hook/hook.h"
#include "log/logger.h"
#include "str/str.h"

namespace bc::Hooking {

namespace {

constexpr uint32_t kEntryPatchSpan = 32;

// The jump that the hooking framework is about to write over a function's start. It leads to a relay behind the
// trampoline, which holds the detour's address. False when there is none.
using EntryJump = std::array<uint8_t, 5>;
bool PredictEntryJump(const void* target, const void* detour, const void* trampoline, EntryJump& jump) {
    constexpr size_t kTrampolineSize = 64;
    std::array<uint8_t, 14> relay{0xff, 0x25};
    std::memcpy(relay.data() + 6, &detour, sizeof(detour));
    const auto* bytes = static_cast<const uint8_t*>(trampoline);
    for (size_t at = 0; bytes != nullptr && at + relay.size() <= kTrampolineSize; ++at) {
        if (std::memcmp(bytes + at, relay.data(), relay.size()) != 0) continue;
        const int64_t distance = (bytes + at) - (static_cast<const uint8_t*>(target) + jump.size());
        const int32_t offset = static_cast<int32_t>(distance);
        jump[0] = 0xe9;
        std::memcpy(jump.data() + 1, &offset, sizeof(offset));
        return offset == distance;
    }
    return false;
}

struct Hook {
    void* target;
    EntryJump jump;
};
bool g_batching = false;
std::vector<Hook> g_batch;

uint32_t RvaOf(const void* target) {
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(target) - Crc::g_imageBase);
}

// Turns on queued hooks and makes the tamper protection's table fit them.
bool EnableSealed(const std::vector<Hook>& hooks) {
    const bool guarded = Crc::g_repatch != nullptr && Crc::g_imageBase != 0;
    bool prepared = guarded;
    for (const Hook& hook : hooks) {
        if (guarded) Crc::g_repatch->Stage(RvaOf(hook.target), hook.jump.data(), hook.jump.size());
    }
    prepared = prepared && Crc::g_repatch->Prepare();

    Crc::EnterPatchWindow();
    const bool enabled = EnableQueued();
    if (guarded) {
        for (const Hook& hook : hooks) {
            prepared = prepared && std::memcmp(hook.target, hook.jump.data(), hook.jump.size()) == 0;
        }
        if (!prepared || !Crc::g_repatch->Finish()) {
            // Works from what the hooks really wrote. The table still changes only once: the game may be reading it.
            for (const Hook& hook : hooks) {
                Crc::g_repatch->Stage(RvaOf(hook.target), static_cast<const uint8_t*>(hook.target), kEntryPatchSpan);
            }
            if (!Crc::g_repatch->Prepare() || !Crc::g_repatch->Finish()) {
                bc::Log::Message(bc::Log::Level::Warn, "Protection", "%s", BC_XOR("A game fix may be unstable: could not reseal tamper protection").c_str());
            }
        }
    }
    Crc::LeavePatchWindow();
    return enabled;
}

}

bool InstallProtected(void* target, void* detour, void** original) {
    if (target == nullptr || !Create(target, detour, original)) {
        bc::Log::Message(bc::Log::Level::Error, "Protection", "%s", BC_XOR("Could not install a game fix (hook creation failed)").c_str());
        return false;
    }

    Hook hook{target, {}};
    // Without a prediction the table is worked out from what the hook wrote.
    if (original == nullptr || !PredictEntryJump(target, detour, *original, hook.jump)) hook.jump = {};
    if (Queue(target)) {
        if (g_batching) {
            g_batch.push_back(hook);
            return true;
        }
        if (EnableSealed({hook})) return true;
    }
    bc::Log::Message(bc::Log::Level::Error, "Protection", "%s", BC_XOR("Could not turn on a game fix (hook enable failed)").c_str());
    Remove(target);
    return false;
}

void BeginProtectedBatch() {
    g_batching = true;
}

bool FinishProtectedBatch() {
    g_batching = false;
    const std::vector<Hook> hooks = std::move(g_batch);
    g_batch.clear();
    if (hooks.empty() || EnableSealed(hooks)) return true;
    bc::Log::Message(bc::Log::Level::Error, "Protection", "%s", BC_XOR("Could not turn on all game fixes (hook enable failed)").c_str());
    return false;
}

}

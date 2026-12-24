#include "game/hud_pawn_guard.h"
#include <Windows.h>
#include <array>
#include <cstdint>
#include <cstring>
#include "crc/bootstrap.h"
#include "crc/memory.h"
#include "log/logger.h"
#include "str/str.h"

namespace bc::Game {

namespace {

// Season 3 (main_1963), sub_D15EA20: the per-frame player HUD/state update.
//
// When the controller's current state type is 11 (the post-match handoff) it returns early through
// "flags(+737).bit4 = pawnInfo(+0x1D318).bit0", where pawnInfo comes from the player's character.
// That pointer is null when the character is already gone (or *a3 has no entity), so the client
// read 0x1D318 and crashed about 14 seconds after a match ended. Retail never reached this with
// no character. The update below is the same sequence with a null check; with no character the
// flag is left unchanged.

constexpr uint32_t kSiteRva = 0x2110377;    // movzx eax, byte ptr [r13+1D318h] ...
constexpr uint32_t kResumeRva = 0x2110390;  // mov r12, [rsp+...] (function epilogue)
constexpr std::array<uint8_t, 25> kOriginal{
    0x41, 0x0f, 0xb6, 0x85, 0x18, 0xd3, 0x01, 0x00,  // movzx eax, byte ptr [r13+1D318h]
    0xc0, 0xe0, 0x04,                                // shl al, 4
    0x32, 0x87, 0xe1, 0x02, 0x00, 0x00,              // xor al, [rdi+2E1h]
    0x24, 0x10,                                      // and al, 10h
    0x30, 0x87, 0xe1, 0x02, 0x00, 0x00,              // xor [rdi+2E1h], al
};

void PutAbsoluteJump(uint8_t* at, uintptr_t target) {
    at[0] = 0xff;  // jmp qword ptr [rip+0]
    at[1] = 0x25;
    std::memset(at + 2, 0, 4);
    std::memcpy(at + 6, &target, sizeof(target));
}

}  // namespace

void InstallHudPawnGuard() {
    if (Crc::g_imageBase == 0 || Crc::g_repatch == nullptr) {
        Log::Message(Log::Level::Warn, "Stability", "%s", BC_XOR("Could not turn on the post-match crash fix: tamper protection is not ready").c_str());
        return;
    }
    const uintptr_t base = Crc::g_imageBase;
    Crc::SafeMemoryAccess memory(base);
    std::array<uint8_t, kOriginal.size()> current{};
    if (!memory.Read(kSiteRva, current.data(), current.size()) || current != kOriginal) {
        Log::Message(Log::Level::Warn, "Stability", "%s", BC_XOR("The post-match crash fix is not available for this game version").c_str());
        return;
    }

    // Stub: test r13, r13 / jnz work / lock inc [skips] / jmp resume / work: <original 25 bytes> / jmp resume
    constexpr size_t kStubSize = 128;
    constexpr size_t kCounterOffset = 96;
    auto* stub = static_cast<uint8_t*>(VirtualAlloc(nullptr, kStubSize, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (stub == nullptr) {
        Log::Message(Log::Level::Warn, "Stability", "%s", BC_XOR("Could not turn on the post-match crash fix (no memory)").c_str());
        return;
    }
    size_t at = 0;
    const uint8_t guard[] = {0x4d, 0x85, 0xed, 0x75, 7 + 14};  // test r13,r13; jnz work
    std::memcpy(stub + at, guard, sizeof(guard));
    at += sizeof(guard);
    const int32_t counterDisp = static_cast<int32_t>(kCounterOffset - (at + 7));
    const uint8_t count[] = {0xf0, 0xff, 0x05};  // lock inc dword ptr [rip+disp]
    std::memcpy(stub + at, count, sizeof(count));
    std::memcpy(stub + at + 3, &counterDisp, sizeof(counterDisp));
    at += 7;
    PutAbsoluteJump(stub + at, base + kResumeRva);
    at += 14;
    std::memcpy(stub + at, kOriginal.data(), kOriginal.size());
    at += kOriginal.size();
    PutAbsoluteJump(stub + at, base + kResumeRva);
    FlushInstructionCache(GetCurrentProcess(), stub, kStubSize);

    std::array<uint8_t, kOriginal.size()> patch{};
    patch.fill(0xcc);  // never reached: the jump below covers the whole span
    PutAbsoluteJump(patch.data(), reinterpret_cast<uintptr_t>(stub));

    Crc::EnterPatchWindow();
    Crc::g_repatch->Stage(kSiteRva, patch.data(), patch.size());
    const bool sealed = Crc::g_repatch->Commit();
    Crc::LeavePatchWindow();

    std::array<uint8_t, kOriginal.size()> after{};
    if (!memory.Read(kSiteRva, after.data(), after.size()) || after != patch) {
        Log::Message(Log::Level::Warn, "Stability", "%s", BC_XOR("Could not turn on the post-match crash fix (patch failed)").c_str());
        return;
    }
    if (!sealed) {
        Log::Message(Log::Level::Warn, "Protection", "%s", BC_XOR("A game fix may be unstable: could not reseal tamper protection").c_str());
    }
    Log::Message(Log::Level::Info, "Stability", "%s", BC_XOR("Post-match HUD crash fix is active").c_str());
    Log::Message(Log::Level::Trace, "Stability", "%s %p", BC_XOR("HUD guard skip counter at").c_str(), static_cast<void*>(stub + kCounterOffset));
}

}  // namespace bc::Game

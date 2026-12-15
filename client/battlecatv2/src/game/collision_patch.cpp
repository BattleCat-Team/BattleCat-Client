#include "game/collision_patch.h"
#include <Windows.h>
#include <array>
#include <cstdint>
#include <cstring>
#include <battlecat/build.h>
#include <battlecat/native/pe_image.h>
#include "crc/bootstrap.h"
#include "crc/memory.h"
#include "hook/protected.h"
#include "log/logger.h"
#include "str/str.h"

namespace bc::Game {

namespace {

using ContactCallbackFn = void*(__fastcall*)(uintptr_t movement, uintptr_t contactInfo, float* contactPos, uint8_t* outResult);
using DynamicCastFn = uintptr_t(__fastcall*)(uintptr_t ptr, uint32_t vfDelta, uintptr_t srcType, uintptr_t targetType, uint32_t isReference);
using IsValidContactFn = uint8_t(__fastcall*)(uintptr_t object);
using IsActiveAgentFn = uintptr_t(__fastcall*)(uintptr_t agent);
using TeamCheckFn = uint8_t(__fastcall*)(uintptr_t otherAgent, uintptr_t localAgent);

ContactCallbackFn g_origContactCallback = nullptr;
DynamicCastFn g_dynamicCast = nullptr;
uintptr_t g_srcType = 0;
uintptr_t g_typeA = 0;
uintptr_t g_typeB = 0;

int32_t ReadI32(const uint8_t* at) {
    int32_t value = 0;
    std::memcpy(&value, at, sizeof(value));
    return value;
}

uintptr_t ResolveRel32(uintptr_t base, uint32_t instrRva, const uint8_t* code, size_t instrLen) {
    return base + instrRva + instrLen + static_cast<int64_t>(ReadI32(code + instrLen - 4));
}

size_t ImageSize(uintptr_t base) {
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 0x100000) {
        return 0;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + static_cast<uintptr_t>(dos->e_lfanew));
    return nt->Signature == IMAGE_NT_SIGNATURE ? nt->OptionalHeader.SizeOfImage : 0;
}

void ApplyTeamCollisionOverride(uintptr_t movement, uintptr_t contactInfo, uint8_t* outResult) {
    __try {
        if (movement == 0 || contactInfo == 0 || outResult == nullptr) {
            return;
        }
        const uintptr_t contactObject = *reinterpret_cast<const uintptr_t*>(contactInfo + 56);
        if (contactObject == 0) {
            return;
        }
        const auto* contactVtable = *reinterpret_cast<const uintptr_t* const*>(contactObject);
        const auto isValid = reinterpret_cast<IsValidContactFn>(contactVtable[5]);
        if (isValid(contactObject) == 0) {
            return;
        }

        uintptr_t castResult = g_dynamicCast(contactObject, 0, g_srcType, g_typeA, 0);
        if (castResult == 0) {
            castResult = g_dynamicCast(contactObject, 0, g_srcType, g_typeB, 0);
        }
        if (castResult == 0) {
            return;
        }

        const uintptr_t otherController = *reinterpret_cast<const uintptr_t*>(castResult + 8);
        if (otherController == 0) {
            return;
        }
        const uintptr_t otherAgent = *reinterpret_cast<const uintptr_t*>(otherController + 0x50);
        const uintptr_t localAgent = *reinterpret_cast<const uintptr_t*>(movement + 0x50);
        if (otherAgent == 0 || localAgent == 0) {
            return;
        }

        const auto* agentVtable = *reinterpret_cast<const uintptr_t* const*>(otherAgent);
        const auto isActive = reinterpret_cast<IsActiveAgentFn>(agentVtable[0x100 / sizeof(uintptr_t)]);
        if (isActive(otherAgent) == 0) {
            return;
        }

        const auto teamCheck = reinterpret_cast<TeamCheckFn>(agentVtable[0x300 / sizeof(uintptr_t)]);
        // vtable+0x300 returns non-zero for hostile agents and 0 for friendly agents
        *outResult = (teamCheck(otherAgent, localAgent) == 0) ? 1 : 2;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void* __fastcall DetourContactCallback(uintptr_t movement, uintptr_t contactInfo, float* contactPos, uint8_t* outResult) {
    void* result = g_origContactCallback(movement, contactInfo, contactPos, outResult);
    ApplyTeamCollisionOverride(movement, contactInfo, outResult);
    return result;
}

}  // namespace

void InstallCollisionPatch() {
    if (Crc::g_imageBase == 0 || Crc::g_repatch == nullptr) {
        Log::Message(Log::Level::Warn, "Collision", "%s", BC_XOR("Could not turn on the player collision fix: tamper protection is not ready").c_str());
        return;
    }

    constexpr std::array<uint8_t, 18> kTeamCheck{
        0xff, 0x90, 0x00, 0x03, 0x00, 0x00, 0x8b, 0x4d, 0x9b,
        0x84, 0xc0, 0x0f, 0xb6, 0xc9, 0x41, 0x0f, 0x45, 0xce
    };
    constexpr uint32_t kCastBlockOffset = 0x88;
    constexpr size_t kCastBlockSize = 72;

    const uintptr_t base = Crc::g_imageBase;
    Crc::SafeMemoryAccess memory(base);
    uint32_t teamCheckRva = 0;
    for (const auto& build : battlecat::KnownBuilds()) {
        const auto site = build.native.playerCollisionTeamCheck;
        std::array<uint8_t, kTeamCheck.size()> bytes{};
        if (site && memory.Read(*site, bytes.data(), bytes.size()) && bytes == kTeamCheck) {
            teamCheckRva = *site;
            break;
        }
    }
    if (teamCheckRva == 0 || teamCheckRva < kCastBlockOffset) {
        Log::Message(Log::Level::Warn, "Collision", "%s", BC_XOR("The player collision fix is not available for this game version").c_str());
        return;
    }

    const size_t imageSize = ImageSize(base);
    if (imageSize == 0) {
        Log::Message(Log::Level::Warn, "Collision", "%s", BC_XOR("Could not turn on the player collision fix: the game image could not be read").c_str());
        return;
    }
    const battlecat::native::PeImage image({reinterpret_cast<const uint8_t*>(base), imageSize});
    const std::optional<uint32_t> callbackRva = image.FunctionStart(teamCheckRva);
    if (!callbackRva) {
        Log::Message(Log::Level::Warn, "Collision", "%s", BC_XOR("Could not turn on the player collision fix: its game code was not found").c_str());
        Log::Message(Log::Level::Trace, "Collision", "%s teamCheck=0x%x", BC_XOR("collision callback start not found:").c_str(), teamCheckRva);
        return;
    }

    const uint32_t castRva = teamCheckRva - kCastBlockOffset;
    std::array<uint8_t, kCastBlockSize> castCode{};
    if (!memory.Read(castRva, castCode.data(), castCode.size())) {
        Log::Message(Log::Level::Warn, "Collision", "%s", BC_XOR("Could not turn on the player collision fix: its game code could not be read").c_str());
        Log::Message(Log::Level::Trace, "Collision", "%s rva=0x%x", BC_XOR("collision cast block unreadable:").c_str(), castRva);
        return;
    }
    if (castCode[0] != 0x4c || castCode[1] != 0x8d || castCode[2] != 0x0d || castCode[0x12] != 0x4c || castCode[0x13] != 0x8d || castCode[0x14] != 0x05 ||
        castCode[0x36] != 0xe8 || castCode[0x40] != 0x4c || castCode[0x41] != 0x8d || castCode[0x42] != 0x0d) {
        Log::Message(Log::Level::Warn, "Collision", "%s", BC_XOR("Could not turn on the player collision fix: its game code looks different than expected").c_str());
        Log::Message(Log::Level::Trace, "Collision", "%s rva=0x%x", BC_XOR("collision cast sequence unexpected:").c_str(), castRva);
        return;
    }

    g_typeA = ResolveRel32(base, castRva + 0x00, castCode.data() + 0x00, 7);
    g_srcType = ResolveRel32(base, castRva + 0x12, castCode.data() + 0x12, 7);
    g_dynamicCast = reinterpret_cast<DynamicCastFn>(ResolveRel32(base, castRva + 0x36, castCode.data() + 0x36, 5));
    g_typeB = ResolveRel32(base, castRva + 0x40, castCode.data() + 0x40, 7);

    if (!Hooking::InstallProtected(reinterpret_cast<void*>(base + *callbackRva), reinterpret_cast<void*>(&DetourContactCallback), reinterpret_cast<void**>(&g_origContactCallback))) {
        Log::Message(Log::Level::Warn, "Collision", "%s", BC_XOR("Could not turn on the player collision fix (hook failed)").c_str());
        return;
    }

    Log::Message(Log::Level::Info, "Collision", "%s", BC_XOR("Player collision fix is active").c_str());
    Log::Message(Log::Level::Trace, "Collision", "%s callback=0x%x teamCheck=0x%x", BC_XOR("player collision hook:").c_str(), *callbackRva, teamCheckRva);
}

}

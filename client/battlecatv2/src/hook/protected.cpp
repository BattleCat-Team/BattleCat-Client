#include "hook/protected.h"

#include <cstdint>

#include "crc/bootstrap.h"
#include "hook/hook.h"
#include "log/logger.h"
#include "str/str.h"

namespace bc::Hooking {

namespace {

constexpr uint32_t kEntryPatchSpan = 32;

}

bool InstallProtected(void* target, void* detour, void** original) {
    if (target == nullptr || !Create(target, detour, original)) {
        bc::Log::Message(bc::Log::Level::Error, "Protection", "%s", BC_XOR("Could not install a game fix (hook creation failed)").c_str());
        return false;
    }

    Crc::EnterPatchWindow();
    const bool enabled = Enable(target);
    if (enabled && Crc::g_repatch != nullptr && Crc::g_imageBase != 0) {
        const uint32_t rva = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(target) - Crc::g_imageBase);
        if (!Crc::g_repatch->ResealRange(rva, kEntryPatchSpan)) {
            bc::Log::Message(bc::Log::Level::Warn, "Protection", "%s", BC_XOR("A game fix may be unstable: could not reseal tamper protection").c_str());
        }
    }
    Crc::LeavePatchWindow();

    if (!enabled) {
        bc::Log::Message(bc::Log::Level::Error, "Protection", "%s", BC_XOR("Could not turn on a game fix (hook enable failed)").c_str());
        Remove(target);
        return false;
    }
    return true;
}

}

#include "crc/bootstrap.h"

#include <Windows.h>

#include <cstring>
#include <optional>
#include <span>

#include "crc/memory.h"
#include "crc/structural_finder.h"
#include "log/logger.h"
#include "str/str.h"

namespace bc::Crc {

uintptr_t g_imageBase = 0;
Repatch* g_repatch = nullptr;

namespace {

SafeMemoryAccess* g_memory = nullptr;
PatchHook g_patchEnter = nullptr;
PatchHook g_patchLeave = nullptr;

}

void SetPatchWindow(PatchHook enter, PatchHook leave) {
    g_patchEnter = enter;
    g_patchLeave = leave;
}

void EnterPatchWindow() {
    if (g_patchEnter != nullptr) {
        g_patchEnter();
    }
}

void LeavePatchWindow() {
    if (g_patchLeave != nullptr) {
        g_patchLeave();
    }
}

bool Bootstrap() {
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        return false;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + static_cast<uintptr_t>(dos->e_lfanew));
    if (nt->Signature != IMAGE_NT_SIGNATURE) {
        return false;
    }

    const uint32_t imageSize = nt->OptionalHeader.SizeOfImage;
    uint32_t textLimit = 0;
    const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        if (std::memcmp(section[i].Name, ".rdata", 6) == 0) {
            textLimit = section[i].VirtualAddress;
            break;
        }
    }

    g_memory = new SafeMemoryAccess(base);
    StructuralParams params{};
    params.firstRecordSize = 32;
    params.textLimit = textLimit;
    params.imageSize = imageSize;
    params.minRecords = 64;

    const std::span<const uint8_t> image(reinterpret_cast<const uint8_t*>(base), imageSize);
    const std::optional<Profile> profile = FindStructural(image, *g_memory, params);
    if (!profile) {
        Log::Message(Log::Level::Warn, "Protection", "%s", BC_XOR("Could not find the game's tamper-protection table; some fixes may not work").c_str());
        return false;
    }

    g_repatch = new Repatch(*g_memory, *profile);
    if (!g_repatch->Load()) {
        Log::Message(Log::Level::Warn, "Protection", "%s", BC_XOR("Found the tamper-protection table but could not load it; some fixes may not work").c_str());
        g_repatch = nullptr;
        return false;
    }

    g_imageBase = base;
    Log::Message(Log::Level::Info, "Protection", "%s", BC_XOR("Game is ready for BattleCat's changes").c_str());
    Log::Message(Log::Level::Trace, "Protection", "%s table=0x%x size=0x%x root=0x%x seed=0x%x", BC_XOR("tamper-protection table").c_str(), profile->tableRva, profile->tableSize, profile->rootRva, profile->seed);
    return true;
}

}

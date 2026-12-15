#include "hook/vmp.h"

#include <Windows.h>

#include <cstdint>
#include <cstring>

namespace bc::Hooking {

bool DisableVmpVirtualProtect() {
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll == nullptr) {
        return false;
    }
    const auto* neighbour = reinterpret_cast<const uint8_t*>(GetProcAddress(ntdll, "NtQuerySection"));
    auto* target = reinterpret_cast<uint8_t*>(GetProcAddress(ntdll, "NtProtectVirtualMemory"));
    if (neighbour == nullptr || target == nullptr) {
        return false;
    }

    // The syscall index is reconstructed from the untouched neighbour (NtProtectVirtualMemory
    // is always one below NtQuerySection). Only the first five bytes are rewritten, so the
    // upper bytes of the original `mov eax, imm32` stay in place.
    __try {
        const uint8_t index = static_cast<uint8_t>(neighbour[4] - 1);
        const uint8_t stub[] = {0x4C, 0x8B, 0xD1, 0xB8, index};  // mov r10, rcx ; mov eax, <index>

        DWORD oldProtect = 0;
        if (!VirtualProtect(target, sizeof(stub), PAGE_EXECUTE_READWRITE, &oldProtect)) {
            return false;
        }
        std::memcpy(target, stub, sizeof(stub));
        DWORD restored = 0;
        VirtualProtect(target, sizeof(stub), oldProtect, &restored);
        FlushInstructionCache(GetCurrentProcess(), target, sizeof(stub));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}

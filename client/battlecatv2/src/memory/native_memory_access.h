#pragma once

#include <Windows.h>

#include <cstddef>
#include <cstdint>
#include <limits>

#include "crc/repatch.h"

namespace bc::Memory {

class NativeMemoryAccess final : public Crc::MemoryAccess {
public:
    explicit NativeMemoryAccess(uintptr_t moduleBase, HANDLE process = GetCurrentProcess()) : moduleBase_(moduleBase), process_(process) {}

    bool Read(uint32_t rva, void* out, size_t len) override {
        if (!ValidRange(rva, len)) {
            return false;
        }
        if (len == 0) {
            return true;
        }
        if (!out) {
            return false;
        }
        SIZE_T bytesRead = 0;
        const BOOL result = ReadProcessMemory(process_, reinterpret_cast<LPCVOID>(moduleBase_ + rva), out, len, &bytesRead);
        return result != FALSE && bytesRead == len;
    }

    bool Write(uint32_t rva, const void* in, size_t len) override {
        if (!ValidRange(rva, len)) {
            return false;
        }
        if (len == 0) {
            return true;
        }
        if (!in) {
            return false;
        }
        void* address = reinterpret_cast<void*>(moduleBase_ + rva);
        DWORD oldProtection = 0;
        if (!VirtualProtectEx(process_, address, len, PAGE_EXECUTE_READWRITE, &oldProtection)) {
            return false;
        }
        SIZE_T bytesWritten = 0;
        const BOOL result = WriteProcessMemory(process_, address, in, len, &bytesWritten);
        const bool written = result != FALSE && bytesWritten == len;
        BOOL flushed = TRUE;
        if (written) {
            flushed = FlushInstructionCache(process_, address, len);
        }
        DWORD ignoredProtection = 0;
        const BOOL restored = VirtualProtectEx(process_, address, len, oldProtection, &ignoredProtection);
        return written && flushed != FALSE && restored != FALSE;
    }

    uintptr_t Base() const { return moduleBase_; }

private:
    bool ValidRange(uint32_t rva, size_t len) const {
        if (!moduleBase_ || !process_) {
            return false;
        }
        constexpr uintptr_t maxAddress = std::numeric_limits<uintptr_t>::max();
        if (moduleBase_ > maxAddress - rva) {
            return false;
        }
        return len <= maxAddress - (moduleBase_ + rva);
    }

    uintptr_t moduleBase_;
    HANDLE process_;
};

}

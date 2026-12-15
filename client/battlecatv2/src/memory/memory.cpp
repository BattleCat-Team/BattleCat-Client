#include "memory/memory.h"

#include <Windows.h>

#include <battlecat/native/pattern.h>
#include <battlecat/native/pe_image.h>

namespace bc::Memory {

namespace {

bool Readable(const MEMORY_BASIC_INFORMATION& region) {
    constexpr DWORD kReadable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return region.State == MEM_COMMIT && (region.Protect & (PAGE_GUARD | PAGE_NOACCESS)) == 0 && (region.Protect & kReadable) != 0;
}

bool ReadImageSize(uintptr_t module, size_t& size) {
    __try {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 0x100000) {
            return false;
        }
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(module + static_cast<uintptr_t>(dos->e_lfanew));
        if (nt->Signature != IMAGE_NT_SIGNATURE) {
            return false;
        }
        size = nt->OptionalHeader.SizeOfImage;
        return size != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool MatchFirst(const battlecat::native::Pattern& pattern, const uint8_t* data, size_t size, size_t& offset) {
    __try {
        const size_t width = pattern.Size();
        if (width == 0 || size < width) {
            return false;
        }
        const size_t last = size - width;
        for (size_t i = 0; i <= last; ++i) {
            if (pattern.MatchesAt({data, size}, i)) {
                offset = i;
                return true;
            }
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}

uintptr_t MainModule() {
    return reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
}

uintptr_t Module(const wchar_t* name) {
    return reinterpret_cast<uintptr_t>(GetModuleHandleW(name));
}

Match SearchPattern(std::string_view pattern) {
    return SearchPattern(MainModule(), pattern);
}

Match SearchPattern(uintptr_t module, std::string_view text) {
    if (module == 0) {
        return {};
    }
    const auto pattern = battlecat::native::Pattern::Parse(text);
    if (!pattern) {
        return {};
    }
    size_t imageSize = 0;
    if (!ReadImageSize(module, imageSize)) {
        return {};
    }

    const battlecat::native::PeImage image({reinterpret_cast<const uint8_t*>(module), imageSize});
    if (!image.Valid()) {
        return {};
    }

    for (const auto& section : image.Sections()) {
        if (!section.Executable()) {
            continue;
        }
        uintptr_t cursor = module + section.rva;
        const uintptr_t end = cursor + section.size;
        while (cursor < end) {
            MEMORY_BASIC_INFORMATION region{};
            if (VirtualQuery(reinterpret_cast<void*>(cursor), &region, sizeof(region)) == 0) {
                break;
            }
            uintptr_t next = reinterpret_cast<uintptr_t>(region.BaseAddress) + region.RegionSize;
            if (next > end) {
                next = end;
            }
            if (next <= cursor) {
                break;
            }
            if (Readable(region)) {
                size_t offset = 0;
                if (MatchFirst(*pattern, reinterpret_cast<const uint8_t*>(cursor), next - cursor, offset)) {
                    return Match(cursor + offset);
                }
            }
            cursor = next;
        }
    }
    return {};
}

}

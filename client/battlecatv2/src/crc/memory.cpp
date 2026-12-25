#include "crc/memory.h"
#include <cstring>

namespace bc::Crc {

    namespace {

        using PNtXfer = LONG(WINAPI*)(HANDLE, PVOID, const PVOID, SIZE_T, PSIZE_T);
        using PNtProtect = LONG(WINAPI*)(HANDLE, PVOID*, PSIZE_T, ULONG, PULONG);

        DWORD SsnOf(const char* name) {
            uint8_t* stub = reinterpret_cast<uint8_t*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), name));
            if (stub && stub[0] == 0x4C && stub[1] == 0x8B && stub[2] == 0xD1 && stub[3] == 0xB8)
                return *reinterpret_cast<DWORD*>(stub + 4);

            static uint8_t* file = nullptr;
            if (!file) {
                HANDLE fh = CreateFileW(L"C:\\Windows\\System32\\ntdll.dll", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
                if (fh == INVALID_HANDLE_VALUE) return 0;
                HANDLE fm = CreateFileMappingW(fh, nullptr, PAGE_READONLY | SEC_IMAGE, 0, 0, nullptr);
                if (!fm) { CloseHandle(fh); return 0; }
                file = static_cast<uint8_t*>(MapViewOfFile(fm, FILE_MAP_READ, 0, 0, 0));
                CloseHandle(fm);
                CloseHandle(fh);
                if (!file) return 0;
            }
            auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(file);
            auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(file + dos->e_lfanew);
            auto* exp = reinterpret_cast<IMAGE_EXPORT_DIRECTORY*>(file + nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress);
            auto* names = reinterpret_cast<uint32_t*>(file + exp->AddressOfNames);
            auto* ords = reinterpret_cast<uint16_t*>(file + exp->AddressOfNameOrdinals);
            auto* funcs = reinterpret_cast<uint32_t*>(file + exp->AddressOfFunctions);
            for (uint32_t i = 0; i < exp->NumberOfNames; ++i) {
                if (!std::strcmp(reinterpret_cast<const char*>(file + names[i]), name)) {
                    uint8_t* s = file + funcs[ords[i]];
                    if (s[0] == 0x4C && s[1] == 0x8B && s[2] == 0xD1 && s[3] == 0xB8)
                        return *reinterpret_cast<DWORD*>(s + 4);
                    return 0;
                }
            }
            return 0;
        }

        uint8_t* MakeStub(DWORD ssn) {
            static uint8_t* pool = nullptr;
            static SIZE_T   used = 0;
            if (!pool) {
                pool = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x10000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
                if (!pool) return nullptr;
            }
            if (used + 16 > 0x10000) return nullptr;
            uint8_t* p = pool + used;
            used += 16;
            p[0] = 0x4C; p[1] = 0x8B; p[2] = 0xD1;
            p[3] = 0xB8; *reinterpret_cast<DWORD*>(p + 4) = ssn;
            p[8] = 0x0F; p[9] = 0x05; p[10] = 0xC3;
            return p;
        }

        PNtXfer    g_zwWrite = nullptr;
        PNtXfer    g_zwRead = nullptr;
        PNtProtect g_zwProtect = nullptr;

        void EnsureSyscalls() {
            if (g_zwWrite) return;
            g_zwWrite = reinterpret_cast<PNtXfer>(MakeStub(SsnOf("ZwWriteVirtualMemory")));
            g_zwRead = reinterpret_cast<PNtXfer>(MakeStub(SsnOf("ZwReadVirtualMemory")));
            g_zwProtect = reinterpret_cast<PNtProtect>(MakeStub(SsnOf("ZwProtectVirtualMemory")));
        }

    }

    SafeMemoryAccess::SafeMemoryAccess(uintptr_t imageBase) : base_(imageBase) {
        EnsureSyscalls();
    }

    bool SafeMemoryAccess::WriteRaw(uintptr_t addr, const void* data, size_t len) {
        if (!len)
            return true;

        EnsureSyscalls();

        if (!g_zwProtect || !g_zwRead)
            return false;

        PVOID  pageBase = reinterpret_cast<PVOID>(addr & ~0xFFFULL);
        SIZE_T span = ((addr + len + 0xFFF) & ~0xFFFULL) - reinterpret_cast<uintptr_t>(pageBase);
        ULONG  oldProtect = 0;
        // Keep pages executable: the CRC table and root share pages with live .UBX0 code.
        if (g_zwProtect(reinterpret_cast<HANDLE>(-1), &pageBase, &span, PAGE_EXECUTE_READWRITE, &oldProtect) != 0)
            return false;

        bool ok = false;
        __try {
            std::memcpy(reinterpret_cast<void*>(addr), data, len);
            ok = true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            ok = false;
        }

        ULONG ignored = 0;
        g_zwProtect(reinterpret_cast<HANDLE>(-1), &pageBase, &span, oldProtect, &ignored);
        return ok;
    }

    bool SafeMemoryAccess::ReadRaw(uintptr_t addr, void* buf, size_t len) {
        if (!len)
            return true;

        EnsureSyscalls();

        if (!g_zwRead)
            return false;

        SIZE_T done = 0;
        return g_zwRead(reinterpret_cast<HANDLE>(-1), reinterpret_cast<PVOID>(addr), buf, len, &done) == 0 && done == len;
    }

    bool SafeMemoryAccess::Read(uint32_t rva, void* out, size_t len) {
        return ReadRaw(base_ + rva, out, len);
    }

    bool SafeMemoryAccess::Write(uint32_t rva, const void* in, size_t len) {
        return WriteRaw(base_ + rva, in, len);
    }

}

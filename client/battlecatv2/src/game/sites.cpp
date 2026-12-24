#include "game/sites.h"
#include <Windows.h>
#include <cstring>
#include <battlecat/native/pe_image.h>

namespace bc::Game {

namespace {

bool Equals(const uint8_t* at, std::span<const uint8_t> expected) {
    return std::memcmp(at, expected.data(), expected.size()) == 0;
}

int32_t ReadI32(const uint8_t* at) {
    int32_t value;
    std::memcpy(&value, at, sizeof(value));
    return value;
}

uint32_t ReadU32(const uint8_t* at) {
    uint32_t value;
    std::memcpy(&value, at, sizeof(value));
    return value;
}

// cmp byte ptr [rdx+10h],0; mov rsi,rdx; mov r15,rcx; je ...
constexpr uint8_t kEarlyCheck[] = {0x80, 0x7a, 0x10, 0x00, 0x48, 0x8b, 0xf2, 0x4c, 0x8b, 0xf9, 0x0f, 0x84};
// verify callback's prologue -> 42 bytes before early check
constexpr uint8_t kCallbackPrologue[] = {0x48, 0x89, 0x5c, 0x24, 0x18, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8d, 0x6c, 0x24, 0xf0, 0x48, 0x81, 0xec, 0x10, 0x01, 0x00, 0x00};
constexpr size_t kPrologueDistance = 42;
// Remote PEM cert file loader: fopen(path, "r") without NULL check -> PEM_read_X509(NULL) crashes with CRT invalid_parameter (0x3)
constexpr uint8_t kRemoteCertFile[] = {
    0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xec, 0x20,
    0x49, 0x8b, 0xf8, 0x48, 0x8b, 0xf1, 0x85, 0xd2, 0x74, 0x0f, 0x83, 0xfa, 0x01, 0x74, 0x0a,
    0x83, 0xfa, 0x02, 0x74, 0x05, 0x83, 0xfa, 0x03
};
// Local client PEM cert/key file loader: same unguarded fopen -> PEM_read_X509(NULL) crash when "certs/" is not there
constexpr uint8_t kLocalCertFile[] = {
    0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c, 0x24, 0x18, 0x48, 0x89, 0x74, 0x24, 0x20,
    0x57, 0x48, 0x83, 0xec, 0x30, 0x49, 0x8b, 0xe9, 0x49, 0x8b, 0xf0, 0x48, 0x8b, 0xf9, 0x85,
    0xd2, 0x74, 0x0f, 0x83, 0xfa, 0x01, 0x74, 0x0a, 0x83, 0xfa, 0x04, 0x74, 0x05, 0x83, 0xfa, 0x03
};

bool IsVerifySite(const uint8_t* p, size_t index, uint32_t& mode, uint32_t& result) {
    if (!(p[0] == 0x39 && p[1] == 0xb3 && p[6] == 0x74 && p[8] == 0x85 && p[9] == 0xc0 && p[10] == 0x7f && p[12] == 0x8b && p[13] == 0x8b && p[18] == 0xe8 && p[23] == 0x8b)) {
        return false;
    }
    if (index < 7 || p[-7] != 0xe8 || p[-2] != 0x8b || p[-1] != 0xf8) {
        return false;
    }
    if (8 + static_cast<int8_t>(p[7]) != 12 + static_cast<int8_t>(p[11])) {
        return false;
    }
    mode = ReadU32(p + 2);
    result = ReadU32(p + 14);
    return mode >= 0x100 && mode < 0x2000 && result > mode && result < 0x2000;
}

bool Readable(const MEMORY_BASIC_INFORMATION& region) {
    constexpr DWORD kReadable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return region.State == MEM_COMMIT && (region.Protect & (PAGE_GUARD | PAGE_NOACCESS)) == 0 && (region.Protect & kReadable) != 0;
}

bool ResolveUnguarded(uintptr_t imageBase, CertSites& sites) {
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(imageBase);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 0x100000) {
        return false;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(imageBase + static_cast<uintptr_t>(dos->e_lfanew));
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64) {
        return false;
    }
    const size_t imageSize = nt->OptionalHeader.SizeOfImage;
    const battlecat::native::PeImage image({reinterpret_cast<const uint8_t*>(imageBase), imageSize});
    if (!image.Valid()) {
        return false;
    }
    const auto text = image.FindSection(".text");
    if (!text || !text->Executable()) {
        return false;
    }
    const uintptr_t start = imageBase + text->rva;
    const uintptr_t end = start + text->size;
    if (end > imageBase + imageSize || end <= start) {
        return false;
    }
    for (uintptr_t cursor = start; cursor < end;) {
        MEMORY_BASIC_INFORMATION region{};
        if (!VirtualQuery(reinterpret_cast<void*>(cursor), &region, sizeof(region))) {
            return false;
        }
        uintptr_t next = reinterpret_cast<uintptr_t>(region.BaseAddress) + region.RegionSize;
        next = next > end ? end : next;
        if (next <= cursor) {
            return false;
        }
        if (Readable(region)) {
            ScanCertSites({reinterpret_cast<const uint8_t*>(cursor), next - cursor}, cursor - imageBase, sites);
        }
        cursor = next;
    }
    return sites.Ready();
}

}  // namespace

void ScanCertSites(std::span<const uint8_t> code, uintptr_t rva, CertSites& sites) {
    const uint8_t* bytes = code.data();
    const size_t size = code.size();
    for (size_t i = 0; i + 24 <= size; ++i) {
        const uint8_t* p = bytes + i;

        uint32_t mode = 0;
        uint32_t result = 0;
        if (IsVerifySite(p, i, mode, result)) {
            ++sites.verifyCount;
            sites.verify = rva + i;
            sites.modeOffset = mode;
            sites.resultOffset = result;
        }

        if (i >= kPrologueDistance && Equals(p - kPrologueDistance, kCallbackPrologue) && Equals(p, kEarlyCheck) &&
            p[16] == 0xe8 && p[21] == 0x85 && p[22] == 0xc0) {
            const int32_t jump = ReadI32(p + 12);
            if (jump > 0 && jump < 0x2000) {
                ++sites.earlyCount;
                sites.early = rva + i;
            }
        }

        if (i + sizeof(kRemoteCertFile) <= size && Equals(p, kRemoteCertFile)) {
            ++sites.remoteCertFileCount;
            sites.remoteCertFile = rva + i;
        }
        if (i + sizeof(kLocalCertFile) <= size && Equals(p, kLocalCertFile)) {
            ++sites.localCertFileCount;
            sites.localCertFile = rva + i;
        }
    }
}

bool ResolveCertSites(uintptr_t imageBase, CertSites& sites) {
    __try {
        return ResolveUnguarded(imageBase, sites);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace bc::Game

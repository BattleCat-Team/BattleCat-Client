#include "game/dx12_patch.h"
#include <Windows.h>
#include <intrin.h>
#include <array>
#include <cstdint>
#include <unordered_map>
#include "crc/bootstrap.h"
#include "crc/memory.h"
#include "hook/protected.h"
#include "log/logger.h"
#include "str/str.h"

namespace bc::Game {

namespace {

using Signature = std::array<uint8_t, 12>;

struct Site {
    uint32_t rva;
    Signature bytes;
};

// Season 3 (main_1963): DX12 buffer init/destroy and Snowdrop RefCounted::Release.
// Buffers store a raw pointer to their 0xD0 DX12 heap sub-allocator at +112 without
// taking a reference, allowing the pool to free the sub-allocator (and its ID3D12Heap)
// while buffers still reference it (CPU UAF at +0x342ba9b / GPU page fault).
constexpr Site kBufferInit{0x34192a0, {0x48, 0x89, 0x5c, 0x24, 0x20, 0x48, 0x89, 0x54, 0x24, 0x10, 0x55, 0x56}};
constexpr Site kBufferDestroy{0x342ba60, {0x48, 0x89, 0x5c, 0x24, 0x08, 0x57, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b}};
constexpr Site kRefRelease{0x2e101a0, {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0x41, 0x08, 0x48, 0x8d, 0x51}};
// Renderer resource base destructor: dereferences the decrypted global renderer singleton
// (+0x77b6270) at +0x158 without a null check, crashing during atexit teardown after the
// renderer has already been destroyed.
constexpr Site kRenderResourceDtor{0x33f0cf0, {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c, 0x24, 0x10, 0x48, 0x89}};
constexpr uint32_t kRendererSlotRva = 0x77b6270;
constexpr uint32_t kRendererCountRva = 0x77b62b5;
// Premature atexit destructors for global DX12 resource caches (+0x69516d0, +0x6951c70, etc.):
// each destroys its CRITICAL_SECTION before later atexit destructors release cached resources.
constexpr std::array<Site, 5> kShutdownCacheDtors{{
    {0x44d7500, {0x48, 0x83, 0xec, 0x28, 0x48, 0x8d, 0x05, 0x8d, 0xde, 0xb7, 0x00, 0x48}},
    {0x44d7830, {0x48, 0x83, 0xec, 0x28, 0x48, 0x8d, 0x05, 0x05, 0x2b, 0xb8, 0x00, 0x48}},
    {0x44d7870, {0x48, 0x83, 0xec, 0x28, 0x48, 0x8d, 0x05, 0xfd, 0x22, 0xb8, 0x00, 0x48}},
    {0x44d78c0, {0x48, 0x83, 0xec, 0x28, 0x48, 0x8d, 0x05, 0xc5, 0x22, 0xb8, 0x00, 0x48}},
    {0x44d7910, {0x48, 0x83, 0xec, 0x28, 0x48, 0x8d, 0x05, 0xe5, 0x28, 0xb8, 0x00, 0x48}},
}};

constexpr size_t kSubAllocatorOffset = 112;
constexpr size_t kRefCountOffset = 8;

using BufferInitFn = uint8_t(__fastcall*)(uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5);
using BufferDestroyFn = void(__fastcall*)(uintptr_t a1, uintptr_t a2);
using RefReleaseFn = int64_t(__fastcall*)(uintptr_t object);
using ShaderCacheDtorFn = void(__fastcall*)();
using RenderResourceDtorFn = void(__fastcall*)(uintptr_t self);

BufferInitFn g_origBufferInit = nullptr;
BufferDestroyFn g_origBufferDestroy = nullptr;
RefReleaseFn g_refRelease = nullptr;
RenderResourceDtorFn g_origRenderResourceDtor = nullptr;
uintptr_t g_imageBase = 0;
std::array<ShaderCacheDtorFn, kShutdownCacheDtors.size()> g_origShutdownCacheDtors{};

void __fastcall HookShaderCacheDtor() {}

uint64_t DecryptRendererSingleton(uintptr_t base) {
    __try {
        const uintptr_t slot = base + kRendererSlotRva;
        uint8_t count = (*reinterpret_cast<const uint8_t*>(base + kRendererCountRva)) & 3u;
        if (count == 0) {
            count = 1;
        }
        uint64_t value = *reinterpret_cast<const uint64_t*>(slot);
        for (int i = static_cast<int>(count) - 1; i >= 0; --i) {
            const uintptr_t entry = slot + static_cast<size_t>(i + 1) * 24u;
            const uint8_t op = (*reinterpret_cast<const uint8_t*>(entry - 4)) & 3u;
            const uint8_t rot = static_cast<uint8_t>((*reinterpret_cast<const uint32_t*>(entry)) & 0x3fu);
            if (op == 0) {
                value = _rotr64(value, rot) ^ 0x144f103b25ef684aULL;
            } else if (op == 1) {
                value = _rotr64(_rotr64(value, rot), 0x24);
            } else if (op == 2) {
                value = _rotr64(value, rot) - 0x73b63fdedb05394eULL;
            }
        }
        return value;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

void __fastcall HookRenderResourceDtor(uintptr_t self) {
    if (g_imageBase != 0 && DecryptRendererSingleton(g_imageBase) == 0) {
        return;
    }
    g_origRenderResourceDtor(self);
}

// Track only buffers we AddRef'd so buffers created before hooks installed are never over-released.
SRWLOCK g_trackedLock = SRWLOCK_INIT;
std::unordered_map<uintptr_t, uintptr_t> g_tracked;

uint8_t __fastcall HookBufferInit(uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5) {
    const uint8_t result = g_origBufferInit(a1, a2, a3, a4, a5);
    if (a1 != 0) {
        const uintptr_t suballoc = *reinterpret_cast<const uintptr_t*>(a1 + kSubAllocatorOffset);
        if (suballoc != 0) {
            uintptr_t previous = 0;
            AcquireSRWLockExclusive(&g_trackedLock);
            auto [it, inserted] = g_tracked.emplace(a1, suballoc);
            if (inserted) {
                InterlockedIncrement(reinterpret_cast<volatile LONG*>(suballoc + kRefCountOffset));
            } else if (it->second != suballoc) {
                previous = it->second;
                it->second = suballoc;
                InterlockedIncrement(reinterpret_cast<volatile LONG*>(suballoc + kRefCountOffset));
            }
            ReleaseSRWLockExclusive(&g_trackedLock);
            if (previous != 0) {
                g_refRelease(previous);
            }
        }
    }
    return result;
}

void __fastcall HookBufferDestroy(uintptr_t a1, uintptr_t a2) {
    uintptr_t tracked = 0;
    if (a1 != 0) {
        AcquireSRWLockExclusive(&g_trackedLock);
        const auto it = g_tracked.find(a1);
        if (it != g_tracked.end()) {
            tracked = it->second;
            g_tracked.erase(it);
        }
        ReleaseSRWLockExclusive(&g_trackedLock);
    }
    g_origBufferDestroy(a1, a2);
    if (tracked != 0) {
        g_refRelease(tracked);
    }
}

bool Matches(Crc::SafeMemoryAccess& memory, const Site& site) {
    Signature actual{};
    return memory.Read(site.rva, actual.data(), actual.size()) && actual == site.bytes;
}

}  // namespace

void InstallDx12Patch() {
    if (Crc::g_imageBase == 0 || Crc::g_repatch == nullptr) {
        return;
    }
    Crc::SafeMemoryAccess memory(Crc::g_imageBase);
    if (!Matches(memory, kBufferInit) || !Matches(memory, kBufferDestroy) || !Matches(memory, kRefRelease)) {
        Log::Message(Log::Level::Warn, "Graphics", "%s", BC_XOR("DX12 allocator lifetime fix is not available for this game version").c_str());
        return;
    }

    g_refRelease = reinterpret_cast<RefReleaseFn>(Crc::g_imageBase + kRefRelease.rva);
    // Install destroy hook first so every AddRef from HookBufferInit has a matching Release.
    const bool okDestroy = Hooking::InstallProtected(
        reinterpret_cast<BufferDestroyFn>(Crc::g_imageBase + kBufferDestroy.rva),
        &HookBufferDestroy,
        &g_origBufferDestroy);
    const bool okInit = okDestroy && Hooking::InstallProtected(
        reinterpret_cast<BufferInitFn>(Crc::g_imageBase + kBufferInit.rva),
        &HookBufferInit,
        &g_origBufferInit);

    if (okInit) {
        Log::Message(Log::Level::Info, "Graphics", "%s", BC_XOR("DX12 allocator lifetime fix is active").c_str());
    } else {
        Log::Message(Log::Level::Warn, "Graphics", "%s", BC_XOR("Could not turn on DX12 allocator lifetime fix (hook failed)").c_str());
    }

    g_imageBase = Crc::g_imageBase;
    size_t shutdownHooks = 0;
    for (size_t i = 0; i < kShutdownCacheDtors.size(); ++i) {
        if (Matches(memory, kShutdownCacheDtors[i]) &&
            Hooking::InstallProtected(
                reinterpret_cast<ShaderCacheDtorFn>(Crc::g_imageBase + kShutdownCacheDtors[i].rva),
                &HookShaderCacheDtor,
                &g_origShutdownCacheDtors[i])) {
            ++shutdownHooks;
        }
    }
    if (Matches(memory, kRenderResourceDtor) &&
        Hooking::InstallProtected(
            reinterpret_cast<RenderResourceDtorFn>(Crc::g_imageBase + kRenderResourceDtor.rva),
            &HookRenderResourceDtor,
            &g_origRenderResourceDtor)) {
        ++shutdownHooks;
    }
    if (shutdownHooks > 0) {
        Log::Message(Log::Level::Info, "Graphics", "%s (%zu/%zu)",
                     BC_XOR("DX12 shutdown crash fix is active").c_str(),
                     shutdownHooks, kShutdownCacheDtors.size() + 1);
    }
}

}  // namespace bc::Game

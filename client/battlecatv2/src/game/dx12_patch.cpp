#include "game/dx12_patch.h"
#include <Windows.h>
#include <intrin.h>
#include <array>
#include <atomic>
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

// Season 3 (main_1963): DX12 buffer and texture init/destroy and Snowdrop RefCounted::Release.
// Both store a raw pointer to their 0xD0 DX12 heap sub-allocator without taking a
// reference, allowing the pool to free the sub-allocator (and its ID3D12Heap) while
// they still use it (CPU UAF at +0x342ba9b / GPU page fault in a shader).
constexpr Site kBufferInit{0x34192a0, {0x48, 0x89, 0x5c, 0x24, 0x20, 0x48, 0x89, 0x54, 0x24, 0x10, 0x55, 0x56}};
constexpr Site kBufferDestroy{0x342ba60, {0x48, 0x89, 0x5c, 0x24, 0x08, 0x57, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b}};
constexpr Site kTextureInit{0x341b840, {0x44, 0x89, 0x44, 0x24, 0x18, 0x48, 0x89, 0x54, 0x24, 0x10, 0x55, 0x53}};
constexpr Site kTextureDestroy{0x342bdf0, {0x48, 0x89, 0x5c, 0x24, 0x08, 0x57, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b}};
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

constexpr size_t kBufferSubAllocatorOffset = 0x70;
constexpr size_t kTextureSubAllocatorOffset = 0x88;
constexpr size_t kRefCountOffset = 8;

using BufferInitFn = uint8_t(__fastcall*)(uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5);
using BufferDestroyFn = void(__fastcall*)(uintptr_t a1, uintptr_t a2);
using TextureInitFn = uint8_t(__fastcall*)(uintptr_t texture, uintptr_t uploads, uint32_t uploadCount);
using TextureDestroyFn = void(__fastcall*)(uintptr_t texture);
using RefReleaseFn = int64_t(__fastcall*)(uintptr_t object);
using ShaderCacheDtorFn = void(__fastcall*)();
using RenderResourceDtorFn = void(__fastcall*)(uintptr_t self);

BufferInitFn g_origBufferInit = nullptr;
BufferDestroyFn g_origBufferDestroy = nullptr;
TextureInitFn g_origTextureInit = nullptr;
TextureDestroyFn g_origTextureDestroy = nullptr;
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

// Track only resources we AddRef'd so those created before the hooks are never over-released.
SRWLOCK g_trackedLock = SRWLOCK_INIT;
std::unordered_map<uintptr_t, uintptr_t> g_tracked;
std::atomic<bool> g_earlyFreeLogged = false;

volatile LONG* RefCount(uintptr_t suballoc) {
    return reinterpret_cast<volatile LONG*>(suballoc + kRefCountOffset);
}

void HoldSubAllocator(uintptr_t resource, size_t offset) {
    const uintptr_t suballoc = *reinterpret_cast<const uintptr_t*>(resource + offset);
    if (suballoc == 0) {
        return;
    }
    uintptr_t previous = 0;
    AcquireSRWLockExclusive(&g_trackedLock);
    auto [it, inserted] = g_tracked.emplace(resource, suballoc);
    if (inserted) {
        InterlockedIncrement(RefCount(suballoc));
    } else if (it->second != suballoc) {
        previous = it->second;
        it->second = suballoc;
        InterlockedIncrement(RefCount(suballoc));
    }
    ReleaseSRWLockExclusive(&g_trackedLock);
    if (previous != 0) {
        g_refRelease(previous);
    }
}

// The caller releases the returned sub-allocator after the game has destroyed the resource.
uintptr_t TakeSubAllocator(uintptr_t resource, const char* kind) {
    uintptr_t suballoc = 0;
    AcquireSRWLockExclusive(&g_trackedLock);
    const auto it = g_tracked.find(resource);
    if (it != g_tracked.end()) {
        suballoc = it->second;
        g_tracked.erase(it);
    }
    ReleaseSRWLockExclusive(&g_trackedLock);
    // Only our reference is left: without it the memory would already be gone.
    if (suballoc != 0 && *RefCount(suballoc) == 1 && !g_earlyFreeLogged.exchange(true)) {
        Log::Message(Log::Level::Info, "Graphics", "%s (%s)", BC_XOR("The DX12 allocator lifetime fix prevented a crash").c_str(), kind);
    }
    return suballoc;
}

uint8_t __fastcall HookBufferInit(uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5) {
    const uint8_t result = g_origBufferInit(a1, a2, a3, a4, a5);
    HoldSubAllocator(a1, kBufferSubAllocatorOffset);
    return result;
}

void __fastcall HookBufferDestroy(uintptr_t a1, uintptr_t a2) {
    const uintptr_t suballoc = TakeSubAllocator(a1, "buffer");
    g_origBufferDestroy(a1, a2);
    if (suballoc != 0) {
        g_refRelease(suballoc);
    }
}

uint8_t __fastcall HookTextureInit(uintptr_t texture, uintptr_t uploads, uint32_t uploadCount) {
    const uint8_t result = g_origTextureInit(texture, uploads, uploadCount);
    HoldSubAllocator(texture, kTextureSubAllocatorOffset);
    return result;
}

void __fastcall HookTextureDestroy(uintptr_t texture) {
    const uintptr_t suballoc = TakeSubAllocator(texture, "texture");
    g_origTextureDestroy(texture);
    if (suballoc != 0) {
        g_refRelease(suballoc);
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
    if (!Matches(memory, kBufferInit) || !Matches(memory, kBufferDestroy) ||
        !Matches(memory, kTextureInit) || !Matches(memory, kTextureDestroy) || !Matches(memory, kRefRelease)) {
        Log::Message(Log::Level::Warn, "Graphics", "%s", BC_XOR("DX12 allocator lifetime fix is not available for this game version").c_str());
        return;
    }

    g_refRelease = reinterpret_cast<RefReleaseFn>(Crc::g_imageBase + kRefRelease.rva);
    // Install the destroy hooks first so every AddRef from an init hook has a matching Release.
    const bool okDestroy = Hooking::InstallProtected(
        reinterpret_cast<BufferDestroyFn>(Crc::g_imageBase + kBufferDestroy.rva),
        &HookBufferDestroy,
        &g_origBufferDestroy);
    const bool okInit = okDestroy && Hooking::InstallProtected(
        reinterpret_cast<BufferInitFn>(Crc::g_imageBase + kBufferInit.rva),
        &HookBufferInit,
        &g_origBufferInit);
    const bool okTextureDestroy = Hooking::InstallProtected(
        reinterpret_cast<TextureDestroyFn>(Crc::g_imageBase + kTextureDestroy.rva),
        &HookTextureDestroy,
        &g_origTextureDestroy);
    const bool okTextureInit = okTextureDestroy && Hooking::InstallProtected(
        reinterpret_cast<TextureInitFn>(Crc::g_imageBase + kTextureInit.rva),
        &HookTextureInit,
        &g_origTextureInit);

    if (okInit && okTextureInit) {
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

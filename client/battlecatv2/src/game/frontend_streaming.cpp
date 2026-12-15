#include "game/frontend_streaming.h"

#include <Windows.h>

#include <algorithm>
#include <bit>
#include <cstring>

namespace bc::Game::FrontendStreaming {

namespace {

template <class T>
T Read(uintptr_t address) {
    return *reinterpret_cast<const volatile T*>(address);
}

template <class T>
void Write(uintptr_t address, T value) {
    *reinterpret_cast<volatile T*>(address) = value;
}

uint64_t Word(std::span<const uint8_t, 64> bytes, size_t offset) {
    uint64_t value;
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
}

size_t ImageSize(uintptr_t base) {
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 0x100000) return 0;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + static_cast<uintptr_t>(dos->e_lfanew));
    return nt->Signature == IMAGE_NT_SIGNATURE ? nt->OptionalHeader.SizeOfImage : 0;
}

const battlecat::ClientBuild* ResolveGuarded(uintptr_t base) {
    __try {
        const size_t size = ImageSize(base);
        return size ? ResolveBuild(base, size) : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

DWORD WINAPI Run(LPVOID parameter) {
    const uintptr_t base = reinterpret_cast<uintptr_t>(parameter);
    const battlecat::ClientBuild* build = nullptr;
    // The image unpacks after injection; the native layout becomes visible within seconds.
    for (int attempt = 0; attempt < 120 && !build; ++attempt) {
        build = ResolveGuarded(base);
        if (!build) Sleep(1000);
    }
    if (!build) return 0;
    Watcher watcher(base, *build);
    for (;;) {
        watcher.Poll();
        Sleep(kPollMilliseconds);
    }
}

}  // namespace

bool Superseded(const Snapshot& snapshot, const battlecat::WorldStreamingLayout& layout) {
    return snapshot.worldLoaded && (snapshot.managerFlags & layout.loadingMask) != 0 &&
           (snapshot.managerFlags & layout.completeMask) == 0 && !snapshot.onFrontendMap;
}

uint64_t DecodeContext(std::span<const uint8_t, 64> descriptor, const battlecat::NativeContextEncoding& encoding) {
    const bool season3 = encoding.cipher == battlecat::ContextCipher::SubtractRotate;
    uint64_t value = Word(descriptor, season3 ? 0x30 : 0);
    const unsigned count = std::max(1u, static_cast<unsigned>(descriptor[season3 ? 0x28 : 0x33] & 3));
    for (unsigned index = count; index-- > 0;) {
        const uint64_t key = Word(descriptor, 0x10 + index * 0x10);
        const unsigned tag = descriptor[(season3 ? 9 : 0x1c) + index * 0x10] & 3;
        if (tag == 0) {
            value = value - key + encoding.add;
        } else if (tag == 1) {
            value = (season3 ? value - key : std::rotr(value, static_cast<int>(key & 63))) ^ encoding.xorValue;
        } else if (!season3 && tag == 2) {
            value = (value ^ key) - encoding.subtract;
        }
    }
    return value;
}

const battlecat::ClientBuild* ResolveBuild(uintptr_t base, size_t imageSize) {
    const battlecat::ClientBuild* found = nullptr;
    for (const auto& build : battlecat::KnownBuilds()) {
        const auto& layout = build.native.worldLoading;
        if (!layout.streaming || layout.requestLoad > imageSize - 12 || layout.context.second > imageSize - 8 ||
            layout.streaming->frontendMap > imageSize - 16) {
            continue;
        }
        // movzx eax,dl; inc eax; mov [rcx+loadRequested],eax; ret: the build's load-request setter.
        uint8_t setter[]{0x0f, 0xb6, 0xc2, 0xff, 0xc0, 0x89, 0x81, 0, 0, 0, 0, 0xc3};
        std::memcpy(setter + 7, &layout.loadRequested, 4);
        if (std::memcmp(reinterpret_cast<const void*>(base + layout.requestLoad), setter, sizeof(setter)) != 0) continue;
        if (found) return nullptr;
        found = &build;
    }
    return found;
}

bool Watcher::Poll() {
    __try {
        return PollUnguarded();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        supersededPolls_ = 0;
        return false;
    }
}

bool Watcher::PollUnguarded() {
    const auto& loading = build_.native.worldLoading;
    const auto& encoding = loading.context;
    const auto& layout = *loading.streaming;
    const uint64_t first = Read<uint64_t>(base_ + encoding.first);
    const uint64_t second = Read<uint64_t>(base_ + encoding.second);
    const uintptr_t raw = encoding.cipher == battlecat::ContextCipher::SubtractRotate
                              ? std::rotr(first - second, 9) : (first ^ second) + encoding.bias;
    uintptr_t context = 0;
    if (raw) {
        context = DecodeContext(std::span<const uint8_t, 64>(reinterpret_cast<const uint8_t*>(raw + encoding.descriptor), 64), encoding);
    }
    const uintptr_t root = context ? Read<uintptr_t>(context + loading.root) : 0;
    const uintptr_t manager = context ? Read<uintptr_t>(context + layout.manager) : 0;
    const uintptr_t streamer = context ? Read<uintptr_t>(context + layout.streamer) : 0;
    if (!root || !manager || !streamer) {
        supersededPolls_ = 0;
        return false;
    }
    Snapshot snapshot;
    const uintptr_t outer = Read<uintptr_t>(root + 32);
    const uintptr_t monitor = Read<uintptr_t>(root + 48);
    snapshot.worldLoaded = outer && monitor && Read<uint32_t>(monitor) == 15 &&
                           std::memcmp(reinterpret_cast<const void*>(outer + 120), "BC_InGameStage", sizeof("BC_InGameStage")) == 0;
    snapshot.managerFlags = Read<uint8_t>(manager + layout.flags);
    const uintptr_t world = Read<uintptr_t>(streamer + layout.streamerWorld);
    snapshot.onFrontendMap = !world || std::memcmp(reinterpret_cast<const void*>(world + layout.worldMap),
                                                   reinterpret_cast<const void*>(base_ + layout.frontendMap), 16) == 0;
    if (!Superseded(snapshot, layout)) {
        supersededPolls_ = 0;
        return false;
    }
    if (++supersededPolls_ < kSupersededPolls) return false;
    supersededPolls_ = 0;
    // What the native completion (1640e80 → 18a93b0) leaves behind: manager complete, streamer idle at 100%.
    Write<uint8_t>(manager + layout.flags, static_cast<uint8_t>((snapshot.managerFlags & ~layout.loadingMask) | layout.completeMask));
    Write<uint8_t>(streamer + layout.streamerLoading, 0);
    Write<uint8_t>(streamer + layout.streamerEnded, 1);
    Write<float>(streamer + layout.progressTarget, 1.0f);
    Write<float>(streamer + layout.progress, 1.0f);
    return true;
}

void Start(uintptr_t imageBase) {
    if (const HANDLE thread = CreateThread(nullptr, 0, Run, reinterpret_cast<LPVOID>(imageBase), 0, nullptr)) {
        CloseHandle(thread);
    }
}

}  // namespace bc::Game::FrontendStreaming

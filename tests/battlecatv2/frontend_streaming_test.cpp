#include <Windows.h>

#include <array>
#include <bit>
#include <cstring>

#include <battlecat/build.h>

#include "game/frontend_streaming.h"
#include "test.h"

namespace {

namespace streaming = bc::Game::FrontendStreaming;

template <class T>
void Store(uint8_t* bytes, size_t offset, T value) {
    std::memcpy(bytes + offset, &value, sizeof(value));
}

template <class T>
T Load(const uint8_t* bytes, size_t offset) {
    T value;
    std::memcpy(&value, bytes + offset, sizeof(value));
    return value;
}

const battlecat::ClientBuild& Season3() {
    return *battlecat::FindBuild("season3");
}

constexpr size_t kImageSize = 0x8000000;

uint8_t* MakeImage(const battlecat::ClientBuild& build) {
    auto* image = static_cast<uint8_t*>(VirtualAlloc(nullptr, kImageSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!image) return nullptr;
    const auto& layout = build.native.worldLoading;
    const uint8_t setter[]{0x0f, 0xb6, 0xc2, 0xff, 0xc0, 0x89, 0x81, 0, 0, 0, 0, 0xc3};
    std::memcpy(image + layout.requestLoad, setter, sizeof(setter));
    Store(image, layout.requestLoad + 7, layout.loadRequested);
    return image;
}

// A stuck menu return: world loaded, manager loading, streamer on the server's map.
struct NativeState {
    std::array<uint8_t, 4096> context{}, root{}, outer{}, monitor{}, descriptor{}, manager{}, streamer{};
    std::array<uint8_t, 64> world{};

    static uintptr_t Address(auto& bytes) { return reinterpret_cast<uintptr_t>(bytes.data()); }

    NativeState(uint8_t* image, const battlecat::ClientBuild& build) {
        const auto& loading = build.native.worldLoading;
        const auto& layout = *loading.streaming;
        const auto& encoding = loading.context;
        Store(image, encoding.first, std::rotl(static_cast<uint64_t>(Address(descriptor) - encoding.descriptor), 9));
        Store(image, encoding.second, uint64_t{0});
        Store(descriptor.data(), 0x30, static_cast<uint64_t>(Address(context) - encoding.add));
        Store(context.data(), loading.root, Address(root));
        Store(context.data(), layout.manager, Address(manager));
        Store(context.data(), layout.streamer, Address(streamer));
        Store(root.data(), 32, Address(outer));
        Store(root.data(), 48, Address(monitor));
        std::memcpy(outer.data() + 120, "BC_InGameStage", sizeof("BC_InGameStage"));
        Store(monitor.data(), 0, uint32_t{15});
        Store(manager.data(), layout.flags, uint8_t{0x0c});
        Store(streamer.data(), layout.streamerWorld, Address(world));
        Store(image, layout.frontendMap, uint64_t{0x7818b682561be256});
        Store(world.data(), layout.worldMap, uint64_t{0x4f163d6c5f4ef432});
        streamer[layout.streamerLoading] = 1;
        Store(streamer.data(), layout.progressTarget, 0.0f);
        Store(streamer.data(), layout.progress, 0.0f);
    }
};

}  // namespace

TEST(FrontendStreamingIsSupersededOnlyByALoadedForeignWorld) {
    const auto& layout = *Season3().native.worldLoading.streaming;
    const streaming::Snapshot stuck{true, 0x0c, false};
    CHECK(streaming::Superseded(stuck, layout));
    auto snapshot = stuck; snapshot.worldLoaded = false; CHECK(!streaming::Superseded(snapshot, layout));
    snapshot = stuck; snapshot.onFrontendMap = true; CHECK(!streaming::Superseded(snapshot, layout));
    snapshot = stuck; snapshot.managerFlags = 0x04; CHECK(!streaming::Superseded(snapshot, layout));
    snapshot = stuck; snapshot.managerFlags = 0x1c; CHECK(!streaming::Superseded(snapshot, layout));
    snapshot = stuck; snapshot.managerFlags = 0x14; CHECK(!streaming::Superseded(snapshot, layout));
}

TEST(FrontendStreamingResolvesOnlyTheBuildWithAStreamingLayout) {
    const auto& build = Season3();
    uint8_t* image = MakeImage(build);
    CHECK(image != nullptr);
    if (!image) return;
    const uintptr_t base = reinterpret_cast<uintptr_t>(image);
    CHECK(streaming::ResolveBuild(base, kImageSize) == &build);
    image[build.native.worldLoading.requestLoad] ^= 1;
    CHECK(streaming::ResolveBuild(base, kImageSize) == nullptr);
    CHECK(VirtualFree(image, 0, MEM_RELEASE));
}

TEST(FrontendStreamingFinishesAPersistentSupersededLoad) {
    const auto& build = Season3();
    const auto& layout = *build.native.worldLoading.streaming;
    uint8_t* image = MakeImage(build);
    CHECK(image != nullptr);
    if (!image) return;
    NativeState state(image, build);
    streaming::Watcher watcher(reinterpret_cast<uintptr_t>(image), build);
    for (unsigned poll = 1; poll < streaming::kSupersededPolls; ++poll) CHECK(!watcher.Poll());
    CHECK(state.manager[layout.flags] == 0x0c);
    CHECK(watcher.Poll());
    CHECK(state.manager[layout.flags] == 0x14);
    CHECK(state.streamer[layout.streamerLoading] == 0);
    CHECK(state.streamer[layout.streamerEnded] == 1);
    CHECK(Load<float>(state.streamer.data(), layout.progressTarget) == 1.0f);
    CHECK(Load<float>(state.streamer.data(), layout.progress) == 1.0f);
    CHECK(!watcher.Poll());
    CHECK(VirtualFree(image, 0, MEM_RELEASE));
}

TEST(FrontendStreamingLeavesTheFrontendLoadAndInterruptedStatesAlone) {
    const auto& build = Season3();
    const auto& layout = *build.native.worldLoading.streaming;
    uint8_t* image = MakeImage(build);
    CHECK(image != nullptr);
    if (!image) return;
    NativeState state(image, build);
    streaming::Watcher watcher(reinterpret_cast<uintptr_t>(image), build);
    // Still on the frontend map: the native completion check can succeed.
    std::memcpy(state.world.data() + layout.worldMap, image + layout.frontendMap, 16);
    for (unsigned poll = 0; poll < 2 * streaming::kSupersededPolls; ++poll) CHECK(!watcher.Poll());
    CHECK(state.manager[layout.flags] == 0x0c);
    // A state that clears before the deadline restarts the count.
    Store(state.world.data(), layout.worldMap, uint64_t{1});
    for (unsigned poll = 1; poll < streaming::kSupersededPolls; ++poll) CHECK(!watcher.Poll());
    Store(state.monitor.data(), 0, uint32_t{2});
    CHECK(!watcher.Poll());
    Store(state.monitor.data(), 0, uint32_t{15});
    for (unsigned poll = 1; poll < streaming::kSupersededPolls; ++poll) CHECK(!watcher.Poll());
    CHECK(state.manager[layout.flags] == 0x0c);
    CHECK(watcher.Poll());
    CHECK(VirtualFree(image, 0, MEM_RELEASE));
}

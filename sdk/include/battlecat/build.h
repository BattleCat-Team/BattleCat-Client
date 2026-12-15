#pragma once
// The client's view of each supported game build: the native addresses the
// client core reads or patches. Generated from the build profiles
// (data/builds/<build>/build.json) by the tools repository's sdk/generate.py.

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace battlecat {

enum class ContextCipher { SubtractRotate, XorBias };

struct NativeContextEncoding {
    ContextCipher cipher;
    uint32_t first, second, descriptor;
    uint64_t bias, add, xorValue, subtract;
};

/// Frontend streaming: context +manager holds the streaming manager (flags byte at +flags);
/// context +streamer holds the cell streamer, whose world (+streamerWorld) names its map at +worldMap.
/// frontendMap is the image RVA of the map ID the frontend load must finish on.
struct WorldStreamingLayout {
    uint32_t manager, flags, loadingMask, completeMask, frontendMap;
    uint32_t streamer, streamerWorld, worldMap, streamerLoading, streamerEnded, progressTarget, progress;
};

struct WorldLoadingLayout {
    uint32_t root, state, pendingRequest, pendingWorld, loadRequested, requestLoad;
    NativeContextEncoding context;
    std::optional<WorldStreamingLayout> streaming;
};

struct NativeAddresses {
    WorldLoadingLayout worldLoading;
    std::optional<uint32_t> playerCollisionTeamCheck;
};

struct ClientBuild {
    std::string_view name;
    std::string_view appBuildId;  ///< ubi-appbuildid
    NativeAddresses native;
};

std::span<const ClientBuild> KnownBuilds();

const ClientBuild* FindBuild(std::string_view key);

}

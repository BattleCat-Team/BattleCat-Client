#pragma once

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
    std::string_view appBuildId;
    NativeAddresses native;
};

std::span<const ClientBuild> KnownBuilds();

const ClientBuild* FindBuild(std::string_view key);

}

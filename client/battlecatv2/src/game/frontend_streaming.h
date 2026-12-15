#pragma once

#include <cstdint>
#include <span>

#include <battlecat/build.h>

namespace bc::Game::FrontendStreaming {

struct Snapshot {
    bool worldLoaded = false;
    uint8_t managerFlags = 0;
    bool onFrontendMap = false;
};

bool Superseded(const Snapshot& snapshot, const battlecat::WorldStreamingLayout& layout);

uint64_t DecodeContext(std::span<const uint8_t, 64> descriptor, const battlecat::NativeContextEncoding& encoding);

const battlecat::ClientBuild* ResolveBuild(uintptr_t base, size_t imageSize);

class Watcher {
public:
    Watcher(uintptr_t base, const battlecat::ClientBuild& build) : base_(base), build_(build) {}

    bool Poll();

private:
    bool PollUnguarded();

    uintptr_t base_;
    const battlecat::ClientBuild& build_;
    unsigned supersededPolls_ = 0;
};

inline constexpr unsigned kPollMilliseconds = 250;
inline constexpr unsigned kSupersededPolls = 8;

void Start(uintptr_t imageBase);

}  // namespace bc::Game::FrontendStreaming

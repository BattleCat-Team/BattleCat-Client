#pragma once

#include <cstdint>
#include <span>

#include <battlecat/build.h>

namespace bc::Game::FrontendStreaming {

// Leaving a match starts a frontend streaming load that only finishes on the frontend map. When the
// menu server's world replaces the streamer's map first, the load restarts every tick and the load
// screen waits at 0% forever (docs/protocol.md, frontend streaming). The watcher finishes such a load.

struct Snapshot {
    bool worldLoaded = false;   ///< BC_InGameStage with the world-load monitor at 15
    uint8_t managerFlags = 0;
    bool onFrontendMap = false;  ///< the streamer's map is the one the frontend load waits for
};

bool Superseded(const Snapshot& snapshot, const battlecat::WorldStreamingLayout& layout);

uint64_t DecodeContext(std::span<const uint8_t, 64> descriptor, const battlecat::NativeContextEncoding& encoding);

// The build whose streaming layout matches the unpacked image at base, or null.
const battlecat::ClientBuild* ResolveBuild(uintptr_t base, size_t imageSize);

class Watcher {
public:
    Watcher(uintptr_t base, const battlecat::ClientBuild& build) : base_(base), build_(build) {}

    // One poll. Returns true when it finished a superseded load.
    bool Poll();

private:
    bool PollUnguarded();

    uintptr_t base_;
    const battlecat::ClientBuild& build_;
    unsigned supersededPolls_ = 0;
};

inline constexpr unsigned kPollMilliseconds = 250;
// The superseded state must persist this long (2 s) before the watcher acts.
inline constexpr unsigned kSupersededPolls = 8;

// Resolves the build once the image has unpacked and watches on a background thread.
void Start(uintptr_t imageBase);

}  // namespace bc::Game::FrontendStreaming

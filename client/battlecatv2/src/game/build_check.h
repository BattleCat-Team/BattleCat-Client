#pragma once

#include <cstdint>
#include <span>
#include <string_view>
#include <battlecat/build.h>

namespace bc::Game::BuildCheck {

enum class Verdict {
    Allowed,
    NotSupported,
    NotAllowed,
};

Verdict Check(std::string_view buildId, std::span<const battlecat::ClientBuild> known, std::string_view allowedBuilds);

void Start(uintptr_t imageBase, bool gate);

}

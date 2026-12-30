#pragma once
#include <cstdint>
#include <span>
#include <vector>

namespace bc::Game {

// A scoreboard's graph with the input device of each player, a gamepad or a mouse, before the name. Empty for any
// other document.
std::vector<uint8_t> ShowInputDevices(std::span<const uint8_t> document);

}

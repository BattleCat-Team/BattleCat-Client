#pragma once
#include <cstdint>
#include <span>
#include <vector>

namespace bc::Game {

// The name plates' graph with the health bar of teammates in the Practice Zone; the game draws one for enemies only.
// Empty for any other document.
std::vector<uint8_t> ShowAllyHealth(std::span<const uint8_t> document);

}

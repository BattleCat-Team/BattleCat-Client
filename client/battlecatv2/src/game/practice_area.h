#pragma once
#include <cstdint>
#include <span>
#include <vector>

namespace bc::Game {

// Reopens the Practice Zone's "Abilities & Ultras" area in a section of the map: the later seasons fenced its entrance,
// turned its sign off and took its text panel away. The section keeps its entities' number, order and uids. Empty when
// the section has nothing of that.
std::vector<uint8_t> ReopenAbilityArea(std::span<const uint8_t> section);

// Whether a place lies on the floor of that area. Height is `y`.
bool OnAbilityAreaFloor(float x, float y, float z);

bool InstallPracticeAreaPatch();

}

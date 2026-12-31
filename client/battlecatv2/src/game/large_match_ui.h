#pragma once
#include <cstdint>
#include <span>
#include <vector>

namespace bc::Game {

// Fits the user interface to teams of up to twelve players: the scoreboard has lower rows, the lineups before and
// after a match are smaller and further back, the faction selection shows the team in rows of six, the
// lists of the teams during a match are smaller, and a lobby lists its
// players in two columns. Up to six players see what the game has. Empty if the document holds none of these.
std::vector<uint8_t> FitLargeMatches(std::span<const uint8_t> document);

}

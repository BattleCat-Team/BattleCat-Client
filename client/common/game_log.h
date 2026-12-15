#pragma once

// The game log every BattleCat module in the game process writes to:
// <game folder>\logs\game <start time> <process>.log, one file per game start.
#include <sal.h>

namespace battlecat::game_log {

enum class Level {
    Info,
    /// Something did not work; marked so it stands out.
    Problem,
    /// Technical detail, written only when BATTLECAT_LOG_DETAILS=1.
    Detail,
};

/// Writes one line. `area` names the part of the game it concerns, e.g. "Connection".
void Write(Level level, const char* area, _Printf_format_string_ const char* format, ...);

}

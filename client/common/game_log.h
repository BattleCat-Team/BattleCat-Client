#pragma once

#include <sal.h>

namespace battlecat::game_log {

enum class Level {
    Info,
    Problem,
    Detail,
};

void Write(Level level, const char* area, _Printf_format_string_ const char* format, ...);

}

#pragma once

#include <sal.h>
#include <string_view>

namespace bc::Log {

enum class Level { Trace, Info, Warn, Error };

void Init();
void Shutdown();

// Writes one line to the shared game log, under `category` (e.g. "Connection").
// Trace lines are technical and appear only when BATTLECAT_LOG_DETAILS=1.
void Message(Level level, std::string_view category, _Printf_format_string_ const char* format, ...);

}

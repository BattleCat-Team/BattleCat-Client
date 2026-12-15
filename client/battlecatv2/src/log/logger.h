#pragma once

#include <sal.h>
#include <string_view>

namespace bc::Log {

enum class Level { Trace, Info, Warn, Error };

void Init();
void Shutdown();

void Message(Level level, std::string_view category, _Printf_format_string_ const char* format, ...);

}

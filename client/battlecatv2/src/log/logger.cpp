#include "log/logger.h"

#include <Windows.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

#include "../../common/game_log.h"
#include "config/config.h"
#include "config/settings.h"

namespace bc::Log {

namespace {

SRWLOCK g_lock = SRWLOCK_INIT;
HANDLE g_console = INVALID_HANDLE_VALUE;
Level g_threshold = Level::Info;
bool g_file = false;
bool g_ready = false;

battlecat::game_log::Level Translate(Level level) {
    switch (level) {
        case Level::Trace: return battlecat::game_log::Level::Detail;
        case Level::Warn:
        case Level::Error: return battlecat::game_log::Level::Problem;
        case Level::Info: break;
    }
    return battlecat::game_log::Level::Info;
}

void EmitConsole(Level level, std::string_view category, std::string_view message) {
    if (g_console == INVALID_HANDLE_VALUE || level < g_threshold) {
        return;
    }
    SYSTEMTIME now{};
    GetLocalTime(&now);
    const char* mark = level == Level::Error ? "!!" : level == Level::Warn ? "!!"
                     : level == Level::Trace ? " ." : "  ";
    char line[1200];
    const int length = _snprintf_s(line, sizeof(line), _TRUNCATE, "%02u:%02u:%02u %s %-11.*s %.*s\n", now.wHour,
        now.wMinute, now.wSecond, mark, static_cast<int>(category.size()), category.data(),
        static_cast<int>(message.size()), message.data());
    if (length <= 0) {
        return;
    }
    DWORD written = 0;
    WriteFile(g_console, line, static_cast<DWORD>(length), &written, nullptr);
}

void WriteTagged(Level level, std::string_view category, std::string_view message) {
    AcquireSRWLockExclusive(&g_lock);
    if (g_ready) {
        EmitConsole(level, category, message);
        if (g_file) {
            char area[32]{};
            const size_t count = std::min(category.size(), sizeof(area) - 1);
            std::memcpy(area, category.data(), count);
            battlecat::game_log::Write(Translate(level), area, "%.*s", static_cast<int>(message.size()), message.data());
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
}

}

void Message(Level level, std::string_view category, const char* format, ...) {
    char message[1024];
    va_list args;
    va_start(args, format);
    const int length = std::vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    if (length < 0) {
        return;
    }
    const auto size = std::min<size_t>(static_cast<size_t>(length), sizeof(message) - 1);
    WriteTagged(level, category, std::string_view(message, size));
}

void Init() {
    const Config::Values& config = Config::Get();

    AcquireSRWLockExclusive(&g_lock);
    g_threshold = config.logLevel;
    g_file = config.fileLog;
    if (config.consoleLog && g_console == INVALID_HANDLE_VALUE) {
        HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
        if ((output == nullptr || output == INVALID_HANDLE_VALUE) && AllocConsole()) {
            SetConsoleTitleW(Settings::kConsoleTitle);
            output = GetStdHandle(STD_OUTPUT_HANDLE);
        }
        if (output != nullptr) {
            g_console = output;
        }
    }
    g_ready = true;
    ReleaseSRWLockExclusive(&g_lock);
}

void Shutdown() {
    if (!TryAcquireSRWLockExclusive(&g_lock)) {
        return;
    }
    g_ready = false;
    ReleaseSRWLockExclusive(&g_lock);
}

}

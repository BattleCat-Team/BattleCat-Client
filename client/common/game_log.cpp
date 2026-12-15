#include "game_log.h"

#include <Windows.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace battlecat::game_log {
namespace {

constexpr size_t KeptLogs = 20;

SRWLOCK lock = SRWLOCK_INIT;
HANDLE file = INVALID_HANDLE_VALUE;
bool opened = false;
bool details = false;

void Append(const char* text, size_t length) {
    DWORD written = 0;
    WriteFile(file, text, static_cast<DWORD>(length), &written, nullptr);
}

std::string Utf8(const std::wstring& text) {
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string result(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), result.data(), size, nullptr, nullptr);
    return result;
}

void RemoveOldLogs(const std::filesystem::path& folder) {
    std::error_code error;
    std::vector<std::filesystem::path> logs;
    for (const auto& entry : std::filesystem::directory_iterator(folder, error)) {
        const auto name = entry.path().filename().wstring();
        if (name.starts_with(L"game ") && entry.path().extension() == L".log") logs.push_back(entry.path());
    }
    // Names start with the start time, so name order is age order.
    std::sort(logs.begin(), logs.end());
    for (size_t i = 0; i + KeptLogs < logs.size(); ++i) std::filesystem::remove(logs[i], error);
}

void Open() {
    opened = true;
    wchar_t flag[2]{};
    details = GetEnvironmentVariableW(L"BATTLECAT_DEBUG_LOG_DETAILS", flag, 2) == 1 && flag[0] == L'1';

    wchar_t executable[MAX_PATH]{};
    GetModuleFileNameW(nullptr, executable, MAX_PATH);
    const auto folder = std::filesystem::path(executable).parent_path() / L"logs";
    std::error_code error;
    std::filesystem::create_directories(folder, error);

    // Every module derives the same name from the process start, so they share one file.
    FILETIME created{}, exited{}, kernel{}, user{}, local{};
    GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
    FileTimeToLocalFileTime(&created, &local);
    SYSTEMTIME start{};
    FileTimeToSystemTime(&local, &start);
    wchar_t name[96]{};
    swprintf_s(name, L"game %04u-%02u-%02u %02u-%02u-%02u (%lu).log", start.wYear, start.wMonth, start.wDay, start.wHour,
               start.wMinute, start.wSecond, GetCurrentProcessId());
    const auto path = folder / name;

    file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                       CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        char header[1024];
        const int length = _snprintf_s(header, sizeof(header), _TRUNCATE,
            "\xEF\xBB\xBF"
            "==============================================================================\n"
            "  BattleCat game log\n"
            "  Started   %04u-%02u-%02u %02u:%02u:%02u\n"
            "  Game      %s  (process %lu)\n"
            "==============================================================================\n\n",
            start.wYear, start.wMonth, start.wDay, start.wHour, start.wMinute, start.wSecond,
            Utf8(executable).c_str(), GetCurrentProcessId());
        if (length > 0) Append(header, static_cast<size_t>(length));
        RemoveOldLogs(folder);
        return;
    }
    file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
}

}

void Write(Level level, const char* area, const char* format, ...) {
    AcquireSRWLockExclusive(&lock);
    if (!opened) Open();
    if (file == INVALID_HANDLE_VALUE || (level == Level::Detail && !details)) {
        ReleaseSRWLockExclusive(&lock);
        return;
    }
    SYSTEMTIME now{};
    GetLocalTime(&now);
    const char* mark = level == Level::Problem ? "!!" : level == Level::Detail ? " ." : "  ";
    char line[1024];
    int length = _snprintf_s(line, sizeof(line), _TRUNCATE, "%02u:%02u:%02u %s %-11s ", now.wHour, now.wMinute,
                             now.wSecond, mark, area);
    va_list arguments;
    va_start(arguments, format);
    const int message = _vsnprintf_s(line + length, sizeof(line) - length - 1, _TRUNCATE, format, arguments);
    va_end(arguments);
    length = message < 0 ? static_cast<int>(sizeof(line)) - 2 : length + message;
    line[length++] = '\n';
    // One write per line keeps lines whole when several modules append at once.
    Append(line, static_cast<size_t>(length));
    ReleaseSRWLockExclusive(&lock);
}

}

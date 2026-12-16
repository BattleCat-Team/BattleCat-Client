#include "diag/crash_report.h"
#include <Windows.h>
#include <DbgHelp.h>
#include <MinHook.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <vector>
#include "log/logger.h"

namespace bc::Diag {

namespace {

constexpr size_t kKeptDumps = 5;
constexpr int kFrames = 12;

using SetFilter = LPTOP_LEVEL_EXCEPTION_FILTER(WINAPI*)(LPTOP_LEVEL_EXCEPTION_FILTER);

SetFilter g_originalSetFilter = nullptr;
std::atomic<LPTOP_LEVEL_EXCEPTION_FILTER> g_gameFilter = nullptr;
std::atomic<bool> g_reported = false;

const char* Describe(DWORD code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION: return "access violation";
        case EXCEPTION_IN_PAGE_ERROR: return "page read error";
        case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction";
        case EXCEPTION_PRIV_INSTRUCTION: return "privileged instruction";
        case EXCEPTION_INT_DIVIDE_BY_ZERO: return "division by zero";
        case EXCEPTION_STACK_OVERFLOW: return "stack overflow";
        case EXCEPTION_BREAKPOINT: return "breakpoint";
        case 0xE06D7363: return "C++ exception";
        default: return "exception";
    }
}

// "XDefiant.exe+0x1a2b3c", or the bare address outside any module.
void Locate(DWORD64 address, char* text, size_t size) {
    HMODULE module = nullptr;
    wchar_t path[MAX_PATH]{};
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(address), &module) && GetModuleFileNameW(module, path, MAX_PATH)) {
        const wchar_t* name = wcsrchr(path, L'\\');
        _snprintf_s(text, size, _TRUNCATE, "%ls+0x%llx", name ? name + 1 : path,
            static_cast<unsigned long long>(address - reinterpret_cast<DWORD64>(module)));
        return;
    }
    _snprintf_s(text, size, _TRUNCATE, "0x%llx", static_cast<unsigned long long>(address));
}

// Return addresses from the faulting context, unwound with the modules' own unwind data.
int Unwind(const CONTEXT& faulting, DWORD64* frames) {
    CONTEXT context = faulting;
    int count = 0;
    while (count < kFrames && context.Rip != 0) {
        DWORD64 image = 0;
        const PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(context.Rip, &image, nullptr);
        if (function == nullptr) {
            // A leaf function: the return address is on top of the stack.
            if (IsBadReadPtr(reinterpret_cast<void*>(context.Rsp), sizeof(DWORD64))) break;
            context.Rip = *reinterpret_cast<DWORD64*>(context.Rsp);
            context.Rsp += sizeof(DWORD64);
        } else {
            void* handlerData = nullptr;
            DWORD64 establisher = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, context.Rip, function, &context, &handlerData, &establisher, nullptr);
        }
        if (context.Rip == 0) break;
        frames[count++] = context.Rip;
    }
    return count;
}

std::filesystem::path LogsFolder() {
    wchar_t executable[MAX_PATH]{};
    GetModuleFileNameW(nullptr, executable, MAX_PATH);
    return std::filesystem::path(executable).parent_path() / L"logs";
}

void RemoveOldDumps(const std::filesystem::path& folder) {
    std::error_code error;
    std::vector<std::filesystem::path> dumps;
    for (const auto& entry : std::filesystem::directory_iterator(folder, error)) {
        if (entry.path().filename().wstring().starts_with(L"crash ") && entry.path().extension() == L".dmp") dumps.push_back(entry.path());
    }
    std::sort(dumps.begin(), dumps.end());
    for (size_t i = 0; i + kKeptDumps < dumps.size(); ++i) std::filesystem::remove(dumps[i], error);
}

struct DumpRequest {
    EXCEPTION_POINTERS* exception;
    DWORD thread;
    wchar_t path[MAX_PATH];
    BOOL written;
    DWORD error;
};

// Runs on its own thread: after a stack overflow the faulting thread has no stack left for MiniDumpWriteDump.
DWORD WINAPI WriteDump(LPVOID parameter) {
    auto* request = static_cast<DumpRequest*>(parameter);
    const HANDLE file = CreateFileW(request->path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        request->error = GetLastError();
        return 0;
    }
    MINIDUMP_EXCEPTION_INFORMATION information{request->thread, request->exception, FALSE};
    const auto type = static_cast<MINIDUMP_TYPE>(MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules);
    request->written = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file, type, &information, nullptr, nullptr);
    if (!request->written) request->error = GetLastError();
    CloseHandle(file);
    if (!request->written) DeleteFileW(request->path);
    return 0;
}

void Report(EXCEPTION_POINTERS* exception) {
    const EXCEPTION_RECORD& record = *exception->ExceptionRecord;
    char where[160];
    Locate(reinterpret_cast<DWORD64>(record.ExceptionAddress), where, sizeof(where));
    char detail[96]{};
    if ((record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION || record.ExceptionCode == EXCEPTION_IN_PAGE_ERROR) && record.NumberParameters >= 2) {
        const ULONG_PTR kind = record.ExceptionInformation[0];
        _snprintf_s(detail, sizeof(detail), _TRUNCATE, " %s 0x%llx", kind == 0 ? "reading" : kind == 1 ? "writing" : "executing",
            static_cast<unsigned long long>(record.ExceptionInformation[1]));
    }
    Log::Message(Log::Level::Error, "Crash", "The game crashed: %s (0x%08lX)%s at %s, thread %lu", Describe(record.ExceptionCode),
        record.ExceptionCode, detail, where, GetCurrentThreadId());

    DWORD64 frames[kFrames]{};
    const int count = Unwind(*exception->ContextRecord, frames);
    for (int i = 0; i < count; ++i) {
        Locate(frames[i], where, sizeof(where));
        Log::Message(Log::Level::Error, "Crash", "  called from %s", where);
    }

    static DumpRequest request{};
    request.exception = exception;
    request.thread = GetCurrentThreadId();
    const auto folder = LogsFolder();
    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t name[96]{};
    swprintf_s(name, L"crash %04u-%02u-%02u %02u-%02u-%02u (%lu).dmp", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute,
        now.wSecond, GetCurrentProcessId());
    wcsncpy_s(request.path, (folder / name).c_str(), _TRUNCATE);
    if (const HANDLE thread = CreateThread(nullptr, 0, WriteDump, &request, 0, nullptr)) {
        WaitForSingleObject(thread, 60000);
        CloseHandle(thread);
    }
    if (request.written) {
        RemoveOldDumps(folder);
        Log::Message(Log::Level::Error, "Crash", "Saved a crash dump: logs\\%ls", name);
    } else {
        Log::Message(Log::Level::Error, "Crash", "Could not save a crash dump (error %lu)", request.error);
    }
}

LONG WINAPI Filter(EXCEPTION_POINTERS* exception) {
    if (!g_reported.exchange(true)) Report(exception);
    const LPTOP_LEVEL_EXCEPTION_FILTER game = g_gameFilter.load();
    return game != nullptr ? game(exception) : EXCEPTION_CONTINUE_SEARCH;
}

// The game installs its own filter (the Ubisoft crash reporter) after startup; it runs behind ours.
LPTOP_LEVEL_EXCEPTION_FILTER WINAPI SetFilterDetour(LPTOP_LEVEL_EXCEPTION_FILTER filter) {
    // Restoring the filter it replaced (ours) removes the game's own.
    return g_gameFilter.exchange(filter == Filter ? nullptr : filter);
}

}  // namespace

bool InstallCrashReport() {
    g_gameFilter = SetUnhandledExceptionFilter(Filter);
    void* address{};
    if (MH_CreateHookApiEx(L"kernelbase.dll", "SetUnhandledExceptionFilter", reinterpret_cast<void*>(SetFilterDetour),
            reinterpret_cast<void**>(&g_originalSetFilter), &address) != MH_OK) {
        return false;
    }
    if (MH_EnableHook(address) != MH_OK) return false;
    // A filter set between the first call and the hook would have replaced ours.
    const LPTOP_LEVEL_EXCEPTION_FILTER current = g_originalSetFilter(Filter);
    if (current != Filter) g_gameFilter = current;
    return true;
}

}

#include "diag/crash_report.h"
#include <Windows.h>
#include <DbgHelp.h>
#include <MinHook.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <string>
#include <vector>
#include "log/logger.h"

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace bc::Diag {

namespace {

constexpr size_t kKeptDumps = 5;
constexpr int kFrames = 24;
constexpr ULONGLONG kRecentExceptionWindowMs = 15000;

using SetFilterFn = LPTOP_LEVEL_EXCEPTION_FILTER(WINAPI*)(LPTOP_LEVEL_EXCEPTION_FILTER);
using TerminateProcessFn = BOOL(WINAPI*)(HANDLE, UINT);
using RtlExitUserProcessFn = VOID(NTAPI*)(UINT);
using RaiseFailFastFn = VOID(WINAPI*)(PEXCEPTION_RECORD, PCONTEXT, DWORD);
using CreateProcessWFn = BOOL(WINAPI*)(LPCWSTR, LPWSTR, LPSECURITY_ATTRIBUTES, LPSECURITY_ATTRIBUTES, BOOL, DWORD, LPVOID, LPCWSTR, LPSTARTUPINFOW, LPPROCESS_INFORMATION);
using CreateProcessAFn = BOOL(WINAPI*)(LPCSTR, LPSTR, LPSECURITY_ATTRIBUTES, LPSECURITY_ATTRIBUTES, BOOL, DWORD, LPVOID, LPCSTR, LPSTARTUPINFOA, LPPROCESS_INFORMATION);

SetFilterFn g_originalSetFilter = nullptr;
TerminateProcessFn g_originalTerminateProcess = nullptr;
RtlExitUserProcessFn g_originalRtlExitUserProcess = nullptr;
RaiseFailFastFn g_originalRaiseFailFast = nullptr;
CreateProcessWFn g_originalCreateProcessW = nullptr;
CreateProcessAFn g_originalCreateProcessA = nullptr;

std::atomic<LPTOP_LEVEL_EXCEPTION_FILTER> g_gameFilter = nullptr;
std::atomic<bool> g_reported = false;
thread_local bool g_inReport = false;

uintptr_t g_selfBase = 0;
uintptr_t g_selfEnd = 0;

struct LastException {
    DWORD code = 0;
    DWORD threadId = 0;
    ULONGLONG tick = 0;
    DWORD64 address = 0;
    DWORD numParams = 0;
    ULONG_PTR info[2]{};
    int frameCount = 0;
    DWORD64 frames[kFrames]{};
};

std::atomic_flag g_lastLock = ATOMIC_FLAG_INIT;
LastException g_lastException{};

const char* Describe(DWORD code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION: return "access violation";
        case EXCEPTION_IN_PAGE_ERROR: return "page read error";
        case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction";
        case EXCEPTION_PRIV_INSTRUCTION: return "privileged instruction";
        case EXCEPTION_INT_DIVIDE_BY_ZERO: return "division by zero";
        case EXCEPTION_INT_OVERFLOW: return "integer overflow";
        case EXCEPTION_STACK_OVERFLOW: return "stack overflow";
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "array bounds exceeded";
        case EXCEPTION_BREAKPOINT: return "breakpoint";
        case 0xC0000409: return "stack buffer overrun / fastfail";
        case 0xC0000374: return "heap corruption";
        case 0x40000015: return "fatal app exit";
        case 0xE06D7363: return "C++ exception";
        default: return "exception";
    }
}

bool IsFatalHardwareOrAbortCode(DWORD code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION:
        case EXCEPTION_IN_PAGE_ERROR:
        case EXCEPTION_ILLEGAL_INSTRUCTION:
        case EXCEPTION_PRIV_INSTRUCTION:
        case EXCEPTION_INT_DIVIDE_BY_ZERO:
        case EXCEPTION_INT_OVERFLOW:
        case EXCEPTION_STACK_OVERFLOW:
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
        case 0xC0000409:  // STATUS_STACK_BUFFER_OVERRUN
        case 0xC0000374:  // STATUS_HEAP_CORRUPTION
        case 0x40000015:  // STATUS_FATAL_APP_EXIT
            return true;
        default:
            return false;
    }
}

// "XDefiant.exe+0x1a2b3c" (example)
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

int Unwind(const CONTEXT& faulting, DWORD64* frames) {
    CONTEXT context = faulting;
    int count = 0;
    __try {
        while (count < kFrames && context.Rip != 0) {
            DWORD64 image = 0;
            const PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(context.Rip, &image, nullptr);
            if (function == nullptr) {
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
    } __except (EXCEPTION_EXECUTE_HANDLER) {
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

DWORD WINAPI WriteDump(LPVOID parameter) {
    auto* request = static_cast<DumpRequest*>(parameter);
    const HANDLE file = CreateFileW(request->path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        request->error = GetLastError();
        return 0;
    }
    MINIDUMP_EXCEPTION_INFORMATION information{request->thread, request->exception, FALSE};
    const auto type = static_cast<MINIDUMP_TYPE>(MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules);
    request->written = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file, type, request->exception ? &information : nullptr, nullptr, nullptr);
    if (!request->written) request->error = GetLastError();
    CloseHandle(file);
    if (!request->written) DeleteFileW(request->path);
    return 0;
}

void SaveMinidump(EXCEPTION_POINTERS* exception) {
    static DumpRequest request{};
    request = {};
    request.exception = exception;
    request.thread = GetCurrentThreadId();
    const auto folder = LogsFolder();
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t name[96]{};
    swprintf_s(name, L"crash %04u-%02u-%02u %02u-%02u-%02u (%lu).dmp", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, GetCurrentProcessId());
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

void LogRecentException() {
    LastException snapshot{};
    bool valid = false;
    if (!g_lastLock.test_and_set(std::memory_order_acquire)) {
        if (g_lastException.code != 0 && (GetTickCount64() - g_lastException.tick) <= kRecentExceptionWindowMs) {
            snapshot = g_lastException;
            valid = true;
        }
        g_lastLock.clear(std::memory_order_release);
    }
    if (!valid) return;

    char where[160];
    Locate(snapshot.address, where, sizeof(where));
    char detail[96]{};
    if ((snapshot.code == EXCEPTION_ACCESS_VIOLATION || snapshot.code == EXCEPTION_IN_PAGE_ERROR) && snapshot.numParams >= 2) {
        const ULONG_PTR kind = snapshot.info[0];
        _snprintf_s(detail, sizeof(detail), _TRUNCATE, " %s 0x%llx", kind == 0 ? "reading" : kind == 1 ? "writing" : "executing", static_cast<unsigned long long>(snapshot.info[1]));
    }
    Log::Message(Log::Level::Error, "Crash", "Recent first-chance exception: %s (0x%08lX)%s at %s, thread %lu (%llu ms ago)", Describe(snapshot.code), snapshot.code, detail, where, snapshot.threadId, static_cast<unsigned long long>(GetTickCount64() - snapshot.tick));
    for (int i = 0; i < snapshot.frameCount; ++i) {
        Locate(snapshot.frames[i], where, sizeof(where));
        Log::Message(Log::Level::Error, "Crash", "  exception frame %s", where);
    }
}

void LogCurrentStack(const CONTEXT& context) {
    DWORD64 frames[kFrames]{};
    const int count = Unwind(context, frames);
    char where[160];
    for (int i = 0; i < count; ++i) {
        Locate(frames[i], where, sizeof(where));
        Log::Message(Log::Level::Error, "Crash", "  called from %s", where);
    }
}

bool CopyStackSlice(const void* src, char* dst, size_t len) {
    __try {
        std::memcpy(dst, src, len);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::string FindSdfFileOnStack(const CONTEXT& context) {
    if (context.Rsp < 0x800) return {};
    constexpr size_t kSpan = 0x800;
    char buf[kSpan]{};
    if (!CopyStackSlice(reinterpret_cast<const void*>(context.Rsp - 0x600), buf, kSpan)) {
        return {};
    }
    const char* prefix = "sdf-";
    for (size_t i = 0; i + 12 < kSpan; ++i) {
        if (std::memcmp(buf + i, prefix, 4) != 0) continue;
        size_t len = 4;
        while (i + len < kSpan && len < 64) {
            const unsigned char c = static_cast<unsigned char>(buf[i + len]);
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.') {
                ++len;
            } else {
                break;
            }
        }
        if (len >= 12 && std::memcmp(buf + i + len - 8, ".sdfdata", 8) == 0) {
            return std::string(buf + i, len);
        }
    }
    return {};
}

void NotifyKnownCrash(const EXCEPTION_RECORD& record, const CONTEXT& context) {
    if (record.ExceptionCode != EXCEPTION_ACCESS_VIOLATION || record.NumberParameters < 2) return;
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    const auto addr = reinterpret_cast<uintptr_t>(record.ExceptionAddress);
    if (base == 0 || addr < base) return;
    const uint64_t rva = static_cast<uint64_t>(addr - base);
    const ULONG_PTR kind = record.ExceptionInformation[0];
    const ULONG_PTR target = record.ExceptionInformation[1];

    // Season 3 (main_1963): Texture Streamer missing/corrupted .sdfdata file (sub_2e4a100 -> *(NULL + 0x110)).
    if (rva == 0x2e4a2a1 && kind == 0 && target == 0x110) {
        const std::string sdf = FindSdfFileOnStack(context);
        if (!sdf.empty()) {
            Log::Message(Log::Level::Error, "Crash", "Hint: missing or corrupted game file hunter\\sdf\\pc\\data\\%s (incomplete XDefiant installation)", sdf.c_str());
        } else {
            Log::Message(Log::Level::Error, "Crash", "Hint: missing or corrupted .sdfdata file in hunter\\sdf\\pc\\data (incomplete XDefiant installation)");
        }
        std::wstring fileText = sdf.empty()
            ? L"a game data file (hunter\\sdf\\pc\\data\\sdf-*.sdfdata)"
            : L"hunter\\sdf\\pc\\data\\" + std::wstring(sdf.begin(), sdf.end());
        std::wstring body = L"XDefiant crashed because " + fileText +
            L" is missing or corrupted in your XDefiant folder.\n\n"
            L"This is caused by an incomplete or damaged copy of XDefiant Season 3 (main_1963), not by BattleCat.\n\n"
            L"A complete Season 3 installation has 581 files (579 .sdfdata + sdf.sdftoc + sdf.sdfver, ~52 GB) in hunter\\sdf\\pc\\data.";
        MessageBoxW(nullptr, body.c_str(), L"BattleCat - Missing or Corrupted Game File", MB_OK | MB_ICONERROR | MB_SYSTEMMODAL);
        return;
    }

    // Season 3 (main_1963): DX12 GPU TDR / DXGI_ERROR_DEVICE_REMOVED deliberate crash (sub_341f6b0 / sub_340de30 -> MEMORY[0] = 0).
    if ((rva == 0x341f6e8 || rva == 0x340de61) && kind == 1 && target == 0) {
        Log::Message(Log::Level::Error, "Crash", "Hint: DirectX 12 GPU driver crash / reset (DXGI_ERROR_DEVICE_REMOVED). Switching to DirectX 11 in video settings is recommended if this keeps happening.");
        const wchar_t* body =
            L"XDefiant crashed because Windows reset your graphics driver (DXGI_ERROR_DEVICE_REMOVED).\n\n"
            L"This is a known DirectX 12 stability issue in XDefiant. Recommendations:\n"
            L"- Update your GPU driver\n"
            L"- Disable GPU overclocks or third-party overlays\n"
            L"- If this keeps happening, we recommend trying DirectX 11 in the in-game video settings";
        MessageBoxW(nullptr, body, L"BattleCat - DirectX 12 Graphics Driver Crash", MB_OK | MB_ICONERROR | MB_SYSTEMMODAL);
    }
}

void Report(EXCEPTION_POINTERS* exception) {
    g_inReport = true;
    const EXCEPTION_RECORD& record = *exception->ExceptionRecord;
    char where[160];
    Locate(reinterpret_cast<DWORD64>(record.ExceptionAddress), where, sizeof(where));
    char detail[96]{};
    if ((record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION || record.ExceptionCode == EXCEPTION_IN_PAGE_ERROR) && record.NumberParameters >= 2) {
        const ULONG_PTR kind = record.ExceptionInformation[0];
        _snprintf_s(detail, sizeof(detail), _TRUNCATE, " %s 0x%llx", kind == 0 ? "reading" : kind == 1 ? "writing" : "executing", static_cast<unsigned long long>(record.ExceptionInformation[1]));
    }
    Log::Message(Log::Level::Error, "Crash", "The game crashed: %s (0x%08lX)%s at %s, thread %lu", Describe(record.ExceptionCode), record.ExceptionCode, detail, where, GetCurrentThreadId());

    LogCurrentStack(*exception->ContextRecord);
    SaveMinidump(exception);
    NotifyKnownCrash(record, *exception->ContextRecord);
    g_inReport = false;
}

void ReportSynthetic(DWORD code, const char* reason) {
    g_inReport = true;
    CONTEXT context{};
    RtlCaptureContext(&context);
    EXCEPTION_RECORD record{};
    record.ExceptionCode = code;
    record.ExceptionAddress = reinterpret_cast<PVOID>(context.Rip);
    EXCEPTION_POINTERS pointers{&record, &context};

    Log::Message(Log::Level::Error, "Crash", "%s (thread %lu)", reason, GetCurrentThreadId());
    LogRecentException();
    LogCurrentStack(context);
    SaveMinidump(&pointers);
    g_inReport = false;
}

LONG CALLBACK VectoredHandler(EXCEPTION_POINTERS* exception) {
    if (g_inReport || exception == nullptr || exception->ExceptionRecord == nullptr || exception->ContextRecord == nullptr) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    const EXCEPTION_RECORD& record = *exception->ExceptionRecord;
    if (!IsFatalHardwareOrAbortCode(record.ExceptionCode)) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    const auto address = reinterpret_cast<uintptr_t>(record.ExceptionAddress);
    if (address >= g_selfBase && address < g_selfEnd) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if (!g_lastLock.test_and_set(std::memory_order_acquire)) {
        g_lastException.code = record.ExceptionCode;
        g_lastException.threadId = GetCurrentThreadId();
        g_lastException.tick = GetTickCount64();
        g_lastException.address = static_cast<DWORD64>(address);
        g_lastException.numParams = record.NumberParameters;
        g_lastException.info[0] = record.NumberParameters >= 1 ? record.ExceptionInformation[0] : 0;
        g_lastException.info[1] = record.NumberParameters >= 2 ? record.ExceptionInformation[1] : 0;
        g_lastException.frameCount = record.ExceptionCode == EXCEPTION_STACK_OVERFLOW ? 0 : Unwind(*exception->ContextRecord, g_lastException.frames);
        g_lastLock.clear(std::memory_order_release);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

LONG WINAPI Filter(EXCEPTION_POINTERS* exception) {
    if (!g_inReport && !g_reported.exchange(true)) Report(exception);
    const LPTOP_LEVEL_EXCEPTION_FILTER game = g_gameFilter.load();
    return game != nullptr ? game(exception) : EXCEPTION_CONTINUE_SEARCH;
}

LPTOP_LEVEL_EXCEPTION_FILTER WINAPI SetFilterDetour(LPTOP_LEVEL_EXCEPTION_FILTER filter) {
    return g_gameFilter.exchange(filter == Filter ? nullptr : filter);
}

bool ContainsCrashReporterW(LPCWSTR text) {
    if (!text) return false;
    std::wstring lower(text);
    for (wchar_t& c : lower) c = static_cast<wchar_t>(std::towlower(c));
    return lower.find(L"crashreporter") != std::wstring::npos;
}

bool ContainsCrashReporterA(LPCSTR text) {
    if (!text) return false;
    std::string lower(text);
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return lower.find("crashreporter") != std::string::npos;
}

std::string ToUtf8(LPCWSTR text) {
    if (!text || !*text) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (size <= 1) return {};
    std::string out(static_cast<size_t>(size - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), size - 1, nullptr, nullptr);
    return out;
}

BOOL WINAPI CreateProcessWDetour(LPCWSTR app, LPWSTR cmd, LPSECURITY_ATTRIBUTES procAttr, LPSECURITY_ATTRIBUTES threadAttr,
        BOOL inherit, DWORD flags, LPVOID env, LPCWSTR dir, LPSTARTUPINFOW si, LPPROCESS_INFORMATION pi) {
    if (!g_inReport && (ContainsCrashReporterW(app) || ContainsCrashReporterW(cmd))) {
        const std::string appText = ToUtf8(app);
        const std::string cmdText = ToUtf8(cmd);
        Log::Message(Log::Level::Error, "Crash", "Game launched crash reporter: app=\"%s\" cmd=\"%s\"", appText.c_str(), cmdText.c_str());
        if (!g_reported.exchange(true)) {
            ReportSynthetic(0x40000015, "Crash reporter launched by the game");
        }
    }
    return g_originalCreateProcessW(app, cmd, procAttr, threadAttr, inherit, flags, env, dir, si, pi);
}

BOOL WINAPI CreateProcessADetour(LPCSTR app, LPSTR cmd, LPSECURITY_ATTRIBUTES procAttr, LPSECURITY_ATTRIBUTES threadAttr,
        BOOL inherit, DWORD flags, LPVOID env, LPCSTR dir, LPSTARTUPINFOA si, LPPROCESS_INFORMATION pi) {
    if (!g_inReport && (ContainsCrashReporterA(app) || ContainsCrashReporterA(cmd))) {
        Log::Message(Log::Level::Error, "Crash", "Game launched crash reporter: app=\"%s\" cmd=\"%s\"", app ? app : "", cmd ? cmd : "");
        if (!g_reported.exchange(true)) {
            ReportSynthetic(0x40000015, "Crash reporter launched by the game");
        }
    }
    return g_originalCreateProcessA(app, cmd, procAttr, threadAttr, inherit, flags, env, dir, si, pi);
}

BOOL WINAPI TerminateProcessDetour(HANDLE process, UINT exitCode) {
    const bool self = process == GetCurrentProcess() || (process != nullptr && GetProcessId(process) == GetCurrentProcessId());
    if (self && exitCode != 0 && !g_inReport) {
        if (!g_reported.exchange(true)) {
            char reason[128];
            _snprintf_s(reason, sizeof(reason), _TRUNCATE, "Game terminated itself with exit code 0x%X (%u)", exitCode, exitCode);
            ReportSynthetic(0x40000015, reason);
        } else {
            Log::Message(Log::Level::Error, "Crash", "Game terminated itself with exit code 0x%X (%u) (thread %lu)", exitCode, exitCode, GetCurrentThreadId());
        }
    }
    return g_originalTerminateProcess(process, exitCode);
}

VOID NTAPI RtlExitUserProcessDetour(UINT exitCode) {
    if (exitCode != 0 && !g_inReport) {
        if (!g_reported.exchange(true)) {
            char reason[128];
            _snprintf_s(reason, sizeof(reason), _TRUNCATE, "Game exited abnormally with code 0x%X (%u)", exitCode, exitCode);
            ReportSynthetic(0x40000015, reason);
        } else {
            Log::Message(Log::Level::Error, "Crash", "Game exited abnormally with code 0x%X (%u) (thread %lu)", exitCode, exitCode, GetCurrentThreadId());
        }
    }
    g_originalRtlExitUserProcess(exitCode);
}

VOID WINAPI RaiseFailFastDetour(PEXCEPTION_RECORD record, PCONTEXT context, DWORD flags) {
    if (!g_inReport && !g_reported.exchange(true)) {
        if (record != nullptr && context != nullptr) {
            EXCEPTION_POINTERS pointers{record, context};
            Report(&pointers);
        } else {
            ReportSynthetic(record ? record->ExceptionCode : 0xC0000409, "Game triggered RaiseFailFastException");
        }
    }
    g_originalRaiseFailFast(record, context, flags);
}

template <class Fn>
bool HookOptional(const wchar_t* module, const char* name, void* detour, Fn& original) {
    void* address{};
    if (MH_CreateHookApiEx(module, name, detour, reinterpret_cast<void**>(&original), &address) != MH_OK) {
        return false;
    }
    return MH_EnableHook(address) == MH_OK;
}

void InitSelfBounds() {
    g_selfBase = reinterpret_cast<uintptr_t>(&__ImageBase);
    g_selfEnd = g_selfBase;
    if (__ImageBase.e_magic == IMAGE_DOS_SIGNATURE && __ImageBase.e_lfanew > 0 && __ImageBase.e_lfanew <= 0x100000) {
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(g_selfBase + static_cast<uintptr_t>(__ImageBase.e_lfanew));
        if (nt->Signature == IMAGE_NT_SIGNATURE) {
            g_selfEnd = g_selfBase + nt->OptionalHeader.SizeOfImage;
        }
    }
}

}  // namespace

bool InstallCrashReport() {
    InitSelfBounds();
    AddVectoredExceptionHandler(1, VectoredHandler);

    g_gameFilter = SetUnhandledExceptionFilter(Filter);
    void* address{};
    if (MH_CreateHookApiEx(L"kernelbase.dll", "SetUnhandledExceptionFilter", reinterpret_cast<void*>(SetFilterDetour), reinterpret_cast<void**>(&g_originalSetFilter), &address) != MH_OK) {
        return false;
    }
    if (MH_EnableHook(address) != MH_OK) return false;
    
    const LPTOP_LEVEL_EXCEPTION_FILTER current = g_originalSetFilter(Filter);
    if (current != Filter) g_gameFilter = current;

    const bool hookedCreateW = HookOptional(L"kernelbase.dll", "CreateProcessW", reinterpret_cast<void*>(CreateProcessWDetour), g_originalCreateProcessW);
    const bool hookedCreateA = HookOptional(L"kernelbase.dll", "CreateProcessA", reinterpret_cast<void*>(CreateProcessADetour), g_originalCreateProcessA);
    const bool hookedTerm = HookOptional(L"kernelbase.dll", "TerminateProcess", reinterpret_cast<void*>(TerminateProcessDetour), g_originalTerminateProcess);
    const bool hookedExit = HookOptional(L"ntdll.dll", "RtlExitUserProcess", reinterpret_cast<void*>(RtlExitUserProcessDetour), g_originalRtlExitUserProcess);
    const bool hookedFastFail = HookOptional(L"kernelbase.dll", "RaiseFailFastException", reinterpret_cast<void*>(RaiseFailFastDetour), g_originalRaiseFailFast);

    Log::Message(Log::Level::Info, "Startup", "Crash diagnostics active (seh=1 veh=1 proc=%d/%d term=%d exit=%d ff=%d)", hookedCreateW ? 1 : 0, hookedCreateA ? 1 : 0, hookedTerm ? 1 : 0, hookedExit ? 1 : 0, hookedFastFail ? 1 : 0);
    return true;
}

}

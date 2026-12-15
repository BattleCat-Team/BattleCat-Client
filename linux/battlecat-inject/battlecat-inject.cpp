// Minimal Windows helper run inside a Proton prefix by the Linux launcher.
// Starts XDefiant.exe suspended with the inherited BATTLECAT_* environment,
// queues inject\BattleCat.dll via early-bird APC, waits for BATTLECAT_ROUTING_READY,
// prints "READY <pid>" to stdout, and then waits for XDefiant.exe to exit.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

static std::wstring quote_arg(const std::wstring& arg) {
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (wchar_t ch : arg) {
        if (ch == L'\\') {
            ++slashes;
            continue;
        }
        out.append(slashes * (ch == L'"' ? 2 : 1), L'\\');
        if (ch == L'"') out.push_back(L'\\');
        out.push_back(ch);
        slashes = 0;
    }
    out.append(slashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}

static bool queue_library(HANDLE process, HANDLE thread, const std::wstring& dll_path) {
    const SIZE_T bytes = (dll_path.size() + 1) * sizeof(wchar_t);
    void* remote = VirtualAllocEx(process, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote) return false;
    HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
    FARPROC load = kernel32 ? GetProcAddress(kernel32, "LoadLibraryW") : nullptr;
    if (!load || !WriteProcessMemory(process, remote, dll_path.c_str(), bytes, nullptr) ||
        QueueUserAPC(reinterpret_cast<PAPCFUNC>(load), thread, reinterpret_cast<ULONG_PTR>(remote)) == 0) {
        VirtualFreeEx(process, remote, 0, MEM_RELEASE);
        return false;
    }
    return true;
}

int wmain(int argc, wchar_t** argv) {
    wchar_t cwd[MAX_PATH * 4]{};
    DWORD cwd_len = GetCurrentDirectoryW(static_cast<DWORD>(std::size(cwd)), cwd);
    if (cwd_len == 0 || cwd_len >= std::size(cwd)) {
        std::fprintf(stderr, "ERROR: Cannot read current directory\n");
        return 1;
    }
    const std::wstring dir(cwd, cwd_len);
    const std::wstring exe = dir + L"\\XDefiant.exe";
    const std::wstring dll = dir + L"\\inject\\BattleCat.dll";

    const std::wstring event_name =
        L"Local\\BattleCat-Ready-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, event_name.c_str());
    if (!ready) {
        std::fprintf(stderr, "ERROR: CreateEventW failed (%lu)\n", GetLastError());
        return 1;
    }
    SetEnvironmentVariableW(L"BATTLECAT_ROUTING_READY", event_name.c_str());

    std::wstring cmd = quote_arg(exe);
    for (int i = 1; i < argc; ++i) {
        cmd.push_back(L' ');
        cmd += quote_arg(argv[i]);
    }
    std::vector<wchar_t> cmd_buf(cmd.begin(), cmd.end());
    cmd_buf.push_back(L'\0');

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION proc{};
    if (!CreateProcessW(exe.c_str(), cmd_buf.data(), nullptr, nullptr, FALSE,
                        CREATE_SUSPENDED, nullptr, dir.c_str(), &startup, &proc)) {
        std::fprintf(stderr, "ERROR: CreateProcessW failed (%lu)\n", GetLastError());
        CloseHandle(ready);
        return 1;
    }

    if (!queue_library(proc.hProcess, proc.hThread, dll)) {
        std::fprintf(stderr, "ERROR: Failed to queue BattleCat.dll\n");
        TerminateProcess(proc.hProcess, 1);
        CloseHandle(proc.hThread);
        CloseHandle(proc.hProcess);
        CloseHandle(ready);
        return 1;
    }
    ResumeThread(proc.hThread);
    CloseHandle(proc.hThread);

    HANDLE handles[2] = { ready, proc.hProcess };
    DWORD wait = WaitForMultipleObjects(2, handles, FALSE, 120000);
    if (wait != WAIT_OBJECT_0) {
        DWORD code = 1;
        if (GetExitCodeProcess(proc.hProcess, &code) && code != STILL_ACTIVE) {
            std::fprintf(stderr, "ERROR: Game exited during startup (0x%lx)\n", code);
        } else {
            TerminateProcess(proc.hProcess, 1);
            std::fprintf(stderr, "ERROR: Game did not connect within 120 seconds\n");
        }
        CloseHandle(proc.hProcess);
        CloseHandle(ready);
        return 1;
    }

    wchar_t ready_file[MAX_PATH * 4]{};
    DWORD rf_len = GetEnvironmentVariableW(L"BATTLECAT_READY_FILE", ready_file, static_cast<DWORD>(std::size(ready_file)));
    if (rf_len > 0 && rf_len < std::size(ready_file)) {
        HANDLE file = CreateFileW(ready_file, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            char buf[64]{};
            int n = std::snprintf(buf, sizeof(buf), "READY %lu\n", proc.dwProcessId);
            DWORD written = 0;
            if (n > 0) WriteFile(file, buf, static_cast<DWORD>(n), &written, nullptr);
            CloseHandle(file);
        }
    }
    std::printf("READY %lu\n", proc.dwProcessId);
    std::fflush(stdout);

    WaitForSingleObject(proc.hProcess, INFINITE);
    DWORD exit_code = 0;
    GetExitCodeProcess(proc.hProcess, &exit_code);
    CloseHandle(proc.hProcess);
    CloseHandle(ready);
    return static_cast<int>(exit_code);
}

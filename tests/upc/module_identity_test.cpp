#include <Windows.h>

#include <cstdio>
#include <string>
#include <vector>

namespace {

using CreateContext = void* (*)(unsigned, void*);
using Update = int (*)(void*);
using FreeContext = int (*)(void*);

std::vector<std::string> ExportNames(HMODULE module) {
    const auto* base = reinterpret_cast<const uint8_t*>(module);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    const IMAGE_DATA_DIRECTORY& directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    std::vector<std::string> names;
    if (directory.Size == 0) {
        return names;
    }
    const auto* exports = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base + directory.VirtualAddress);
    const auto* nameRvas = reinterpret_cast<const DWORD*>(base + exports->AddressOfNames);
    for (DWORD i = 0; i < exports->NumberOfNames; ++i) {
        names.emplace_back(reinterpret_cast<const char*>(base + nameRvas[i]));
    }
    return names;
}

}

int wmain(int argc, wchar_t** argv) {
    // LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR needs absolute paths.
    wchar_t folder[MAX_PATH]{};
    GetFullPathNameW(argc > 1 ? argv[1] : L".", MAX_PATH, folder, nullptr);
    HMODULE runtime = LoadLibraryExW((std::wstring(folder) + L"\\uplay_r264.dll").c_str(), nullptr,
                                     LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    HMODULE loader = LoadLibraryExW((std::wstring(folder) + L"\\upc_r2_loader64.dll").c_str(), nullptr,
                                    LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (runtime == nullptr || loader == nullptr) {
        std::printf("FAIL LoadLibrary error=%lu\n", GetLastError());
        return 1;
    }

    int failures = 0;
    const auto names = ExportNames(runtime);
    for (const std::string& name : names) {
        const FARPROC implementation = GetProcAddress(runtime, name.c_str());
        if (implementation == nullptr || GetProcAddress(loader, name.c_str()) != implementation) {
            std::printf("FAIL %s does not resolve to the runtime implementation through the loader\n", name.c_str());
            ++failures;
        }
    }
    std::printf("%s all %zu runtime exports resolve to one implementation through the loader\n",
                failures == 0 && !names.empty() ? "PASS" : "FAIL", names.size());
    failures += names.empty() ? 1 : 0;

    auto create = reinterpret_cast<CreateContext>(GetProcAddress(runtime, "UPC_ContextCreate"));
    auto update = reinterpret_cast<Update>(GetProcAddress(loader, "UPC_Update"));
    auto release = reinterpret_cast<FreeContext>(GetProcAddress(runtime, "UPC_ContextFree"));
    void* context = create != nullptr ? create(0x02000b01, nullptr) : nullptr;
    const bool requires_session = context == nullptr && update != nullptr && update(nullptr) == -2;
    std::printf("%s the R2 adapter refuses a context without an authenticated backend session\n", requires_session ? "PASS" : "FAIL");
    failures += requires_session ? 0 : 1;
    if (context != nullptr && release != nullptr) {
        release(context);
    }
    FreeLibrary(loader);
    FreeLibrary(runtime);
    return failures;
}

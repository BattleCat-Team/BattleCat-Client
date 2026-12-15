#include "game/build_check.h"
#include <Windows.h>
#include <array>
#include <cstring>
#include <string>
#include <battlecat/native/version_stamp.h>
#include "config/config.h"
#include "log/logger.h"
#include "net/routing.h"
#include "str/str.h"

namespace bc::Game::BuildCheck {

namespace {

constexpr int kAttempts = 1200;
constexpr DWORD kIntervalMs = 100;

struct Args {
    uintptr_t base;
    bool gate;
};

bool DataSection(uintptr_t base, uint32_t& rva, uint32_t& size) {
    __try {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 0x100000) return false;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + static_cast<uintptr_t>(dos->e_lfanew));
        if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
        const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
        for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
            if (std::memcmp(section[i].Name, ".data\0\0\0", 8) == 0) {
                rva = section[i].VirtualAddress;
                size = section[i].Misc.VirtualSize;
                return true;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

bool CopyStamp(uintptr_t base, uint32_t rva, uint32_t size, uint8_t* out) {
    const std::string_view marker = battlecat::native::kVersionStampMarker;
    if (size < battlecat::native::kVersionStampSize) return false;
    __try {
        const auto* data = reinterpret_cast<const uint8_t*>(base + rva);
        const uint32_t last = size - static_cast<uint32_t>(battlecat::native::kVersionStampSize);
        for (uint32_t offset = 0; offset <= last;) {
            const void* hit = std::memchr(data + offset, marker[0], last - offset + 1);
            if (hit == nullptr) return false;
            offset = static_cast<uint32_t>(static_cast<const uint8_t*>(hit) - data);
            if (std::memcmp(data + offset, marker.data(), marker.size()) == 0) {
                std::memcpy(out, data + offset, battlecat::native::kVersionStampSize);
                return true;
            }
            ++offset;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

std::string Narrow(const std::wstring& text) {
    std::string result;
    result.reserve(text.size());
    for (const wchar_t c : text) result.push_back(c < 0x80 ? static_cast<char>(c) : '?');
    return result;
}

DWORD WINAPI Run(LPVOID parameter) {
    const Args args = *static_cast<Args*>(parameter);
    delete static_cast<Args*>(parameter);

    std::array<uint8_t, battlecat::native::kVersionStampSize> bytes{};
    std::optional<battlecat::native::VersionStamp> stamp;
    for (int attempt = 0; attempt < kAttempts && !stamp; ++attempt) {
        uint32_t rva = 0, size = 0;
        if (DataSection(args.base, rva, size) && CopyStamp(args.base, rva, size, bytes.data())) {
            stamp = battlecat::native::ParseVersionStamp(bytes);
        }
        if (!stamp) Sleep(kIntervalMs);
    }
    if (!stamp) {
        Log::Message(Log::Level::Warn, "Game", "%s", BC_XOR("Could not read the game's version stamp; the game build is unknown").c_str());
        return 0;
    }

    Log::Message(Log::Level::Info, "Game", "%s %s (%s %s, %s %s, %s, %s)", BC_XOR("Game build").c_str(), stamp->buildId.c_str(), BC_XOR("changelist").c_str(), stamp->changelist.c_str(), BC_XOR("built").c_str(), stamp->built.c_str(), stamp->branch.c_str(), stamp->executable.c_str());

    const std::string allowed = Narrow(Config::Get().allowedBuilds);
    const Verdict verdict = Check(stamp->buildId, battlecat::KnownBuilds(), allowed);
    if (verdict != Verdict::Allowed && Config::Get().anyBuild) {
        Log::Message(Log::Level::Warn, "Game", "%s %s %s", BC_XOR("Build check is off (BATTLECAT_DEBUG_ANY_BUILD):").c_str(), stamp->buildId.c_str(),
                     verdict == Verdict::NotSupported ? BC_XOR("is not supported by this BattleCat version").c_str() : BC_XOR("is not allowed by the server").c_str());
        return 0;
    }
    if (verdict == Verdict::Allowed) {
        Log::Message(Log::Level::Trace, "Game", "%s %s", BC_XOR("allowed builds:").c_str(), allowed.empty() ? "-" : allowed.c_str());
        return 0;
    }
    if (verdict == Verdict::NotSupported) {
        Log::Message(Log::Level::Error, "Game", "%s %s; %s", BC_XOR("This BattleCat version does not support game build").c_str(), stamp->buildId.c_str(), BC_XOR("the game will not connect").c_str());
    } else {
        Log::Message(Log::Level::Error, "Game", "%s %s; %s", BC_XOR("The chosen server does not allow game build").c_str(), stamp->buildId.c_str(), BC_XOR("the game will not connect").c_str());
        Log::Message(Log::Level::Trace, "Game", "%s %s", BC_XOR("allowed builds:").c_str(), allowed.c_str());
    }
    if (args.gate) {
        Net::RemoveRouting();
    }
    return 0;
}

}

void Start(uintptr_t imageBase, bool gate) {
    auto* args = new Args{imageBase, gate};
    if (const HANDLE thread = CreateThread(nullptr, 0, Run, args, 0, nullptr)) {
        CloseHandle(thread);
    } else {
        delete args;
    }
}

}

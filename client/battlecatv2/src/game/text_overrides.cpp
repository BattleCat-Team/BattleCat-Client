#include "game/text_overrides.h"
#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <unordered_map>
#include "crc/bootstrap.h"
#include "crc/memory.h"
#include "hook/protected.h"
#include "hook/vmp.h"
#include "log/logger.h"
#include "str/str.h"

namespace bc::Game {

namespace {

// Season 3 (main_1963): File::Open(this, path, mode). Every text and interface layout is read whole into a buffer
// from the game's allocator here, whether it comes from an archive or from disk.
constexpr uint32_t kFileOpenRva = 0x2e8d190;
constexpr uint32_t kAllocateRva = 0x349e180;
constexpr uint32_t kFreeRva = 0x349e1a0;
constexpr std::array<uint8_t, 20> kFileOpenSig{ 0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c, 0x24, 0x18, 0x56, 0x57, 0x41, 0x54, 0x41, 0x56, 0x41, 0x57, 0x48, 0x81 };
constexpr size_t kFileSize = 4;        // uint32: size used by the readers
constexpr size_t kFileSizeOnDisk = 20; // uint32
constexpr size_t kFileData = 56;       // the buffer; empty when the file is streamed
constexpr uintmax_t kMaxFileSize = 8u << 20;

using FileOpenFn = uint8_t(__fastcall*)(uint8_t* file, const char* path, uint32_t mode);
using AllocateFn = void*(__fastcall*)(size_t size);
using FreeFn = void(__fastcall*)(void* memory);

FileOpenFn g_original = nullptr;
AllocateFn g_allocate = nullptr;
FreeFn g_free = nullptr;
std::unordered_map<std::string, std::string> g_texts;  // Filled before the hook is on, read-only afterwards.

std::string Normalize(std::string_view path) {
    std::string key(path);
    std::ranges::transform(key, key.begin(), [](char c) {
        return c == '\\' ? '/' : (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c;
    });
    return key;
}

const std::string* Find(const char* path) {
    if (path == nullptr) {
        return nullptr;
    }
    const auto found = g_texts.find(Normalize(path));
    return found == g_texts.end() ? nullptr : &found->second;
}

uint8_t __fastcall DetourFileOpen(uint8_t* file, const char* path, uint32_t mode) {
    const uint8_t opened = g_original(file, path, mode);
    const std::string* text = opened ? Find(path) : nullptr;
    void*& data = *reinterpret_cast<void**>(file + kFileData);
    if (text == nullptr || data == nullptr) {
        return opened;
    }
    void* replacement = g_allocate(text->size());
    if (replacement == nullptr) {
        return opened;
    }
    std::memcpy(replacement, text->data(), text->size());
    g_free(data);
    data = replacement;
    *reinterpret_cast<uint32_t*>(file + kFileSize) = static_cast<uint32_t>(text->size());
    *reinterpret_cast<uint32_t*>(file + kFileSizeOnDisk) = static_cast<uint32_t>(text->size());
    if (static std::atomic<bool> first{true}; first.exchange(false) || text->starts_with("\xff" "BV2")) {
        Log::Message(Log::Level::Info, "Quests", "%s %s", BC_XOR("Replaced in memory:").c_str(), path);
    }
    return opened;
}

void LoadTexts() {
    std::wstring folder(32768, L'\0');
    folder.resize(GetEnvironmentVariableW(L"BATTLECAT_QUEST_FILES", folder.data(), static_cast<DWORD>(folder.size())));
    if (folder.empty()) {
        return;
    }
    const std::filesystem::path root(folder);
    std::error_code error;
    for (std::filesystem::recursive_directory_iterator it(root, error), end; !error && it != end; it.increment(error)) {
        std::error_code ignored;
        if (!it->is_regular_file(ignored) || it->file_size(ignored) > kMaxFileSize || ignored) {
            continue;
        }
        std::ifstream file(it->path(), std::ios::binary);
        std::string text(std::istreambuf_iterator<char>(file), {});
        g_texts.emplace(Normalize(it->path().lexically_relative(root).generic_string()), std::move(text));
    }
}

}

void InstallTextOverrides() {
    if (Crc::g_imageBase == 0 || Crc::g_repatch == nullptr) {
        return;
    }
    try {
        LoadTexts();
    } catch (const std::exception&) {
        g_texts.clear();
        Log::Message(Log::Level::Warn, "Quests", "%s", BC_XOR("Could not read the custom quest texts").c_str());
    }
    if (g_texts.empty()) {
        return;
    }
    Crc::SafeMemoryAccess memory(Crc::g_imageBase);
    std::array<uint8_t, kFileOpenSig.size()> bytes{};
    if (!memory.Read(kFileOpenRva, bytes.data(), bytes.size()) || bytes != kFileOpenSig) {
        Log::Message(Log::Level::Warn, "Quests", "%s", BC_XOR("Custom quests are not available for this game version").c_str());
        return;
    }
    Hooking::DisableVmpVirtualProtect();  // Otherwise the page stays read-only; the later patches do this again.
    g_allocate = reinterpret_cast<AllocateFn>(Crc::g_imageBase + kAllocateRva);
    g_free = reinterpret_cast<FreeFn>(Crc::g_imageBase + kFreeRva);
    if (Hooking::InstallProtected(reinterpret_cast<FileOpenFn>(Crc::g_imageBase + kFileOpenRva), &DetourFileOpen, &g_original)) {
        Log::Message(Log::Level::Info, "Quests", "%s (%zu)", BC_XOR("Custom quest texts are active").c_str(), g_texts.size());
    }
}

}

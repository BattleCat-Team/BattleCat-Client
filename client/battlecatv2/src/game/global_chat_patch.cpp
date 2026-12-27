#include "game/global_chat_patch.h"
#include <Windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "crc/bootstrap.h"
#include "game/world_load_patch.h"
#include "log/logger.h"
#include "str/str.h"

namespace bc::Game {

namespace {

// Season 3 (main_1963) native chat layout (matches data/builds/season3/build.json).
constexpr size_t kChatHandlerOffset = 0x9e0;
constexpr size_t kConnectionOffset = 0x1e8;
constexpr size_t kConnectedOffset = 0x18;
constexpr size_t kLocationOffset = 0x20;
constexpr size_t kInstanceNameOffset = 0xa0;
constexpr size_t kJoinedTeamOffset = 0x4dd8;

constexpr uint32_t kChatJoinRva = 0x126c500;
constexpr uint32_t kChatLeaveRva = 0x131a840;
constexpr uint32_t kChatSelectRva = 0x1394f60;

constexpr int kKindPublic = 7;
constexpr int kKindTeam = 8;
constexpr int kKindQuickChat = 9;
constexpr int kTeamNone = 12;

using JoinFn = bool(__fastcall*)(uintptr_t handler, const int* kind, const char* label, const char* room);
using LeaveFn = void(__fastcall*)(uintptr_t handler, const int* kind, bool flag);
using SelectFn = void(__fastcall*)(uintptr_t handler, const int* kind);

enum class ChatEvent {
    None,
    Joined,
    Left,
};

bool g_enabled = false;
uintptr_t g_imageBase = 0;
uintptr_t g_handler = 0;
bool g_hasMatch = false;
char g_matchId[37]{};
int g_team = kTeamNone;

bool ParseMatchId(const char* text, char out[37]) {
    if (text == nullptr) {
        return false;
    }
    const size_t len = strnlen_s(text, 64);
    if (len != 42 || std::memcmp(text, "match_", 6) != 0) {
        return false;
    }
    const char* uuid = text + 6;
    for (size_t i = 0; i < 36; ++i) {
        const bool sep = (i == 8 || i == 13 || i == 18 || i == 23);
        const char c = uuid[i];
        if (sep ? (c != '-') : !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            return false;
        }
    }
    std::memcpy(out, uuid, 36);
    out[36] = '\0';
    return true;
}

void LeaveChannels(uintptr_t handler) {
    const auto leave = reinterpret_cast<LeaveFn>(g_imageBase + kChatLeaveRva);
    const int kinds[] = {kKindPublic, kKindQuickChat, kKindTeam};
    for (const int kind : kinds) {
        leave(handler, &kind, false);
    }
    g_hasMatch = false;
    g_matchId[0] = '\0';
    g_team = kTeamNone;
}

// Mirrors BattleCatCore's Channels::Update: registers the public match channel directly via
// the native join/select/leave functions instead of replaying the mutually exclusive match
// chat reconciler. Runs inside SEH with no C++ objects needing unwinding.
ChatEvent TickGlobalChatUnguarded(uintptr_t client) {
    __try {
        if (client == 0) {
            return ChatEvent::None;
        }
        const uintptr_t handler = *reinterpret_cast<const volatile uintptr_t*>(client + kChatHandlerOffset);
        if (handler != g_handler) {
            g_handler = handler;
            g_hasMatch = false;
            g_matchId[0] = '\0';
            g_team = kTeamNone;
        }
        if (g_handler == 0) {
            return ChatEvent::None;
        }

        const uintptr_t connection = *reinterpret_cast<const volatile uintptr_t*>(client + kConnectionOffset);
        char matchId[37]{};
        bool inMatch = false;
        if (connection != 0 && *reinterpret_cast<const volatile uint8_t*>(connection + kConnectedOffset) != 0) {
            const uintptr_t namePtr = *reinterpret_cast<const volatile uintptr_t*>(
                connection + kLocationOffset + kInstanceNameOffset);
            inMatch = ParseMatchId(reinterpret_cast<const char*>(namePtr), matchId);
        }

        const bool matchChanged = (inMatch != g_hasMatch) ||
                                  (inMatch && std::memcmp(matchId, g_matchId, 36) != 0);
        ChatEvent event = ChatEvent::None;
        if (matchChanged && g_hasMatch) {
            LeaveChannels(g_handler);
            event = ChatEvent::Left;
        }
        if (!inMatch) {
            return event;
        }

        // The native updater joins the team channels once the player has a team (0 or 1) and selects team chat.
        const int joinedTeam = *reinterpret_cast<const volatile int*>(g_handler + kJoinedTeamOffset);
        if (joinedTeam != 0 && joinedTeam != 1) {
            return event;
        }

        if (!g_hasMatch) {
            const auto join = reinterpret_cast<JoinFn>(g_imageBase + kChatJoinRva);
            char room[64];
            std::snprintf(room, sizeof(room), "system_pvpAll_%s", matchId);
            join(g_handler, &kKindPublic, "Public", room);
            std::memcpy(g_matchId, matchId, sizeof(g_matchId));
            g_hasMatch = true;
            event = ChatEvent::Joined;
        }
        if (g_team == joinedTeam) {
            return event;
        }
        // Retain public chat on match entry and after a team change.
        g_team = joinedTeam;
        const auto select = reinterpret_cast<SelectFn>(g_imageBase + kChatSelectRva);
        select(g_handler, &kKindPublic);
        return event;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return ChatEvent::None;
    }
}

}  // namespace

void InstallGlobalChatPatch() {
    if (Crc::g_imageBase == 0 || !IsWorldLoadHookActive()) {
        Log::Message(Log::Level::Warn, "Chat", "%s",
                     BC_XOR("Global chat is not available for this game version").c_str());
        return;
    }
    g_imageBase = Crc::g_imageBase;
    g_enabled = true;
    Log::Message(Log::Level::Info, "Chat", "%s",
                 BC_XOR("Global chat is active").c_str());
}

void UpdateGlobalChat(uintptr_t client) {
    if (!g_enabled) {
        return;
    }
    const ChatEvent event = TickGlobalChatUnguarded(client);
    if (event == ChatEvent::Joined) {
        Log::Message(Log::Level::Info, "Chat", "%s",
                     BC_XOR("Joined global match chat").c_str());
    } else if (event == ChatEvent::Left) {
        Log::Message(Log::Level::Info, "Chat", "%s",
                     BC_XOR("Left global match chat").c_str());
    }
}

}  // namespace bc::Game

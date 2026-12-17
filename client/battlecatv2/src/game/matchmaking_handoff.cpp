#include "game/matchmaking_handoff.h"
#include <Windows.h>
#include <intrin.h>
#include <array>
#include <cstdint>
#include <cstring>
#include "crc/bootstrap.h"
#include "crc/memory.h"
#include "hook/protected.h"
#include "log/logger.h"
#include "str/str.h"

namespace bc::Game {

namespace {

// Season 3 (main_1963).
//
// The matchmaking manager is rebuilt on every world switch, which drops its selected playlist
// (+296). Retail kept the selection only for worlds loaded by server event 442 with reason 4
// (flow sub_BE97860); matchmade loads carry reason 0, so the selection is gone on both the
// menu -> match and the match -> menu load. While the lobby unloads that briefly shows "Unable
// to Find Match", and the post-match requeue (myRejoinMatchmaking, manager +8384) starts its
// search without a playlist and fails.
//
// This keeps the playlist the player picked and puts it back on the rebuilt manager from the
// manager's own update, on the game thread. Every explicit clear (leaving the lobby, a failed or
// cancelled search, the post-match handler without rejoin, party changes) goes through the
// setter and ends the handoff.
constexpr uint32_t kSetPlaylistRva = 0x1cf8220;      // sub_CD48220(manager, const Playlist*, bool)
constexpr uint32_t kSetPlaylistGuardedRva = 0x1d8f010; // sub_CDDF010(manager, const Playlist*, bool, bool)
constexpr uint32_t kUpdateRva = 0x1cfd660;           // sub_CD4D660(manager, ...), switch on +272
constexpr uint32_t kPostMatchRva = 0x1cd2c20;       // sub_CD22C20(flow): decides myRejoinMatchmaking
constexpr uint32_t kTransitionCallRva = 0xe48252;    // world transition: call sub_CDDF010(manager, null, 1, 0)
constexpr uint32_t kTransitionReturnRva = kTransitionCallRva + 5;
constexpr uint32_t kSelectedPlaylist = 296;
constexpr uint32_t kState = 272;
constexpr uint32_t kRequeuePending = 8384;          // byte: post-match requeue armed
constexpr uint32_t kFlowMatchInfo = 80;             // post-match flow -> match info
constexpr uint32_t kMatchPlaylist = 1984;           // match info -> playlist (same key as +296)
constexpr int kStateJoiningMatch = 10;

struct Playlist {
    uint64_t low = 0, high = 0;
    bool Null() const { return low == 0 && high == 0; }
};

using SetPlaylistFn = uint64_t(__fastcall*)(uintptr_t manager, const Playlist* playlist, bool notify);
using SetPlaylistGuardedFn = uint64_t(__fastcall*)(uintptr_t manager, const Playlist* playlist, bool notify, bool force);
using UpdateFn = uint64_t(__fastcall*)(uintptr_t manager, uintptr_t a2, uintptr_t a3);
using PostMatchFn = char(__fastcall*)(uintptr_t flow);

SetPlaylistFn g_setPlaylist = nullptr;
SetPlaylistGuardedFn g_setPlaylistGuarded = nullptr;
UpdateFn g_update = nullptr;
PostMatchFn g_postMatch = nullptr;
uintptr_t g_transitionReturn = 0;

Playlist g_chosen;      // the last playlist the player (or their party) selected
bool g_handoff = false; // a matchmade trip is in progress: keep g_chosen across world switches
bool g_restoring = false;
bool g_inTransition = false;
Playlist g_matchPlaylist; // the playlist of the match that just ended (requeue fallback)

Playlist ReadPlaylist(const Playlist* playlist) {
    __try {
        return playlist ? *playlist : Playlist{};
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return {};
    }
}

uint64_t __fastcall DetourSetPlaylist(uintptr_t manager, const Playlist* playlist, bool notify) {
    if (!g_restoring) {
        g_chosen = ReadPlaylist(playlist);
        if (g_chosen.Null() && !g_inTransition) {
            g_handoff = false;
            g_matchPlaylist = {};
        }
    }
    return g_setPlaylist(manager, playlist, notify);
}

uint64_t __fastcall DetourSetPlaylistGuarded(uintptr_t manager, const Playlist* playlist, bool notify, bool force) {
    // The world transition's own clear is not the player's choice; the handoff replaces it.
    if (reinterpret_cast<uintptr_t>(_ReturnAddress()) == g_transitionReturn && ReadPlaylist(playlist).Null()) {
        if (g_handoff) return 0;
        g_inTransition = true;
        const uint64_t result = g_setPlaylistGuarded(manager, playlist, notify, force);
        g_inTransition = false;
        return result;
    }
    return g_setPlaylistGuarded(manager, playlist, notify, force);
}

void Restore(uintptr_t manager) {
    __try {
        const int state = *reinterpret_cast<const int*>(manager + kState);
        const Playlist selected = *reinterpret_cast<const Playlist*>(manager + kSelectedPlaylist);
        if (state == kStateJoiningMatch && !selected.Null()) {
            g_chosen = selected;
            g_handoff = true;
        }
        // Joined without queueing ourselves (a friend's match, a direct join): requeue into the
        // playlist the match was played on.
        if (!g_handoff && selected.Null() && !g_matchPlaylist.Null() && *reinterpret_cast<const uint8_t*>(manager + kRequeuePending) != 0) {
            g_chosen = g_matchPlaylist;
            g_handoff = true;
        }
        if (g_handoff && selected.Null() && !g_chosen.Null()) {
            g_restoring = true;
            g_setPlaylist(manager, &g_chosen, false);
            g_restoring = false;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_restoring = false;
    }
}

uint64_t __fastcall DetourUpdate(uintptr_t manager, uintptr_t a2, uintptr_t a3) {
    if (manager) Restore(manager);
    return g_update(manager, a2, a3);
}

char __fastcall DetourPostMatch(uintptr_t flow) {
    __try {
        const uintptr_t info = flow ? *reinterpret_cast<const uintptr_t*>(flow + kFlowMatchInfo) : 0;
        g_matchPlaylist = info ? *reinterpret_cast<const Playlist*>(info + kMatchPlaylist) : Playlist{};
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_matchPlaylist = {};
    }
    return g_postMatch(flow);
}

bool Hook(uintptr_t base, uint32_t rva, void* detour, void** original) {
    return Hooking::InstallProtected(reinterpret_cast<void*>(base + rva), detour, original);
}

}  // namespace

void InstallMatchmakingHandoff() {
    if (Crc::g_imageBase == 0 || Crc::g_repatch == nullptr) {
        Log::Message(Log::Level::Warn, "Matchmaking", "%s", BC_XOR("Could not turn on the matchmaking handoff: tamper protection is not ready").c_str());
        return;
    }
    const uintptr_t base = Crc::g_imageBase;
    Crc::SafeMemoryAccess memory(base);
    // Only the build these addresses belong to: its transition clear calls the guarded setter.
    std::array<uint8_t, 5> call{};
    int32_t rel = 0;
    if (!memory.Read(kTransitionCallRva, call.data(), call.size()) || call[0] != 0xe8 ||
        (std::memcpy(&rel, call.data() + 1, sizeof(rel)), static_cast<int64_t>(kTransitionReturnRva) + rel != kSetPlaylistGuardedRva)) {
        Log::Message(Log::Level::Warn, "Matchmaking", "%s", BC_XOR("The matchmaking handoff is not available for this game version").c_str());
        return;
    }
    g_transitionReturn = base + kTransitionReturnRva;
    if (!Hook(base, kSetPlaylistRva, reinterpret_cast<void*>(&DetourSetPlaylist), reinterpret_cast<void**>(&g_setPlaylist)) ||
        !Hook(base, kSetPlaylistGuardedRva, reinterpret_cast<void*>(&DetourSetPlaylistGuarded), reinterpret_cast<void**>(&g_setPlaylistGuarded)) ||
        !Hook(base, kUpdateRva, reinterpret_cast<void*>(&DetourUpdate), reinterpret_cast<void**>(&g_update)) ||
        !Hook(base, kPostMatchRva, reinterpret_cast<void*>(&DetourPostMatch), reinterpret_cast<void**>(&g_postMatch))) {
        Log::Message(Log::Level::Warn, "Matchmaking", "%s", BC_XOR("Could not turn on the matchmaking handoff (hook failed)").c_str());
        return;
    }
    Log::Message(Log::Level::Info, "Matchmaking", "%s", BC_XOR("Matchmaking playlist is kept across world loads").c_str());
}

}  // namespace bc::Game

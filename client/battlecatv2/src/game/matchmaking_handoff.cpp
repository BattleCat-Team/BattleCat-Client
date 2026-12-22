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
// manager's own update, on the game thread. Until that first update there is no manager, or one
// without a playlist, and a lobby that is still on screen asks whether it is matchmaking: a no
// shows the popup, whose close clears the playlist. The graph node behind that question says yes
// for the whole handoff. Every explicit clear (leaving the lobby, a failed or
// cancelled search, the post-match handler without rejoin, party changes) goes through the
// setter and ends the handoff.
constexpr uint32_t kSetPlaylistRva = 0x1cf8220;      // sub_CD48220(manager, const Playlist*, bool)
constexpr uint32_t kSetPlaylistGuardedRva = 0x1d8f010; // sub_CDDF010(manager, const Playlist*, bool, bool)
constexpr uint32_t kUpdateRva = 0x1cfd660;           // sub_CD4D660(manager, ...), switch on +272
constexpr uint32_t kSetStateRva = 0x1cf7ea0;         // sub_CD47EA0(manager, const int*): the only writer of +272
constexpr uint32_t kPostMatchRva = 0x1cd2c20;       // sub_CD22C20(flow): decides myRejoinMatchmaking
constexpr uint32_t kTransitionCallRva = 0xe48252;    // world transition: call sub_CDDF010(manager, null, 1, 0)
constexpr uint32_t kTransitionReturnRva = kTransitionCallRva + 5;
constexpr uint32_t kQuickplaySentinelRva = 0x755bb80; // qword_7FF7325ABB80: Quickplay sentinel playlist GUID
constexpr uint32_t kSetQuickplayRva = 0x1d8b890;     // sub_CDDB890(manager, const PlaylistArray*): copies the list
constexpr uint32_t kInPipelineNodeRva = 0x1be7f80;   // graph node PvpMatch:IsInMatchmakingPipelineOrInGame(node, pins)
constexpr uint32_t kSelectedPlaylist = 296;
constexpr uint32_t kState = 272;
constexpr uint32_t kQuickplayPlaylists = 8272;       // the custom playlist's entries (+8320 is the ranked list)
constexpr uint32_t kRequeuePending = 8384;          // byte: post-match requeue armed
constexpr uint32_t kNodeOutput = 32;                // graph node pins -> output value (a bool)
constexpr uint32_t kFlowMatchInfo = 80;             // post-match flow -> match info
constexpr uint32_t kMatchPlaylist = 1984;           // match info -> playlist (same key as +296)
constexpr int kStateJoiningMatch = 10;
constexpr int kStateJoiningNextMatch = 12;          // the same, from the game server the client is already on
constexpr int kStateFailed = 13;
constexpr size_t kMaxQuickplayPlaylists = 64;

bool IsJoining(int state) { return state == kStateJoiningMatch || state == kStateJoiningNextMatch; }

struct Playlist {
    uint64_t low = 0, high = 0;
    bool Null() const { return low == 0 && high == 0; }
    bool operator==(const Playlist& other) const { return low == other.low && high == other.high; }
};

struct PlaylistArray {
    Playlist* data;
    uint32_t count;
    uint32_t capacity;
};

using SetPlaylistFn = uint64_t(__fastcall*)(uintptr_t manager, const Playlist* playlist, bool notify);
using SetPlaylistGuardedFn = uint64_t(__fastcall*)(uintptr_t manager, const Playlist* playlist, bool notify, bool force);
using UpdateFn = uint64_t(__fastcall*)(uintptr_t manager, uintptr_t a2, uintptr_t a3);
using SetStateFn = void(__fastcall*)(uintptr_t manager, const int* state);
using PostMatchFn = char(__fastcall*)(uintptr_t flow);
using InPipelineFn = uint64_t(__fastcall*)(uintptr_t node, uintptr_t pins);
using SetQuickplayFn = char(__fastcall*)(uintptr_t manager, const PlaylistArray* playlists);

SetPlaylistFn g_setPlaylist = nullptr;
SetPlaylistGuardedFn g_setPlaylistGuarded = nullptr;
UpdateFn g_update = nullptr;
SetStateFn g_setState = nullptr;
PostMatchFn g_postMatch = nullptr;
InPipelineFn g_inPipeline = nullptr;
SetQuickplayFn g_setQuickplay = nullptr;
uintptr_t g_transitionReturn = 0;
Playlist g_quickplaySentinel;

Playlist g_chosen;      // the last playlist the player (or their party) selected
bool g_handoff = false; // a matchmade trip is in progress: keep g_chosen across world switches
bool g_restoring = false;
bool g_inTransition = false;
Playlist g_matchPlaylist; // the playlist of the match that just ended (requeue fallback)
Playlist g_quickplayList[kMaxQuickplayPlaylists]{};
size_t g_quickplayCount = 0;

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
            g_quickplayCount = 0;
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

void SnapshotQuickplay(uintptr_t manager) {
    const auto* arr = reinterpret_cast<const PlaylistArray*>(manager + kQuickplayPlaylists);
    const uint32_t count = arr->count & 0x7FFFFFFFu;
    if (count == 0 || arr->data == nullptr) return;
    const size_t n = count < kMaxQuickplayPlaylists ? count : kMaxQuickplayPlaylists;
    for (size_t i = 0; i < n; ++i) {
        g_quickplayList[i] = arr->data[i];
    }
    g_quickplayCount = n;
}

void RestoreQuickplay(uintptr_t manager) {
    const auto* current = reinterpret_cast<const PlaylistArray*>(manager + kQuickplayPlaylists);
    if ((current->count & 0x7FFFFFFFu) != 0) return;
    const auto count = static_cast<uint32_t>(g_quickplayCount);
    const PlaylistArray saved{ g_quickplayList, count, count };
    g_setQuickplay(manager, &saved);
}

void Restore(uintptr_t manager) {
    __try {
        const int state = *reinterpret_cast<const int*>(manager + kState);
        const Playlist selected = *reinterpret_cast<const Playlist*>(manager + kSelectedPlaylist);
        if (!g_quickplaySentinel.Null() && selected == g_quickplaySentinel) {
            SnapshotQuickplay(manager);
        }
        if (IsJoining(state) && !selected.Null()) {
            g_chosen = selected;
            g_handoff = true;
        }
        // Joined without queueing ourselves (a friend's match, a direct join): requeue into the
        // playlist the match was played on.
        if (!g_handoff && selected.Null() && !g_matchPlaylist.Null() && *reinterpret_cast<const uint8_t*>(manager + kRequeuePending) != 0) {
            g_chosen = g_matchPlaylist;
            g_handoff = true;
        }
        if (g_handoff && !g_chosen.Null()) {
            const bool isQuickplay = !g_quickplaySentinel.Null() && g_chosen == g_quickplaySentinel;
            if (isQuickplay) {
                if (g_quickplayCount > 0) {
                    RestoreQuickplay(manager);
                } else if (!g_matchPlaylist.Null()) {
                    // Never allow Quickplay to start with an empty playlist vector.
                    g_chosen = g_matchPlaylist;
                }
            }
            if (selected.Null()) {
                g_restoring = true;
                g_setPlaylist(manager, &g_chosen, false);
                g_restoring = false;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_restoring = false;
    }
}

uint64_t __fastcall DetourUpdate(uintptr_t manager, uintptr_t a2, uintptr_t a3) {
    if (manager != 0) {
        Restore(manager);
    }
    return g_update(manager, a2, a3);
}

// Joining a match starts the handoff here, so nothing can clear the playlist between the match's
// arrival and the manager's next update. Returns whether the search fails with this change.
bool NoteState(uintptr_t manager, int next, int& previous) {
    __try {
        previous = *reinterpret_cast<const int*>(manager + kState);
        const Playlist selected = *reinterpret_cast<const Playlist*>(manager + kSelectedPlaylist);
        if (IsJoining(next) && !selected.Null()) {
            g_chosen = selected;
            g_handoff = true;
        }
        return next == kStateFailed && previous != kStateFailed;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void __fastcall DetourSetState(uintptr_t manager, const int* next) {
    const uintptr_t caller = reinterpret_cast<uintptr_t>(_ReturnAddress()) - Crc::g_imageBase;
    int previous = 0;
    if (NoteState(manager, *next, previous)) {
        Log::Message(Log::Level::Warn, "Matchmaking", "%s state=%d caller=0x%llx", BC_XOR("The search for a match failed:").c_str(), previous, static_cast<unsigned long long>(caller));
    }
    g_setState(manager, next);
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

uint64_t __fastcall DetourInPipeline(uintptr_t node, uintptr_t pins) {
    const uint64_t result = g_inPipeline(node, pins);
    if (!g_handoff) return result;
    __try {
        if (uint8_t* value = *reinterpret_cast<uint8_t* const*>(pins + kNodeOutput)) {
            *value = 1;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return result;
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
    g_setQuickplay = reinterpret_cast<SetQuickplayFn>(base + kSetQuickplayRva);
    memory.Read(kQuickplaySentinelRva, &g_quickplaySentinel, sizeof(g_quickplaySentinel));
    if (!Hook(base, kSetPlaylistRva, reinterpret_cast<void*>(&DetourSetPlaylist), reinterpret_cast<void**>(&g_setPlaylist)) ||
        !Hook(base, kSetPlaylistGuardedRva, reinterpret_cast<void*>(&DetourSetPlaylistGuarded), reinterpret_cast<void**>(&g_setPlaylistGuarded)) ||
        !Hook(base, kUpdateRva, reinterpret_cast<void*>(&DetourUpdate), reinterpret_cast<void**>(&g_update)) ||
        !Hook(base, kInPipelineNodeRva, reinterpret_cast<void*>(&DetourInPipeline), reinterpret_cast<void**>(&g_inPipeline)) ||
        !Hook(base, kSetStateRva, reinterpret_cast<void*>(&DetourSetState), reinterpret_cast<void**>(&g_setState)) ||
        !Hook(base, kPostMatchRva, reinterpret_cast<void*>(&DetourPostMatch), reinterpret_cast<void**>(&g_postMatch))) {
        Log::Message(Log::Level::Warn, "Matchmaking", "%s", BC_XOR("Could not turn on the matchmaking handoff (hook failed)").c_str());
        return;
    }
    Log::Message(Log::Level::Info, "Matchmaking", "%s", BC_XOR("Matchmaking playlist is kept across world loads").c_str());
}

}  // namespace bc::Game

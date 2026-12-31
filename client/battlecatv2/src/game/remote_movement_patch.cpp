#include "game/remote_movement_patch.h"
#include <Windows.h>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include "crc/bootstrap.h"
#include "crc/memory.h"
#include "hook/protected.h"
#include "log/logger.h"
#include "str/str.h"

// Two things about other players' soldiers.
//
// The game plays a movement record only once it has played the record that one follows. After a record that never came
// or was thrown away, every later one waits, and the soldier stands still for this player while the real one plays on.
// The game skips such a gap only while it has played nothing before it, which mid-match is never. This skips it after
// half a second.
//
// Players have also been invisible to others, for a reason not yet found. What the server sends about a soldier is
// compared with what the game holds, and a line is logged when the two disagree for longer than they ever should.

namespace bc::Game {

namespace {

// Season 3 (main_1963): takes one relayed movement message for a remote soldier (its input sampler).
constexpr uint32_t kReceiveRva = 0xF9F8C0;
constexpr uint32_t kAgentProfileRva = 0x22E7FA0;
constexpr std::array<uint8_t, 12> kReceiveSig{0x48, 0x89, 0x5c, 0x24, 0x20, 0x57, 0x48, 0x83, 0xec, 0x20, 0xf7, 0x42};
constexpr std::array<uint8_t, 12> kAgentProfileSig{0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x80, 0xb9, 0x90, 0x09, 0x00, 0x00};

// The sampler: its queue of records, sorted by sequence, and the sequence it has played up to.
constexpr size_t kQueueOffset = 112;
constexpr size_t kQueueCountOffset = 120;
constexpr size_t kPlayedOffset = 464;
constexpr size_t kAgentOffset = 584;
constexpr size_t kEntrySize = 208;
constexpr size_t kEntryFollowsOffset = 120;
constexpr size_t kEntryStateOffset = 202;
constexpr uint8_t kEntryWaiting = 5;
// The soldier's agent: where the game has it, and whether it counts it as dead (7FF72D357540, isAlive).
constexpr size_t kAgentPositionOffset = 0x70;
constexpr size_t kAgentRemovedOffset = 586;
constexpr size_t kAgentLifeOffset = 624;
// The message: its records, each with its sequence, position and health.
constexpr size_t kRecordsOffset = 32;
constexpr size_t kRecordCountOffset = 40;
constexpr size_t kRecordSize = 144;
constexpr size_t kRecordSequenceOffset = 24;
constexpr size_t kRecordPositionOffset = 32;
constexpr size_t kRecordHealthOffset = 80;

constexpr uint64_t kPatienceMs = 500;
constexpr uint64_t kSilenceMs = 5000;
// Longer than a death and respawn.
constexpr uint64_t kAbsentMs = 20000;
// How long the game and the records may disagree. A dying player's client goes on moving for up to a second or so
// before it knows, so a death counts only from a few seconds in.
constexpr uint64_t kDisagreeMs = 5000;
constexpr uint64_t kSettleMs = 3000;
// Metres. Playback runs a fraction of a second behind the newest record.
constexpr float kAstray = 8.f;
constexpr float kDeadMoved = 5.f;
constexpr uint32_t kMostLines = 50;

using ReceiveFn = void(__fastcall*)(uintptr_t sampler, uintptr_t message);
using AgentProfileFn = uintptr_t(__fastcall*)(uintptr_t agent);

ReceiveFn g_origReceive = nullptr;
AgentProfileFn g_agentProfile = nullptr;

using Point = std::array<float, 3>;

// What the game holds about a soldier.
struct Held {
    Point position{};
    int32_t life = 0;
    bool alive = false;
};

struct Soldier {
    char name[32]{};
    uintptr_t agent = 0;
    uintptr_t vtable = 0;
    uint64_t arrived = 0;
    int32_t health = 0;
    Point position{};
    int32_t waiting = 0;
    uint64_t waitingSince = 0;
    bool waitingLogged = false;
    bool silentLogged = false;
    uint64_t deadSince = 0;
    uint64_t astraySince = 0;
    Point deadAt{};
    bool deadSettled = false;
    bool deadLogged = false;
    bool astrayLogged = false;
};

std::mutex g_mutex;
std::unordered_map<uintptr_t, Soldier> g_soldiers;
uint64_t g_lastArrival = 0;
uint32_t g_lines = 0;

template <typename T>
T Read(uintptr_t address) { return *reinterpret_cast<const T*>(address); }

void Name(uintptr_t sampler, char (&name)[32]) {
    __try {
        const uintptr_t profile = g_agentProfile(Read<uintptr_t>(sampler + kAgentOffset));
        const uintptr_t text = profile + 24;
        const char* chars = Read<uint8_t>(text + 15) ? Read<const char*>(text) : reinterpret_cast<const char*>(text);
        for (size_t i = 0; i + 1 < sizeof(name) && chars[i]; ++i) name[i] = chars[i];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    if (!name[0]) strcpy_s(name, "?");
}

bool MayLog() { return g_lines < kMostLines && ++g_lines; }

// False when the agent is gone or has become something else.
bool Look(uintptr_t agent, uintptr_t vtable, Held& held) {
    __try {
        if (!agent || Read<uintptr_t>(agent) != vtable) return false;
        held.position = Read<Point>(agent + kAgentPositionOffset);
        held.life = Read<int32_t>(agent + kAgentLifeOffset);
        held.alive = !Read<uint8_t>(agent + kAgentRemovedOffset) && static_cast<uint32_t>(held.life - 3) > 1;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

float Distance(const Point& a, const Point& b) { return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]); }

void Report(const Soldier& soldier, const Held& held, const char* what, uint64_t ms) {
    if (!MayLog()) return;
    Log::Message(Log::Level::Warn, "Movement",
        BC_XOR("%s: %s for %llu ms (game: life %d at %.1f %.1f %.1f; records: health %d at %.1f %.1f %.1f)").c_str(),
        soldier.name, what, ms, held.life, held.position[0], held.position[1], held.position[2],
        soldier.health, soldier.position[0], soldier.position[1], soldier.position[2]);
}

// Compares the game's soldier with the records that keep arriving for it.
void Compare(Soldier& soldier, uint64_t now) {
    Held held;
    if (!Look(soldier.agent, soldier.vtable, held)) return;

    if (held.alive) {
        if (soldier.deadLogged) Report(soldier, held, BC_XOR("alive again after being dead but moving").c_str(), now - soldier.deadSince);
        soldier.deadSince = 0;
        soldier.deadSettled = soldier.deadLogged = false;
    } else if (!soldier.deadSince) {
        soldier.deadSince = now;
    } else if (!soldier.deadSettled && now - soldier.deadSince >= kSettleMs) {
        soldier.deadSettled = true;
        soldier.deadAt = soldier.position;
    } else if (soldier.deadSettled && !soldier.deadLogged && now - soldier.deadSince >= kDisagreeMs &&
               Distance(soldier.position, soldier.deadAt) > kDeadMoved) {
        soldier.deadLogged = true;
        Report(soldier, held, BC_XOR("dead in the game but moving").c_str(), now - soldier.deadSince);
    }

    if (!held.alive || Distance(held.position, soldier.position) <= kAstray) {
        if (soldier.astrayLogged) Report(soldier, held, BC_XOR("back in place after being elsewhere").c_str(), now - soldier.astraySince);
        soldier.astraySince = 0;
        soldier.astrayLogged = false;
    } else if (!soldier.astraySince) {
        soldier.astraySince = now;
    } else if (!soldier.astrayLogged && now - soldier.astraySince >= kDisagreeMs) {
        soldier.astrayLogged = true;
        Report(soldier, held, BC_XOR("elsewhere in the game than the records say").c_str(), now - soldier.astraySince);
    }
}

// The first record that waits for one not yet played, or null.
uintptr_t Gap(uintptr_t sampler) {
    const uintptr_t queue = Read<uintptr_t>(sampler + kQueueOffset);
    const uint32_t count = Read<uint32_t>(sampler + kQueueCountOffset) & 0x7FFFFFFF;
    for (uint32_t i = 0; i < count; ++i) {
        const uintptr_t entry = queue + kEntrySize * i;
        if (Read<uint8_t>(entry + kEntryStateOffset) == kEntryWaiting)
            return Read<int32_t>(entry + kEntryFollowsOffset) > Read<int32_t>(sampler + kPlayedOffset) ? entry : 0;
    }
    return 0;
}

// Living soldiers of whom nothing comes while others' records do.
void ReportSilent(uint64_t now) {
    // Between matches and rounds nothing comes of anybody.
    if (now - g_lastArrival > kSilenceMs) g_soldiers.clear();
    g_lastArrival = now;
    for (auto& [sampler, soldier] : g_soldiers) {
        Held held;
        if (soldier.silentLogged || now - soldier.arrived <= kAbsentMs) continue;
        if (!Look(soldier.agent, soldier.vtable, held) || !held.alive) continue;
        soldier.silentLogged = true;
        Report(soldier, held, BC_XOR("alive in the game but without records").c_str(), now - soldier.arrived);
    }
}

void __fastcall HookReceive(uintptr_t sampler, uintptr_t message) {
    const uint32_t count = Read<uint32_t>(message + kRecordCountOffset) & 0x7FFFFFFF;
    if (count == 0) return g_origReceive(sampler, message);
    const uintptr_t record = Read<uintptr_t>(message + kRecordsOffset) + kRecordSize * (count - 1);
    const int32_t newest = Read<int32_t>(record + kRecordSequenceOffset);
    const uint64_t now = GetTickCount64();

    std::lock_guard lock(g_mutex);
    ReportSilent(now);
    Soldier& soldier = g_soldiers[sampler];
    const uintptr_t agent = Read<uintptr_t>(sampler + kAgentOffset);
    // The game may give a sampler to another player.
    if (soldier.agent != agent || soldier.silentLogged) {
        soldier = Soldier{};
        soldier.agent = agent;
        soldier.vtable = agent ? Read<uintptr_t>(agent) : 0;
        Name(sampler, soldier.name);
    }
    soldier.arrived = now;
    soldier.health = Read<int32_t>(record + kRecordHealthOffset);
    soldier.position = Read<Point>(record + kRecordPositionOffset);

    const uintptr_t gap = Gap(sampler);
    if (!gap) {
        soldier.waitingSince = 0;
    } else if (!soldier.waitingSince || soldier.waiting != Read<int32_t>(gap)) {
        soldier.waiting = Read<int32_t>(gap);
        soldier.waitingSince = now;
        soldier.waitingLogged = false;
    } else if (now - soldier.waitingSince >= kPatienceMs) {
        const int32_t follows = Read<int32_t>(gap + kEntryFollowsOffset);
        if (!soldier.waitingLogged && MayLog())
            Log::Message(Log::Level::Warn, "Movement", BC_XOR("%s: stood still, gap: played %d, record %d follows %d, newest %d, queued %u").c_str(),
                soldier.name, Read<int32_t>(sampler + kPlayedOffset), soldier.waiting, follows, newest,
                Read<uint32_t>(sampler + kQueueCountOffset) & 0x7FFFFFFF);
        soldier.waitingLogged = true;
        // What the game does itself about a gap before everything it holds: it counts from what the record follows.
        // Left alone, the waiting records pile up, and at 1000 the game disconnects this player.
        *reinterpret_cast<int32_t*>(sampler + kPlayedOffset) = follows;
        soldier.waitingSince = 0;
    }

    g_origReceive(sampler, message);
    Compare(soldier, now);
}

bool Matches(Crc::SafeMemoryAccess& memory, uint32_t rva, const std::array<uint8_t, 12>& expected) {
    std::array<uint8_t, 12> actual{};
    return memory.Read(rva, actual.data(), actual.size()) && actual == expected;
}

}  // namespace

void InstallRemoteMovementPatch() {
    const uintptr_t base = Crc::g_imageBase;
    if (base == 0 || Crc::g_repatch == nullptr) return;
    Crc::SafeMemoryAccess memory(base);
    g_agentProfile = reinterpret_cast<AgentProfileFn>(base + kAgentProfileRva);
    if (!Matches(memory, kReceiveRva, kReceiveSig) || !Matches(memory, kAgentProfileRva, kAgentProfileSig) ||
        !Hooking::InstallProtected(reinterpret_cast<ReceiveFn>(base + kReceiveRva), &HookReceive, &g_origReceive)) {
        Log::Message(Log::Level::Warn, "Movement", "%s", BC_XOR("Soldier checks not available for this game version").c_str());
        return;
    }
    Log::Message(Log::Level::Info, "Movement", "%s", BC_XOR("Soldier checks active").c_str());
}

}  // namespace bc::Game

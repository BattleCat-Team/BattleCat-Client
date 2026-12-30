#include "game/remote_movement_patch.h"
#include <Windows.h>
#include <array>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include "crc/bootstrap.h"
#include "crc/memory.h"
#include "hook/protected.h"
#include "log/logger.h"
#include "str/str.h"

// The game plays another player's movement record only once it has played the record that one follows. After a record
// that never came or was thrown away, every later one waits, and the soldier stands still for this player while the
// real one plays on. The game skips such a gap only while it has played nothing before it, which mid-match is never.
// This skips it after half a second, and logs what it saw so that the cause can be found.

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
constexpr size_t kDiscardUpToOffset = 452;
constexpr size_t kPlayedOffset = 464;
constexpr size_t kAgentOffset = 584;
constexpr size_t kEntrySize = 208;
constexpr size_t kEntryFollowsOffset = 120;
constexpr size_t kEntryStateOffset = 202;
constexpr uint8_t kEntryWaiting = 5;
// The message: its records, each with its sequence.
constexpr size_t kRecordsOffset = 32;
constexpr size_t kRecordCountOffset = 40;
constexpr size_t kRecordSize = 144;
constexpr size_t kRecordSequenceOffset = 24;

constexpr uint64_t kPatienceMs = 500;
constexpr uint64_t kSilenceMs = 5000;
// Longer than a death and respawn, so that a line about one soldier without records means more than that.
constexpr uint64_t kAbsentMs = 20000;
constexpr uint32_t kMostLines = 50;

using ReceiveFn = void(__fastcall*)(uintptr_t sampler, uintptr_t message);
using AgentProfileFn = uintptr_t(__fastcall*)(uintptr_t agent);

ReceiveFn g_origReceive = nullptr;
AgentProfileFn g_agentProfile = nullptr;

struct Soldier {
    char name[32]{};
    uint64_t arrived = 0;
    int32_t waiting = 0;
    uint64_t waitingSince = 0;
    uint64_t ignoredSince = 0;
    bool waitingLogged = false;
    bool ignoredLogged = false;
    bool silentLogged = false;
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

bool Queued(uintptr_t sampler, int32_t sequence) {
    const uintptr_t queue = Read<uintptr_t>(sampler + kQueueOffset);
    for (uint32_t i = Read<uint32_t>(sampler + kQueueCountOffset) & 0x7FFFFFFF; i > 0; --i)
        if (Read<int32_t>(queue + kEntrySize * (i - 1)) == sequence) return true;
    return false;
}

// Soldiers of whom nothing comes while others' records do.
void ReportSilent(uint64_t now) {
    // Between matches and rounds nothing comes of anybody.
    if (now - g_lastArrival > kSilenceMs) g_soldiers.clear();
    g_lastArrival = now;
    for (auto& [sampler, soldier] : g_soldiers) {
        if (soldier.silentLogged || now - soldier.arrived <= kAbsentMs) continue;
        soldier.silentLogged = true;
        if (MayLog()) Log::Message(Log::Level::Warn, "Movement", BC_XOR("%s: no records for %llu ms while others have some").c_str(), soldier.name, now - soldier.arrived);
    }
}

void __fastcall HookReceive(uintptr_t sampler, uintptr_t message) {
    const uint32_t count = Read<uint32_t>(message + kRecordCountOffset) & 0x7FFFFFFF;
    if (count == 0) return g_origReceive(sampler, message);
    const uintptr_t records = Read<uintptr_t>(message + kRecordsOffset);
    const int32_t newest = Read<int32_t>(records + kRecordSize * (count - 1) + kRecordSequenceOffset);
    const uint64_t now = GetTickCount64();

    std::lock_guard lock(g_mutex);
    ReportSilent(now);
    auto [found, added] = g_soldiers.try_emplace(sampler);
    Soldier& soldier = found->second;
    if (added) Name(sampler, soldier.name);
    if (soldier.silentLogged) {
        // The game may have given this sampler to another player meanwhile.
        std::memset(soldier.name, 0, sizeof(soldier.name));
        Name(sampler, soldier.name);
        if (MayLog()) Log::Message(Log::Level::Warn, "Movement", BC_XOR("%s: records again after %llu ms").c_str(), soldier.name, now - soldier.arrived);
    }
    soldier.silentLogged = false;
    soldier.arrived = now;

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

    const int32_t played = Read<int32_t>(sampler + kPlayedOffset);
    g_origReceive(sampler, message);

    // Records the game throws away, or that lie behind what it has played.
    if (newest > played && Queued(sampler, newest)) {
        soldier.ignoredSince = 0;
        soldier.ignoredLogged = false;
    } else if (!soldier.ignoredSince) {
        soldier.ignoredSince = now;
    } else if (!soldier.ignoredLogged && now - soldier.ignoredSince >= kPatienceMs && MayLog()) {
        soldier.ignoredLogged = true;
        Log::Message(Log::Level::Warn, "Movement", BC_XOR("%s: records ignored: newest %d, played %d, discards up to %d").c_str(),
            soldier.name, newest, played, Read<int32_t>(sampler + kDiscardUpToOffset));
    }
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
        Log::Message(Log::Level::Warn, "Movement", "%s", BC_XOR("Frozen soldier fix not available for this game version").c_str());
        return;
    }
    Log::Message(Log::Level::Info, "Movement", "%s", BC_XOR("Frozen soldier fix active").c_str());
}

}  // namespace bc::Game

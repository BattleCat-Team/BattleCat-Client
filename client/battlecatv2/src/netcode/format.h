// Soldier movement as changes from a record the other side confirmed. Mirrors BattleCat-Server's
// wire::compact::movement, wire::compact::native and netcode::window.
#pragma once
#include <array>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include "netcode/coder.h"

namespace bc::Netcode {

constexpr uint8_t kActions = 64;
constexpr uint8_t kHealth = 128;
constexpr uint8_t kComplete = 0xff;
// The index of an action that stands for a record's whole action list, exactly as this client wrote it.
constexpr uint16_t kWholeList = 31;

// One movement record with all its fields, including those the game's message leaves out.
struct State {
    uint8_t flags = 0;
    int32_t sequence = 0;
    uint32_t delta = 0;
    int64_t clock = 0;
    std::array<int32_t, 4> push{};
    std::array<int32_t, 3> turn{};
    std::array<uint32_t, 3> position{};
    std::array<uint32_t, 3> lean{};
    int32_t health = 0;
    uint8_t stance = 0;
    uint8_t buttons = 0;

    // Makes the record name every field itself.
    void Complete() { flags = kComplete; delta = 0; }
    // Fills in what the record leaves out from the one it builds on.
    void Fill(const State& before);
};

struct Action {
    uint16_t index = 0;
    // Everything but the booleans, which the game packs together for a whole message.
    Bytes bytes;
    // The booleans, each with the number of bytes before it.
    std::vector<std::pair<uint16_t, bool>> bits;
};

struct Record {
    State state;
    std::vector<Action> actions;
};

struct Message {
    int64_t base = 0;
    std::array<uint32_t, 3> origin{};
    std::vector<Record> records;
};

constexpr size_t kClasses = 6;
using LatestActions = std::array<std::shared_ptr<const Action>, kClasses>;

// The last record of a message, with what later messages are predicted from.
struct Known {
    int64_t base = 0;
    std::array<uint32_t, 3> origin{};
    State state;
    bool first = false;
    bool measured = false;
    std::array<int64_t, 3> rate{};
    int64_t spacing = 0;
    int64_t swing = 0;
    int64_t spread = 0;
    int64_t speed = 0;
    LatestActions actions;
    uint32_t entity = 0;
    int32_t seed = 0;
    uint32_t epoch = 0;
    uint32_t wait = 0;
    uint32_t groups = 0;
};

// The messages of one soldier the other side has, or may have, by the number of their packet.
class History {
public:
    void Add(uint32_t packet, Known known);
    void Lost(uint32_t packet);
    void Clear() { entries_.clear(); }
    void Forget(uint32_t newest);
    std::optional<Known> Reference(uint32_t newest) const;

private:
    size_t After(uint32_t packet) const;
    std::deque<std::pair<uint32_t, Known>> entries_;
};

// What a packet says about one soldier.
struct Part {
    uint8_t slot = 0;
    uint32_t entity = 0;
    int32_t seed = 0;
    uint32_t epoch = 0;
    uint32_t wait = 0;
    uint32_t groups = 0;
    bool grouped = false;
    bool hurt = false;
    Message message;
};

// Actions and health of a message that was lost, on their own.
struct Group {
    uint8_t slot = 0;
    uint32_t entity = 0;
    uint32_t epoch = 0;
    uint32_t wait = 0;
    uint32_t number = 0;
    std::optional<int32_t> health;
    std::vector<Action> actions;
};

// Which packets arrived: the newest, and runs of arrived and missing ones before it.
struct Received {
    uint16_t newest = 0;
    Bytes runs;
};

struct Acknowledgement {
    uint16_t sequence = 0;
    // The stream position it needs and the player's own ID index, unless known.
    std::optional<std::pair<uint32_t, uint32_t>> about;
};

// A packet from the server.
struct Downlink {
    std::optional<Received> received;
    std::optional<Acknowledgement> acknowledgement;
    std::vector<Group> groups;
    std::vector<std::pair<Part, Known>> parts;
};

const uint16_t* Table();

// Reads a packet from the server; `references` gives what the soldier in a slot was written against. None if it is
// unreadable, or was written against something this side does not have.
using References = std::function<std::optional<Known>(uint8_t slot)>;
std::optional<Downlink> ReadDownlink(std::span<const uint8_t> body, bool compact, bool rounded, const References& references);
std::optional<Group> ReadGroup(std::span<const uint8_t> body, bool compact);
// Writes a packet to the server. `known` gets what later ones can be written against.
Bytes WriteUplink(bool compact, const std::optional<Received>& received, const Message* message, const std::optional<Known>& reference,
    std::optional<Known>& known);

// The numbers of the server's packets that arrived.
class Window {
public:
    static constexpr uint32_t kReach = 512;

    uint32_t newest() const { return newest_; }
    void Arrive(uint32_t number);
    // Back to packet `known`, about which the server has a report already.
    Received Report(uint32_t known) const;

private:
    uint32_t newest_ = 0;
    std::deque<bool> arrived_;
};

// Reads a report: whether the packet `back` before the newest arrived.
bool Arrived(const Bytes& runs, uint32_t back);

// The full number of a packet close to `near`, from its low 16 bits.
inline uint32_t Expand(uint16_t number, uint32_t close) {
    return close + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(static_cast<uint16_t>(number - static_cast<uint16_t>(close)))));
}

// Records of one sender that reached the game. The game can only build a record on one it has.
class Passed {
public:
    Passed() = default;
    // Starts after `sequence`, which itself is no record.
    explicit Passed(int32_t sequence) : newest_(sequence) {}
    std::optional<int32_t> newest() const { return newest_; }
    void Add(int32_t sequence, bool counts);
    bool Has(int32_t sequence) const;

private:
    std::optional<int32_t> newest_;
    bool counts_ = false;
    uint64_t before_ = 0;
};

// The game's own encoding.
class NativeWriter {
public:
    Bytes bytes;
    void Byte(uint8_t value) { bytes.push_back(value); }
    void Varint(uint64_t value);
    void Int(int32_t value) { Varint(static_cast<uint32_t>(static_cast<uint32_t>(value) << 1 ^ static_cast<uint32_t>(value >> 31))); }
    void Long(int64_t value) { Varint(static_cast<uint64_t>(value) << 1 ^ static_cast<uint64_t>(value >> 63)); }
    void Fixed32(uint32_t value);
    void Boolean(bool value);
    void Append(const Bytes& values) { bytes.insert(bytes.end(), values.begin(), values.end()); }
    void Write(int64_t base, const State& state, const std::vector<Action>& actions, uint8_t last);
    // The finished message, behind its length and opcode.
    void Finish(uint16_t opcode, Bytes& out) const;

private:
    size_t boolByte_ = 0;
    uint32_t boolBit_ = 8;
};

class NativeReader {
public:
    explicit NativeReader(std::span<const uint8_t> data) : data_(data) {}
    bool ok() const { return ok_; }
    size_t position() const { return at_; }
    size_t left() const { return data_.size() - at_; }
    uint8_t Byte();
    uint64_t Varint();
    int32_t Int() { const auto value = static_cast<uint32_t>(Varint()); return static_cast<int32_t>(value >> 1 ^ (0 - (value & 1))); }
    int64_t Long() { const uint64_t value = Varint(); return static_cast<int64_t>(value >> 1 ^ (0 - (value & 1))); }
    uint32_t Fixed32();
    std::span<const uint8_t> Take(size_t count);
    // A record up to its action list. Fields it leaves out stay zero.
    State Head(int64_t base);

private:
    std::span<const uint8_t> data_;
    size_t at_ = 0;
    bool ok_ = true;
};

// Reads the game's own input batch. None for one the packets cannot carry.
std::optional<Message> ReadBatch(std::span<const uint8_t> body);

}  // namespace bc::Netcode

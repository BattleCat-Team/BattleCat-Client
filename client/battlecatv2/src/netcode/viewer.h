#pragma once

#include <map>
#include "netcode/format.h"

namespace bc::Netcode {

constexpr uint8_t kVersion = 1;

struct Features {
    bool movement = false;
    bool input = false;
    bool compact = false;
    bool rounded = false;
};

class Viewer {
public:
    explicit Viewer(Features features) : features_(features) {}

    Features features() const { return features_; }

    void Control(std::span<const uint8_t> control, uint64_t now, Bytes& out);
    void Oversized(std::span<const uint8_t> group, uint64_t now);
    bool Datagram(std::span<const uint8_t> packet, uint64_t now, Bytes& out);
    void Flush(uint64_t now, Bytes& out);

    std::optional<Bytes> Input(Message input, uint64_t now, bool& ordered);
    std::optional<Bytes> Answer(uint64_t now);

    // A soldier of whom every record for half a second was older than what the game already has.
    struct Stale { uint32_t entity; int32_t sequence; int32_t newest; };
    std::vector<Stale> TakeStale() { return std::exchange(stale_, {}); }

private:
    struct Soldier {
        uint32_t entity = 0;
        History history;
        std::optional<uint32_t> epoch;
        Passed passed;
        std::optional<int32_t> health;
        uint32_t healthFrom = 0;
        std::deque<std::pair<int32_t, int32_t>> shown;
        uint32_t next = 0;
        std::map<uint32_t, Group> held;
        std::vector<Action> ready;
        std::optional<int32_t> readyHealth;
        std::optional<uint64_t> readySince;
        std::optional<std::pair<int64_t, State>> newest;
        std::vector<std::pair<uint64_t, Part>> waiting;
        std::optional<uint64_t> staleSince;
        bool staleTold = false;
    };
    struct Played { State state; std::vector<Action> actions; uint8_t last; };

    void Take(size_t at, uint64_t came, Part part, uint64_t now, Bytes& out);
    void Take(Group group, uint64_t now);
    void Retry(uint64_t now);
    void Release(Soldier& soldier, uint64_t now);
    void Settle(size_t at, uint64_t now, Bytes& out);
    void Acknowledge(Bytes& out);
    void Report(const Received& report);
    Bytes Packet(const Message* message, bool ordered, uint64_t now);
    static void Relayed(uint32_t entity, int64_t base, const std::vector<Played>& records, Bytes& out);

    Features features_;
    Window window_;
    uint32_t position_ = 0;
    std::map<uint32_t, uint32_t> resets_;
    std::map<uint32_t, int32_t> played_;
    std::vector<Soldier> soldiers_;
    std::vector<Group> early_;
    std::vector<Stale> stale_;
    uint32_t ackEpoch_ = 0;
    uint32_t player_ = 0;
    uint32_t ackReset_ = 0;
    std::optional<std::pair<uint32_t, int32_t>> ack_;
    std::optional<int32_t> acked_;
    std::deque<std::pair<int32_t, int64_t>> clocks_;

    uint32_t number_ = 0;
    uint32_t confirmed_ = 0;
    std::deque<std::pair<uint32_t, uint32_t>> sent_;
    uint32_t settled_ = 0;
    History own_;
    std::map<int32_t, State> ownStates_;
    uint64_t left_ = 0;
    uint32_t told_ = 0;
    bool asked_ = false;
};

}  // namespace bc::Netcode

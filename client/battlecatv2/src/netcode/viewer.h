// This client's side of the movement packets: puts what the server sent in datagrams back together as the game's own
// messages, and turns the player's movement into packets. Mirrors BattleCat-Server's netcode::viewer, which its tests
// run against the server's side.
#pragma once
#include <map>
#include "netcode/format.h"

namespace bc::Netcode {

constexpr uint8_t kVersion = 1;

// What the server uses, from the first control message on stream 2.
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

    // Takes a control message: everything the stream carried before it has reached the game. `out` gets messages for
    // the game, as if the stream had carried them.
    void Control(std::span<const uint8_t> control, uint64_t now, Bytes& out);
    // Takes actions that were too large for a packet.
    void Oversized(std::span<const uint8_t> group, uint64_t now);
    // Takes a datagram; false if it was late or unreadable.
    bool Datagram(std::span<const uint8_t> packet, uint64_t now, Bytes& out);
    // Plays what waited for the stream long enough, and late actions whose soldier sends no more records.
    void Flush(uint64_t now, Bytes& out);

    // Takes every input batch the game sends, and turns it into a packet. That goes on the ordered stream if it has
    // actions. None if the server takes no packets, or the batch builds on a record that was never seen: it then goes
    // as it is.
    std::optional<Bytes> Input(Message input, uint64_t now, bool& ordered);
    // A packet with only a report, where the server needs one and the player sends nothing.
    std::optional<Bytes> Answer(uint64_t now);

private:
    struct Soldier {
        uint32_t entity = 0;
        History history;
        std::optional<uint32_t> epoch;
        Passed passed;
        // The health the game was told, and what it was in the last records that reached it.
        std::optional<int32_t> health;
        // The first health came with this group count, ahead of the groups up to there.
        uint32_t healthFrom = 0;
        std::deque<std::pair<int32_t, int32_t>> shown;
        // The number of the next group to play.
        uint32_t next = 0;
        std::map<uint32_t, Group> held;
        std::vector<Action> ready;
        std::optional<int32_t> readyHealth;
        std::optional<uint64_t> readySince;
        std::optional<std::pair<int64_t, State>> newest;
        // Messages that need more of the stream, with the time they came.
        std::vector<std::pair<uint64_t, Part>> waiting;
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
    // Control messages read so far.
    uint32_t position_ = 0;
    // The position that last reset each soldier.
    std::map<uint32_t, uint32_t> resets_;
    // The newest record the game has of each soldier, or what it counts from since the soldier's creation.
    std::map<uint32_t, int32_t> played_;
    std::vector<Soldier> soldiers_;
    // Lost actions that came before the movement they belong to.
    std::vector<Group> early_;
    uint32_t ackEpoch_ = 0;
    // The player's own ID index.
    uint32_t player_ = 0;
    uint32_t ackReset_ = 0;
    std::optional<std::pair<uint32_t, int32_t>> ack_;
    std::optional<int32_t> acked_;
    // The clocks of the inputs sent.
    std::deque<std::pair<int32_t, int64_t>> clocks_;

    // The client's own packets.
    uint32_t number_ = 0;
    uint32_t confirmed_ = 0;
    // Packets on their way, each with the newest packet it reported; and the newest report that arrived.
    std::deque<std::pair<uint32_t, uint32_t>> sent_;
    uint32_t settled_ = 0;
    History own_;
    std::map<int32_t, State> ownStates_;
    // When the last packet left, and the newest of the server's packets it reported.
    uint64_t left_ = 0;
    uint32_t told_ = 0;
    // Whether the server waits for an answer.
    bool asked_ = false;
};

}  // namespace bc::Netcode

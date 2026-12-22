#include "netcode/viewer.h"

#include <iterator>
#include <tuple>
#include <utility>

namespace bc::Netcode {

namespace {

// Season 3's opcodes.
constexpr uint16_t kRelayedInput = 3;
constexpr uint16_t kInputAck = 36;

// Actions with no record to go with leave in one of their own after this long.
constexpr uint64_t kPatienceMs = 50;
constexpr size_t kHeld = 4096;
// A datagram arrives just ahead of what the stream carries from the same moment. Records with actions that belong after
// that wait for it, but no longer than this: then it was lost, and only the actions still wait.
constexpr uint64_t kCatchUpMs = 5;
// The player's input carries the reports. Without any for this long, reports go alone: at once after a loss, or when
// this many packets arrived.
constexpr uint64_t kSilenceMs = 50;
constexpr uint32_t kUnreported = 16;
// The game plays a record when its last byte tells exactly how far back the newest record before it is, up to this far.
// If one does not fit, none after it ever plays, and the game leaves with DELTA-42.
constexpr int32_t kFarthest = 127;

}  // namespace

void Viewer::Control(std::span<const uint8_t> control, uint64_t now, Bytes& out) {
    ++position_;
    NativeReader r(control);
    while (r.left() > 0 && r.ok()) {
        const uint64_t value = r.Varint();
        if (value == 0) {
            ackReset_ = position_;
            if (ack_ && ack_->first < position_) ack_.reset();
            acked_.reset();
            continue;
        }
        const uint32_t entity = static_cast<uint32_t>((value - 1) >> 1);
        resets_[entity] = position_;
        if (((value - 1) & 1) != 0) played_[entity] = static_cast<int32_t>(static_cast<uint32_t>(r.Varint()));
        for (Soldier& soldier : soldiers_) {
            if (soldier.entity != entity || (soldier.epoch && *soldier.epoch >= position_)) continue;
            Soldier fresh;
            fresh.entity = entity;
            fresh.history = std::move(soldier.history);
            fresh.waiting = std::move(soldier.waiting);
            soldier = std::move(fresh);
        }
    }
    for (size_t at = 0; at < soldiers_.size(); ++at) {
        Settle(at, now, out);
        Release(soldiers_[at], now);
    }
    Retry(now);
    Acknowledge(out);
}

void Viewer::Oversized(std::span<const uint8_t> bytes, uint64_t now) {
    if (std::optional<Group> group = ReadGroup(bytes, features_.compact)) Take(std::move(*group), now);
}

bool Viewer::Datagram(std::span<const uint8_t> packet, uint64_t now, Bytes& out) {
    if (packet.size() < 3) return false;
    const uint32_t number = Expand(static_cast<uint16_t>(packet[0] | packet[1] << 8), (std::max)(window_.newest(), 1u));
    if (number <= window_.newest()) return false;
    const bool written = packet[2] != 0 && number >= packet[2];
    const uint32_t newest = number - packet[2];
    std::optional<Downlink> read = ReadDownlink(packet.subspan(3), features_.compact, features_.rounded, [&](uint8_t slot) {
        while (soldiers_.size() <= slot) soldiers_.emplace_back();
        return written ? soldiers_[slot].history.Reference(newest) : std::nullopt;
    });
    if (!read) return false;

    asked_ |= number > window_.newest() + 1 || (read->parts.empty() && read->groups.empty() && !read->acknowledgement);
    window_.Arrive(number);
    if (written) for (Soldier& soldier : soldiers_) soldier.history.Forget(newest);
    if (read->received) Report(*read->received);
    for (Group& group : read->groups) Take(std::move(group), now);
    for (auto& [part, known] : read->parts) {
        const size_t slot = part.slot;
        if (soldiers_[slot].entity != part.entity) {
            soldiers_[slot] = Soldier{};
            soldiers_[slot].entity = part.entity;
        }
        soldiers_[slot].history.Add(number, std::move(known));
        Take(slot, now, std::move(part), now, out);
    }
    Retry(now);
    if (read->acknowledgement) {
        if (read->acknowledgement->about) std::tie(ackEpoch_, player_) = *read->acknowledgement->about;
        if (ackEpoch_ >= ackReset_ && !clocks_.empty()) {
            const int32_t latest = clocks_.back().first;
            const int32_t sequence = Add32(latest, static_cast<int16_t>(static_cast<uint16_t>(read->acknowledgement->sequence - static_cast<uint16_t>(latest))));
            if (sequence <= latest && (!ack_ || sequence > ack_->second)) ack_ = {ackEpoch_, sequence};
        }
        Acknowledge(out);
    }
    Flush(now, out);
    return true;
}

void Viewer::Acknowledge(Bytes& out) {
    if (!ack_ || ack_->first > position_) return;
    const auto [epoch, sequence] = *ack_;
    ack_.reset();
    if (epoch < ackReset_ || (acked_ && sequence <= *acked_)) return;
    while (!clocks_.empty() && clocks_.front().first < sequence) clocks_.pop_front();
    if (clocks_.empty() || clocks_.front().first != sequence) return;
    acked_ = sequence;
    NativeWriter w;
    w.Varint(player_);
    w.Int(sequence);
    w.Long(clocks_.front().second);
    w.Byte(0);
    w.Int(0);
    w.Boolean(false);
    w.Finish(kInputAck, out);
}

void Viewer::Take(Group group, uint64_t now) {
    if (const auto reset = resets_.find(group.entity); reset != resets_.end() && group.epoch < reset->second) return;
    if (group.slot >= soldiers_.size() || soldiers_[group.slot].entity != group.entity || soldiers_[group.slot].epoch < group.epoch) {
        if (early_.size() < kHeld) early_.push_back(std::move(group));
        return;
    }
    Soldier& soldier = soldiers_[group.slot];
    if (soldier.epoch != group.epoch || group.number < soldier.next || soldier.held.size() >= kHeld) return;
    const uint32_t number = group.number;
    soldier.held.insert_or_assign(number, std::move(group));
    Release(soldier, now);
}

void Viewer::Retry(uint64_t now) {
    std::vector<Group> early = std::move(early_);
    early_.clear();
    for (Group& group : early) Take(std::move(group), now);
}

// Makes the groups that are next in order ready to go with the soldier's next record.
void Viewer::Release(Soldier& soldier, uint64_t now) {
    while (!soldier.held.empty() && soldier.held.begin()->first == soldier.next && soldier.held.begin()->second.wait <= position_) {
        Group group = std::move(soldier.held.begin()->second);
        soldier.held.erase(soldier.held.begin());
        ++soldier.next;
        std::move(group.actions.begin(), group.actions.end(), std::back_inserter(soldier.ready));
        if (group.health && group.number > soldier.healthFrom) soldier.readyHealth = group.health;
        if (!soldier.readySince) soldier.readySince = now;
    }
}

// Plays what waited for the stream, as far as it came or was waited for long enough.
void Viewer::Settle(size_t at, uint64_t now, Bytes& out) {
    const std::vector<std::pair<uint64_t, Part>> waiting = std::exchange(soldiers_[at].waiting, {});
    for (const auto& [came, part] : waiting) Take(at, came, part, now, out);
}

void Viewer::Take(size_t at, uint64_t came, Part part, uint64_t now, Bytes& out) {
    if (const auto reset = resets_.find(part.entity); reset != resets_.end() && part.epoch < reset->second) return;
    Soldier& soldier = soldiers_[at];
    const uint32_t next = soldier.epoch == part.epoch ? soldier.next : 1;
    const bool early = part.grouped && part.groups == next && part.wait > position_ && now < came + kCatchUpMs;
    if (part.epoch > position_ || early || !soldier.waiting.empty()) {
        if (soldier.waiting.size() < kHeld) soldier.waiting.emplace_back(came, std::move(part));
        return;
    }
    if (soldier.epoch != part.epoch) {
        Soldier fresh;
        fresh.entity = soldier.entity;
        fresh.history = std::move(soldier.history);
        fresh.epoch = part.epoch;
        fresh.next = 1;
        const auto played = played_.find(fresh.entity);
        fresh.passed = Passed(played != played_.end() ? played->second : part.seed);
        soldier = std::move(fresh);
    }
    const bool own = part.grouped && part.groups == soldier.next && part.wait <= position_;
    if (own) {
        ++soldier.next;
    } else if (part.grouped && part.groups >= soldier.next && soldier.held.size() < kHeld) {
        Group group{part.slot, part.entity, part.epoch, part.wait, part.groups, std::nullopt, {}};
        if (part.hurt) group.health = part.message.records.empty() ? 0 : part.message.records.back().state.health;
        for (const Record& record : part.message.records) group.actions.insert(group.actions.end(), record.actions.begin(), record.actions.end());
        soldier.held.insert_or_assign(part.groups, std::move(group));
    }
    if (!soldier.health) soldier.healthFrom = part.groups;

    std::vector<Played> records;
    for (Record& record : part.message.records) {
        State state = record.state;
        std::vector<Action> actions;
        if (own) actions = std::move(record.actions);
        if (own && part.hurt) soldier.health = state.health;
        int32_t last = soldier.passed.newest().value_or(part.seed);
        if (state.sequence <= last) {
            std::move(actions.begin(), actions.end(), std::back_inserter(soldier.ready));
            if (own && part.hurt) soldier.readyHealth = state.health;
            if ((!soldier.ready.empty() || soldier.readyHealth) && !soldier.readySince) soldier.readySince = now;
            continue;
        }
        const int32_t base = Sub32(state.sequence, static_cast<int32_t>(state.delta));
        if (state.delta != 0 && !soldier.passed.Has(base)) state.Complete();
        if (!soldier.ready.empty() || soldier.readyHealth) {
            // The byte before the list counts at most 255 actions.
            std::move(actions.begin(), actions.end(), std::back_inserter(soldier.ready));
            const auto end = soldier.ready.begin() + static_cast<ptrdiff_t>((std::min)(soldier.ready.size(), size_t{255}));
            actions.assign(std::make_move_iterator(soldier.ready.begin()), std::make_move_iterator(end));
            soldier.ready.erase(soldier.ready.begin(), end);
            if (soldier.readyHealth) {
                if (!(own && part.hurt)) soldier.health = soldier.readyHealth;
                soldier.readyHealth.reset();
                state.Complete();
            }
            if (soldier.ready.empty()) soldier.readySince.reset();
            state.flags |= kActions;
        } else if (part.grouped && !own && state.delta != 0) {
            state.flags &= static_cast<uint8_t>(~kActions);
        }
        soldier.newest = {part.message.base, state};
        if (!soldier.health) soldier.health = state.health;
        state.health = *soldier.health;
        // After seconds without packets, records made up here lead to this one.
        while (Sub32(state.sequence, last) > kFarthest && records.size() < 200) {
            State between = state;
            between.Complete();
            last = Add32(last, kFarthest);
            between.sequence = last;
            between.clock = Sub(state.clock, 16 * int64_t{Sub32(state.sequence, last)});
            soldier.passed.Add(last, false);
            records.push_back({between, {}, static_cast<uint8_t>(0x80 | kFarthest)});
        }
        // The game takes a left-out health from the record this one builds on.
        if ((state.flags & kHealth) == 0 && std::any_of(soldier.shown.begin(), soldier.shown.end(), [&](const auto& shown) {
                return shown.first == base && shown.second != state.health; })) {
            state.Complete();
        }
        soldier.shown.emplace_back(state.sequence, state.health);
        if (soldier.shown.size() > 65) soldier.shown.pop_front();
        soldier.passed.Add(state.sequence, true);
        played_[soldier.entity] = state.sequence;
        const uint8_t distance = static_cast<uint8_t>(std::clamp(Sub32(state.sequence, last), 1, kFarthest));
        records.push_back({state, std::move(actions), static_cast<uint8_t>(0x80 | distance)});
    }
    if (!records.empty()) Relayed(soldier.entity, part.message.base, records, out);
    Release(soldier, now);
}

void Viewer::Flush(uint64_t now, Bytes& out) {
    for (size_t at = 0; at < soldiers_.size(); ++at) Settle(at, now, out);
    for (Soldier& soldier : soldiers_) {
        if (!soldier.readySince || now < *soldier.readySince + kPatienceMs || !soldier.newest) continue;
        const int64_t base = soldier.newest->first;
        State state = soldier.newest->second;
        state.Complete();
        state.sequence = Add32(state.sequence, 1);
        state.clock = Add(state.clock, 16);
        if (soldier.readyHealth) soldier.health = std::exchange(soldier.readyHealth, std::nullopt);
        const auto end = soldier.ready.begin() + static_cast<ptrdiff_t>((std::min)(soldier.ready.size(), size_t{255}));
        std::vector<Action> actions(std::make_move_iterator(soldier.ready.begin()), std::make_move_iterator(end));
        soldier.ready.erase(soldier.ready.begin(), end);
        if (soldier.ready.empty()) soldier.readySince.reset();
        soldier.newest->second = state;
        soldier.passed.Add(state.sequence, false);
        played_[soldier.entity] = state.sequence;
        if (soldier.health) state.health = *soldier.health;
        std::vector<Played> records;
        records.push_back({state, std::move(actions), 0x81});
        Relayed(soldier.entity, base, records, out);
    }
}

void Viewer::Relayed(uint32_t entity, int64_t base, const std::vector<Played>& records, Bytes& out) {
    NativeWriter w;
    w.Varint(entity);
    w.Long(base);
    w.Byte(static_cast<uint8_t>(records.size()));
    for (const Played& record : records) w.Write(base, record.state, record.actions, record.last);
    w.Finish(kRelayedInput, out);
}

void Viewer::Report(const Received& report) {
    const uint32_t newest = Expand(report.newest, (std::max)(confirmed_, 1u));
    if (newest <= confirmed_ || newest > number_) return;
    while (!sent_.empty() && sent_.front().first <= newest) {
        const auto [number, told] = sent_.front();
        sent_.pop_front();
        const uint32_t back = newest - number;
        if (back >= Window::kReach) own_.Clear();
        else if (Arrived(report.runs, back)) settled_ = told;
        else own_.Lost(number);
    }
    confirmed_ = newest;
    own_.Forget(newest);
}

std::optional<Bytes> Viewer::Input(Message input, uint64_t now, bool& ordered) {
    ordered = false;
    bool known = features_.input;
    for (Record& record : input.records) {
        State& state = record.state;
        if (state.delta == 0 && !clocks_.empty() && state.sequence <= clocks_.back().first) {
            // Input that starts over, as in a new match.
            ownStates_.clear();
            clocks_.clear();
            ack_.reset();
            acked_.reset();
        }
        // The server acknowledges every input by packet, however it was sent.
        clocks_.emplace_back(state.sequence, state.clock);
        while (clocks_.size() > 4096) clocks_.pop_front();
        if (state.delta != 0) {
            const auto before = ownStates_.find(Sub32(state.sequence, static_cast<int32_t>(state.delta)));
            if (before == ownStates_.end()) {
                known = false;
                continue;
            }
            state.Fill(before->second);
        }
        ownStates_.insert_or_assign(state.sequence, state);
        while (ownStates_.size() > 128) ownStates_.erase(ownStates_.begin());
        if ((state.flags & kActions) != 0) {
            for (const Action& list : record.actions) ordered |= list.bytes.size() != 1 || list.bytes[0] != 0;
        }
    }
    if (!known) return std::nullopt;
    return Packet(&input, ordered, now);
}

std::optional<Bytes> Viewer::Answer(uint64_t now) {
    if ((!asked_ && window_.newest() - told_ < kUnreported) || now < left_ + kSilenceMs) return std::nullopt;
    return Packet(nullptr, false, now);
}

Bytes Viewer::Packet(const Message* message, bool ordered, uint64_t now) {
    left_ = now;
    told_ = window_.newest();
    asked_ = false;
    ++number_;
    const uint32_t back = number_ - confirmed_;
    std::optional<Known> reference;
    if (confirmed_ != 0 && back <= 255) reference = own_.Reference(confirmed_);
    std::optional<Received> received;
    if (window_.newest() != 0) received = window_.Report(settled_);
    std::optional<Known> known;
    const Bytes body = WriteUplink(features_.compact, received, message, reference, known);
    Bytes packet{static_cast<uint8_t>(number_), static_cast<uint8_t>(number_ >> 8), static_cast<uint8_t>(confirmed_ != 0 && back <= 255 ? back : 0)};
    packet.insert(packet.end(), body.begin(), body.end());
    if (!ordered) {
        if (known) own_.Add(number_, std::move(*known));
        sent_.emplace_back(number_, told_);
    }
    return packet;
}

}  // namespace bc::Netcode

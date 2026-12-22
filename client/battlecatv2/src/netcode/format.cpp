#include "netcode/format.h"

#include <iterator>

namespace bc::Netcode {

namespace {

// Longest pause between two records whose difference still says how fast the soldier moves, in ms.
constexpr int64_t kRateSpan = 100;
// The largest speed kept for predictions.
constexpr int64_t kFastest = 1 << 20;
constexpr size_t kAges = 6;
constexpr size_t kSteps = 6;
constexpr uint64_t kLongestAction = 4096;
constexpr uint32_t kPosition = 24;
constexpr uint8_t kAll = 255;
constexpr uint8_t kLong = 254;
constexpr uint32_t kRoundedBits = 16;
constexpr uint32_t kGridBits = 11;

// Where each kind of value has its table entries, in the server's order.
struct Contexts {
    size_t end = 0;
    constexpr size_t Take(size_t size) { const size_t at = end; end += size; return at; }

    size_t count = Take(kNumber);
    size_t base = Take(2);
    size_t moved = Take(2);
    size_t baseChange = Take(2 * kNumber);
    size_t elapsed = Take(3 * kNumber);
    size_t sequence = Take(3 * kNumber);
    size_t whole = Take(4);
    size_t delta = Take(kNumber);
    size_t changed = Take(7 * kAges * 8);
    size_t flag = Take(8 * 8);
    size_t direction = Take(10 * 16);
    size_t longer = Take(4);
    size_t push = Take((kAges + 1) * kNumber);
    size_t speed = Take(3 * kAges * kNumber);
    size_t drift = Take(4 * kNumber);
    size_t turn = Take(kAges * kSteps * kNumber);
    size_t pitch = Take(kAges * kSteps * kNumber);
    size_t spread = Take(kAges * kSteps * kNumber);
    size_t grid = Take(6);
    size_t across = Take(3 * kAges * kSteps * kNumber);
    size_t along = Take(3 * kAges * kSteps * kNumber);
    size_t height = Take(3 * kAges * kSteps * kNumber);
    size_t health = Take(kNumber);
    size_t stance = Take(256);
    size_t buttons = Take(256);
    size_t list = Take(2 * kNumber);
    size_t kind = Take(32);
    size_t length = Take(kClasses * kNumber);
    size_t repeat = Take(kClasses * kPlaces * 5);
    size_t bytes = Take(kClasses * kPlaces * 256);
    size_t layout = Take(kClasses);
    size_t bits = Take(kClasses * kNumber);
    size_t gap = Take(kClasses * kNumber);
    size_t bit = Take(kClasses * 16);
    size_t header = Take(4);
    size_t also = Take(2);
    size_t more = Take(16);
    size_t slot = Take(32);
    size_t reference = Take(1);
    size_t same = Take(1);
    size_t wait = Take(kNumber);
    size_t group = Take(2);
    size_t groups = Take(kNumber);
};
constexpr Contexts kAt{};

const uint16_t kTable[] = {
#include "netcode/table.inc"
};
static_assert(std::size(kTable) == kAt.end, "the coding table does not match the format");

size_t Class(uint16_t index) {
    switch (index) { case 0: return 0; case 1: return 1; case 7: return 2; case 12: return 3; case 13: return 4; default: return 5; }
}

// Change per 16 ms.
int64_t Rate(int64_t change, int64_t elapsed) { return std::clamp(change * 16 / elapsed, -(int64_t{1} << 40), int64_t{1} << 40); }

size_t Age(int64_t elapsed) { return elapsed <= 20 ? 0 : elapsed <= 45 ? 1 : elapsed <= 90 ? 2 : elapsed <= 150 ? 3 : elapsed <= 250 ? 4 : 5; }

uint64_t Size(int64_t value) { return value < 0 ? 0 - static_cast<uint64_t>(value) : static_cast<uint64_t>(value); }
int64_t Magnitude(int64_t value) { return value == INT64_MIN ? INT64_MAX : value < 0 ? -value : value; }

// How large a change was, in steps of a few bits.
size_t Step(int64_t change) { return (std::min)((static_cast<size_t>(std::bit_width(Size(change))) + 2) / 3, kSteps - 1); }

// An f32 in 1/2^24, cut off towards zero. Values no soldier reaches count as 0.
int64_t Fixed(uint32_t bits) {
    const int32_t exponent = static_cast<int32_t>(bits >> 23 & 0xff);
    if (exponent == 0 || exponent > 150) return 0;
    const int64_t whole = static_cast<int64_t>(bits & 0x7fffff) | 0x800000;
    const int32_t shift = exponent - 126;
    const int64_t size = shift >= 0 ? whole << shift : shift > -24 ? whole >> -shift : 0;
    return bits >> 31 != 0 ? -size : size;
}

std::array<int64_t, 3> Fixed(const std::array<uint32_t, 3>& bits) { return {Fixed(bits[0]), Fixed(bits[1]), Fixed(bits[2])}; }

// The f32 for a value in 1/2^24, cut off towards zero.
uint32_t Float(int64_t value) {
    const uint64_t size = Size(value);
    if (size == 0) return 0;
    const uint32_t top = 63 - static_cast<uint32_t>(std::countl_zero(size));
    const uint32_t fraction = static_cast<uint32_t>(top >= 23 ? size >> (top - 23) : size << (23 - top)) & 0x7fffff;
    return (value < 0 ? 1u << 31 : 0u) | (top + 103) << 23 | fraction;
}

// Float bits as integers in the order of their values.
int64_t Ordered(uint32_t bits) { return bits >> 31 != 0 ? -1 - static_cast<int64_t>(bits & 0x7fffffff) : static_cast<int64_t>(bits); }
uint32_t Unordered(int64_t value) { return value < 0 ? static_cast<uint32_t>(~value) | 0x80000000u : static_cast<uint32_t>(value); }

int64_t ShiftLeft(int64_t value, uint32_t by) { return static_cast<int64_t>(static_cast<uint64_t>(value) << by); }

// Moves a whole multiple of 1/8192 m to the world as the server does.
uint32_t Placed(int64_t steps, uint32_t origin) {
    const uint32_t moved = Float(ShiftLeft(steps, kGridBits));
    if (origin == 0) return moved;
    // Single precision, as the server adds: a volatile sum keeps the compiler from fusing or widening it.
    volatile float sum = std::bit_cast<float>(moved) + std::bit_cast<float>(origin);
    return std::bit_cast<uint32_t>(static_cast<float>(sum));
}

int64_t Nearest(uint32_t bits, uint32_t origin, uint32_t step) { return (Fixed(bits) - Fixed(origin) + (int64_t{1} << (step - 1))) >> step; }

// The multiple of 1/8192 m that ends up at `bits`, if there is one.
std::optional<int64_t> Steps(uint32_t bits, uint32_t origin) {
    const int64_t close = Nearest(bits, origin, kGridBits);
    if (Placed(close, origin) != bits) return std::nullopt;
    return close;
}

// The directions of a keyboard, by symbol.
constexpr int32_t kDirections[9][2] = {{0, 0}, {0, 32767}, {0, -32767}, {32767, 0}, {-32767, 0}, {23170, 23170}, {-23170, 23170},
    {23170, -23170}, {-23170, -23170}};

size_t Direction(const std::array<int32_t, 4>& push) {
    for (size_t at = 0; at < 9; ++at) if (kDirections[at][0] == push[2] && kDirections[at][1] == push[3]) return at;
    return 9;
}

// The square root, cut off.
int64_t Root(int64_t value) {
    int64_t low = 0, high = 32768;
    while (high - low > 1) { const int64_t middle = (low + high) / 2; (middle * middle <= value ? low : high) = middle; }
    return low;
}

// What the parts of one packet share.
struct Shared {
    bool rounded = false;
    std::optional<int64_t> elapsed;
};

struct Coordinate { uint32_t bits; int64_t off; };

// One coordinate against where the soldier was expected.
template <typename C>
Coordinate CodeCoordinate(C& c, bool rounded, size_t grid, size_t context, uint32_t origin, int64_t expected, uint32_t before, uint32_t value) {
    if (rounded) {
        const int64_t close = (expected - Fixed(origin) + (int64_t{1} << (kRoundedBits - 1))) >> kRoundedBits;
        const int64_t off = c.Signed(context + 2 * kAges * kSteps * kNumber, Sub(Nearest(value, origin, kRoundedBits), close));
        return {Placed(ShiftLeft(Add(close, off), kRoundedBits - kGridBits), origin), ShiftLeft(off, kRoundedBits - kGridBits)};
    }
    const std::optional<int64_t> whole = Steps(value, origin);
    if (c.Bit(grid + (Steps(before, origin) ? 1 : 0), whole.has_value())) {
        const int64_t close = (expected - Fixed(origin) + (int64_t{1} << (kGridBits - 1))) >> kGridBits;
        const int64_t off = c.Signed(context, Sub(whole.value_or(0), close));
        return {Placed(Add(close, off), origin), off};
    }
    const int64_t close = Ordered(Float(expected));
    const int64_t off = c.Signed(context + kAges * kSteps * kNumber, Sub(Ordered(value), close));
    return {Unordered(Add(close, off)), off >> 5};
}

template <typename C>
Action CodeAction(C& c, LatestActions& latest, const Action& now) {
    Action action;
    action.index = static_cast<uint16_t>(c.Tree(kAt.kind, 5, now.index));
    const size_t kind = Class(action.index);
    const std::shared_ptr<const Action> before = std::move(latest[kind]);
    const size_t length = static_cast<size_t>((std::min)(c.Number(kAt.length + kind * kNumber, now.bytes.size()), kLongestAction));
    action.bytes = c.Text(kAt.repeat + kind * kPlaces * 5, kAt.bytes + kind * kPlaces * 256, before ? &before->bytes : nullptr, now.bytes, length);

    const size_t known = before ? before->bits.size() : 0;
    bool same = known == now.bits.size();
    for (size_t at = 0; same && at < known; ++at) same = before->bits[at].first == now.bits[at].first;
    std::vector<uint16_t> places;
    if (c.Bit(kAt.layout + kind, same)) {
        for (size_t at = 0; at < known; ++at) places.push_back(before->bits[at].first);
    } else {
        const size_t count = static_cast<size_t>((std::min)(c.Number(kAt.bits + kind * kNumber, now.bits.size()), kLongestAction));
        uint16_t last = 0;
        for (size_t at = 0; at < count; ++at) {
            const uint16_t place = at < now.bits.size() ? now.bits[at].first : 0;
            last = static_cast<uint16_t>(last + c.Number(kAt.gap + kind * kNumber, static_cast<uint16_t>(place - last)));
            places.push_back(last);
        }
    }
    for (size_t at = 0; at < places.size(); ++at) {
        action.bits.emplace_back(places[at], c.Bit(kAt.bit + kind * 16 + (std::min)(at, size_t{15}), at < now.bits.size() && now.bits[at].second));
    }
    latest[kind] = std::make_shared<const Action>(action);
    return action;
}

template <typename C>
std::vector<Action> CodeList(C& c, LatestActions& latest, size_t kind, const std::vector<Action>& actions) {
    const size_t count = static_cast<size_t>((std::min)(c.Number(kAt.list + kind * kNumber, actions.size()), uint64_t{255}));
    const Action nothing;
    std::vector<Action> out;
    while (out.size() < count && !c.Spent()) out.push_back(CodeAction(c, latest, out.size() < actions.size() ? actions[out.size()] : nothing));
    return out;
}

template <typename C>
Record CodeRecord(C& c, Shared& packet, Known& known, size_t index, bool first, const Record& record) {
    const State before = known.state;
    const State& now = record.state;
    State state;

    const int64_t likely = index > 0 ? 16 : packet.elapsed.value_or(16);
    const size_t kind = index > 0 ? 2 : packet.elapsed ? 1 : 0;
    int64_t elapsed = Add(likely, c.Signed(kAt.elapsed + kind * kNumber, Sub(Sub(now.clock, before.clock), likely)));
    state.clock = Add(before.clock, elapsed);
    if (index == 0 && !first) packet.elapsed = elapsed;
    elapsed = std::clamp(elapsed, int64_t{0}, int64_t{4096});
    const size_t age = Age(elapsed);
    int64_t steps = (std::max)((elapsed * 16 + known.spacing / 2) / known.spacing, int64_t{1});
    steps = Add(steps, c.Signed(kAt.sequence + kind * kNumber, static_cast<int64_t>(now.sequence) - before.sequence - steps));
    state.sequence = static_cast<int32_t>(Add(before.sequence, steps));
    if (steps > 0 && !first) known.spacing = std::clamp((known.spacing + elapsed * 16 / steps) / 2, int64_t{16}, int64_t{1024});

    const bool whole = c.Bit(kAt.whole + (before.flags == kComplete ? 1 : 0) + (first ? 2 : 0), now.flags == kComplete && now.delta == 0);
    if (!whole) state.delta = static_cast<uint32_t>(c.Number(kAt.delta, now.delta));
    const bool changes[7] = {now.push != before.push, now.turn != before.turn, now.position != before.position, now.stance != before.stance,
        now.lean != before.lean, now.buttons != before.buttons, now.health != before.health};
    bool changed[7]{};
    const size_t moving = known.rate != std::array<int64_t, 3>{} ? 1 : 0;
    for (size_t part = 0; part < 7; ++part) {
        const size_t close = part < 3 ? moving + 2 * static_cast<size_t>(before.flags >> part & 1) + (part > 0 && changed[part - 1] ? 4 : 0) : 0;
        changed[part] = c.Bit(kAt.changed + (part * kAges + age) * 8 + close, changes[part]);
    }
    if (whole) {
        state.flags = kComplete;
    } else {
        for (size_t bit = 0; bit < 8; ++bit) {
            const bool named = bit < 6 ? changed[bit] : bit == 7 && changed[6];
            const size_t close = (named ? 1 : 0) + 2 * static_cast<size_t>(before.flags >> bit & 1) + (steps > 1 ? 4 : 0);
            if (c.Bit(kAt.flag + bit * 8 + close, (now.flags >> bit & 1) != 0)) state.flags |= static_cast<uint8_t>(1u << bit);
        }
    }

    state.push = before.push;
    if (changed[0]) {
        const size_t was = Direction(before.push);
        const size_t way = c.Tree(kAt.direction + was * 16, 4, static_cast<uint32_t>(Direction(now.push)));
        if (way < 9) {
            state.push[2] = kDirections[way][0];
            state.push[3] = kDirections[way][1];
        } else {
            const bool second = c.Bit(kAt.longer + (Magnitude(before.push[3]) > Magnitude(before.push[2]) ? 1 : 0), Magnitude(now.push[3]) > Magnitude(now.push[2]));
            const size_t shorter = second ? 2 : 3, longer = second ? 3 : 2;
            state.push[shorter] = Add32(before.push[shorter], static_cast<int32_t>(c.Signed(kAt.push + age * kNumber, static_cast<int64_t>(now.push[shorter]) - before.push[shorter])));
            const bool side = c.Bit(kAt.longer + 2 + (before.push[longer] < 0 ? 1 : 0), now.push[longer] < 0);
            const int64_t square = static_cast<int64_t>(state.push[shorter]) * state.push[shorter];
            int64_t size = Root((std::max)(int64_t{32767} * 32767 - square, int64_t{0}));
            size = Add(size, c.Signed(kAt.push + kAges * kNumber, Magnitude(now.push[longer]) - size));
            state.push[longer] = static_cast<int32_t>(side ? Sub(0, size) : size);
        }
        const int64_t ways[2] = {state.push[2], state.push[3]};
        int64_t speed = 0;
        if (way != 0) {
            const int64_t along = now.push[0] * ways[0] + now.push[1] * ways[1];
            const size_t turned = way == was ? 0 : was == 0 ? 1 : 2;
            const int64_t measured = (along + (along < 0 ? -16383 : 16383)) / 32767;
            speed = std::clamp(Add(known.speed, c.Signed(kAt.speed + (turned * kAges + age) * kNumber, measured - known.speed)), -kFastest, kFastest);
            known.speed = speed;
        }
        for (size_t part = 0; part < 2; ++part) {
            const int64_t expected = speed * ways[part] / 32767;
            state.push[part] = static_cast<int32_t>(Add(expected, c.Signed(kAt.drift + (part + (speed == 0 ? 2 : 0)) * kNumber, now.push[part] - expected)));
        }
    }

    state.turn = before.turn;
    int64_t swing = 0;
    if (changed[1]) {
        const int64_t turned = c.Signed(kAt.turn + (age * kSteps + Step(known.swing)) * kNumber, static_cast<int16_t>(static_cast<uint16_t>(Sub32(now.turn[0], before.turn[0]))));
        state.turn[0] = Add32(before.turn[0], static_cast<int32_t>(turned)) & 0xffff;
        const int64_t raised = c.Signed(kAt.pitch + (age * kSteps + Step(turned)) * kNumber, static_cast<int64_t>(now.turn[1]) - before.turn[1]);
        state.turn[1] = Add32(state.turn[1], static_cast<int32_t>(raised));
        const int64_t spread = c.Signed(kAt.spread + (age * kSteps + Step(known.spread)) * kNumber, static_cast<int64_t>(now.turn[2]) - before.turn[2]);
        state.turn[2] = Add32(state.turn[2], static_cast<int32_t>(spread));
        known.spread = spread;
        swing = (std::max)(Magnitude(turned), Magnitude(raised));
    }
    known.swing = swing;

    state.position = before.position;
    const std::array<int64_t, 3> was = Fixed(before.position);
    if (changed[2]) {
        std::array<int64_t, 3> expected{};
        for (size_t axis = 0; axis < 3; ++axis) expected[axis] = was[axis] + known.rate[axis] * elapsed / 16;
        const int64_t speed = (std::max)(Magnitude(known.rate[0]), Magnitude(known.rate[2])) >> 14;
        const Coordinate x = CodeCoordinate(c, packet.rounded, kAt.grid, kAt.across + (age * kSteps + Step(speed)) * kNumber, known.origin[0], expected[0], before.position[0], now.position[0]);
        const Coordinate z = CodeCoordinate(c, packet.rounded, kAt.grid + 2, kAt.along + (age * kSteps + Step(x.off)) * kNumber, known.origin[2], expected[2], before.position[2], now.position[2]);
        const Coordinate y = CodeCoordinate(c, packet.rounded, kAt.grid + 4, kAt.height + (age * kSteps + Step(known.rate[1] >> 12)) * kNumber, known.origin[1], expected[1], before.position[1], now.position[1]);
        state.position = {x.bits, y.bits, z.bits};
    }
    if (elapsed > 0) {
        const std::array<int64_t, 3> here = Fixed(state.position);
        for (size_t axis = 0; axis < 3; ++axis) known.rate[axis] = first ? 0 : Rate(here[axis] - was[axis], elapsed);
        if (index > 0) known.measured = true;
    }

    state.lean = before.lean;
    if (changed[4]) for (size_t axis = 0; axis < 3; ++axis) state.lean[axis] = static_cast<uint32_t>(c.Raw(32, now.lean[axis]));
    state.health = before.health;
    if (changed[6]) state.health = Add32(before.health, static_cast<int32_t>(c.Signed(kAt.health, static_cast<int64_t>(now.health) - before.health)));
    state.stance = changed[3] ? static_cast<uint8_t>(c.Tree(kAt.stance, 8, now.stance)) : before.stance;
    state.buttons = changed[5] ? static_cast<uint8_t>(c.Tree(kAt.buttons, 8, now.buttons)) : before.buttons;

    Record out;
    if ((state.flags & kActions) != 0) out.actions = CodeList(c, known.actions, whole ? 1 : 0, record.actions);
    known.state = state;
    out.state = state;
    return out;
}

template <typename C>
Message CodeMessage(C& c, Shared& packet, const std::optional<Known>& reference, const Message& message, Known& known) {
    known = reference.value_or(Known{});
    const size_t count = static_cast<size_t>((std::min)(c.Number(kAt.count, message.records.size()), uint64_t{255}));
    const size_t alone = reference ? 0 : 1;
    const bool changed = c.Bit(kAt.base + alone, message.base != known.base);
    if (!reference) {
        if (changed) known.base = c.Signed(kAt.baseChange, message.base);
        known.state.clock = known.base;
        known.spacing = 256;
    }
    known.first = !reference;
    known.measured = false;
    if (c.Bit(kAt.moved + alone, message.origin != known.origin)) {
        for (size_t axis = 0; axis < 3; ++axis) known.origin[axis] = static_cast<uint32_t>(c.Raw(32, message.origin[axis]));
    }
    Message out{known.base, known.origin, {}};
    const Record nothing;
    for (size_t index = 0; index < count && !c.Spent(); ++index) {
        Record record = CodeRecord(c, packet, known, index, !reference && index == 0, index < message.records.size() ? message.records[index] : nothing);
        if (index == 0 && changed && reference) {
            // Bots count from their first record.
            known.base = Add(record.state.clock, c.Signed(kAt.baseChange + kNumber, Sub(message.base, record.state.clock)));
            out.base = known.base;
        }
        out.records.push_back(std::move(record));
    }
    return out;
}

template <typename C>
std::optional<Received> CodeReceived(C& c, const std::optional<Received>& now) {
    if (!c.Bit(kAt.header, now.has_value())) return std::nullopt;
    Received out;
    out.newest = static_cast<uint16_t>(c.Raw(16, now ? now->newest : 0));
    if (c.Bit(kAt.header + 1, now && now->runs.size() == 1 && now->runs[0] == kAll)) { out.runs = {kAll}; return out; }
    while (out.runs.size() < 1024) {
        const uint8_t run = static_cast<uint8_t>(c.Raw(8, now && out.runs.size() < now->runs.size() ? now->runs[out.runs.size()] : kAll));
        out.runs.push_back(run);
        if (run == kAll) break;
    }
    return out;
}

template <typename C>
Group ReadGroupFrom(C& c) {
    Group group;
    group.slot = static_cast<uint8_t>(c.Tree(kAt.slot, 5, 0));
    group.entity = static_cast<uint32_t>(c.Raw(32, 0));
    group.epoch = static_cast<uint32_t>(c.Raw(kPosition, 0));
    group.wait = static_cast<uint32_t>(c.Raw(kPosition, 0));
    group.number = static_cast<uint32_t>(c.Raw(kPosition, 0));
    if (c.Even(false)) group.health = static_cast<int32_t>(c.Signed(kAt.health, 0));
    LatestActions latest;
    group.actions = CodeList(c, latest, 0, {});
    return group;
}

template <typename C>
std::optional<Downlink> ReadDownlinkFrom(C& c, bool rounded, const References& references) {
    Downlink out;
    out.received = CodeReceived(c, std::nullopt);
    if (c.Bit(kAt.header + 2, false)) {
        Acknowledgement acknowledgement;
        acknowledgement.sequence = static_cast<uint16_t>(c.Raw(16, 0));
        if (c.Bit(kAt.also, false)) {
            const uint32_t epoch = static_cast<uint32_t>(c.Raw(kPosition, 0));
            acknowledgement.about = {epoch, static_cast<uint32_t>(c.Raw(32, 0))};
        }
        out.acknowledgement = acknowledgement;
    }
    while (c.Bit(kAt.also + 1, false) && out.groups.size() < 256 && !c.Spent()) out.groups.push_back(ReadGroupFrom(c));

    Shared shared{rounded, std::nullopt};
    while (c.Bit(kAt.more + (std::min)(out.parts.size(), size_t{15}), false)) {
        if (out.parts.size() >= 256) return std::nullopt;
        Part part;
        part.slot = static_cast<uint8_t>(c.Tree(kAt.slot, 5, 0));
        std::optional<Known> reference = references(part.slot);
        if (c.Bit(kAt.reference, false)) {
            if (!reference) return std::nullopt;
            part.entity = reference->entity;
            part.seed = reference->seed;
            part.epoch = c.Bit(kAt.same, false) ? reference->epoch : static_cast<uint32_t>(c.Raw(kPosition, 0));
            part.wait = reference->wait + static_cast<uint32_t>(c.Number(kAt.wait, 0));
            part.grouped = c.Bit(kAt.group, false);
            part.groups = reference->groups + static_cast<uint32_t>(c.Number(kAt.groups, 0)) + (part.grouped ? 1 : 0);
        } else {
            reference.reset();
            part.entity = static_cast<uint32_t>(c.Raw(32, 0));
            part.seed = static_cast<int32_t>(static_cast<uint32_t>(c.Raw(32, 0)));
            part.epoch = static_cast<uint32_t>(c.Raw(kPosition, 0));
            part.wait = static_cast<uint32_t>(c.Raw(kPosition, 0));
            part.grouped = c.Even(false);
            part.groups = static_cast<uint32_t>(c.Raw(kPosition, 0));
        }
        if (part.grouped) part.hurt = c.Bit(kAt.group + 1, false);
        Known known;
        part.message = CodeMessage(c, shared, reference, {}, known);
        known.entity = part.entity;
        known.seed = part.seed;
        known.epoch = part.epoch;
        known.wait = part.wait;
        known.groups = part.groups;
        out.parts.emplace_back(std::move(part), std::move(known));
    }
    if (!c.Complete()) return std::nullopt;
    return out;
}

template <typename C>
Bytes WriteUplinkTo(C c, const std::optional<Received>& received, const Message* message, const std::optional<Known>& reference, std::optional<Known>& known) {
    CodeReceived(c, received);
    if (c.Bit(kAt.header + 3, message != nullptr)) {
        c.Bit(kAt.reference, reference.has_value());
        Shared shared;
        CodeMessage(c, shared, reference, *message, known.emplace());
    }
    return c.Finish();
}

}  // namespace

void State::Fill(const State& before) {
    if ((flags & 1) == 0) push = before.push;
    if ((flags & 2) == 0) turn = before.turn;
    if ((flags & 4) == 0) position = before.position;
    if ((flags & 16) == 0) lean = before.lean;
    if ((flags & kHealth) == 0) health = before.health;
    if ((flags & 8) == 0) stance = before.stance;
    if ((flags & 32) == 0) buttons = before.buttons;
}

size_t History::After(uint32_t packet) const {
    return static_cast<size_t>(std::partition_point(entries_.begin(), entries_.end(), [&](const auto& entry) { return entry.first <= packet; }) - entries_.begin());
}

void History::Add(uint32_t packet, Known known) {
    Lost(packet);
    entries_.emplace_back(packet, std::move(known));
    while (entries_.size() > 512) entries_.pop_front();
}

void History::Lost(uint32_t packet) {
    const size_t after = After(packet);
    if (after > 0 && entries_[after - 1].first == packet) entries_.erase(entries_.begin() + static_cast<ptrdiff_t>(after - 1));
}

void History::Forget(uint32_t newest) {
    const size_t known = After(newest);
    if (known > 2) entries_.erase(entries_.begin(), entries_.begin() + static_cast<ptrdiff_t>(known - 2));
}

std::optional<Known> History::Reference(uint32_t newest) const {
    const size_t after = After(newest);
    if (after == 0) return std::nullopt;
    Known known = entries_[after - 1].second;
    if (after > 1 && !known.first) {
        const Known& before = entries_[after - 2].second;
        const int64_t elapsed = Sub(known.state.clock, before.state.clock);
        if (elapsed > 0 && elapsed <= kRateSpan) {
            if (!known.measured) {
                const auto here = Fixed(known.state.position), there = Fixed(before.state.position);
                for (size_t axis = 0; axis < 3; ++axis) known.rate[axis] = Rate(here[axis] - there[axis], elapsed);
            }
            known.swing = static_cast<int64_t>(static_cast<int16_t>(static_cast<uint16_t>(Sub32(known.state.turn[0], before.state.turn[0])))) * 16 / elapsed;
            known.spread = static_cast<int64_t>(known.state.turn[2]) - before.state.turn[2];
        }
    }
    return known;
}

const uint16_t* Table() { return kTable; }

std::optional<Downlink> ReadDownlink(std::span<const uint8_t> body, bool compact, bool rounded, const References& references) {
    if (compact) { Reader c(kTable, body); return ReadDownlinkFrom(c, rounded, references); }
    PlainReader c(body);
    return ReadDownlinkFrom(c, rounded, references);
}

std::optional<Group> ReadGroup(std::span<const uint8_t> body, bool compact) {
    if (compact) {
        Reader c(kTable, body);
        Group group = ReadGroupFrom(c);
        return c.Complete() ? std::optional(std::move(group)) : std::nullopt;
    }
    PlainReader c(body);
    Group group = ReadGroupFrom(c);
    return c.Complete() ? std::optional(std::move(group)) : std::nullopt;
}

Bytes WriteUplink(bool compact, const std::optional<Received>& received, const Message* message, const std::optional<Known>& reference, std::optional<Known>& known) {
    return compact ? WriteUplinkTo(Writer(kTable), received, message, reference, known) : WriteUplinkTo(PlainWriter(), received, message, reference, known);
}

void Window::Arrive(uint32_t number) {
    if (number > newest_) {
        for (uint32_t missing = (std::min)(number - newest_, kReach) - 1; missing > 0; --missing) arrived_.push_front(false);
        arrived_.push_front(true);
        if (arrived_.size() > kReach) arrived_.resize(kReach);
        newest_ = number;
    } else if (newest_ - number < arrived_.size()) {
        arrived_[newest_ - number] = true;
    }
}

Received Window::Report(uint32_t known) const {
    Received out{static_cast<uint16_t>(newest_), {}};
    bool arrived = true;
    uint32_t length = 0;
    const size_t end = (std::min)(arrived_.size(), static_cast<size_t>(newest_ - (std::min)(known, newest_)));
    for (size_t at = 1; at < end; ++at) {
        if (arrived_[at] != arrived) {
            for (; length >= kLong; length -= kLong) out.runs.push_back(kLong);
            out.runs.push_back(static_cast<uint8_t>(length));
            arrived = arrived_[at];
            length = 0;
        }
        ++length;
    }
    out.runs.push_back(kAll);
    return out;
}

bool Arrived(const Bytes& runs, uint32_t back) {
    if (back == 0) return true;
    uint32_t left = back - 1;
    bool arrived = true;
    for (const uint8_t run : runs) {
        if (run == kAll || left < run) return arrived;
        left -= run;
        if (run != kLong) arrived = !arrived;
    }
    return arrived;
}

void Passed::Add(int32_t sequence, bool counts) {
    if (newest_) {
        const int32_t step = Sub32(sequence, *newest_);
        before_ = step >= 64 || step <= 0 ? 0 : before_ << step | static_cast<uint64_t>(counts_) << (step - 1);
    }
    newest_ = sequence;
    counts_ = counts;
}

bool Passed::Has(int32_t sequence) const {
    if (!newest_) return false;
    const int64_t back = static_cast<int64_t>(*newest_) - sequence;
    return back == 0 ? counts_ : back >= 1 && back <= 64 && (before_ >> (back - 1) & 1) != 0;
}

void NativeWriter::Varint(uint64_t value) {
    for (; value > 0x7f; value >>= 7) Byte(static_cast<uint8_t>(value | 0x80));
    Byte(static_cast<uint8_t>(value));
}

void NativeWriter::Fixed32(uint32_t value) { for (int shift = 0; shift < 32; shift += 8) Byte(static_cast<uint8_t>(value >> shift)); }

void NativeWriter::Boolean(bool value) {
    if (boolBit_ >= 8) {
        boolByte_ = bytes.size();
        Byte(value ? 1 : 0);
        boolBit_ = 1;
        return;
    }
    if (value) bytes[boolByte_] |= static_cast<uint8_t>(1u << boolBit_);
    ++boolBit_;
}

void NativeWriter::Write(int64_t base, const State& state, const std::vector<Action>& actions, uint8_t last) {
    Byte(state.flags);
    Varint(static_cast<uint32_t>(static_cast<uint32_t>(state.sequence) << 1 | 1));
    Varint(state.delta);
    Int(static_cast<int32_t>(Sub(state.clock, base)));
    if ((state.flags & 1) != 0) for (const int32_t value : state.push) Int(value);
    if ((state.flags & 2) != 0) {
        Byte(static_cast<uint8_t>(state.turn[0]));
        Byte(static_cast<uint8_t>(state.turn[0] >> 8));
        Int(state.turn[1]);
        Varint(static_cast<uint32_t>(state.turn[2]));
    }
    if ((state.flags & 4) != 0) for (const uint32_t value : state.position) Fixed32(value);
    if ((state.flags & 16) != 0) for (const uint32_t value : state.lean) Fixed32(value);
    if ((state.flags & kHealth) != 0) Int(state.health);
    if ((state.flags & 8) != 0) Byte(state.stance);
    if ((state.flags & 32) != 0) Byte(state.buttons);
    if ((state.flags & kActions) != 0) {
        if (actions.size() == 1 && actions[0].index == kWholeList) {
            Append(actions[0].bytes);
        } else {
            Byte(static_cast<uint8_t>(actions.size()));
            for (const Action& action : actions) {
                Varint(action.index);
                size_t at = 0;
                for (const auto& [place, value] : action.bits) {
                    const size_t end = std::clamp(static_cast<size_t>(place), at, action.bytes.size());
                    bytes.insert(bytes.end(), action.bytes.begin() + static_cast<ptrdiff_t>(at), action.bytes.begin() + static_cast<ptrdiff_t>(end));
                    at = end;
                    Boolean(value);
                }
                bytes.insert(bytes.end(), action.bytes.begin() + static_cast<ptrdiff_t>(at), action.bytes.end());
            }
        }
    }
    Byte(last);
}

void NativeWriter::Finish(uint16_t opcode, Bytes& out) const {
    NativeWriter head;
    head.Varint(opcode);
    const size_t length = head.bytes.size() + bytes.size();
    NativeWriter size;
    size.Varint(static_cast<uint64_t>(length) << 1);
    out.insert(out.end(), size.bytes.begin(), size.bytes.end());
    out.insert(out.end(), head.bytes.begin(), head.bytes.end());
    out.insert(out.end(), bytes.begin(), bytes.end());
}

uint8_t NativeReader::Byte() {
    if (at_ >= data_.size()) { ok_ = false; return 0; }
    return data_[at_++];
}

uint64_t NativeReader::Varint() {
    uint64_t value = 0;
    for (uint32_t shift = 0; shift < 64; shift += 7) {
        const uint8_t byte = Byte();
        value |= static_cast<uint64_t>(byte & 0x7f) << shift;
        if ((byte & 0x80) == 0) return value;
    }
    ok_ = false;
    return value;
}

uint32_t NativeReader::Fixed32() {
    uint32_t value = 0;
    for (int shift = 0; shift < 32; shift += 8) value |= static_cast<uint32_t>(Byte()) << shift;
    return value;
}

std::span<const uint8_t> NativeReader::Take(size_t count) {
    if (count > left()) { ok_ = false; return {}; }
    at_ += count;
    return data_.subspan(at_ - count, count);
}

State NativeReader::Head(int64_t base) {
    State state;
    state.flags = Byte();
    const uint32_t sequence = static_cast<uint32_t>(Varint());
    if ((sequence & 1) == 0) ok_ = false;
    state.sequence = static_cast<int32_t>(sequence >> 1);
    state.delta = static_cast<uint32_t>(Varint());
    state.clock = Add(base, Int());
    if ((state.flags & 1) != 0) for (int32_t& value : state.push) value = Int();
    if ((state.flags & 2) != 0) {
        const uint8_t low = Byte();
        state.turn[0] = low | Byte() << 8;
        state.turn[1] = Int();
        state.turn[2] = static_cast<int32_t>(static_cast<uint32_t>(Varint()));
    }
    if ((state.flags & 4) != 0) for (uint32_t& value : state.position) value = Fixed32();
    if ((state.flags & 16) != 0) for (uint32_t& value : state.lean) value = Fixed32();
    if ((state.flags & kHealth) != 0) state.health = Int();
    if ((state.flags & 8) != 0) state.stance = Byte();
    if ((state.flags & 32) != 0) state.buttons = Byte();
    return state;
}

std::optional<Message> ReadBatch(std::span<const uint8_t> body) {
    NativeReader r(body);
    Message out;
    out.base = r.Long();
    for (int left = r.Byte(); left-- > 0 && r.ok();) {
        Record record;
        record.state = r.Head(out.base);
        if ((record.state.flags & kActions) != 0) {
            // The server knows where actions end; here only the last record's list is known to reach to the end.
            const auto list = r.Take(left == 0 && r.left() > 0 ? r.left() - 1 : 1);
            if (left != 0 && (list.empty() || list[0] != 0)) return std::nullopt;
            record.actions.push_back({kWholeList, Bytes(list.begin(), list.end()), {}});
        }
        r.Byte();
        out.records.push_back(std::move(record));
    }
    if (!r.ok() || r.left() != 0 || out.records.empty()) return std::nullopt;
    return out;
}

}  // namespace bc::Netcode

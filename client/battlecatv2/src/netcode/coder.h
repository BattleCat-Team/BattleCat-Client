// Reading and writing of movement packets. Mirrors BattleCat-Server's wire::compact::coder: both sides must compute
// exactly the same, so all arithmetic is on integers and wraps around.
#pragma once
#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace bc::Netcode {

using Bytes = std::vector<uint8_t>;

constexpr int64_t Add(int64_t a, int64_t b) { return static_cast<int64_t>(static_cast<uint64_t>(a) + static_cast<uint64_t>(b)); }
constexpr int64_t Sub(int64_t a, int64_t b) { return static_cast<int64_t>(static_cast<uint64_t>(a) - static_cast<uint64_t>(b)); }
constexpr int32_t Add32(int32_t a, int32_t b) { return static_cast<int32_t>(static_cast<uint32_t>(a) + static_cast<uint32_t>(b)); }
constexpr int32_t Sub32(int32_t a, int32_t b) { return static_cast<int32_t>(static_cast<uint32_t>(a) - static_cast<uint32_t>(b)); }

// Table entries one Number or Signed uses.
constexpr size_t kNumber = 192;
// How many bytes of an action have their own table entries.
constexpr size_t kPlaces = 48;

// The shared description of the format: every call takes the value to write, and returns the value written or read.
template <typename Self>
class Coder {
public:
    uint64_t Raw(uint32_t count, uint64_t value) {
        uint64_t read = 0;
        for (uint32_t at = count; at-- > 0;) read = read << 1 | static_cast<uint64_t>(self().Even((value >> at & 1) != 0));
        return read;
    }

    uint32_t Tree(size_t context, uint32_t count, uint32_t value) {
        size_t node = 1;
        for (uint32_t at = count; at-- > 0;) node = node << 1 | static_cast<size_t>(self().Bit(context + node, (value >> at & 1) != 0));
        return static_cast<uint32_t>(node) - (1u << count);
    }

    uint64_t Number(size_t context, uint64_t value) {
        const uint32_t length = (std::min)(self().Tree(context, 6, 64 - static_cast<uint32_t>(std::countl_zero(value))), 63u);
        if (length < 2) return length;
        uint64_t read = 1;
        const uint32_t modelled = (std::min)(length - 1, 2u);
        size_t node = 1;
        for (uint32_t step = 0; step < modelled; ++step) {
            bool bit = (value >> (length - 2 - step) & 1) != 0;
            bit = length < 32 ? self().Bit(context + 64 + 4 * static_cast<size_t>(length) + node, bit) : self().Even(bit);
            node = node << 1 | static_cast<size_t>(bit);
            read = read << 1 | static_cast<uint64_t>(bit);
        }
        const uint32_t rest = length - 1 - modelled;
        return read << rest | self().Raw(rest, value & ((uint64_t{1} << rest) - 1));
    }

    int64_t Signed(size_t context, int64_t value) {
        const uint64_t coded = self().Number(context, static_cast<uint64_t>(value) << 1 ^ static_cast<uint64_t>(value >> 63));
        return static_cast<int64_t>(coded >> 1 ^ (0 - (coded & 1)));
    }

    Bytes Text(size_t same, size_t other, const Bytes* before, const Bytes& now, size_t length) {
        Bytes out;
        out.reserve(length);
        size_t run = 0;
        for (size_t at = 0; at < length; ++at) {
            const uint8_t byte = at < now.size() ? now[at] : 0;
            const size_t place = (std::min)(at, kPlaces - 1);
            if (before != nullptr && at < before->size()) {
                const uint8_t guess = (*before)[at];
                if (self().Bit(same + place * 5 + run, byte == guess)) {
                    run = (std::min)(run + 1, size_t{4});
                    out.push_back(guess);
                    continue;
                }
                run = 0;
            }
            out.push_back(static_cast<uint8_t>(self().Tree(other + place * 256, 8, byte)));
        }
        return out;
    }

private:
    Self& self() { return static_cast<Self&>(*this); }
};

constexpr uint32_t Split(uint32_t low, uint32_t high, uint32_t probability) {
    return low + static_cast<uint32_t>(static_cast<uint64_t>(high - low) * probability >> 16);
}

// Arithmetic coding with the fixed probabilities of `table`.
class Writer : public Coder<Writer> {
public:
    explicit Writer(const uint16_t* table) : table_(table) {}

    bool Bit(size_t context, bool bit) { return Code(table_[context], bit); }
    bool Even(bool bit) { return Code(1u << 15, bit); }
    bool Spent() const { return false; }

    // The shortest ending: the reader continues with zero bytes past the end.
    Bytes Finish() {
        for (uint32_t kept = 0; kept <= 4; ++kept) {
            const uint32_t mask = kept == 0 ? 0 : UINT32_MAX << (32 - 8 * kept);
            uint64_t value = low_;
            if ((low_ & ~mask) != 0) {
                if (kept == 0) continue;
                value = static_cast<uint64_t>(low_ & mask) + (static_cast<uint32_t>(~mask) + uint64_t{1});
            }
            if (value > UINT32_MAX || value < low_ || value > high_) continue;
            for (uint32_t at = 0; at < kept; ++at) out_.push_back(static_cast<uint8_t>(value >> (24 - 8 * at)));
            break;
        }
        return std::move(out_);
    }

private:
    bool Code(uint32_t probability, bool bit) {
        const uint32_t middle = Split(low_, high_, probability);
        if (bit) high_ = middle; else low_ = middle + 1;
        while (((low_ ^ high_) & 0xff000000u) == 0) {
            out_.push_back(static_cast<uint8_t>(high_ >> 24));
            low_ <<= 8;
            high_ = high_ << 8 | 0xff;
        }
        return bit;
    }

    const uint16_t* table_;
    uint32_t low_ = 0;
    uint32_t high_ = UINT32_MAX;
    Bytes out_;
};

class Reader : public Coder<Reader> {
public:
    Reader(const uint16_t* table, std::span<const uint8_t> input) : table_(table), input_(input) {
        for (int at = 0; at < 4; ++at) Shift();
    }

    bool Bit(size_t context, bool) { return Code(table_[context]); }
    bool Even(bool) { return Code(1u << 15); }
    // Whether reading is past the end, so that what is read means nothing.
    bool Spent() const { return at_ > input_.size() + 4; }
    // Whether reading stopped where a writer would have.
    bool Complete() const { return at_ >= input_.size() && at_ <= input_.size() + 4; }

private:
    void Shift() {
        value_ = value_ << 8 | (at_ < input_.size() ? input_[at_] : 0u);
        ++at_;
    }

    bool Code(uint32_t probability) {
        const uint32_t middle = Split(low_, high_, probability);
        const bool bit = value_ <= middle;
        if (bit) high_ = middle; else low_ = middle + 1;
        while (((low_ ^ high_) & 0xff000000u) == 0) {
            low_ <<= 8;
            high_ = high_ << 8 | 0xff;
            Shift();
        }
        return bit;
    }

    const uint16_t* table_;
    std::span<const uint8_t> input_;
    size_t at_ = 0;
    uint32_t low_ = 0;
    uint32_t high_ = UINT32_MAX;
    uint32_t value_ = 0;
};

// The same values in whole bytes, for servers with the compact format switched off.
class PlainWriter : public Coder<PlainWriter> {
public:
    bool Bit(size_t, bool bit) { return Even(bit); }
    bool Even(bool bit) { out_.push_back(bit ? 1 : 0); return bit; }
    bool Spent() const { return false; }
    uint64_t Raw(uint32_t count, uint64_t value) {
        for (uint32_t at = 0; at < (count + 7) / 8; ++at) out_.push_back(static_cast<uint8_t>(value >> (8 * at)));
        return value;
    }
    uint32_t Tree(size_t, uint32_t count, uint32_t value) { return static_cast<uint32_t>(Raw(count, value)); }
    uint64_t Number(size_t, uint64_t value) {
        uint64_t rest = value;
        for (; rest > 0x7f; rest >>= 7) out_.push_back(static_cast<uint8_t>(rest | 0x80));
        out_.push_back(static_cast<uint8_t>(rest));
        return value;
    }
    Bytes Text(size_t, size_t, const Bytes*, const Bytes& now, size_t) {
        out_.insert(out_.end(), now.begin(), now.end());
        return now;
    }
    Bytes Finish() { return std::move(out_); }

private:
    Bytes out_;
};

class PlainReader : public Coder<PlainReader> {
public:
    explicit PlainReader(std::span<const uint8_t> input) : input_(input) {}

    bool Bit(size_t, bool) { return Byte() != 0; }
    bool Even(bool) { return Byte() != 0; }
    bool Spent() const { return at_ > input_.size(); }
    bool Complete() const { return at_ == input_.size(); }
    uint64_t Raw(uint32_t count, uint64_t) {
        uint64_t value = 0;
        for (uint32_t at = 0; at < (count + 7) / 8; ++at) value |= static_cast<uint64_t>(Byte()) << (8 * at);
        return count < 64 ? value & ((uint64_t{1} << count) - 1) : value;
    }
    uint32_t Tree(size_t, uint32_t count, uint32_t) { return static_cast<uint32_t>(Raw(count, 0)); }
    uint64_t Number(size_t, uint64_t) {
        uint64_t value = 0;
        for (uint32_t shift = 0; shift < 64; shift += 7) {
            const uint8_t byte = Byte();
            value |= static_cast<uint64_t>(byte & 0x7f) << shift;
            if ((byte & 0x80) == 0) break;
        }
        return value;
    }
    Bytes Text(size_t, size_t, const Bytes*, const Bytes&, size_t length) {
        Bytes out(length);
        for (uint8_t& byte : out) byte = Byte();
        return out;
    }

private:
    uint8_t Byte() {
        const uint8_t byte = at_ < input_.size() ? input_[at_] : 0;
        ++at_;
        return byte;
    }

    std::span<const uint8_t> input_;
    size_t at_ = 0;
};

}  // namespace bc::Netcode

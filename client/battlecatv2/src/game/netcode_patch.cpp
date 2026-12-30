#include "game/netcode_patch.h"
#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>
#include "crc/bootstrap.h"
#include "crc/memory.h"
#include "hook/protected.h"
#include "log/logger.h"
#include "netcode/viewer.h"
#include "str/str.h"

namespace bc::Game {

namespace {

// Season 3 (main_1963)
constexpr uint32_t kGatherInputRecordsRva = 0xF7EEA0;   // sub_7FF72BFCEEA0
constexpr uint32_t kBuildStream4BatchRva = 0xFA0740;    // sub_7FF72BFF0740
constexpr uint32_t kStreamImplSendRva = 0x2CE7C0;       // harbour::keel::Stream::Impl::send
constexpr uint32_t kStreamImplOnReceiveRva = 0x242BB0;  // harbour::keel::Stream::Impl::onStreamReceive
constexpr uint32_t kConnectionOnSendRva = 0x23DA30;     // harbour::keel::Connection::Impl::onStreamSend

constexpr std::array<uint8_t, 12> kGatherSig{0x48, 0x89, 0x5c, 0x24, 0x20, 0x55, 0x56, 0x57, 0x41, 0x55, 0x41, 0x56};
constexpr std::array<uint8_t, 12> kBuildS4Sig{0x48, 0x8b, 0xc4, 0x48, 0x89, 0x70, 0x20, 0x55, 0x41, 0x56, 0x41, 0x57};
constexpr std::array<uint8_t, 12> kSendSig{0x40, 0x55, 0x53, 0x56, 0x57, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48};
constexpr std::array<uint8_t, 12> kRecvSig{0x48, 0x89, 0x5c, 0x24, 0x08, 0x57, 0x48, 0x83, 0xec, 0x60, 0x48, 0x8b};

constexpr std::array<uint8_t, 12> kOnSendSig{0x48, 0x89, 0x5c, 0x24, 0x18, 0x48, 0x89, 0x74, 0x24, 0x20, 0x55, 0x57};

constexpr uint64_t kStream1Id = 0x101;  // Handshake stream (PoW + join)
constexpr uint64_t kStream2Id = 0x201;  // S2C runtime events
constexpr uint64_t kStream3Id = 0x301;  // C2S reliable runtime events
constexpr uint64_t kStream4Id = 0x401;  // C2S input batches (reliable in BattleCat)
constexpr uint64_t kPacketStreamId = 0x525;  // Movement and input packets in datagrams, both ways
constexpr uint8_t kPowBcz4Tag = 0x42;     // Advertises BCZ4 support in PoW solution tag
constexpr uint8_t kPowPacketsTag = 0x43;  // Advertises BCZ4 and movement packets
constexpr size_t kStreamIdOffset = 280;   // Stream::Impl::getId() -> *(uint64_t*)(this + 280)
constexpr size_t kConnectionOffset = 424; // The connection's mutex, the same for all its streams
constexpr uint64_t kStatusOk = 0x0001002d42308040;  // What the game's own sends and receives report
constexpr uint64_t kPacketContext = 0x4243504b54;   // Marks our own sends on the packet stream
constexpr size_t kLargestDatagram = 1100;

constexpr uint8_t kInputBatchOpcode = 2;

constexpr uint8_t kMagic[4] = {'B', 'C', 'Z', '4'};
constexpr size_t kMaxChunk = 32767;
constexpr size_t kDictSize = 65536;
constexpr size_t kHashBits = 12;
constexpr size_t kHashSize = 1u << kHashBits;
constexpr size_t kMinMatch = 4;

inline uint32_t ReadU32LE(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

inline uint16_t ReadU16LE(const uint8_t* p) {
    uint16_t v;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

inline void AppendU16LE(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
}

inline size_t Hash4(const uint8_t* buf, size_t pos) {
    const uint32_t v = ReadU32LE(buf + pos);
    return static_cast<size_t>((v * 2654435761u) >> (32 - kHashBits));
}

// Mirrors BattleCat-Server's wire::lz4::StreamEncoder.
class Lz4StreamEncoder {
public:
    Lz4StreamEncoder() {
        window_.reserve(kDictSize + kMaxChunk);
        table_.fill(0);
    }

    bool headerSent = false;

    void Encode(const uint8_t* data, size_t len, std::vector<uint8_t>& out) {
        if (!headerSent) {
            out.insert(out.end(), kMagic, kMagic + 4);
            headerSent = true;
        }
        size_t off = 0;
        while (off < len) {
            const size_t chunkLen = (std::min)(len - off, kMaxChunk);
            EncodeChunk(data + off, chunkLen, out);
            off += chunkLen;
        }
    }

    // A message for the server's own use between the data, uncompressed: an empty chunk, its length and the message.
    void Control(const std::vector<uint8_t>& message, std::vector<uint8_t>& out) {
        Encode(nullptr, 0, out);
        AppendU16LE(out, 0);
        AppendU16LE(out, static_cast<uint16_t>(message.size()));
        out.insert(out.end(), message.begin(), message.end());
    }

private:
    void EncodeChunk(const uint8_t* chunk, size_t chunkLen, std::vector<uint8_t>& out) {
        const size_t start = window_.size();
        window_.insert(window_.end(), chunk, chunk + chunkLen);
        const size_t end = window_.size();
        comp_.clear();

        const bool useLz4 = chunkLen >= 16 && CompressBlock(start, end) && (comp_.size() + 2 < chunkLen);
        if (useLz4) {
            AppendU16LE(out, static_cast<uint16_t>(0x8000u | chunkLen));
            AppendU16LE(out, static_cast<uint16_t>(comp_.size()));
            out.insert(out.end(), comp_.begin(), comp_.end());
        } else {
            AppendU16LE(out, static_cast<uint16_t>(chunkLen));
            out.insert(out.end(), chunk, chunk + chunkLen);
        }

        if (window_.size() > kDictSize) {
            const size_t drop = window_.size() - kDictSize;
            window_.erase(window_.begin(), window_.begin() + static_cast<ptrdiff_t>(drop));
            base_ += drop;
        }
    }

    bool CompressBlock(size_t start, size_t end) {
        const size_t mflimit = end > 12 ? end - 12 : 0;
        const size_t matchLimit = end > 5 ? end - 5 : 0;
        size_t anchor = start;
        size_t ip = start;
        const uint8_t* w = window_.data();

        while (ip <= mflimit) {
            const size_t h = Hash4(w, ip);
            const size_t absIp = base_ + ip;
            const size_t candPlus1 = table_[h];
            table_[h] = absIp + 1;

            if (candPlus1 == 0) {
                ++ip;
                continue;
            }
            const size_t candAbs = candPlus1 - 1;
            const size_t dist = absIp >= candAbs ? absIp - candAbs : 0;
            if (dist == 0 || dist > 65535 || candAbs < base_) {
                ++ip;
                continue;
            }
            const size_t cand = candAbs - base_;
            if (ReadU32LE(w + cand) != ReadU32LE(w + ip)) {
                ++ip;
                continue;
            }

            size_t matchLen = kMinMatch;
            while (ip + matchLen < matchLimit && w[cand + matchLen] == w[ip + matchLen]) {
                ++matchLen;
            }

            const size_t litLen = ip - anchor;
            const uint8_t litCode = static_cast<uint8_t>((std::min)(litLen, size_t{15}));
            const uint8_t mlCode = static_cast<uint8_t>((std::min)(matchLen - kMinMatch, size_t{15}));
            comp_.push_back(static_cast<uint8_t>((litCode << 4) | mlCode));
            if (litLen >= 15) {
                size_t rem = litLen - 15;
                while (rem >= 255) { comp_.push_back(255); rem -= 255; }
                comp_.push_back(static_cast<uint8_t>(rem));
            }
            comp_.insert(comp_.end(), w + anchor, w + ip);
            AppendU16LE(comp_, static_cast<uint16_t>(dist));
            if (matchLen - kMinMatch >= 15) {
                size_t rem = matchLen - kMinMatch - 15;
                while (rem >= 255) { comp_.push_back(255); rem -= 255; }
                comp_.push_back(static_cast<uint8_t>(rem));
            }

            ip += matchLen;
            anchor = ip;
            if (ip <= mflimit) {
                const size_t hPrev = Hash4(w, ip - 2);
                table_[hPrev] = (base_ + ip - 2) + 1;
            }
        }

        const size_t litLen = end - anchor;
        const uint8_t litCode = static_cast<uint8_t>((std::min)(litLen, size_t{15}));
        comp_.push_back(static_cast<uint8_t>(litCode << 4));
        if (litLen >= 15) {
            size_t rem = litLen - 15;
            while (rem >= 255) { comp_.push_back(255); rem -= 255; }
            comp_.push_back(static_cast<uint8_t>(rem));
        }
        comp_.insert(comp_.end(), w + anchor, w + end);
        return comp_.size() <= kMaxChunk;
    }

    std::vector<uint8_t> window_;
    std::vector<uint8_t> comp_;
    size_t base_ = 0;
    std::array<size_t, kHashSize> table_{};
};

// Mirrors BattleCat-Server's wire::lz4::StreamDecoder.
class Lz4StreamDecoder {
public:
    enum class Mode { Probing, Lz4, Raw };
    Mode mode = Mode::Probing;

    // Calls `control` with each control message, when `out` has all the data before it.
    template <typename Control>
    bool PushAndDecode(const uint8_t* data, size_t len, std::vector<uint8_t>& out, Control control) {
        size_t pos = 0;
        if (mode == Mode::Probing) {
            while (pos < len && probe_.size() < 4) {
                probe_.push_back(data[pos++]);
                if (probe_.back() != kMagic[probe_.size() - 1]) {
                    mode = Mode::Raw;
                    out.insert(out.end(), probe_.begin(), probe_.end());
                    probe_.clear();
                    break;
                }
            }
            if (mode == Mode::Probing && probe_.size() == 4) {
                mode = Mode::Lz4;
                probe_.clear();
            }
        }
        if (mode == Mode::Raw) {
            if (pos < len) {
                out.insert(out.end(), data + pos, data + len);
            }
            return true;
        }
        if (mode == Mode::Probing) {
            return true;
        }
        if (inPos_ != 0) {
            inBuf_.erase(inBuf_.begin(), inBuf_.begin() + static_cast<ptrdiff_t>(inPos_));
            inPos_ = 0;
        }
        if (pos < len) {
            inBuf_.insert(inBuf_.end(), data + pos, data + len);
        }
        return DecodeLoop(out, control);
    }

private:
    template <typename Control>
    bool DecodeLoop(std::vector<uint8_t>& out, Control control) {
        while (true) {
            const size_t avail = inBuf_.size() - inPos_;
            if (avail < 2) break;
            const uint16_t header = ReadU16LE(inBuf_.data() + inPos_);
            const bool compressed = (header & 0x8000u) != 0;
            const size_t rawLen = header & 0x7FFFu;
            if (rawLen == 0) {
                if (compressed) return false;
                if (avail < 4) break;
                const size_t size = ReadU16LE(inBuf_.data() + inPos_ + 2);
                if (avail < 4 + size) break;
                control(std::span<const uint8_t>(inBuf_.data() + inPos_ + 4, size));
                inPos_ += 4 + size;
                continue;
            }

            if (compressed) {
                if (avail < 4) break;
                const size_t compLen = ReadU16LE(inBuf_.data() + inPos_ + 2);
                if (compLen == 0 || compLen > kMaxChunk) return false;
                if (avail < 4 + compLen) break;
                const size_t outStart = out.size();
                if (!DecompressBlock(inBuf_.data() + inPos_ + 4, compLen, rawLen, out)) {
                    return false;
                }
                AppendDict(out.data() + outStart, out.size() - outStart);
                inPos_ += 4 + compLen;
            } else {
                if (avail < 2 + rawLen) break;
                const uint8_t* raw = inBuf_.data() + inPos_ + 2;
                out.insert(out.end(), raw, raw + rawLen);
                AppendDict(raw, rawLen);
                inPos_ += 2 + rawLen;
            }
        }
        return true;
    }

    bool DecompressBlock(const uint8_t* src, size_t srcLen, size_t rawLen, std::vector<uint8_t>& out) {
        const size_t startLen = out.size();
        const size_t targetLen = startLen + rawLen;
        out.reserve(targetLen);
        size_t ip = 0;

        while (ip < srcLen) {
            const uint8_t token = src[ip++];
            size_t litLen = token >> 4;
            if (litLen == 15) {
                while (true) {
                    if (ip >= srcLen) return false;
                    const uint8_t extra = src[ip++];
                    litLen += extra;
                    if (extra != 255) break;
                }
            }
            if (ip + litLen > srcLen || out.size() + litLen > targetLen) return false;
            out.insert(out.end(), src + ip, src + ip + litLen);
            ip += litLen;

            if (ip == srcLen) break;

            if (ip + 2 > srcLen) return false;
            const size_t offset = ReadU16LE(src + ip);
            ip += 2;
            if (offset == 0) return false;

            size_t matchLen = (token & 0x0Fu) + kMinMatch;
            if ((token & 0x0Fu) == 15) {
                while (true) {
                    if (ip >= srcLen) return false;
                    const uint8_t extra = src[ip++];
                    matchLen += extra;
                    if (extra != 255) break;
                }
            }
            if (out.size() + matchLen > targetLen) return false;

            const size_t produced = out.size() - startLen;
            if (offset > produced + dict_.size()) return false;
            for (size_t i = 0; i < matchLen; ++i) {
                const size_t curProduced = out.size() - startLen;
                const uint8_t b = (offset <= curProduced)
                    ? out[out.size() - offset]
                    : dict_[dict_.size() - (offset - curProduced)];
                out.push_back(b);
            }
        }
        return out.size() == targetLen;
    }

    void AppendDict(const uint8_t* data, size_t len) {
        if (len >= kDictSize) {
            dict_.assign(data + (len - kDictSize), data + len);
        } else {
            dict_.insert(dict_.end(), data, data + len);
            if (dict_.size() > kDictSize) {
                const size_t drop = dict_.size() - kDictSize;
                dict_.erase(dict_.begin(), dict_.begin() + static_cast<ptrdiff_t>(drop));
            }
        }
    }

    std::vector<uint8_t> probe_;
    std::vector<uint8_t> inBuf_;
    size_t inPos_ = 0;
    std::vector<uint8_t> dict_;
};

using GatherInputRecordsFn = int(__fastcall*)(int64_t a1, int64_t a2, char a3, int64_t* a4);
using BuildStream4BatchFn = void(__fastcall*)(int64_t a1, int64_t a2, int64_t a3);
using StreamImplSendFn = uint64_t*(__fastcall*)(void* streamImpl, uint64_t* outStatus, uint64_t* span, uint64_t a4);
using StreamImplOnReceiveFn = int64_t(__fastcall*)(int64_t a1, uint64_t* a2);
using ConnectionOnSendFn = int64_t(__fastcall*)(uint64_t* event);

GatherInputRecordsFn g_origGatherInputRecords = nullptr;
BuildStream4BatchFn g_origBuildStream4Batch = nullptr;
StreamImplSendFn g_origStreamImplSend = nullptr;
StreamImplOnReceiveFn g_origStreamImplOnReceive = nullptr;
ConnectionOnSendFn g_origConnectionOnSend = nullptr;

// What this patch keeps for one Keel connection.
struct Connection {
    Lz4StreamDecoder decoder;
    std::unordered_map<uint64_t, Lz4StreamEncoder> encoders;
    // Present if the server uses movement packets.
    std::optional<Netcode::Viewer> viewer;
    uintptr_t events = 0;   // Stream 2's Stream::Impl
    uintptr_t packets = 0;  // The packet stream's Stream::Impl
    std::vector<uint8_t> received;  // The start of a message on stream 2 whose rest has not arrived
    std::vector<uint8_t> unsent;    // The start of a message on stream 4 whose rest the game has not sent
};

// Guards everything below. Never held while calling the game.
std::mutex g_mutex;
std::unordered_map<uintptr_t, std::unique_ptr<Connection>> g_connections;
// Keeps our C2S buffers alive across async Keel QUIC transmission until onStreamSend completes.
class BufferPool {
public:
    std::vector<uint8_t>& Keep(std::vector<uint8_t>&& data) {
        auto& buffer = buffers_[next_];
        next_ = (next_ + 1) % buffers_.size();
        buffer = std::move(data);
        return buffer;
    }

private:
    std::array<std::vector<uint8_t>, 512> buffers_;
    size_t next_ = 0;
};
// Stream data can be needed again until it is acknowledged, so the many packets have their own pool.
BufferPool g_streamBuffers;
BufferPool g_packetBuffers;

uint64_t StreamId(uintptr_t streamImpl) { return *reinterpret_cast<const uint64_t*>(streamImpl + kStreamIdOffset); }
uintptr_t ConnectionKey(uintptr_t streamImpl) { return *reinterpret_cast<const uintptr_t*>(streamImpl + kConnectionOffset); }

uint64_t NowMs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

// The length of the message `data` starts with, including its own length in front. 0 if that has not arrived.
size_t MessageLength(const uint8_t* data, size_t len) {
    uint64_t value = 0;
    for (size_t at = 0; at < len && at < 9; ++at) {
        value |= static_cast<uint64_t>(data[at] & 0x7F) << (7 * at);
        if ((data[at] & 0x80) == 0) return at + 1 + static_cast<size_t>(value >> 1);
    }
    return 0;
}

// How much of `data` is whole messages.
size_t WholeMessages(const std::vector<uint8_t>& data) {
    size_t at = 0;
    while (at < data.size()) {
        const size_t length = MessageLength(data.data() + at, data.size() - at);
        if (length == 0 || length > data.size() - at) break;
        at += length;
    }
    return at;
}

// #6a: Stream 4 is reliable QUIC in BattleCat; mark gathered records as already-sent-reliably
// so Snowdrop never retransmits them on Stream 4 or promotes duplicates onto Stream 3.
int __fastcall HookGatherInputRecords(int64_t a1, int64_t a2, char a3, int64_t* a4) {
    const int ret = g_origGatherInputRecords(a1, a2, a3, a4);
    if (a4 != nullptr) {
        const auto* records = reinterpret_cast<const uintptr_t*>(a4[0]);
        const uint32_t count = static_cast<uint32_t>(a4[1]) & 0x7FFFFFFFu;
        if (records != nullptr && count <= 256) {
            for (uint32_t i = 0; i < count; ++i) {
                if (records[i] != 0) {
                    *reinterpret_cast<uint8_t*>(records[i] + 205) = 1;
                }
            }
        }
    }
    return ret;
}

// #6b: Immediately mark records sent on reliable Stream 4 as receipted locally so delta compression
// always references the previous record (delta = 1) and the server can omit inputReceipt (opcode 4).
void __fastcall HookBuildStream4Batch(int64_t a1, int64_t a2, int64_t a3) {
    g_origBuildStream4Batch(a1, a2, a3);
    if (a2 != 0) {
        const uintptr_t base = static_cast<uintptr_t>(a2);
        const uint32_t ringCount = *reinterpret_cast<const uint32_t*>(base + 27104 + 68);
        const uintptr_t tracker = base + 27184;
        const uintptr_t entries = *reinterpret_cast<const uintptr_t*>(tracker + 16);
        const uint32_t cap = *reinterpret_cast<const uint32_t*>(tracker + 24);
        const uint32_t head = *reinterpret_cast<const uint32_t*>(tracker + 36);
        if (entries != 0 && cap > 0 && ringCount > 0 && ringCount <= cap) {
            for (uint32_t i = 0; i < ringCount; ++i) {
                const uint32_t slot = (head + i) % cap;
                *reinterpret_cast<uint8_t*>(entries + 56ULL * slot + 48) = 1;
            }
            *reinterpret_cast<int32_t*>(tracker + 72) = static_cast<int32_t>(ringCount) - 1;
        }
    }
}

// Takes a control message from stream 2: first what the server uses, then the movement that is not in datagrams.
void ReceiveControl(Connection& connection, std::span<const uint8_t> message, uint64_t now, std::vector<uint8_t>& out) {
    if (!connection.viewer) {
        if (message.size() < 2 || message[0] != Netcode::kVersion) {
            Log::Message(Log::Level::Error, "Netcode", "%s", BC_XOR("The server's movement packets have an unknown version").c_str());
            return;
        }
        const uint8_t flags = message[1];
        connection.viewer.emplace(Netcode::Features{(flags & 1) != 0, (flags & 2) != 0, (flags & 4) != 0, (flags & 8) != 0});
        Log::Message(Log::Level::Info, "Netcode", BC_XOR("Movement packets: movement %d, input %d, compact %d, rounded %d").c_str(),
            flags & 1, flags >> 1 & 1, flags >> 2 & 1, flags >> 3 & 1);
    } else if (!message.empty() && message[0] == 0) {
        connection.viewer->Control(message.subspan(1), now, out);
    } else if (!message.empty() && message[0] == 1) {
        connection.viewer->Oversized(message.subspan(1), now);
    }
}

// Sends a packet of our own on the packet stream.
void SendPacket(uintptr_t streamImpl, const std::vector<uint8_t>& packet) {
    uint64_t status = 0;
    uint64_t span[4]{reinterpret_cast<uint64_t>(packet.data()), packet.size(), 0, 0};
    g_origStreamImplSend(reinterpret_cast<void*>(streamImpl), &status, span, kPacketContext);
}

// Gives the game messages as if they came on stream 2.
int64_t Deliver(uintptr_t events, const std::vector<uint8_t>& messages) {
    if (messages.empty()) return 0;
    uint64_t event[8]{events, kStatusOk, reinterpret_cast<uint64_t>(messages.data()), messages.size(), messages.size()};
    return g_origStreamImplOnReceive(0, event);
}

// #8a: Decompress S2C Stream 2 (0x201) if the server starts it with b"BCZ4"; otherwise pass through raw.
// Movement that comes in datagrams joins it here, between two messages.
int64_t __fastcall HookStreamImplOnReceive(int64_t a1, uint64_t* a2) {
    if (a2 == nullptr || a2[0] == 0) {
        return g_origStreamImplOnReceive(a1, a2);
    }
    const uintptr_t streamImpl = static_cast<uintptr_t>(a2[0]);
    const uint64_t streamId = StreamId(streamImpl);
    if (streamId != kStream2Id && streamId != kPacketStreamId) {
        return g_origStreamImplOnReceive(a1, a2);
    }
    const uintptr_t key = ConnectionKey(streamImpl);
    const int16_t statusHi = static_cast<int16_t>(a2[1] >> 48);
    if (statusHi <= 0) {
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            const auto found = g_connections.find(key);
            if (found != g_connections.end()) {
                if (streamId == kStream2Id) g_connections.erase(found);
                else found->second->packets = 0;
            }
        }
        return g_origStreamImplOnReceive(a1, a2);
    }

    const auto* data = reinterpret_cast<const uint8_t*>(a2[2]);
    const size_t len = static_cast<size_t>(a2[4]);
    if (data == nullptr || len == 0) {
        return g_origStreamImplOnReceive(a1, a2);
    }

    const uint64_t now = NowMs();
    std::vector<uint8_t> decoded;
    const std::vector<uint8_t>* answer = nullptr;
    uintptr_t events = 0;
    uintptr_t packets = 0;
    bool opened = false;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_connections.size() > 16 && !g_connections.contains(key)) {
            g_connections.clear();
        }
        auto& slot = g_connections[key];
        if (!slot) slot = std::make_unique<Connection>();
        Connection& connection = *slot;

        if (streamId == kPacketStreamId) {
            connection.packets = streamImpl;
            // The byte that opens the stream comes on the stream itself.
            opened = len == 1;
            if (!opened && connection.viewer && connection.events != 0) {
                connection.viewer->Datagram(std::span<const uint8_t>(data, len), now, decoded);
                for (const auto& stale : connection.viewer->TakeStale()) {
                    static std::atomic<uint32_t> lines{0};
                    if (lines++ >= 50) break;
                    Log::Message(Log::Level::Warn, "Movement", BC_XOR("Soldier %u: packets only bring old records: %d, have %d").c_str(),
                        stale.entity, stale.sequence, stale.newest);
                }
            }
        } else {
            connection.events = streamImpl;
            decoded.swap(connection.received);
            const bool ok = connection.decoder.PushAndDecode(data, len, decoded,
                [&](std::span<const uint8_t> message) { ReceiveControl(connection, message, now, decoded); });
            if (!ok) {
                Log::Message(Log::Level::Error, "Netcode", "%s", BC_XOR("BCZ4 S2C decompression failed").c_str());
            }
            if (connection.viewer) {
                const size_t whole = WholeMessages(decoded);
                connection.received.assign(decoded.begin() + static_cast<ptrdiff_t>(whole), decoded.end());
                decoded.resize(whole);
                connection.viewer->Flush(now, decoded);
            }
        }
        if (!opened && connection.viewer && connection.packets != 0) {
            if (std::optional<std::vector<uint8_t>> packet = connection.viewer->Answer(now)) {
                answer = &g_packetBuffers.Keep(std::move(*packet));
            }
        }
        events = connection.events;
        packets = connection.packets;
    }
    if (opened) return g_origStreamImplOnReceive(a1, a2);
    if (answer != nullptr) SendPacket(packets, *answer);
    return Deliver(events, decoded);
}

// Our own packets need no completion: the game never saw them.
int64_t __fastcall HookConnectionOnSend(uint64_t* event) {
    if (event != nullptr && event[0] != 0 && event[4] == kPacketContext && StreamId(static_cast<uintptr_t>(event[0])) == kPacketStreamId) {
        return 0;
    }
    return g_origConnectionOnSend(event);
}

// Turns what the game sends on stream 4 into packets: `datagrams`, and `ordered` for the stream itself. Without packets
// for input it goes on the stream as it is, but the acknowledgements still need to know it.
void PackInput(Connection& connection, const uint8_t* data, size_t len, uint64_t now, std::vector<uint8_t>& ordered,
    std::vector<const std::vector<uint8_t>*>& datagrams) {
    std::vector<uint8_t>& pending = connection.unsent;
    pending.insert(pending.end(), data, data + len);
    Lz4StreamEncoder& encoder = connection.encoders[kStream4Id];
    const size_t whole = WholeMessages(pending);
    for (size_t at = 0; at < whole;) {
        const size_t length = MessageLength(pending.data() + at, pending.size() - at);
        const std::span<const uint8_t> message(pending.data() + at, length);
        at += length;
        size_t head = 1;
        while ((message[head - 1] & 0x80) != 0) ++head;

        std::optional<std::vector<uint8_t>> packet;
        bool inOrder = false;
        if (head < length && message[head] == kInputBatchOpcode) {
            if (std::optional<Netcode::Message> batch = Netcode::ReadBatch(message.subspan(head + 1))) {
                packet = connection.viewer->Input(std::move(*batch), now, inOrder);
            }
            if (!packet && connection.viewer->features().input) {
                static bool logged = false;
                if (!logged) Log::Message(Log::Level::Warn, "Netcode", "%s", BC_XOR("An input batch does not fit in a packet").c_str());
                logged = true;
            }
        }
        if (!packet) {
            encoder.Encode(message.data(), message.size(), ordered);
        } else if (inOrder || connection.packets == 0 || packet->size() > kLargestDatagram) {
            encoder.Control(*packet, ordered);
        } else {
            datagrams.push_back(&g_packetBuffers.Keep(std::move(*packet)));
        }
    }
    pending.erase(pending.begin(), pending.begin() + static_cast<ptrdiff_t>(whole));
}

// #8b: Advertise BCZ4 and movement packets in the Stream 1 PoW solution tag for backward-compatible negotiation,
// compress C2S Streams 3 & 4 (0x301, 0x401) when the server enabled BCZ4 on Stream 2, and send input as packets.
uint64_t* __fastcall HookStreamImplSend(void* streamImpl, uint64_t* outStatus, uint64_t* span, uint64_t a4) {
    if (streamImpl == nullptr || span == nullptr || span[0] == 0 || span[1] == 0) {
        return g_origStreamImplSend(streamImpl, outStatus, span, a4);
    }
    const uintptr_t implAddr = reinterpret_cast<uintptr_t>(streamImpl);
    const uint64_t streamId = StreamId(implAddr);
    const auto* srcPtr = reinterpret_cast<const uint8_t*>(span[0]);
    const size_t srcLen = static_cast<size_t>(span[1]);
    uint64_t modSpan[4]{};
    std::memcpy(modSpan, span, sizeof(modSpan));

    if (streamId == kStream1Id) {
        // PoW solution frame: [varint(len<<1), opcode=1, tag=0, sol_len, sol...]
        if (srcLen >= 4 && srcLen < 64 && (srcPtr[0] & 0x81) == 0 && static_cast<size_t>(srcPtr[0] >> 1) == srcLen - 1 &&
            srcPtr[1] == 0x01 && srcPtr[2] == 0x00) {
            std::lock_guard<std::mutex> lock(g_mutex);
            // A new connection.
            g_connections.erase(ConnectionKey(implAddr));
            auto& buffer = g_streamBuffers.Keep(std::vector<uint8_t>(srcPtr, srcPtr + srcLen));
            buffer[2] = g_origConnectionOnSend != nullptr ? kPowPacketsTag : kPowBcz4Tag;
            modSpan[0] = reinterpret_cast<uint64_t>(buffer.data());
        }
        return g_origStreamImplSend(streamImpl, outStatus, modSpan, a4);
    }
    if (streamId != kStream3Id && streamId != kStream4Id) {
        return g_origStreamImplSend(streamImpl, outStatus, span, a4);
    }

    std::vector<const std::vector<uint8_t>*> datagrams;
    uintptr_t packets = 0;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        const auto found = g_connections.find(ConnectionKey(implAddr));
        if (found != g_connections.end() && found->second->decoder.mode == Lz4StreamDecoder::Mode::Lz4) {
            Connection& connection = *found->second;
            std::vector<uint8_t> wire;
            if (streamId == kStream4Id && connection.viewer) {
                packets = connection.packets;
                PackInput(connection, srcPtr, srcLen, NowMs(), wire, datagrams);
            } else {
                connection.encoders[streamId].Encode(srcPtr, srcLen, wire);
            }
            modSpan[1] = static_cast<uint64_t>(wire.size());
            if (!wire.empty()) modSpan[0] = reinterpret_cast<uint64_t>(g_streamBuffers.Keep(std::move(wire)).data());
        }
    }
    for (const std::vector<uint8_t>* packet : datagrams) SendPacket(packets, *packet);
    if (modSpan[1] != 0) return g_origStreamImplSend(streamImpl, outStatus, modSpan, a4);
    // Nothing is left for stream 4. The game holds its buffer until it hears that it was sent.
    uint64_t event[8]{implAddr, kStatusOk, 0, 0, a4, 0, 1};
    g_origConnectionOnSend(event);
    *outStatus = kStatusOk;
    return outStatus;
}

bool MatchesSig(Crc::SafeMemoryAccess& memory, uint32_t rva, const std::array<uint8_t, 12>& expected) {
    std::array<uint8_t, 12> actual{};
    return memory.Read(rva, actual.data(), actual.size()) && actual == expected;
}

}  // namespace

void InstallNetcodePatch() {
    if (Crc::g_imageBase == 0 || Crc::g_repatch == nullptr) {
        Log::Message(Log::Level::Warn, "Netcode", "%s", BC_XOR("Netcode patch skipped: tamper protection is not ready").c_str());
        return;
    }
    const uintptr_t base = Crc::g_imageBase;
    Crc::SafeMemoryAccess memory(base);

    if (MatchesSig(memory, kGatherInputRecordsRva, kGatherSig) && MatchesSig(memory, kBuildStream4BatchRva, kBuildS4Sig)) {
        const bool okGather = Hooking::InstallProtected(
            reinterpret_cast<GatherInputRecordsFn>(base + kGatherInputRecordsRva),
            &HookGatherInputRecords,
            &g_origGatherInputRecords);
        const bool okBuild = Hooking::InstallProtected(
            reinterpret_cast<BuildStream4BatchFn>(base + kBuildStream4BatchRva),
            &HookBuildStream4Batch,
            &g_origBuildStream4Batch);
        if (okGather && okBuild) {
            Log::Message(Log::Level::Info, "Netcode", "%s", BC_XOR("Input deduplication & instant-receipt patch active").c_str());
        } else {
            Log::Message(Log::Level::Warn, "Netcode", "%s", BC_XOR("Could not install input deduplication hooks").c_str());
        }
    } else {
        Log::Message(Log::Level::Warn, "Netcode", "%s", BC_XOR("Input deduplication patch not available for this game version").c_str());
    }

    if (MatchesSig(memory, kStreamImplSendRva, kSendSig) && MatchesSig(memory, kStreamImplOnReceiveRva, kRecvSig)) {
        // Without it this client says it has no movement packets.
        if (!MatchesSig(memory, kConnectionOnSendRva, kOnSendSig) ||
            !Hooking::InstallProtected(
                reinterpret_cast<ConnectionOnSendFn>(base + kConnectionOnSendRva),
                &HookConnectionOnSend,
                &g_origConnectionOnSend)) {
            g_origConnectionOnSend = nullptr;
            Log::Message(Log::Level::Warn, "Netcode", "%s", BC_XOR("Could not install the movement packet hook").c_str());
        }
        const bool okRecv = Hooking::InstallProtected(
            reinterpret_cast<StreamImplOnReceiveFn>(base + kStreamImplOnReceiveRva),
            &HookStreamImplOnReceive,
            &g_origStreamImplOnReceive);
        const bool okSend = Hooking::InstallProtected(
            reinterpret_cast<StreamImplSendFn>(base + kStreamImplSendRva),
            &HookStreamImplSend,
            &g_origStreamImplSend);
        if (okRecv && okSend) {
            Log::Message(Log::Level::Info, "Netcode", "%s", BC_XOR("BCZ4 stream compression hooks active").c_str());
        } else {
            Log::Message(Log::Level::Warn, "Netcode", "%s", BC_XOR("Could not install BCZ4 stream compression hooks").c_str());
        }
    } else {
        Log::Message(Log::Level::Warn, "Netcode", "%s", BC_XOR("BCZ4 stream compression not available for this game version").c_str());
    }
}

}  // namespace bc::Game

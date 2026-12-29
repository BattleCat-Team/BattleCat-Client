#include "game/map_document.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <string_view>

namespace bc::Game {

namespace {

constexpr std::array<uint8_t, 4> kMagic{0xff, 'B', 'V', '2'};
constexpr uint32_t kVersion = 4;
constexpr uint32_t kMaxCount = 0x1000000;
// Words of each object type but nodes.
constexpr std::array<uint32_t, 14> kTypeWords{0, 1, 2, 1, 1, 4, 4, 3, 3, 2, 2, 4, 4, 4};

class Reader {
public:
    explicit Reader(std::span<const uint8_t> bytes) : m_bytes(bytes) {}

    // The two low bits of the first byte tell the length.
    template <typename Byte, typename Half, typename Word>
    uint32_t Number() {
        if (m_at >= m_bytes.size()) return Fail();
        switch (m_bytes[m_at] & 3) {
            case 0: return static_cast<uint32_t>(Take<Byte>() >> 2);
            case 1: return static_cast<uint32_t>(Take<Half>() >> 2);
            case 2: return static_cast<uint32_t>(Take<Word>() >> 2);
            default: ++m_at; return Take<uint32_t>();
        }
    }
    uint32_t Count() { return Number<uint8_t, uint16_t, uint32_t>(); }
    uint32_t Value() { return Number<int8_t, int16_t, int32_t>(); }

    std::span<const uint8_t> Bytes(size_t count) {
        if (count > Left()) { Fail(); return {}; }
        m_at += count;
        return m_bytes.subspan(m_at - count, count);
    }
    size_t Left() const { return m_bytes.size() - m_at; }
    bool Failed() const { return m_failed; }

private:
    uint32_t Fail() { m_failed = true; m_at = m_bytes.size(); return 0; }

    template <typename T>
    T Take() {
        T value{};
        if (sizeof(T) > Left()) { Fail(); return value; }
        std::memcpy(&value, m_bytes.data() + m_at, sizeof(T));
        m_at += sizeof(T);
        return value;
    }

    std::span<const uint8_t> m_bytes;
    size_t m_at = 0;
    bool m_failed = false;
};

void Append(std::vector<uint8_t>& bytes, uint32_t value, size_t size) {
    for (size_t i = 0; i < size; ++i) bytes.push_back(static_cast<uint8_t>(value >> 8 * i));
}

void WriteCount(std::vector<uint8_t>& bytes, uint32_t count) {
    if (count < 1u << 6) Append(bytes, count << 2, 1);
    else if (count < 1u << 14) Append(bytes, count << 2 | 1, 2);
    else if (count < 1u << 30) Append(bytes, count << 2 | 2, 4);
    else { bytes.push_back(3); Append(bytes, count, 4); }
}

}  // namespace

void MapDocument::WriteWord(std::vector<uint8_t>& bytes, uint32_t word) {
    const auto value = static_cast<int32_t>(word);
    const auto fits = [value](int bits) { return value >= -(1 << (bits - 1)) && value < 1 << (bits - 1); };
    if (fits(6)) Append(bytes, word << 2, 1);
    else if (fits(14)) Append(bytes, word << 2 | 1, 2);
    else if (fits(30)) Append(bytes, word << 2 | 2, 4);
    else { bytes.push_back(3); Append(bytes, word, 4); }
}

bool MapDocument::Read(std::span<const uint8_t> bytes, MapDocument& document) {
    document = {};
    if (bytes.size() < kMagic.size() || !std::equal(kMagic.begin(), kMagic.end(), bytes.begin())) return false;
    Reader reader(bytes.subspan(kMagic.size()));
    const uint32_t version = reader.Count();
    const uint32_t textCount = reader.Count();
    const uint32_t objectCount = reader.Count();
    document.sharedObjects = reader.Count();
    const uint32_t wordCount = reader.Count();
    document.root = reader.Value();
    // Every text, object and word takes at least one byte.
    if (reader.Failed() || version != kVersion || std::max({textCount, objectCount, wordCount}) > std::min<size_t>(kMaxCount, reader.Left())) {
        return false;
    }

    std::vector<uint32_t> lengths(textCount);
    for (uint32_t& length : lengths) length = reader.Count();
    document.texts.reserve(textCount);
    for (const uint32_t length : lengths) {
        const auto text = reader.Bytes(static_cast<size_t>(length >> 1) + 1);
        if (reader.Failed()) return false;
        document.texts.push_back({std::string(text.begin(), text.end() - 1), (length & 1) != 0});
    }

    std::vector<uint32_t> words(wordCount);
    for (uint32_t& word : words) word = reader.Value();
    document.objects.reserve(objectCount);
    size_t used = 0;
    for (uint32_t i = 0; i < objectCount; ++i) {
        const uint32_t tag = reader.Count();
        const uint32_t type = tag >> 1;
        if (reader.Failed() || type >= kTypeWords.size()) return false;
        size_t size = kTypeWords[type];
        if (type == kNode) {
            if (words.size() - used < 2) return false;
            size = 2 + size_t{words[used]} + 2 * size_t{words[used + 1]};
        }
        if (words.size() - used < size) return false;
        const auto first = words.begin() + static_cast<ptrdiff_t>(used);
        document.objects.push_back({type, (tag & 1) != 0, {first, first + static_cast<ptrdiff_t>(size)}});
        used += size;
    }
    return !reader.Failed() && used == words.size() && reader.Left() == 0;
}

std::vector<uint8_t> MapDocument::Write() const {
    size_t wordCount = 0;
    for (const Object& object : objects) wordCount += object.words.size();
    std::vector<uint8_t> bytes(kMagic.begin(), kMagic.end());
    for (const size_t count : {size_t{kVersion}, texts.size(), objects.size(), size_t{sharedObjects}, wordCount}) {
        WriteCount(bytes, static_cast<uint32_t>(count));
    }
    WriteWord(bytes, root);
    for (const Text& text : texts) WriteCount(bytes, static_cast<uint32_t>(text.text.size() << 1 | (text.isKey ? 1 : 0)));
    for (const Text& text : texts) bytes.insert(bytes.end(), text.text.c_str(), text.text.c_str() + text.text.size() + 1);
    for (const Object& object : objects) {
        for (const uint32_t word : object.words) WriteWord(bytes, word);
    }
    for (const Object& object : objects) WriteCount(bytes, object.type << 1 | (object.shared ? 1 : 0));
    return bytes;
}

uint32_t MapDocument::Referenced(uint32_t value) const {
    const uint32_t object = (value >> 2) - 3;
    return (value & 3) == 3 && value >> 2 >= 3 && object < objects.size() ? object : kNoObject;
}

uint32_t MapDocument::KeyValue(std::string_view key) const {
    for (uint32_t i = 0; i < texts.size(); ++i) {
        if (texts[i].isKey && texts[i].text == key) return TextValue(i);
    }
    return UINT32_MAX;
}

uint32_t* MapDocument::FindValue(uint32_t node, uint32_t key) {
    if (node >= objects.size() || objects[node].type != kNode) return nullptr;
    std::vector<uint32_t>& words = objects[node].words;
    const auto keys = words.begin() + 2 + words[0];
    const auto found = std::find(keys, keys + words[1], key);
    return found == keys + words[1] ? nullptr : &*(found + words[1]);
}

uint32_t* MapDocument::Find(uint32_t node, std::string_view key) { return FindValue(node, KeyValue(key)); }
uint32_t* MapDocument::Find(uint32_t node, uint32_t integerKey) { return FindValue(node, IntegerValue(integerKey)); }

void MapDocument::Erase(uint32_t node, std::string_view key) {
    const uint32_t* value = Find(node, key);
    if (value == nullptr) return;
    std::vector<uint32_t>& words = objects[node].words;
    const auto at = words.begin() + (value - words.data());
    const auto keyAt = at - words[1];
    words.erase(at);
    words.erase(keyAt);
    --words[1];
}

uint32_t MapDocument::Add(Object object) {
    objects.push_back(std::move(object));
    return static_cast<uint32_t>(objects.size() - 1);
}

uint32_t MapDocument::AddText(std::string_view text) {
    texts.push_back({std::string(text), false});
    return static_cast<uint32_t>(texts.size() - 1);
}

}  // namespace bc::Game

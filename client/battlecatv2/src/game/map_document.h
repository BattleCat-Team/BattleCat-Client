#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace bc::Game {

// The game's binary documents ("BV2"), which hold among others the sections of a map. An object is either a node with
// items and keyed values or a few plain words. A value's low bits tell what the rest is: an integer, a text or an object.
struct MapDocument {
    static constexpr uint32_t kNode = 0;
    static constexpr uint32_t kUid = 11;
    static constexpr uint32_t kNoObject = UINT32_MAX;

    struct Text {
        std::string text;
        bool isKey = false;
    };
    // Words of a node: the number of items, the number of keys, the items, the keys, the keys' values.
    struct Object {
        uint32_t type = kNode;
        bool shared = false;
        std::vector<uint32_t> words;
    };

    std::vector<Text> texts;
    std::vector<Object> objects;
    uint32_t sharedObjects = 0;
    uint32_t root = 0;

    static uint32_t Reference(uint32_t object) { return (object + 3) << 2 | 3; }
    static uint32_t TextValue(uint32_t text) { return text << 3 | 2; }
    static uint32_t IntegerValue(uint32_t integer) { return integer << 2; }

    // The object a value refers to, or kNoObject.
    uint32_t Referenced(uint32_t value) const;
    // The value of `key` in a node, or null.
    uint32_t* Find(uint32_t node, std::string_view key);
    uint32_t* Find(uint32_t node, uint32_t integerKey);
    void Erase(uint32_t node, std::string_view key);
    uint32_t Add(Object object);
    uint32_t AddText(std::string_view text);

    // The same document with every object behind those it refers to. The game refuses any other order.
    MapDocument Ordered() const;

    // False unless the bytes are one whole document that the game accepts.
    static bool Read(std::span<const uint8_t> bytes, MapDocument& document);
    std::vector<uint8_t> Write() const;
    // A word as it is in a document's bytes.
    static void WriteWord(std::vector<uint8_t>& bytes, uint32_t word);

private:
    // Whether an object with `objectsBefore` others before it may hold the value.
    bool IsValid(uint32_t value, uint32_t objectsBefore) const;
    uint32_t* FindValue(uint32_t node, uint32_t key);
    uint32_t KeyValue(std::string_view key) const;
};

}

#include "game/practice_area.h"
#include <algorithm>
#include <array>
#include <bit>
#include <functional>
#include <string_view>
#include "game/map_document.h"

namespace bc::Game {

namespace {

using Uid = std::array<uint32_t, 4>;

// From a uid's two halves as the map tools write them.
constexpr Uid MakeUid(uint64_t low, uint64_t high) {
    return {static_cast<uint32_t>(low), static_cast<uint32_t>(low >> 32), static_cast<uint32_t>(high), static_cast<uint32_t>(high >> 32)};
}

constexpr Uid kPlayerBlocker = MakeUid(0x1D1A6C8965FB2E73, 0x000BA6A8651E75A3);
// What closes the entrance besides the invisible wall.
constexpr std::array kClosure{
    kPlayerBlocker,
    MakeUid(0x29E1002565FBD960, 0x0005DB16775621F6),  // fences
    MakeUid(0x29E1002565FBD960, 0x0005DB18F703BF1B),
    MakeUid(0x29E1002565FBD960, 0x0005DB175CE0D0BC),
    MakeUid(0x29E1002565FBD97A, 0x0005DB297B34D0A5),  // caution tapes
    MakeUid(0x29E1002565FBD97A, 0x0005DB2A7F2B83B5),
    MakeUid(0x29E1002565FBD97A, 0x0005DB2B4F23A7B8),
    MakeUid(0x29E1002565FBD97A, 0x0005DB2C645C802F),
};
// The sign above the entrance; its inputs only turn its lights off.
constexpr Uid kSign = MakeUid(0x1D1A6C8965FC94D3, 0x000D020C09D5D149);

// The panel in front of the Assault Course, which the new one copies.
constexpr Uid kCoursePanel = MakeUid(0x93D8B0CA6203DF11, 0x0005C74B61B4C33F);
constexpr Uid kPanel = MakeUid(0x93D8B0CA61D6F64C, 0x000AE2401A352752);
constexpr std::array<std::array<float, 4>, 3> kPanelMatrix{{
    {0.95533556f, 0.f, 0.29552001f, -751.68042f},
    {0.f, 0.99999881f, 0.f, 26.565001f},
    {-0.29552001f, 0.f, 0.95533556f, 273.17914f},
}};
// The game still has the translations of both texts. It shows the ones here only without them.
struct PanelText {
    uint32_t input;
    Uid uid;
    uint32_t version;
    std::string_view text;
};
constexpr std::array kPanelTexts{
    PanelText{102, MakeUid(0x93D8B0CA61D6F64C, 0x000AE2416D536123), 4, "Abilities & Ultras"},
    PanelText{104, MakeUid(0x93D8B0CA61D6F64C, 0x000AE242FD29CFCF), 8, "Test your skills and ultra on different bot behaviors."},
};
constexpr uint32_t kFloat4 = 5;

bool Contains(std::span<const uint8_t> section, const Uid& uid) {
    std::vector<uint8_t> bytes;
    for (const uint32_t word : uid) MapDocument::WriteWord(bytes, word);
    return std::search(section.begin(), section.end(), std::boyer_moore_horspool_searcher(bytes.begin(), bytes.end())) != section.end();
}

bool HasUid(MapDocument& map, uint32_t entity, const Uid& uid) {
    const uint32_t* value = map.Find(entity, "uid");
    const uint32_t object = value != nullptr ? map.Referenced(*value) : MapDocument::kNoObject;
    return object != MapDocument::kNoObject && map.objects[object].type == MapDocument::kUid
        && std::equal(uid.begin(), uid.end(), map.objects[object].words.begin());
}

uint32_t AddUid(MapDocument& map, const Uid& uid) {
    return MapDocument::Reference(map.Add({MapDocument::kUid, false, {uid.begin(), uid.end()}}));
}

// A copy of the node that `key` of `node` refers to, which then belongs to `node` alone.
template <typename Key>
uint32_t Detach(MapDocument& map, uint32_t node, Key key) {
    const uint32_t* value = map.Find(node, key);
    const uint32_t source = value != nullptr ? map.Referenced(*value) : MapDocument::kNoObject;
    if (source == MapDocument::kNoObject || map.objects[source].type != MapDocument::kNode) return MapDocument::kNoObject;
    const uint32_t copy = map.Add(MapDocument::Object(map.objects[source]));
    *map.Find(node, key) = MapDocument::Reference(copy);
    return copy;
}

template <typename Key>
bool Set(MapDocument& map, uint32_t node, Key key, uint32_t value) {
    uint32_t* at = map.Find(node, key);
    if (at == nullptr) return false;
    *at = value;
    return true;
}

// The panel's entity, or kNoObject when the source is not built as expected.
uint32_t AddPanel(MapDocument& map, uint32_t source) {
    const uint32_t panel = map.Add(MapDocument::Object(map.objects[source]));
    if (!Set(map, panel, "uid", AddUid(map, kPanel))) return MapDocument::kNoObject;
    const uint32_t matrix = Detach(map, panel, "matrix");
    if (matrix == MapDocument::kNoObject || map.objects[matrix].words[0] < kPanelMatrix.size()) return MapDocument::kNoObject;
    for (size_t row = 0; row < kPanelMatrix.size(); ++row) {
        std::vector<uint32_t> words;
        for (const float value : kPanelMatrix[row]) words.push_back(std::bit_cast<uint32_t>(value));
        const uint32_t added = map.Add({kFloat4, false, std::move(words)});
        map.objects[matrix].words[2 + row] = MapDocument::Reference(added);
    }
    const uint32_t inputs = Detach(map, panel, "graphInput");
    for (const PanelText& text : kPanelTexts) {
        const uint32_t node = inputs != MapDocument::kNoObject ? Detach(map, inputs, text.input) : MapDocument::kNoObject;
        if (node == MapDocument::kNoObject || !Set(map, node, "guid", AddUid(map, text.uid))
            || !Set(map, node, "lineVersion", MapDocument::IntegerValue(text.version))
            || !Set(map, node, "text", MapDocument::TextValue(map.AddText(text.text)))) {
            return MapDocument::kNoObject;
        }
    }
    return panel;
}

}  // namespace

std::vector<uint8_t> ReopenAbilityArea(std::span<const uint8_t> section) {
    if (!Contains(section, kSign) && !Contains(section, kPlayerBlocker)) return {};
    MapDocument map;
    if (!MapDocument::Read(section, map)) return {};
    const uint32_t root = map.Referenced(map.root);
    if (root == MapDocument::kNoObject || map.objects[root].type != MapDocument::kNode) return {};

    const std::vector<uint32_t> before(map.objects[root].words);
    std::vector<uint32_t> entities;
    uint32_t coursePanel = MapDocument::kNoObject;
    bool hasPanel = false;
    for (uint32_t i = 0; i < before[0]; ++i) {
        const uint32_t entity = map.Referenced(before[2 + i]);
        if (std::any_of(kClosure.begin(), kClosure.end(), [&](const Uid& uid) { return HasUid(map, entity, uid); })) continue;
        entities.push_back(before[2 + i]);
        if (HasUid(map, entity, kSign)) map.Erase(entity, "graphInput");
        if (HasUid(map, entity, kCoursePanel)) coursePanel = entity;
        hasPanel = hasPanel || HasUid(map, entity, kPanel);
    }
    if (coursePanel != MapDocument::kNoObject && !hasPanel) {
        const uint32_t panel = AddPanel(map, coursePanel);
        if (panel != MapDocument::kNoObject) entities.push_back(MapDocument::Reference(panel));
    }

    std::vector<uint32_t>& words = map.objects[root].words;
    words.assign({static_cast<uint32_t>(entities.size()), before[1]});
    words.insert(words.end(), entities.begin(), entities.end());
    words.insert(words.end(), before.begin() + 2 + before[0], before.end());
    return map.Write();
}

}  // namespace bc::Game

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

// The invisible wall in the entrance.
constexpr Uid kPlayerBlocker = MakeUid(0x1D1A6C8965FB2E73, 0x000BA6A8651E75A3);
// What else closes the entrance.
constexpr std::array kClosure{
    MakeUid(0x29E1002565FBD960, 0x0005DB16775621F6),  // a fence
    MakeUid(0x29E1002565FBD97A, 0x0005DB297B34D0A5),  // caution tapes
    MakeUid(0x29E1002565FBD97A, 0x0005DB2A7F2B83B5),
    MakeUid(0x29E1002565FBD97A, 0x0005DB2B4F23A7B8),
    MakeUid(0x29E1002565FBD97A, 0x0005DB2C645C802F),
};
// The other fence. It becomes the music of the Far Cry display at the Firing Range, whose emitter the map lost.
constexpr Uid kSpareFence = MakeUid(0x29E1002565FBD960, 0x0005DB18F703BF1B);
// The emitter of another display, which the new one copies.
constexpr Uid kDisplayEmitter = MakeUid(0x13E5CF1163E69AC7, 0x0004C5168A91B988);
// Play_Prop_Diorama_IP_01. The game lost the sound, too: see lost_sounds.h.
constexpr Uid kDisplayEvent = MakeUid(0x4D42554FB9E97E20, 0xC7958FDB077192AA);
constexpr uint32_t kGuid = 12;
// The Rabbid that leaned on the fences. The Rabbid hunt needs it, so it stands beside the planter now.
constexpr Uid kRabbid = MakeUid(0x29E1002565FBD960, 0x0005DB175CE0D0BC);
// The sign above the entrance; its inputs only turn its lights off.
constexpr Uid kSign = MakeUid(0x1D1A6C8965FC94D3, 0x000D020C09D5D149);

// The panel in front of the Assault Course, which the new one copies.
constexpr Uid kCoursePanel = MakeUid(0x93D8B0CA6203DF11, 0x0005C74B61B4C33F);
using Matrix = std::array<std::array<float, 4>, 3>;
constexpr Matrix kPanelMatrix{{
    {0.95533556f, 0.f, 0.29552001f, -751.68042f},
    {0.f, 0.99999881f, 0.f, 26.565001f},
    {-0.29552001f, 0.f, 0.95533556f, 273.17914f},
}};
constexpr Matrix kRabbidMatrix{{
    {0.95533556f, 0.f, 0.29552001f, -752.85f},
    {0.f, 1.f, 0.f, 25.13f},
    {-0.29552001f, 0.f, 0.95533556f, 275.05f},
}};
constexpr Matrix kDisplayMatrix{{
    {1.f, 0.f, 0.f, -763.232422f},
    {0.f, 1.f, 0.f, 25.945425f},
    {0.f, 0.f, 1.f, 263.284760f},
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
// Puts a prop far below the map, where nobody sees or touches it.
constexpr float kSinkBy = 60.f;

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

uint32_t AddRow(MapDocument& map, std::vector<uint32_t> row) {
    return MapDocument::Reference(map.Add({kFloat4, false, std::move(row)}));
}

bool Place(MapDocument& map, uint32_t entity, const Matrix& place) {
    const uint32_t matrix = Detach(map, entity, "matrix");
    if (matrix == MapDocument::kNoObject || map.objects[matrix].words[0] < place.size()) return false;
    for (size_t i = 0; i < place.size(); ++i) {
        std::vector<uint32_t> row;
        for (const float value : place[i]) row.push_back(std::bit_cast<uint32_t>(value));
        const uint32_t added = AddRow(map, std::move(row));
        map.objects[matrix].words[2 + i] = added;
    }
    return true;
}

void Sink(MapDocument& map, uint32_t entity) {
    const uint32_t matrix = Detach(map, entity, "matrix");
    if (matrix == MapDocument::kNoObject || map.objects[matrix].words[0] < 2) return;
    const uint32_t height = map.Referenced(map.objects[matrix].words[3]);
    if (height == MapDocument::kNoObject || map.objects[height].type != kFloat4) return;
    std::vector<uint32_t> row = map.objects[height].words;
    row[3] = std::bit_cast<uint32_t>(std::bit_cast<float>(row[3]) - kSinkBy);
    const uint32_t lowered = AddRow(map, std::move(row));
    map.objects[matrix].words[3] = lowered;
}

// Turns `entity` into the display's emitter, but for its uid. False when the source is not built as expected.
bool BecomeDisplayMusic(MapDocument& map, uint32_t entity, uint32_t source) {
    const uint32_t* uid = map.Find(entity, "uid");
    const uint32_t music = map.Add(MapDocument::Object(map.objects[source]));
    if (uid == nullptr || !Set(map, music, "uid", *uid) || !Place(map, music, kDisplayMatrix)) return false;
    const uint32_t emitter = Detach(map, music, "emitter");
    const uint32_t event = emitter != MapDocument::kNoObject ? Detach(map, emitter, "event") : MapDocument::kNoObject;
    if (event == MapDocument::kNoObject) return false;
    const uint32_t guid = MapDocument::Reference(map.Add({kGuid, false, {kDisplayEvent.begin(), kDisplayEvent.end()}}));
    if (!Set(map, event, "guid", guid)) return false;
    map.objects[entity].words = std::vector<uint32_t>(map.objects[music].words);
    return true;
}

// Turns `entity` into the area's panel, but for its uid. False when the source is not built as expected.
bool BecomePanel(MapDocument& map, uint32_t entity, uint32_t source) {
    const uint32_t* uid = map.Find(entity, "uid");
    const uint32_t panel = map.Add(MapDocument::Object(map.objects[source]));
    if (uid == nullptr || !Set(map, panel, "uid", *uid)) return false;
    if (!Place(map, panel, kPanelMatrix)) return false;
    const uint32_t inputs = Detach(map, panel, "graphInput");
    for (const PanelText& text : kPanelTexts) {
        const uint32_t node = inputs != MapDocument::kNoObject ? Detach(map, inputs, text.input) : MapDocument::kNoObject;
        if (node == MapDocument::kNoObject || !Set(map, node, "guid", AddUid(map, text.uid))
            || !Set(map, node, "lineVersion", MapDocument::IntegerValue(text.version))
            || !Set(map, node, "text", MapDocument::TextValue(map.AddText(text.text)))) {
            return false;
        }
    }
    map.objects[entity].words = std::vector<uint32_t>(map.objects[panel].words);
    return true;
}

}  // namespace

bool OnAbilityAreaFloor(float x, float y, float z) {
    return x > -769.f && x < -733.f && z > 212.f && z < 277.f && y > 24.8f && y < 28.f;
}

std::vector<uint8_t> ReopenAbilityArea(std::span<const uint8_t> section) {
    if (!Contains(section, kSign) && !Contains(section, kPlayerBlocker)) return {};
    MapDocument map;
    if (!MapDocument::Read(section, map)) return {};
    const uint32_t root = map.Referenced(map.root);
    if (root == MapDocument::kNoObject || map.objects[root].type != MapDocument::kNode) return {};

    // The map also stores how many entities a section has, so none go or come.
    const std::vector<uint32_t> items(map.objects[root].words.begin() + 2, map.objects[root].words.begin() + 2 + map.objects[root].words[0]);
    uint32_t blocker = MapDocument::kNoObject, coursePanel = MapDocument::kNoObject;
    uint32_t fence = MapDocument::kNoObject, emitter = MapDocument::kNoObject;
    for (const uint32_t item : items) {
        const uint32_t entity = map.Referenced(item);
        const auto is = [&](const Uid& uid) { return HasUid(map, entity, uid); };
        if (is(kPlayerBlocker)) blocker = entity;
        else if (is(kCoursePanel)) coursePanel = entity;
        else if (is(kSpareFence)) fence = entity;
        else if (is(kDisplayEmitter)) emitter = entity;
        else if (is(kRabbid)) {
            Place(map, entity, kRabbidMatrix);
            // Players walk through it alone of all Rabbids: nobody could reach it behind the fences.
            map.Erase(entity, "disablePlayerCollision");
        }
        else if (is(kSign)) map.Erase(entity, "graphInput");
        else if (std::any_of(kClosure.begin(), kClosure.end(), is)) Sink(map, entity);
    }
    if (blocker != MapDocument::kNoObject && (coursePanel == MapDocument::kNoObject || !BecomePanel(map, blocker, coursePanel))) {
        Sink(map, blocker);
    }
    if (fence != MapDocument::kNoObject && (emitter == MapDocument::kNoObject || !BecomeDisplayMusic(map, fence, emitter))) {
        Sink(map, fence);
    }
    std::vector<uint8_t> reopened = map.Ordered().Write();
    // The game would drop a section it cannot read and wait for it forever.
    return MapDocument::Read(reopened, map) ? reopened : std::vector<uint8_t>();
}

}  // namespace bc::Game

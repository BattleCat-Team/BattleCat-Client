#include <algorithm>
#include <bit>
#include <initializer_list>
#include <utility>
#include "game/map_document.h"
#include "game/practice_area.h"
#include "test.h"

using bc::Game::MapDocument;
using bc::Game::ReopenAbilityArea;

namespace {

uint32_t Key(MapDocument& map, const char* text) {
    for (uint32_t i = 0; i < map.texts.size(); ++i) {
        if (map.texts[i].isKey && map.texts[i].text == text) return MapDocument::TextValue(i);
    }
    map.texts.push_back({text, true});
    return MapDocument::TextValue(static_cast<uint32_t>(map.texts.size() - 1));
}

uint32_t Node(MapDocument& map, std::initializer_list<uint32_t> items, std::initializer_list<std::pair<uint32_t, uint32_t>> values = {}) {
    std::vector<uint32_t> words{static_cast<uint32_t>(items.size()), static_cast<uint32_t>(values.size())};
    words.insert(words.end(), items);
    for (const auto& [key, value] : values) words.push_back(key);
    for (const auto& [key, value] : values) words.push_back(value);
    return MapDocument::Reference(map.Add({MapDocument::kNode, false, words}));
}

uint32_t Uid(MapDocument& map, uint64_t low, uint64_t high) {
    return MapDocument::Reference(map.Add({MapDocument::kUid, false, {static_cast<uint32_t>(low), static_cast<uint32_t>(low >> 32),
        static_cast<uint32_t>(high), static_cast<uint32_t>(high >> 32)}}));
}

uint32_t Text(MapDocument& map, uint32_t uid, const char* text) {
    return Node(map, {}, {{Key(map, "guid"), uid}, {Key(map, "lineVersion"), MapDocument::IntegerValue(6)},
        {Key(map, "text"), MapDocument::TextValue(map.AddText(text))}});
}

// A section with a tree, the sign, the invisible wall, a fence, the Assault Course's panel and the Rabbid.
MapDocument Section() {
    MapDocument map;
    const uint32_t uid = Key(map, "uid"), inputs = Key(map, "graphInput"), matrix = Key(map, "matrix");
    const uint32_t row = MapDocument::Reference(map.Add({5, false, {std::bit_cast<uint32_t>(1.f), 0, 0, std::bit_cast<uint32_t>(-744.9f)}}));
    const uint32_t rows = Node(map, {row, row, row, row});
    const uint32_t lightsOff = Node(map, {}, {{MapDocument::IntegerValue(110), 7}});
    const uint32_t panelInputs = Node(map, {}, {{MapDocument::IntegerValue(102), Text(map, Uid(map, 1, 2), "Assault Course")},
        {MapDocument::IntegerValue(104), Text(map, Uid(map, 3, 4), "Test your movement and reflexes.")}});
    const uint32_t tree = Node(map, {}, {{matrix, rows}, {uid, Uid(map, 0x1111, 0x2222)}});
    const uint32_t sign = Node(map, {}, {{uid, Uid(map, 0x1D1A6C8965FC94D3, 0x000D020C09D5D149)}, {inputs, lightsOff}, {matrix, rows}});
    const uint32_t wall = Node(map, {}, {{uid, Uid(map, 0x1D1A6C8965FB2E73, 0x000BA6A8651E75A3)}, {matrix, rows}});
    const uint32_t fence = Node(map, {}, {{uid, Uid(map, 0x29E1002565FBD960, 0x0005DB16775621F6)}, {matrix, rows}});
    const uint32_t panel = Node(map, {}, {{uid, Uid(map, 0x93D8B0CA6203DF11, 0x0005C74B61B4C33F)}, {inputs, panelInputs}, {matrix, rows}});
    const uint32_t rabbid = Node(map, {}, {{uid, Uid(map, 0x29E1002565FBD960, 0x0005DB175CE0D0BC)}, {matrix, rows},
        {Key(map, "disablePlayerCollision"), MapDocument::IntegerValue(1)}});
    map.root = Node(map, {tree, sign, wall, fence, panel, rabbid});
    return map;
}

bool Same(const MapDocument& a, const MapDocument& b) {
    return a.root == b.root && a.sharedObjects == b.sharedObjects
        && std::equal(a.texts.begin(), a.texts.end(), b.texts.begin(), b.texts.end(),
            [](const auto& x, const auto& y) { return x.text == y.text && x.isKey == y.isKey; })
        && std::equal(a.objects.begin(), a.objects.end(), b.objects.begin(), b.objects.end(),
            [](const auto& x, const auto& y) { return x.type == y.type && x.shared == y.shared && x.words == y.words; });
}

std::string TextOf(MapDocument& map, uint32_t node) {
    const uint32_t* text = map.Find(node, "text");
    return text != nullptr ? map.texts[*text >> 3].text : "";
}

}

TEST(MapDocumentsReadBackAsWritten) {
    MapDocument map = Section();
    for (const uint32_t word : {0u, 31u, 32u, 8191u, 8192u, 0x1fffffffu, 0x20000000u, 0x7fffffffu, 0x80000000u, 0xdfffffffu, 0xffffffffu}) {
        map.Add({1, true, {word}});
    }
    map.sharedObjects = 11;
    MapDocument read;
    CHECK(MapDocument::Read(map.Write(), read));
    CHECK(Same(map, read));
}

TEST(BrokenMapDocumentsAreRefused) {
    const std::vector<uint8_t> whole = Section().Write();
    MapDocument read;
    for (size_t size = 0; size < whole.size(); ++size) CHECK(!MapDocument::Read({whole.data(), size}, read));
    std::vector<uint8_t> longer = whole;
    longer.push_back(0);
    CHECK(!MapDocument::Read(longer, read));
}

TEST(ObjectsGoBehindThoseTheyReferTo) {
    MapDocument map, read;
    const uint32_t late = map.Add({MapDocument::kNode, false, {1, 0, 0}});
    map.root = MapDocument::Reference(late);
    map.objects[late].words[2] = Node(map, {MapDocument::IntegerValue(5)});
    CHECK(!MapDocument::Read(map.Write(), read));
    CHECK(MapDocument::Read(map.Ordered().Write(), read));
    CHECK(read.Referenced(read.root) == 1 && read.Referenced(read.objects[1].words[2]) == 0 && read.objects[0].words[2] == MapDocument::IntegerValue(5));
    CHECK(Same(Section(), Section().Ordered()));
    map.root = MapDocument::TextValue(0);
    CHECK(!MapDocument::Read(map.Ordered().Write(), read));
}

TEST(ASpareFenceBecomesTheMusicOfTheFarCryDisplay) {
    MapDocument map = Section(), after;
    const auto add = [&](uint32_t entity) {
        std::vector<uint32_t>& words = map.objects[map.Referenced(map.root)].words;
        words.insert(words.begin() + 2 + words[0]++, entity);
    };
    const uint32_t uid = Key(map, "uid"), matrix = Key(map, "matrix"), guid = Key(map, "guid"), event = Key(map, "event");
    const uint32_t row = MapDocument::Reference(map.Add({5, false, {0, 0, 0, 0}})), rows = Node(map, {row, row, row, row});
    const uint32_t other = MapDocument::Reference(map.Add({12, false, {1, 2, 3, 4}}));
    const uint32_t spare = Uid(map, 0x29E1002565FBD960, 0x0005DB18F703BF1B);
    add(Node(map, {}, {{uid, spare}, {matrix, rows}}));
    const MapDocument alone = map;
    add(Node(map, {}, {{uid, Uid(map, 0x13E5CF1163E69AC7, 0x0004C5168A91B988)}, {matrix, rows},
        {Key(map, "emitter"), Node(map, {}, {{event, Node(map, {}, {{guid, other}})}})}}));

    const auto height = [&](uint32_t entity) {
        return std::bit_cast<float>(after.objects[after.Referenced(after.objects[after.Referenced(*after.Find(entity, "matrix"))].words[3])].words[3]);
    };
    const auto event_of = [&](uint32_t entity) {
        const uint32_t node = after.Referenced(*after.Find(after.Referenced(*after.Find(entity, "emitter")), "event"));
        return after.objects[after.Referenced(*after.Find(node, "guid"))];
    };
    CHECK(MapDocument::Read(ReopenAbilityArea(map.Ordered().Write()), after));
    const std::vector<uint32_t> root = after.objects[after.Referenced(after.root)].words;
    CHECK(root[0] == 8);
    const uint32_t music = after.Referenced(root[8]), neighbour = after.Referenced(root[9]);
    CHECK(after.objects[after.Referenced(*after.Find(music, "uid"))].words == map.objects[map.Referenced(spare)].words);
    CHECK(height(music) == 25.945425f && height(neighbour) == 0.f);
    CHECK(event_of(music).type == 12 && event_of(music).words == std::vector<uint32_t>({0xB9E97E20, 0x4D42554F, 0x077192AA, 0xC7958FDB}));
    CHECK(event_of(neighbour).words == std::vector<uint32_t>({1, 2, 3, 4}));

    CHECK(MapDocument::Read(ReopenAbilityArea(MapDocument(alone).Ordered().Write()), after));
    CHECK(height(after.Referenced(after.objects[after.Referenced(after.root)].words[8])) == -60.f);
}

TEST(TheAbilityAreaIsReopened) {
    MapDocument before = Section(), after;
    CHECK(MapDocument::Read(ReopenAbilityArea(before.Write()), after));
    // The map also stores the number of entities, so each stays in its place.
    const std::vector<uint32_t> root = after.objects[after.Referenced(after.root)].words;
    const std::vector<uint32_t> rootBefore = before.objects[before.Referenced(before.root)].words;
    CHECK(root.size() == 8 && root[0] == rootBefore[0] && root[1] == 0);
    if (root.size() != 8) return;
    const uint32_t tree = after.Referenced(root[2]), sign = after.Referenced(root[3]), panel = after.Referenced(root[4]),
        fence = after.Referenced(root[5]), course = after.Referenced(root[6]), rabbid = after.Referenced(root[7]);
    const auto uid = [](MapDocument& map, uint32_t entity) { return map.objects[map.Referenced(*map.Find(entity, "uid"))].words; };
    for (uint32_t i = 2; i < root.size(); ++i) CHECK(uid(after, after.Referenced(root[i])) == uid(before, before.Referenced(rootBefore[i])));
    CHECK(after.Find(sign, "graphInput") == nullptr && after.Find(sign, "matrix") != nullptr);

    const auto title = [&](uint32_t entity) { return after.Referenced(*after.Find(after.Referenced(*after.Find(entity, "graphInput")), 102)); };
    CHECK(TextOf(after, title(course)) == "Assault Course");
    CHECK(TextOf(after, title(panel)) == "Abilities & Ultras");
    const auto place = [&](uint32_t entity, uint32_t axis) {
        const uint32_t row = after.objects[after.Referenced(*after.Find(entity, "matrix"))].words[2 + axis];
        return std::bit_cast<float>(after.objects[after.Referenced(row)].words[3]);
    };
    CHECK(place(course, 0) == -744.9f && place(panel, 0) < -751.f);
    CHECK(place(rabbid, 0) == -752.85f && place(rabbid, 1) == 25.13f && place(rabbid, 2) == 275.05f);
    CHECK(after.Find(rabbid, "disablePlayerCollision") == nullptr);
    CHECK(place(fence, 0) == -744.9f && place(fence, 1) == -804.9f && place(tree, 1) == -744.9f && place(sign, 1) == -744.9f);
}

TEST(TheAbilityAreaHasItsFloor) {
    CHECK(bc::Game::OnAbilityAreaFloor(-746.f, 25.56f, 241.5f) && bc::Game::OnAbilityAreaFloor(-747.5f, 25.04f, 265.2f));
    CHECK(!bc::Game::OnAbilityAreaFloor(-746.f, 32.76f, 241.5f) && !bc::Game::OnAbilityAreaFloor(-746.f, 24.39f, 241.5f));
    CHECK(!bc::Game::OnAbilityAreaFloor(-745.f, 25.14f, 285.f) && !bc::Game::OnAbilityAreaFloor(-722.f, 25.f, 241.f));
}

TEST(OtherMapSectionsStayAsTheyAre) {
    MapDocument map = Section();
    map.objects.clear();
    map.root = Node(map, {Node(map, {}, {{Key(map, "uid"), Uid(map, 0x1111, 0x2222)}})});
    CHECK(ReopenAbilityArea(map.Write()).empty());
    CHECK(ReopenAbilityArea({}).empty());
}

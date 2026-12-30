#include <algorithm>
#include <array>
#include <initializer_list>
#include <utility>
#include "game/ally_health.h"
#include "game/map_document.h"
#include "test.h"

using bc::Game::MapDocument;
using bc::Game::ShowAllyHealth;

namespace {

constexpr uint32_t kEdge = 6;
constexpr uint32_t kOnlyOutput = static_cast<uint32_t>(-1);
using Edge = std::array<uint32_t, 4>;

uint32_t Key(MapDocument& map, const char* text) {
    for (uint32_t i = 0; i < map.texts.size(); ++i) {
        if (map.texts[i].isKey && map.texts[i].text == text) return MapDocument::TextValue(i);
    }
    map.texts.push_back({text, true});
    return MapDocument::TextValue(static_cast<uint32_t>(map.texts.size() - 1));
}

uint32_t Kind(MapDocument& map, const char* type) {
    const uint32_t key = Key(map, "type");
    return MapDocument::Reference(map.Add({MapDocument::kNode, false, {0, 1, key, MapDocument::TextValue(map.AddText(type))}}));
}

uint32_t Graph(MapDocument& map, std::initializer_list<std::pair<uint32_t, uint32_t>> nodes, std::initializer_list<Edge> edges) {
    std::vector<uint32_t> byId{0, static_cast<uint32_t>(nodes.size())}, connections{static_cast<uint32_t>(edges.size()), 0};
    for (const auto& [id, kind] : nodes) byId.push_back(MapDocument::IntegerValue(id));
    for (const auto& [id, kind] : nodes) byId.push_back(kind);
    for (const Edge& edge : edges) connections.push_back(MapDocument::Reference(map.Add({kEdge, false, {edge.begin(), edge.end()}})));
    const uint32_t nodesKey = Key(map, "nodesById"), edgesKey = Key(map, "connectionsById");
    const uint32_t nodesValue = MapDocument::Reference(map.Add({MapDocument::kNode, false, byId}));
    const uint32_t edgesValue = MapDocument::Reference(map.Add({MapDocument::kNode, false, connections}));
    return MapDocument::Reference(map.Add({MapDocument::kNode, false, {0, 2, edgesKey, nodesKey, edgesValue, nodesValue}}));
}

// The parts of the name plates' graph that the edit works on.
MapDocument Plates(bool withMode = true) {
    MapDocument map;
    map.AddText("Constants/Status Icon/Animation/Status Icon Lowest Opacity");
    const uint32_t either = Kind(map, "native:Or"), variable = Kind(map, "internal:VariableNode"), choice = Kind(map, "native:SelectExecution");
    const uint32_t mode = Kind(map, "OrganizedPvP:PvPGetCurrentGameModeTypeNode"), equal = Kind(map, "internal:TypeSelectByLabel");
    const uint32_t constant = Kind(map, "native:Constant"), condition = Kind(map, "native:ConditionalExecution");
    const uint32_t others = Graph(map, {{141374, variable}, {142373, Kind(map, "native:Not")}, {146027, Kind(map, "native:And")}}, {});
    const uint32_t info = Graph(map, {{147891, mode}, {147892, equal}, {withMode ? 147893u : 147894u, constant}}, {{147891, kOnlyOutput, 147892, 1}, {147893, 0, 147892, 2}});
    const uint32_t layouts = Graph(map, {{141564, choice}, {141565, variable}, {142052, variable}, {142054, either}},
        {{141564, 0, 141539, static_cast<uint32_t>(-101)}, {141565, 0, 142054, 1}, {142054, 0, 141564, 1}, {142052, 0, 142054, 2}});
    const uint32_t plate = Graph(map, {{141415, condition}, {141417, variable}}, {{141417, 0, 141415, 1}, {141716, 0, 141415, 2}});
    map.root = MapDocument::Reference(map.Add({MapDocument::kNode, false, {4, 0, others, info, layouts, plate}}));
    return map;
}

bool HasEdge(const MapDocument& map, const Edge& edge) {
    return std::any_of(map.objects.begin(), map.objects.end(), [&](const MapDocument::Object& object) {
        return object.type == kEdge && std::equal(edge.begin(), edge.end(), object.words.begin());
    });
}

}  // namespace

TEST(AlliesGetTheLayoutWithAHealthBarInPractice) {
    MapDocument map;
    CHECK(MapDocument::Read(ShowAllyHealth(Plates().Ordered().Write()), map));
    // Whether the mode is Practice, not so, an ally and not so, and then the plain layout.
    for (const Edge& edge : {Edge{149901, kOnlyOutput, 149903, 1}, Edge{149902, 0, 149903, 2}, Edge{149903, 0, 149904, 1}, Edge{141565, 0, 149905, 1},
             Edge{149904, 0, 149905, 2}, Edge{149905, 0, 142054, 1}, Edge{142052, 0, 142054, 2}, Edge{142054, 0, 141564, 1}}) {
        CHECK(HasEdge(map, edge));
    }
    // Whether an enemy is seen or it is an ally.
    for (const Edge& edge : {Edge{141417, 0, 149907, 1}, Edge{149906, 0, 149907, 2}, Edge{149907, 0, 141415, 1}, Edge{141716, 0, 141415, 2}}) {
        CHECK(HasEdge(map, edge));
    }
}

TEST(OtherGraphsStayAsTheyAre) {
    MapDocument other = Plates();
    other.texts[0].text = "Something else";
    CHECK(ShowAllyHealth(other.Ordered().Write()).empty());
    CHECK(ShowAllyHealth(Plates(false).Ordered().Write()).empty());
    CHECK(ShowAllyHealth({}).empty());
}

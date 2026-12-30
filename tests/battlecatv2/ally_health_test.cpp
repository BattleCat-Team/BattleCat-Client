#include "game/ally_health.h"
#include "graph_document.h"
#include "test.h"

using bc::Game::ShowAllyHealth;
using namespace GraphDocument;

namespace {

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

}  // namespace

TEST(AlliesGetTheLayoutWithAHealthBarInPractice) {
    MapDocument map;
    CHECK(MapDocument::Read(ShowAllyHealth(Plates().Ordered().Write()), map));
    CHECK(KeysAreOrdered(map));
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

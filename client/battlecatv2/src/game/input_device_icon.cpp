#include "game/input_device_icon.h"
#include "game/graph_editor.h"

namespace bc::Game {

namespace {

using Edge = GraphEditor::Edge;

// Season 3 (main_1963): nodes of a scoreboard, by their ids. The new nodes repeat some of them. The scoreboard for two teams
// and the one for more share these. The list of players before a ranked match is another one and stays as it is: the game
// refuses it with the icon, and then the whole introduction of the match is missing.
struct Scoreboard {
    uint32_t voice;  // draws the space with the voice icon
    uint32_t row;    // the stack that holds it, as its last
    uint32_t next;   // stands in it where the input device goes: the group leader's mark before the name
    uint32_t profile, color;
    uint32_t space, ifShown, equal, isNot, none;
    uint32_t anchor, offset, flag, otherFlag;  // the space's constants
    uint32_t size, isLarge, largeSize, choose;
};
constexpr Scoreboard kScoreboard{21347, 6146, 15979, 21365, 23356, 21355, 21351, 21362, 23591, 17662, 21356, 21357, 21358, 21359, 21354, 24829, 24830, 24828};

// The graph's new nodes. Its own ids end before these.
enum : uint32_t {
    kProfile = 90001, kIsGamepad, kIcon, kSpace, kPing, kNoPing, kIsBot, kIsPlayer, kIfPlayer,
    kAnchor, kOffset, kFlag, kOtherFlag, kSize, kIsLarge, kLargeSize, kChosenSize, kIconSize, kColor, kPlatform
};
constexpr uint32_t kDraw = static_cast<uint32_t>(-101);  // the output of a drawn group or compound
// Pins of the game's compound with the icon.
constexpr uint32_t kIconColor = 102, kIconPlatform = 105, kIconIsGamepad = 106, kIconSizeInPixels = 108;

void AddIcon(GraphEditor& editor, const GraphEditor::Graph& graph) {
    const Edge voice = editor.EdgeBetween(graph, kScoreboard.voice, kScoreboard.row);
    const Edge next = editor.EdgeBetween(graph, kScoreboard.next, kScoreboard.row);
    if (!editor.IsWhole()) return;
    const auto repeat = [&](uint32_t id, uint32_t node) { editor.AddNode(graph, id, editor.Kind(node)); };
    const auto add = [&](uint32_t id, std::string_view type) { editor.AddNode(graph, id, editor.NewKind({{"type", editor.Text(type)}})); };

    repeat(kProfile, kScoreboard.profile);
    add(kIsGamepad, "PlayerProfile:GetPlatformIsInputGamepad");
    editor.AddEdge(graph, {kProfile, 0, kIsGamepad, 1});
    // The server gives no ping for bots, and a row without a player has none.
    add(kPing, "PlayerProfile:GetGameServerPing");
    repeat(kNoPing, kScoreboard.none);
    repeat(kIsBot, kScoreboard.equal);
    repeat(kIsPlayer, kScoreboard.isNot);
    repeat(kIfPlayer, kScoreboard.ifShown);
    editor.AddEdge(graph, {kProfile, 0, kPing, 1});
    editor.AddEdge(graph, {kPing, 0, kIsBot, 1});
    editor.AddEdge(graph, {kNoPing, 0, kIsBot, 2});
    editor.AddEdge(graph, {kIsBot, 0, kIsPlayer, 1});
    editor.AddEdge(graph, {kIsPlayer, 0, kIfPlayer, 1});
    editor.AddEdge(graph, {kIcon, kDraw, kIfPlayer, 2});

    repeat(kSize, kScoreboard.size);
    repeat(kIsLarge, kScoreboard.isLarge);
    repeat(kLargeSize, kScoreboard.largeSize);
    repeat(kChosenSize, kScoreboard.choose);
    editor.AddEdge(graph, {kIsLarge, 0, kChosenSize, 1});
    editor.AddEdge(graph, {kLargeSize, 0, kChosenSize, 2});
    editor.AddEdge(graph, {kSize, 0, kChosenSize, 3});
    // The game refuses the whole scoreboard unless the icon gets its platform and size the way the lobby gives them.
    add(kPlatform, "PlayerProfile:GetPlatform");
    editor.AddEdge(graph, {kProfile, 0, kPlatform, 1});
    editor.AddNode(graph, kIconSize, editor.NewKind({{"type", editor.Text("native:Constant")}, {"value", editor.Integers(25, 25)}, {"valueType", editor.Text("float2")}}));
    editor.AddNode(graph, kIcon, editor.NewKind({{"type", editor.Text("internal:Compound")}, {"name", editor.Text("bc_ui_input_device_icon")},
        {"filename", editor.File("battlecat/nodes/compounds/bc_ui_input_device_icon.mcompoundnode")}}));
    editor.AddEdge(graph, {kPlatform, 0, kIcon, kIconPlatform});
    editor.AddEdge(graph, {kIsGamepad, 0, kIcon, kIconIsGamepad});
    editor.AddEdge(graph, {kIconSize, 0, kIcon, kIconSizeInPixels});
    repeat(kColor, kScoreboard.color);
    editor.AddEdge(graph, {kColor, 0, kIcon, kIconColor});

    repeat(kSpace, kScoreboard.space);
    repeat(kAnchor, kScoreboard.anchor);
    repeat(kOffset, kScoreboard.offset);
    repeat(kFlag, kScoreboard.flag);
    repeat(kOtherFlag, kScoreboard.otherFlag);
    editor.AddEdge(graph, {kIfPlayer, 0, kSpace, 21});
    editor.AddEdge(graph, {kAnchor, 0, kSpace, 22});
    editor.AddEdge(graph, {kFlag, 0, kSpace, 23});
    editor.AddEdge(graph, {kOffset, 0, kSpace, 24});
    editor.AddEdge(graph, {kOtherFlag, 0, kSpace, 25});
    editor.AddEdge(graph, {kChosenSize, 0, kSpace, 201});
    editor.AddEdge(graph, {kChosenSize, 0, kSpace, 202});

    // Bots get the space too, so that all names line up.
    editor.MakeRoom(graph, kScoreboard.row, next[3], voice[3]);
    editor.AddEdge(graph, {kSpace, 0, kScoreboard.row, next[3]});
}

}  // namespace

std::vector<uint8_t> ShowInputDevices(std::span<const uint8_t> document) {
    // Its bytes are only searched when it can be a scoreboard at all.
    constexpr size_t kMinSize = 0x10000, kMaxSize = 0x20000;
    if (document.size() < kMinSize || document.size() > kMaxSize || !Mentions(document, "VOIP Icons Enabled")) return {};
    MapDocument map;
    if (!MapDocument::Read(document, map)) return {};
    GraphEditor editor(map);
    const GraphEditor::Graph graph = editor.GraphWith(kScoreboard.voice);
    if (graph.nodes == MapDocument::kNoObject || map.Find(graph.nodes, kScoreboard.row) == nullptr) return {};
    AddIcon(editor, graph);
    if (!editor.IsWhole()) return {};
    std::vector<uint8_t> edited = map.Ordered().Write();
    return MapDocument::Read(edited, map) ? edited : std::vector<uint8_t>();
}

}  // namespace bc::Game

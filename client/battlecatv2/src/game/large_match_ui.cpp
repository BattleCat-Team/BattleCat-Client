#include "game/large_match_ui.h"
#include <initializer_list>
#include <string_view>
#include <utility>
#include "game/graph_editor.h"

namespace bc::Game {

namespace {

using Edge = GraphEditor::Edge;
using Graph = GraphEditor::Graph;

// Season 3 (main_1963): nodes of the scoreboard for two teams, which is also the one after a match.
constexpr uint32_t kUpdate = 5273;  // the steps that find the selected player, every frame
// The first of them that needs the size of the teams, and the last one.
constexpr uint32_t kFirstUserPin = 3, kLastPin = 4;
// Where rows take their height and their icons' size from.
constexpr uint32_t kRowHeights[] = {6167, 23550, 24750, 24796, 24800, 24804, 24808, 24822};
constexpr uint32_t kIconSizes[] = {23293, 23357, 23420, 24763, 24767};
// A team's rows get lower once they would take more pixels than this. A team of eight still has the usual ones.
constexpr uint32_t kTeamHeight = 352;
constexpr uint32_t kIconMargin = 4;
constexpr uint32_t kUsualTeam = 6;  // Larger teams have no place for the rows of the enlarged interface.
constexpr uint32_t kLargestTeam = 12;

constexpr uint32_t kPlayerInTeam = 19412;  // reads an array of numbers with a fallback
constexpr uint32_t kFalse = 24867;

// Nodes of the lineup after a match: the results of the team, and the variable with its players.
constexpr uint32_t kTeamResult = 714, kSetPlayers = 712;
// Where the soldiers and the light on them take their distance, and the panels their size and position.
constexpr uint32_t kDistances[][2] = {{304144, 304136}, {304164, 304165}};
constexpr uint32_t kPanelScale[] = {303199, 303200}, kPanelPosition[] = {303031, 303032};
constexpr uint32_t kHeaderDistance[] = {311865, 311862};  // of the text behind the soldiers
constexpr uint32_t kEndPoses[] = {310954, 310953};
// There are six poses.
constexpr uint32_t kEndPoseOrder[kLargestTeam] = {0, 1, 2, 3, 4, 5, 0, 1, 2, 3, 4, 5};

// Nodes of the lineup before a match: the values of its variables, and the loop over its places.
constexpr uint32_t kTeamPlaces[] = {344591, 344595}, kTeamPlayers = 342460, kNoSpectators = 342461, kLocalFirst = 342462;
constexpr uint32_t kSlots[] = {339100, 342775}, kBoxScale[] = {345321, 345315}, kBoxPositions[] = {345814, 345345};
constexpr uint32_t kSoldierSpacing[] = {345521, 345526}, kSoldierX[] = {345539, 345556}, kSoldierZ[] = {345563, 345558};
constexpr uint32_t kPlaceLoop[] = {345863, 335630};
constexpr uint32_t kTitleDistance[] = {350842, 350837};  // of the text behind the soldiers
constexpr uint32_t kStartPoses = 348444, kStartPose = 348448;  // an array with eleven poses, and one of them
// The local player, who comes first in the list of the team, has the fifth place.
constexpr uint32_t kLocalPlace = 4;
constexpr uint32_t kSlotOrder[kLargestTeam] = {4, 1, 2, 3, 0, 5, 6, 7, 8, 9, 10, 11};

// Nodes of the faction and loadout menu, which draws the local player's soldier in the lineup before a match too: the
// positions of the soldier and of their light.
constexpr uint32_t kLocalPositions[][2] = {{350560, 350556}, {352360, 345598}};

// Nodes of a team's list at the side of the screen during a match: the most rows it has, the sizes of both teams' windows,
// and the size and position of the rows for missing players.
constexpr uint32_t kListRows[] = {8543, 8450}, kListSizes[][2] = {{9162, 9156}, {9170, 9164}};
constexpr uint32_t kMissingSize[] = {8866, 8856}, kMissingPosition[] = {8896, 8856};

// Nodes of the player list in a lobby: the list, and the loop that fills it.
constexpr uint32_t kPlayerList = 344279, kPlayerLoop = 344278;
constexpr uint32_t kSetListWidth = 344688, kLobbyUpdate = 343859, kListWidthPin = 4, kLastLobbyPin = 9;
constexpr uint32_t kRowWidths[] = {18600, 344702, 345733, 20741};
constexpr uint32_t kRowsInColumn = 12, kColumnGap = 10;
constexpr uint32_t kOpenCards[] = {344141, 344155};  // how far the card of each row is open
// Constants of the list that a grid also has, by pin: the anchor, others, the downward direction and the padding.
constexpr uint32_t kListPins[][2] = {{344280, 22}, {344282, 23}, {344281, 24}, {344283, 25}, {344284, 201}, {344288, 2201}};
constexpr uint32_t kFirstItemPin = 202;

// Nodes of the faction selection: the row with the team's characters, the loop that fills it and its count. The player's
// own place comes first and is not in the list of teammates.
constexpr uint32_t kTeamRow = 15207, kTeamLoop = 16474, kTeamSize = 15267;
constexpr uint32_t kPlaceSize = 15335;  // a constant with the size of a place
constexpr uint32_t kFactionGrid = 779;  // a grid, which starts a new row after some items
constexpr uint32_t kPlacesInRow = 6, kPlaceSpacing = 8;
// Pins of a stack and a grid. Both have the anchor, the direction, the content and the padding in common.
constexpr uint32_t kSpacingPin = 2200, kPaddingPin = 2201, kLastStackPin = 2206;
constexpr uint32_t kGridFlagPin = 2202, kGridOtherFlagPin = 2203, kGridRowPin = 2204, kGridItemPin = 2205;

// Puts calculations into a graph. Every use of a value gets its own nodes, so none is read before it changed.
class Calculation {
public:
    Calculation(GraphEditor& editor, const Graph& graph, uint32_t& nextId) : m_editor(editor), m_graph(graph), m_nextId(nextId) {}

    uint32_t Number(uint32_t value) {
        return Node({{"type", m_editor.Text("native:Constant")}, {"value", MapDocument::IntegerValue(value)}, {"valueType", m_editor.Text("integer")}});
    }
    uint32_t Pair(uint32_t x, uint32_t y) {
        return Node({{"type", m_editor.Text("native:Constant")}, {"value", m_editor.Integers(x, y)}, {"valueType", m_editor.Text("float2")}});
    }
    uint32_t True() { return Of("Comparison/Equal", {Number(0), Number(0)}); }
    uint32_t False() { return Native("native:Not", {True()}); }
    uint32_t Real(uint32_t integer) { return Of("Conversion/To Float", {integer}); }
    uint32_t Fraction(uint32_t a, uint32_t b) { return Divide(Real(Number(a)), Real(Number(b))); }
    uint32_t Array(std::span<const uint32_t> values) {
        const uint32_t array = Native("native:ArrayCreate");
        uint32_t pin = 1;
        for (const uint32_t value : values) m_editor.AddEdge(m_graph, {Number(value), 0, array, pin++});
        return array;
    }
    uint32_t First(uint32_t array, uint32_t count) { return Native("native:ArraySelectRange", {array, Number(0), count}); }
    uint32_t Get(uint32_t variable) { return Variable("Get", variable); }
    uint32_t GetKind(uint32_t variable) { return VariableKind("Get", variable); }
    uint32_t Set(uint32_t variable, uint32_t value) { return Connect(Variable("Set", variable), {value}); }
    uint32_t Of(std::string_view label, std::initializer_list<uint32_t> inputs, uint32_t firstPin = 1) {
        return Connect(Node({{"type", m_editor.Text("internal:TypeSelectByLabel")}, {"label", m_editor.Text(label)}}), inputs, firstPin);
    }
    uint32_t Native(std::string_view type, std::initializer_list<uint32_t> inputs = {}) {
        return Connect(Node({{"type", m_editor.Text(type)}}), inputs);
    }
    uint32_t Repeat(uint32_t node) {
        m_editor.AddNode(m_graph, m_nextId, m_editor.Kind(node));
        return m_nextId++;
    }
    uint32_t Connect(uint32_t node, std::initializer_list<uint32_t> inputs, uint32_t firstPin = 1) {
        for (const uint32_t input : inputs) m_editor.AddEdge(m_graph, {input, 0, node, firstPin++});
        return node;
    }

    // Unlike others, this one has its result at the third pin. The maximum with zero brings it to the first.
    uint32_t Largest(uint32_t array) {
        const uint32_t largest = Of("Array/Largest Item", {array, Number(0)}, 0);
        const uint32_t result = Of("Comparison/Max", {});
        m_editor.AddEdge(m_graph, {largest, 2, result, 1});
        return Connect(result, {Number(0)}, 2);
    }
    uint32_t Min(uint32_t a, uint32_t b) { return Of("Comparison/Min", {a, b}); }
    uint32_t Max(uint32_t a, uint32_t b) { return Of("Comparison/Max", {a, b}); }
    uint32_t Subtract(uint32_t a, uint32_t b) { return Of("Arithmetic/Subtract", {a, b}); }
    uint32_t Multiply(uint32_t a, uint32_t b) { return Of("Arithmetic/Multiply", {a, b}); }
    uint32_t Divide(uint32_t a, uint32_t b) { return Of("Arithmetic/Divide", {a, b}); }
    uint32_t IsUpTo(uint32_t value, uint32_t limit) { return Of("Comparison/Less", {value, Number(limit + 1)}); }

    // Uses another value in place of an edge's, unless `usual` holds.
    void Unless(uint32_t usual, const Edge& edge, uint32_t other) {
        const uint32_t choice = Of("Comparison/Select", {usual});
        m_editor.AddEdge(m_graph, {edge[0], edge[1], choice, 2});
        m_editor.AddEdge(m_graph, {other, 0, choice, 3});
        m_editor.Reroute(m_graph, edge, choice);
    }

private:
    uint32_t Node(std::initializer_list<std::pair<std::string_view, uint32_t>> values) {
        m_editor.AddNode(m_graph, m_nextId, m_editor.NewKind(values));
        return m_nextId++;
    }
    uint32_t Variable(std::string_view access, uint32_t variable) {
        m_editor.AddNode(m_graph, m_nextId, VariableKind(access, variable));
        return m_nextId++;
    }
    uint32_t VariableKind(std::string_view access, uint32_t variable) {
        return m_editor.NewKind({{"type", m_editor.Text("internal:VariableNode")}, {"accessTypeEnum", m_editor.Text(access)}, {"varId", variable}});
    }

    GraphEditor& m_editor;
    const Graph& m_graph;
    uint32_t& m_nextId;
};

// The graphs' own ids end before this.
constexpr uint32_t kFirstNewNode = 91001;
constexpr uint32_t kFirstOutput = static_cast<uint32_t>(-1);  // of the nodes that count their outputs from there
constexpr uint32_t kSetDone = 2;  // the output of a node that sets a variable, for the steps

void FitScoreboard(GraphEditor& editor) {
    const uint32_t sizes = editor.Variable("Max Team Size"), players = editor.Variable("Team Player Counts");
    const uint32_t isLarge = editor.Variable("Is Large Size");
    const uint32_t usualHeight = editor.Variable("Table Row Height"), usualIcon = editor.Variable("Faction Skill Icon Size");
    const uint32_t height = editor.NewVariable("Fitted Row Height", "Score Max Width");
    const uint32_t icon = editor.NewVariable("Fitted Icon Size", "Table Header Max Width");
    const Graph update = editor.GraphWith(kUpdate);
    if (!editor.IsWhole()) return;
    uint32_t nextId = kFirstNewNode;
    Calculation to(editor, update, nextId);
    const auto pixels = [&](uint32_t integer) { return to.Of("Conversion/To Float", {to.Number(integer)}); };
    const auto teamSize = [&] { return to.Connect(to.Repeat(kPlayerInTeam), {to.Get(sizes), to.Number(0), to.Number(0), to.Repeat(kFalse)}); };

    // The server names the match's own team size, which added players exceed.
    const uint32_t rows = to.Max(teamSize(), to.Largest(to.Get(players)));
    const uint32_t setSizes = to.Set(sizes, to.Native("native:ArrayFilled", {rows, to.Native("native:ArrayCount", {to.Get(sizes)})}));
    const uint32_t setLarge = to.Set(isLarge, to.Native("native:And", {to.Get(isLarge), to.Of("Comparison/Less", {teamSize(), to.Number(kUsualTeam + 1)})}));
    const uint32_t fitting = to.Of("Arithmetic/Divide", {pixels(kTeamHeight), to.Of("Conversion/To Float", {to.Max(teamSize(), to.Number(1))})});
    const uint32_t setHeight = to.Set(height, to.Min(to.Get(usualHeight), fitting));
    const uint32_t setIcon = to.Set(icon, to.Min(to.Get(usualIcon), to.Subtract(to.Get(height), pixels(kIconMargin))));

    const uint32_t steps = to.Native("native:ExecutionSequence");
    uint32_t pin = 1;
    for (const uint32_t step : {setSizes, setLarge, setHeight, setIcon}) editor.AddEdge(update, {step, kSetDone, steps, pin++});
    editor.MakeRoom(update, kUpdate, kFirstUserPin, kLastPin);
    editor.AddEdge(update, {steps, 0, kUpdate, kFirstUserPin});

    for (const uint32_t node : kRowHeights) editor.Replace(node, to.GetKind(height));
    for (const uint32_t node : kIconSizes) editor.Replace(node, to.GetKind(icon));
}

// Calls `change` with the graph that holds an edge between two nodes, and the edge.
template <typename Change>
void AtEdge(GraphEditor& editor, uint32_t& nextId, const uint32_t (&nodes)[2], const Change& change) {
    const Graph graph = editor.GraphWith(nodes[0], nodes[1]);
    if (!editor.IsWhole()) return;
    const Edge edge = editor.EdgeBetween(graph, nodes[0], nodes[1]);
    if (!editor.IsWhole()) return;
    Calculation to(editor, graph, nextId);
    change(to, graph, edge);
}

// The results have the best players first. Everything else in the lineup follows from the list of players, so it is cut
// where it enters, as the lineup before a match does it.
void FitEndLineup(GraphEditor& editor) {
    const uint32_t players = editor.Variable("Player Count");
    uint32_t nextId = kFirstNewNode;
    AtEdge(editor, nextId, {kTeamResult, kSetPlayers}, [&](Calculation& to, const Graph& graph, const Edge& edge) {
        const uint32_t count = to.Native("native:ArrayCount");
        editor.AddEdge(graph, {kTeamResult, edge[1], count, 1});
        const uint32_t best = to.Native("native:ArraySelectRange");
        editor.AddEdge(graph, {kTeamResult, edge[1], best, 1});
        to.Connect(best, {to.Number(0), to.Min(count, to.Number(kLargestTeam))}, 2);
        editor.Reroute(graph, edge, best);
    });

    // A large team stands as much further back as it is wider, and everything around it shrinks by as much. That is one for
    // up to six players.
    const auto growth = [&](Calculation& to) {
        return to.Divide(to.Real(to.Max(to.Get(players), to.Number(kUsualTeam))), to.Real(to.Number(kUsualTeam)));
    };
    for (const auto& distance : kDistances) {
        AtEdge(editor, nextId, distance, [&](Calculation& to, const Graph& graph, const Edge& edge) {
            editor.Reroute(graph, edge, to.Multiply(edge[0], growth(to)));
        });
    }
    AtEdge(editor, nextId, kPanelScale, [&](Calculation& to, const Graph& graph, const Edge& edge) {
        editor.Reroute(graph, edge, to.Divide(edge[0], growth(to)));
    });
    // The camera is 0.75 m high and the panels hang 0.45 m below it.
    AtEdge(editor, nextId, kPanelPosition, [&](Calculation& to, const Graph&, const Edge& edge) {
        const uint32_t height = to.Subtract(to.Fraction(75, 100), to.Divide(to.Fraction(45, 100), growth(to)));
        to.Unless(to.IsUpTo(to.Get(players), kUsualTeam), edge, to.Of("Vector/Combine3", {to.Fraction(0, 1), height, to.Fraction(3, 2)}));
    });
    // The text has the same size at any distance. It stays a metre behind the soldiers.
    AtEdge(editor, nextId, kHeaderDistance, [&](Calculation& to, const Graph&, const Edge& edge) {
        to.Unless(to.IsUpTo(to.Get(players), kUsualTeam), edge, to.Of("Arithmetic/Add", {to.Fraction(24, 10), to.Multiply(to.Fraction(2, 1), growth(to))}));
    });
    AtEdge(editor, nextId, kEndPoses, [&](Calculation& to, const Graph&, const Edge& edge) {
        to.Unless(to.IsUpTo(to.Get(players), kUsualTeam), edge, to.First(to.Array(kEndPoseOrder), to.Get(players)));
    });
}

// Where the soldier in the first place stands in a row of `count`, and how far back the row is. The camera is 4.29 m in front
// of the usual row's middle and 0.25 m beside it, and these put every soldier above their box.
uint32_t FirstSoldierX(Calculation& to, uint32_t count) { return to.Subtract(to.Multiply(count, to.Fraction(2955, 10000)), to.Fraction(5501, 10000)); }
uint32_t SoldierStep(Calculation& to) { return to.Subtract(to.Fraction(0, 1), to.Fraction(591, 1000)); }
uint32_t SoldierZ(Calculation& to, uint32_t count) { return to.Subtract(to.Fraction(4289, 1000), to.Multiply(count, to.Fraction(6673, 10000))); }

// The game has places for up to eleven players in two rows. Teams of more than six get one row of their own, which is as
// wide as the one of six: smaller boxes, and soldiers further back.
void FitStartLineup(GraphEditor& editor) {
    const uint32_t places = editor.Variable("Team Max Players"), team = editor.Variable("Player Team");
    uint32_t nextId = kFirstNewNode;
    // The server names the match's own team size, which added players exceed.
    AtEdge(editor, nextId, kTeamPlaces, [&](Calculation& to, const Graph& graph, const Edge& edge) {
        const uint32_t players = to.Native("native:ArrayCount", {to.Connect(to.Repeat(kTeamPlayers), {to.Get(team), to.Repeat(kNoSpectators), to.Repeat(kLocalFirst)})});
        const uint32_t most = to.Of("Comparison/Max", {});
        editor.AddEdge(graph, {edge[0], edge[1], most, 1});
        editor.Reroute(graph, edge, to.Connect(most, {to.Min(players, to.Number(kLargestTeam))}, 2));
    });
    const auto replace = [&](const uint32_t (&nodes)[2], const auto& value) {
        AtEdge(editor, nextId, nodes, [&](Calculation& to, const Graph&, const Edge& edge) {
            to.Unless(to.IsUpTo(to.Get(places), kUsualTeam), edge, value(to));
        });
    };
    const auto count = [&](Calculation& to) { return to.Real(to.Get(places)); };

    replace(kSlots, [&](Calculation& to) { return to.First(to.Array(kSlotOrder), to.Get(places)); });
    replace(kPlaceLoop, [&](Calculation& to) { return to.Get(places); });
    // Six boxes are 0.9 times their size and take 1680 units, at a height of 230.
    replace(kBoxScale, [&](Calculation& to) { return to.Divide(to.Fraction(54, 10), count(to)); });
    replace(kBoxPositions, [&](Calculation& to) {
        const uint32_t left = to.Subtract(to.Divide(to.Fraction(840, 1), count(to)), to.Fraction(840, 1));
        const uint32_t step = to.Of("Vector/Combine2", {to.Divide(to.Fraction(1680, 1), count(to)), to.Fraction(0, 1)});
        return to.Of("Array/Generate Array", {to.Of("Vector/Combine2", {left, to.Fraction(230, 1)}), step, to.Get(places)});
    });
    replace(kSoldierSpacing, [&](Calculation& to) { return to.Fraction(1, 1); });
    replace(kSoldierX, [&](Calculation& to) {
        return to.Of("Array/Generate Array", {FirstSoldierX(to, count(to)), SoldierStep(to), to.Get(places)});
    });
    replace(kSoldierZ, [&](Calculation& to) {
        return to.Native("native:ArrayFilled", {SoldierZ(to, count(to)), to.Get(places)});
    });
    replace(kTitleDistance, [&](Calculation& to) { return to.Of("Arithmetic/Add", {to.Multiply(count(to), to.Fraction(6673, 10000)), to.Fraction(4, 10)}); });
    const Graph poses = editor.GraphWith(kStartPoses);
    if (editor.IsWhole()) editor.AddEdge(poses, {kStartPose, 0, kStartPoses, kLargestTeam});
}

// The local player's soldier walks to their place in the row while the menu turns into the lineup.
void FitLocalSoldier(GraphEditor& editor) {
    const uint32_t inLineup = editor.Variable("To Prematch Transition Value");
    uint32_t nextId = kFirstNewNode;
    for (const auto& position : kLocalPositions) {
        AtEdge(editor, nextId, position, [&](Calculation& to, const Graph& graph, const Edge& edge) {
            const auto team = [&] { return to.Native("OrganizedPvP:GetTeamForLocalPlayer"); };
            const auto places = [&] {
                const uint32_t layout = to.Native("OrganizedPvP:GetTeamLayout"), size = to.Native("native:ArrayEnsureNotEmptyNode");
                editor.AddEdge(graph, {team(), 0, layout, 0});
                editor.AddEdge(graph, {layout, kFirstOutput, size, 1});
                to.Connect(size, {to.Number(0)}, 2);
                const uint32_t players = to.Native("native:ArrayCount", {to.Native("OrganizedPvP:GetPlayerUIDsForTeam", {team(), to.False(), to.True()})});
                return to.Max(size, to.Min(players, to.Number(kLargestTeam)));
            };
            const uint32_t x = to.Of("Arithmetic/Add", {FirstSoldierX(to, to.Real(places())), to.Multiply(SoldierStep(to), to.Fraction(kLocalPlace, 1))});
            const uint32_t z = SoldierZ(to, to.Real(places()));
            to.Unless(to.IsUpTo(places(), kUsualTeam), edge, to.Of("Vector/Combine3",
                {to.Multiply(x, to.Get(inLineup)), to.Fraction(0, 1), to.Multiply(z, to.Get(inLineup))}));
        });
    }
}

// The lists grow upwards into the chat, so more than eight rows get smaller together.
void FitTeamLists(GraphEditor& editor) {
    const uint32_t rows = editor.Variable("Max group size"), players = editor.Variable("Players UIDs");
    uint32_t nextId = kFirstNewNode;
    AtEdge(editor, nextId, kListRows, [&](Calculation& to, const Graph& graph, const Edge& edge) {
        editor.Reroute(graph, edge, to.Max(edge[0], to.Min(to.Native("native:ArrayCount", {to.Get(players)}), to.Number(kLargestTeam))));
    });
    const auto size = [&](Calculation& to) { return to.Divide(to.Fraction(84, 10), to.Real(to.Get(rows))); };
    const auto isUsual = [&](Calculation& to) { return to.IsUpTo(to.Get(rows), 8); };
    for (const auto& window : kListSizes) {
        AtEdge(editor, nextId, window, [&](Calculation& to, const Graph&, const Edge& edge) {
            to.Unless(isUsual(to), edge, to.Of("Vector/Combine2", {size(to), size(to)}));
        });
    }
    // This one's position is in units of its size.
    AtEdge(editor, nextId, kMissingSize, [&](Calculation& to, const Graph&, const Edge& edge) {
        to.Unless(isUsual(to), edge, to.Multiply(edge[0], to.Of("Vector/Combine3", {size(to), size(to), size(to)})));
    });
    AtEdge(editor, nextId, kMissingPosition, [&](Calculation& to, const Graph&, const Edge& edge) {
        to.Unless(isUsual(to), edge, to.Divide(edge[0], to.Of("Vector/Combine3", {size(to), size(to), size(to)})));
    });
}

// A lobby for more than twelve players lists them in two columns.
void FitLobby(GraphEditor& editor) {
    const uint32_t places = editor.Variable("Max Players"), listWidth = editor.Variable("Player List Width");
    const uint32_t rowWidth = editor.NewVariable("Fitted Row Width", "Player List Width");
    const uint32_t rowHeight = editor.Variable("Player Button Deseslected Height"), rowSpacing = editor.Variable("Calculated List Spacing");
    const Graph update = editor.GraphWith(kSetListWidth), list = editor.GraphWith(kPlayerList);
    const Edge content = editor.EdgeBetween(list, kPlayerLoop, kPlayerList);
    if (!editor.IsWhole()) return;
    uint32_t nextId = kFirstNewNode;

    Calculation toWidth(editor, update, nextId);
    const uint32_t half = toWidth.Divide(toWidth.Subtract(toWidth.Get(listWidth), toWidth.Fraction(kColumnGap, 1)), toWidth.Fraction(2, 1));
    const uint32_t setWidth = toWidth.Set(rowWidth, toWidth.Of("Comparison/Select",
        {toWidth.IsUpTo(toWidth.Get(places), kRowsInColumn), toWidth.Get(listWidth), half}));
    editor.MakeRoom(update, kLobbyUpdate, kListWidthPin + 1, kLastLobbyPin);
    editor.AddEdge(update, {setWidth, kSetDone, kLobbyUpdate, kListWidthPin + 1});
    for (const uint32_t node : kRowWidths) editor.Replace(node, toWidth.GetKind(rowWidth));

    // The game's own graphs never draw the same row from two loops, so one loop fills either the list or a grid in it.
    Calculation to(editor, list, nextId);
    const uint32_t grid = to.Native("UI:StackGrid");
    for (const auto& [constant, pin] : kListPins) editor.AddEdge(list, {constant, 0, grid, pin});
    editor.AddEdge(list, {kPlayerLoop, 0, grid, kFirstItemPin});
    editor.AddEdge(list, {to.Pair(kColumnGap, 0), 0, grid, kSpacingPin});
    editor.AddEdge(list, {to.False(), 0, grid, kGridFlagPin});
    editor.AddEdge(list, {to.False(), 0, grid, kGridOtherFlagPin});
    editor.AddEdge(list, {to.Number(kRowsInColumn), 0, grid, kGridRowPin});
    editor.AddEdge(list, {to.Of("Vector/Combine2", {to.Get(rowWidth), to.Of("Arithmetic/Add", {to.Get(rowHeight), to.Get(rowSpacing)})}), 0, grid, kGridItemPin});
    editor.Reroute(list, content, to.Native("native:SelectExecution", {to.IsUpTo(to.Get(places), kRowsInColumn), kPlayerLoop, grid}));

    // A grid has no place for the card that opens in the selected row.
    AtEdge(editor, nextId, kOpenCards, [&](Calculation& cards, const Graph&, const Edge& edge) {
        cards.Unless(cards.IsUpTo(cards.Get(places), kRowsInColumn), edge, cards.Native("native:ArrayFilled", {cards.Fraction(0, 1), cards.Get(places)}));
    });
}

void WrapTeamRow(GraphEditor& editor) {
    const uint32_t teammates = editor.Variable("Team Agents");
    const Graph graph = editor.GraphWith(kTeamRow);
    const Edge count = editor.EdgeBetween(graph, kTeamSize, kTeamLoop);
    const uint32_t grid = editor.Kind(kFactionGrid);
    if (!editor.IsWhole()) return;
    uint32_t nextId = kFirstNewNode;
    Calculation to(editor, graph, nextId);

    const uint32_t places = to.Of("Comparison/Max", {});
    editor.AddEdge(graph, {kTeamSize, count[1], places, 1});
    to.Connect(places, {to.Of("Arithmetic/Add", {to.Native("native:ArrayCount", {to.Get(teammates)}), to.Number(1)})}, 2);
    editor.Reroute(graph, count, places);

    editor.Disconnect(graph, kTeamRow, kSpacingPin, kSpacingPin);
    editor.Disconnect(graph, kTeamRow, kPaddingPin + 1, kLastStackPin);
    editor.Replace(kTeamRow, grid);
    editor.AddEdge(graph, {to.Pair(kPlaceSpacing, kPlaceSpacing), 0, kTeamRow, kSpacingPin});
    editor.AddEdge(graph, {to.False(), 0, kTeamRow, kGridFlagPin});
    editor.AddEdge(graph, {to.False(), 0, kTeamRow, kGridOtherFlagPin});
    editor.AddEdge(graph, {to.Number(kPlacesInRow), 0, kTeamRow, kGridRowPin});
    editor.AddEdge(graph, {to.Repeat(kPlaceSize), 0, kTeamRow, kGridItemPin});
}

struct Change {
    std::string_view mention;  // a text that the document has, to look no further into others
    uint32_t nodes[2];
    void (*apply)(GraphEditor& editor);
};
constexpr Change kChanges[] = {
    {"Table Index to Data Lookup Index", {kUpdate, kPlayerInTeam}, FitScoreboard},
    {"Players Inviting To Quick Party", {kTeamResult, kSetPlayers}, FitEndLineup},
    {"Characters Base X Positions", {kTeamPlayers, kStartPoses}, FitStartLineup},
    {"To Prematch Transition Value", {350556, 345598}, FitLocalSoldier},
    {"Max group size", {8450, 9156}, FitTeamLists},
    {"CACHE_LOBBY_PLAYERS", {kPlayerList, kSetListWidth}, FitLobby},
    {"Team Comp Hover Index", {kTeamRow, kPlaceSize}, WrapTeamRow},
};

}  // namespace

std::vector<uint8_t> FitLargeMatches(std::span<const uint8_t> document) {
    // Its bytes are only searched when it can be one of the graphs at all.
    constexpr size_t kMinSize = 0x3000, kMaxSize = 0x40000;
    if (document.size() < kMinSize || document.size() > kMaxSize) return {};
    for (const Change& change : kChanges) {
        if (!Mentions(document, change.mention)) continue;
        MapDocument map;
        if (!MapDocument::Read(document, map)) return {};
        GraphEditor editor(map);
        for (const uint32_t node : change.nodes) {
            if (editor.GraphWith(node).nodes == MapDocument::kNoObject) return {};
        }
        change.apply(editor);
        if (!editor.IsWhole()) return {};
        std::vector<uint8_t> edited = map.Ordered().Write();
        return MapDocument::Read(edited, map) ? edited : std::vector<uint8_t>();
    }
    return {};
}

}  // namespace bc::Game

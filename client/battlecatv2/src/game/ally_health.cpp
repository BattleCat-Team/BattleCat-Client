#include "game/ally_health.h"
#include "game/graph_editor.h"

namespace bc::Game {

namespace {

// Season 3 (main_1963): nodes of `Agent Label`, by their ids.
constexpr uint32_t kIsAlly = 141565;
constexpr uint32_t kIsAllyOrDisguised = 142054;
constexpr uint32_t kChooseLayout = 141564;  // the allies' layout with a name and an arrow, or the enemies' with a health bar
constexpr uint32_t kIsVisible = 141417;
constexpr uint32_t kIfVisible = 141415;  // draws the enemies' layout
constexpr uint32_t kIsGameMode = 147892;
constexpr uint32_t kGameMode = 147891;
constexpr uint32_t kPracticeMode = 147893;
// The graph's new nodes. Its own ids end before these.
enum : uint32_t { kModeNow = 149901, kPractice, kInPractice, kNotInPractice, kPlainAlly, kIsAllyToo, kMayShow };
constexpr uint32_t kGameModePin = static_cast<uint32_t>(-1);  // its only output

}  // namespace

std::vector<uint8_t> ShowAllyHealth(std::span<const uint8_t> document) {
    // Its bytes are only searched when it can be the graph at all.
    constexpr size_t kMaxSize = 0x10000;
    if (document.size() > kMaxSize || !Mentions(document, "Status Icon Lowest Opacity")) return {};
    MapDocument map;
    if (!MapDocument::Read(document, map)) return {};
    GraphEditor editor(map);
    const GraphEditor::Graph layouts = editor.GraphWith(kChooseLayout), plate = editor.GraphWith(kIfVisible);
    if (layouts.nodes == MapDocument::kNoObject || plate.nodes == MapDocument::kNoObject) return {};

    // In Practice an ally is no longer one that gets the plain layout.
    editor.AddNode(layouts, kModeNow, editor.Kind(kGameMode));
    editor.AddNode(layouts, kPractice, editor.Kind(kPracticeMode));
    editor.AddNode(layouts, kInPractice, editor.Kind(kIsGameMode));
    editor.AddNode(layouts, kNotInPractice, editor.Kind("native:Not"));
    editor.AddNode(layouts, kPlainAlly, editor.Kind("native:And"));
    editor.Reroute(layouts, {kIsAlly, 0, kIsAllyOrDisguised, 1}, kPlainAlly);
    editor.AddEdge(layouts, {kModeNow, kGameModePin, kInPractice, 1});
    editor.AddEdge(layouts, {kPractice, 0, kInPractice, 2});
    editor.AddEdge(layouts, {kInPractice, 0, kNotInPractice, 1});
    editor.AddEdge(layouts, {kIsAlly, 0, kPlainAlly, 1});
    editor.AddEdge(layouts, {kNotInPractice, 0, kPlainAlly, 2});
    // The other layout waits until an enemy is seen; an ally always is.
    editor.AddNode(plate, kIsAllyToo, editor.Kind(kIsAlly));
    editor.AddNode(plate, kMayShow, editor.Kind(kIsAllyOrDisguised));
    editor.Reroute(plate, {kIsVisible, 0, kIfVisible, 1}, kMayShow);
    editor.AddEdge(plate, {kIsVisible, 0, kMayShow, 1});
    editor.AddEdge(plate, {kIsAllyToo, 0, kMayShow, 2});
    if (!editor.IsWhole()) return {};

    std::vector<uint8_t> edited = map.Ordered().Write();
    return MapDocument::Read(edited, map) ? edited : std::vector<uint8_t>();
}

}  // namespace bc::Game

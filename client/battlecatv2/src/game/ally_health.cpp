#include "game/ally_health.h"
#include <algorithm>
#include <array>
#include <functional>
#include <string_view>
#include "game/map_document.h"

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
constexpr uint32_t kEdge = 6;

using Edge = std::array<uint32_t, 4>;  // from a node's pin to another's

struct Graph {
    uint32_t nodes = MapDocument::kNoObject;
    uint32_t edges = MapDocument::kNoObject;
};

class Editor {
public:
    explicit Editor(MapDocument& map) : m_map(map) {}

    Graph GraphWith(uint32_t node) {
        for (uint32_t i = 0; i < m_map.objects.size(); ++i) {
            const Graph graph{Child(i, "nodesById"), Child(i, "connectionsById")};
            if (graph.edges != MapDocument::kNoObject && m_map.Find(graph.nodes, node) != nullptr) return graph;
        }
        return {};
    }

    // What a node of any graph is, for another node of the same kind.
    uint32_t Kind(uint32_t node) {
        const uint32_t* kind = m_map.Find(GraphWith(node).nodes, node);
        return kind != nullptr ? *kind : Failed();
    }
    uint32_t Kind(std::string_view type) {
        for (uint32_t i = 0; i < m_map.objects.size(); ++i) {
            const uint32_t* value = m_map.Find(i, "type");
            if (value != nullptr && (*value & 7) == 2 && m_map.texts[*value >> 3].text == type && m_map.objects[i].words[1] == 1) {
                return MapDocument::Reference(i);
            }
        }
        return Failed();
    }

    void AddNode(const Graph& graph, uint32_t id, uint32_t kind) {
        std::vector<uint32_t>& words = m_map.objects[graph.nodes].words;
        words.push_back(kind);
        words.insert(words.begin() + 2 + words[0] + words[1], MapDocument::IntegerValue(id));
        ++words[1];
    }

    // The game's own edges go by the pin they lead to.
    void AddEdge(const Graph& graph, const Edge& edge) {
        const uint32_t added = MapDocument::Reference(m_map.Add({kEdge, false, {edge.begin(), edge.end()}}));
        std::vector<uint32_t>& words = m_map.objects[graph.edges].words;
        const auto end = words.begin() + 2 + words[0];
        const auto later = std::find_if(words.begin() + 2, end, [&](uint32_t other) {
            const uint32_t object = m_map.Referenced(other);
            return object != MapDocument::kNoObject && static_cast<int32_t>(m_map.objects[object].words[3]) > static_cast<int32_t>(edge[3]);
        });
        words.insert(later, added);
        ++words[0];
    }

    // Puts another source in place of the one at the end of `edge`.
    void Reroute(const Graph& graph, const Edge& edge, uint32_t from) {
        const std::vector<uint32_t> old(edge.begin(), edge.end());
        for (size_t i = 0; i < m_map.objects[graph.edges].words[0]; ++i) {
            const uint32_t object = m_map.Referenced(m_map.objects[graph.edges].words[2 + i]);
            if (object == MapDocument::kNoObject || m_map.objects[object].type != kEdge || m_map.objects[object].words != old) continue;
            const uint32_t rerouted = m_map.Add({kEdge, false, {from, 0, edge[2], edge[3]}});
            m_map.objects[graph.edges].words[2 + i] = MapDocument::Reference(rerouted);
            return;
        }
        Failed();
    }

    bool IsWhole() const { return m_whole; }

private:
    uint32_t Failed() { m_whole = false; return 0; }

    uint32_t Child(uint32_t node, std::string_view key) {
        const uint32_t* value = m_map.Find(node, key);
        const uint32_t child = value != nullptr ? m_map.Referenced(*value) : MapDocument::kNoObject;
        return child != MapDocument::kNoObject && m_map.objects[child].type == MapDocument::kNode ? child : MapDocument::kNoObject;
    }

    MapDocument& m_map;
    bool m_whole = true;
};

bool Mentions(std::span<const uint8_t> document, std::string_view text) {
    const std::vector<uint8_t> bytes(text.begin(), text.end());
    return std::search(document.begin(), document.end(), std::boyer_moore_horspool_searcher(bytes.begin(), bytes.end())) != document.end();
}

}  // namespace

std::vector<uint8_t> ShowAllyHealth(std::span<const uint8_t> document) {
    // Its bytes are only searched when it can be the graph at all.
    constexpr size_t kMaxSize = 0x10000;
    if (document.size() > kMaxSize || !Mentions(document, "Status Icon Lowest Opacity")) return {};
    MapDocument map;
    if (!MapDocument::Read(document, map)) return {};
    Editor editor(map);
    const Graph layouts = editor.GraphWith(kChooseLayout), plate = editor.GraphWith(kIfVisible);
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

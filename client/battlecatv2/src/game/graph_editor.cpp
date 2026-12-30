#include "game/graph_editor.h"
#include <algorithm>
#include <functional>
#include <vector>

namespace bc::Game {

GraphEditor::Graph GraphEditor::GraphWith(uint32_t node) {
    for (uint32_t i = 0; i < m_map.objects.size(); ++i) {
        const Graph graph{Child(i, "nodesById"), Child(i, "connectionsById")};
        if (graph.edges != MapDocument::kNoObject && m_map.Find(graph.nodes, node) != nullptr) return graph;
    }
    return {};
}

uint32_t GraphEditor::Kind(uint32_t node) {
    const uint32_t* kind = m_map.Find(GraphWith(node).nodes, node);
    return kind != nullptr ? *kind : Failed();
}

uint32_t GraphEditor::Kind(std::string_view type) {
    for (uint32_t i = 0; i < m_map.objects.size(); ++i) {
        const uint32_t* value = m_map.Find(i, "type");
        if (value != nullptr && (*value & 7) == 2 && m_map.texts[*value >> 3].text == type && m_map.objects[i].words[1] == 1) {
            return MapDocument::Reference(i);
        }
    }
    return Failed();
}

uint32_t GraphEditor::NewKind(std::initializer_list<std::pair<std::string_view, uint32_t>> values) {
    std::vector<std::pair<uint32_t, uint32_t>> pairs;
    for (const auto& [name, value] : values) {
        const auto key = std::find_if(m_map.texts.begin(), m_map.texts.end(), [&](const MapDocument::Text& text) { return text.isKey && text.text == name; });
        if (key == m_map.texts.end()) return Failed();
        pairs.emplace_back(MapDocument::TextValue(static_cast<uint32_t>(key - m_map.texts.begin())), value);
    }
    std::sort(pairs.begin(), pairs.end());
    std::vector<uint32_t> words{0, static_cast<uint32_t>(pairs.size())};
    for (const auto& pair : pairs) words.push_back(pair.first);
    for (const auto& pair : pairs) words.push_back(pair.second);
    return MapDocument::Reference(m_map.Add({MapDocument::kNode, false, std::move(words)}));
}

uint32_t GraphEditor::Text(std::string_view text) {
    const auto known = std::find_if(m_map.texts.begin(), m_map.texts.end(), [&](const MapDocument::Text& other) { return other.text == text; });
    return MapDocument::TextValue(known != m_map.texts.end() ? static_cast<uint32_t>(known - m_map.texts.begin()) : m_map.AddText(text));
}

void GraphEditor::AddNode(const Graph& graph, uint32_t id, uint32_t kind) {
    std::vector<uint32_t>& words = m_map.objects[graph.nodes].words;
    const uint32_t key = MapDocument::IntegerValue(id);
    const auto keys = words.begin() + 2 + words[0], end = keys + words[1];
    const auto place = std::lower_bound(keys, end, key) - keys;
    words.insert(end + place, kind);
    words.insert(words.begin() + 2 + words[0] + place, key);
    ++words[1];
}

// The game's own edges go by the pin they lead to.
void GraphEditor::AddEdge(const Graph& graph, const Edge& edge) {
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

GraphEditor::Edge GraphEditor::EdgeBetween(const Graph& graph, uint32_t from, uint32_t to) {
    for (size_t i = 0; i < m_map.objects[graph.edges].words[0]; ++i) {
        const uint32_t object = m_map.Referenced(m_map.objects[graph.edges].words[2 + i]);
        if (object == MapDocument::kNoObject || m_map.objects[object].type != kEdge) continue;
        const std::vector<uint32_t>& words = m_map.objects[object].words;
        if (words[0] == from && words[2] == to) return {words[0], words[1], words[2], words[3]};
    }
    Failed();
    return {};
}

void GraphEditor::MakeRoom(const Graph& graph, uint32_t to, uint32_t first, uint32_t last) {
    std::vector<Edge> moved;
    std::vector<uint32_t>& words = m_map.objects[graph.edges].words;
    for (size_t i = 0; i < words[0];) {
        const uint32_t object = m_map.Referenced(words[2 + i]);
        const std::vector<uint32_t>* edge = object != MapDocument::kNoObject && m_map.objects[object].type == kEdge ? &m_map.objects[object].words : nullptr;
        if (edge == nullptr || (*edge)[2] != to || (*edge)[3] < first || (*edge)[3] > last) {
            ++i;
            continue;
        }
        moved.push_back({(*edge)[0], (*edge)[1], to, (*edge)[3] + 1});
        words.erase(words.begin() + 2 + i);
        --words[0];
    }
    for (const Edge& edge : moved) AddEdge(graph, edge);
}

void GraphEditor::Reroute(const Graph& graph, const Edge& edge, uint32_t from) {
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

uint32_t GraphEditor::Child(uint32_t node, std::string_view key) {
    const uint32_t* value = m_map.Find(node, key);
    const uint32_t child = value != nullptr ? m_map.Referenced(*value) : MapDocument::kNoObject;
    return child != MapDocument::kNoObject && m_map.objects[child].type == MapDocument::kNode ? child : MapDocument::kNoObject;
}

bool Mentions(std::span<const uint8_t> document, std::string_view text) {
    const std::vector<uint8_t> bytes(text.begin(), text.end());
    return std::search(document.begin(), document.end(), std::boyer_moore_horspool_searcher(bytes.begin(), bytes.end())) != document.end();
}

}  // namespace bc::Game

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

GraphEditor::Graph GraphEditor::GraphWith(uint32_t from, uint32_t to) {
    for (uint32_t i = 0; i < m_map.objects.size(); ++i) {
        const Graph graph{Child(i, "nodesById"), Child(i, "connectionsById")};
        if (graph.nodes != MapDocument::kNoObject && graph.edges != MapDocument::kNoObject
            && FindEdge(graph.edges, from, to) < m_map.objects[graph.edges].words[0]) return graph;
    }
    Failed();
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

uint32_t GraphEditor::Described(std::string_view name) {
    const uint32_t variables = Child(m_map.Referenced(m_map.root), "variables");
    if (variables == MapDocument::kNoObject) return MapDocument::kNoObject;
    for (uint32_t i = 0; i < m_map.objects[variables].words[0]; ++i) {
        const uint32_t variable = m_map.Referenced(m_map.objects[variables].words[2 + i]);
        const uint32_t* text = variable != MapDocument::kNoObject ? m_map.Find(variable, "name") : nullptr;
        if (text != nullptr && (*text & 7) == 2 && m_map.texts[*text >> 3].text == name) return variable;
    }
    return MapDocument::kNoObject;
}

uint32_t GraphEditor::Variable(std::string_view name) {
    const uint32_t variable = Described(name);
    const uint32_t* id = variable != MapDocument::kNoObject ? m_map.Find(variable, "varId") : nullptr;
    return id != nullptr ? *id : Failed();
}

uint32_t GraphEditor::NewVariable(std::string_view name, std::string_view like) {
    const uint32_t variables = Child(m_map.Referenced(m_map.root), "variables"), other = Described(like);
    const uint32_t otherId = other != MapDocument::kNoObject ? m_map.Referenced(Variable(like)) : MapDocument::kNoObject;
    if (otherId == MapDocument::kNoObject) return Failed();
    MapDocument::Object id = m_map.objects[otherId];
    // The ids are random, so one next to another is free.
    ++id.words.back();
    id.shared = false;
    const uint32_t newId = MapDocument::Reference(m_map.Add(std::move(id)));
    const uint32_t variable = m_map.Add(m_map.objects[other]);
    m_map.objects[variable].shared = false;
    *m_map.Find(variable, "name") = Text(name);
    *m_map.Find(variable, "varId") = newId;
    std::vector<uint32_t>& words = m_map.objects[variables].words;
    words.insert(words.begin() + 2 + words[0], MapDocument::Reference(variable));
    ++words[0];
    return newId;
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

void GraphEditor::Replace(uint32_t node, uint32_t kind) {
    uint32_t* old = m_map.Find(GraphWith(node).nodes, node);
    if (old != nullptr) *old = kind;
    else Failed();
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
    const std::vector<uint32_t>& list = m_map.objects[graph.edges].words;
    const size_t place = FindEdge(graph.edges, from, to);
    if (place == list[0]) {
        Failed();
        return {};
    }
    const std::vector<uint32_t>& words = m_map.objects[m_map.Referenced(list[2 + place])].words;
    return {words[0], words[1], words[2], words[3]};
}

size_t GraphEditor::FindEdge(uint32_t edges, uint32_t from, uint32_t to) const {
    const std::vector<uint32_t>& list = m_map.objects[edges].words;
    size_t i = 0;
    for (; i < list[0]; ++i) {
        const uint32_t object = m_map.Referenced(list[2 + i]);
        if (object == MapDocument::kNoObject || m_map.objects[object].type != kEdge) continue;
        const std::vector<uint32_t>& words = m_map.objects[object].words;
        if (words[0] == from && words[2] == to) break;
    }
    return i;
}

std::vector<GraphEditor::Edge> GraphEditor::TakeEdges(const Graph& graph, uint32_t to, uint32_t first, uint32_t last) {
    std::vector<Edge> taken;
    std::vector<uint32_t>& words = m_map.objects[graph.edges].words;
    for (size_t i = 0; i < words[0];) {
        const uint32_t object = m_map.Referenced(words[2 + i]);
        const std::vector<uint32_t>* edge = object != MapDocument::kNoObject && m_map.objects[object].type == kEdge ? &m_map.objects[object].words : nullptr;
        if (edge == nullptr || (*edge)[2] != to || (*edge)[3] < first || (*edge)[3] > last) {
            ++i;
            continue;
        }
        taken.push_back({(*edge)[0], (*edge)[1], to, (*edge)[3]});
        words.erase(words.begin() + 2 + i);
        --words[0];
    }
    return taken;
}

void GraphEditor::MakeRoom(const Graph& graph, uint32_t to, uint32_t first, uint32_t last) {
    for (const Edge& edge : TakeEdges(graph, to, first, last)) AddEdge(graph, {edge[0], edge[1], to, edge[3] + 1});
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

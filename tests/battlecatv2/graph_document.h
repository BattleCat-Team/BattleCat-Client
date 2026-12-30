#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <initializer_list>
#include <utility>
#include <vector>
#include "game/map_document.h"

// Small documents with graphs, for the tests of their changes.
namespace GraphDocument {

using bc::Game::MapDocument;

constexpr uint32_t kEdge = 6;
constexpr uint32_t kOnlyOutput = static_cast<uint32_t>(-1);
using Edge = std::array<uint32_t, 4>;

inline uint32_t Key(MapDocument& map, const char* text) {
    for (uint32_t i = 0; i < map.texts.size(); ++i) {
        if (map.texts[i].isKey && map.texts[i].text == text) return MapDocument::TextValue(i);
    }
    map.texts.push_back({text, true});
    return MapDocument::TextValue(static_cast<uint32_t>(map.texts.size() - 1));
}

inline uint32_t Kind(MapDocument& map, const char* type) {
    const uint32_t key = Key(map, "type");
    return MapDocument::Reference(map.Add({MapDocument::kNode, false, {0, 1, key, MapDocument::TextValue(map.AddText(type))}}));
}

// A node with its keys in order, as in the game's own documents.
inline uint32_t Node(MapDocument& map, std::vector<std::pair<uint32_t, uint32_t>> values) {
    std::sort(values.begin(), values.end());
    std::vector<uint32_t> words{0, static_cast<uint32_t>(values.size())};
    for (const auto& value : values) words.push_back(value.first);
    for (const auto& value : values) words.push_back(value.second);
    return MapDocument::Reference(map.Add({MapDocument::kNode, false, std::move(words)}));
}

inline uint32_t Graph(MapDocument& map, std::initializer_list<std::pair<uint32_t, uint32_t>> nodes, std::initializer_list<Edge> edges) {
    std::vector<std::pair<uint32_t, uint32_t>> byId;
    for (const auto& [id, kind] : nodes) byId.emplace_back(MapDocument::IntegerValue(id), kind);
    std::vector<uint32_t> connections{static_cast<uint32_t>(edges.size()), 0};
    for (const Edge& edge : edges) connections.push_back(MapDocument::Reference(map.Add({kEdge, false, {edge.begin(), edge.end()}})));
    const uint32_t nodesKey = Key(map, "nodesById"), edgesKey = Key(map, "connectionsById");
    const uint32_t nodesValue = Node(map, std::move(byId));
    return Node(map, {{nodesKey, nodesValue}, {edgesKey, MapDocument::Reference(map.Add({MapDocument::kNode, false, connections}))}});
}

// Whether every node has its keys in order. The game searches them by halves and misses others.
inline bool KeysAreOrdered(const MapDocument& map) {
    return std::all_of(map.objects.begin(), map.objects.end(), [](const MapDocument::Object& object) {
        if (object.type != MapDocument::kNode) return true;
        const auto keys = object.words.begin() + 2 + object.words[0];
        return std::is_sorted(keys, keys + object.words[1]);
    });
}

inline bool HasEdge(const MapDocument& map, const Edge& edge) {
    return std::any_of(map.objects.begin(), map.objects.end(), [&](const MapDocument::Object& object) {
        return object.type == kEdge && std::equal(edge.begin(), edge.end(), object.words.begin());
    });
}

}

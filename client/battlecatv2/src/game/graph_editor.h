#pragma once
#include <array>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string_view>
#include <utility>
#include <vector>
#include "game/map_document.h"

namespace bc::Game {

// Changes the graphs in one of the game's user interface documents.
class GraphEditor {
public:
    // From a node's pin to another's.
    using Edge = std::array<uint32_t, 4>;
    static constexpr uint32_t kEdge = 6, kIntegers = 10;  // object types

    struct Graph {
        uint32_t nodes = MapDocument::kNoObject;
        uint32_t edges = MapDocument::kNoObject;
    };

    explicit GraphEditor(MapDocument& map) : m_map(map) {}

    Graph GraphWith(uint32_t node);
    // A node's id is only unique in its own graph, so an edge tells graphs apart better.
    Graph GraphWith(uint32_t from, uint32_t to);

    // What a node of any graph is, for another node of the same kind.
    uint32_t Kind(uint32_t node);
    uint32_t Kind(std::string_view type);
    // A kind the document lacks.
    uint32_t NewKind(std::initializer_list<std::pair<std::string_view, uint32_t>> values);
    uint32_t Text(std::string_view text);
    uint32_t Integers(uint32_t x, uint32_t y) { return MapDocument::Reference(m_map.Add({kIntegers, false, {x, y}})); }
    uint32_t File(std::string_view path) { return Text(path) | 4; }

    // The id of one of the document's variables, by its name.
    uint32_t Variable(std::string_view name);
    // Adds a variable of the same kind and start value as another.
    uint32_t NewVariable(std::string_view name, std::string_view like);

    // Kept in the order of the ids, by which the game looks for a node.
    void AddNode(const Graph& graph, uint32_t id, uint32_t kind);
    // Makes a node of any graph another kind, with the same edges.
    void Replace(uint32_t node, uint32_t kind);
    void AddEdge(const Graph& graph, const Edge& edge);
    // The edge between two nodes. All zero if there is none.
    Edge EdgeBetween(const Graph& graph, uint32_t from, uint32_t to);
    // Moves the edges to a node's pins from `first` to `last` on by one, which leaves `first` free.
    void MakeRoom(const Graph& graph, uint32_t to, uint32_t first, uint32_t last);
    // Removes the edges to a node's pins from `first` to `last`.
    void Disconnect(const Graph& graph, uint32_t to, uint32_t first, uint32_t last) { TakeEdges(graph, to, first, last); }
    // Puts another source in place of the one at the end of `edge`.
    void Reroute(const Graph& graph, const Edge& edge, uint32_t from);

    // False once something to work on was missing.
    bool IsWhole() const { return m_whole; }

private:
    uint32_t Failed() { m_whole = false; return 0; }
    std::vector<Edge> TakeEdges(const Graph& graph, uint32_t to, uint32_t first, uint32_t last);
    // The place of the edge between two nodes in the list of a graph's edges, or the size of the list.
    size_t FindEdge(uint32_t edges, uint32_t from, uint32_t to) const;
    uint32_t Child(uint32_t node, std::string_view key);
    // The object that describes a variable.
    uint32_t Described(std::string_view name);

    MapDocument& m_map;
    bool m_whole = true;
};

bool Mentions(std::span<const uint8_t> document, std::string_view text);

}

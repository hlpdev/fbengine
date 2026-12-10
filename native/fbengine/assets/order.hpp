#pragma once

// The order meshoptimizer gives a triangle list's triangles and vertices for the GPU, which the
// cooker gives a model it optimizes and the engine a model it loads from a game's source, so a
// debug build has the triangles and vertices of a release's cook, in the same order, and what goes
// by their order, as collision does, goes the same way in both.

#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace fbe::assets {

/// Where a triangle list's vertices go once it's ordered: each one's new index, or UINT32_MAX for
/// one no triangle uses, which is left out; and how many are kept.
struct vertex_order_t {
    std::vector<std::uint32_t> remap;
    std::size_t kept = 0;
};

/// Orders `indices`, a list of whole triangles of `vertices` vertices, in place: its triangles for
/// the GPU's vertex cache, and, by `points`, their positions' x, y, and z, to draw less over
/// themselves when there are points; then its vertices for the GPU's fetches, the indices made
/// theirs. Gives where the vertices go, which each attribute's values are put by.
vertex_order_t order_triangles(std::span<std::uint32_t> indices, std::size_t vertices,
                               std::span<const float> points);

/// `values`, one a vertex, each put where `order` sends its vertex, those it leaves out dropped;
/// none stay none.
template <typename T>
void reorder(std::vector<T>& values, const vertex_order_t& order) {
    if (values.empty()) {
        return;
    }
    std::vector<T> put(order.kept);
    for (std::size_t i = 0; i < values.size() && i < order.remap.size(); ++i) {
        if (order.remap[i] != UINT32_MAX) {
            put[order.remap[i]] = values[i];
        }
    }
    values = std::move(put);
}

} // namespace fbe::assets

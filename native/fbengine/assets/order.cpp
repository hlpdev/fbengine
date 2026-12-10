#include "assets/order.hpp"

#include <algorithm>
#include <meshoptimizer.h>

namespace fbe::assets {

vertex_order_t order_triangles(std::span<std::uint32_t> indices, std::size_t vertices,
                               std::span<const float> points) {
    std::vector<unsigned int> ordered(indices.size());
    meshopt_optimizeVertexCache(ordered.data(), indices.data(), indices.size(), vertices);
    if (points.empty()) {
        std::ranges::copy(ordered, indices.begin());
    } else {
        meshopt_optimizeOverdraw(indices.data(), ordered.data(), ordered.size(), points.data(),
                                 vertices, 3 * sizeof(float), 1.05F);
    }
    vertex_order_t order;
    order.remap.resize(vertices);
    order.kept = meshopt_optimizeVertexFetchRemap(order.remap.data(), indices.data(),
                                                  indices.size(), vertices);
    meshopt_remapIndexBuffer(indices.data(), indices.data(), indices.size(), order.remap.data());
    return order;
}

} // namespace fbe::assets

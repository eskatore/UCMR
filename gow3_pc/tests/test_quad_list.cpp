// A quad list drawn as a triangle list (video_core/renderer_vulkan/vk_quad_list.h): the indices
// written for draws with and without an index buffer. No game or Vulkan device needed.

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "video_core/renderer_vulkan/vk_quad_list.h"

namespace {

using namespace Vulkan::QuadList;

template <typename Index>
std::vector<Index> Triangles(const std::vector<Index>* quads, std::uint32_t quad_indices) {
    // One index more than is written, to see that nothing is written behind the last triangle.
    std::vector<Index> out(TriangleIndexCount(quad_indices) + 1, Index(0xABCD));
    WriteTriangleIndices(quads ? quads->data() : nullptr, quad_indices, sizeof(Index), out.data());
    assert(out.back() == Index(0xABCD));
    out.pop_back();
    return out;
}

/// Twice the signed area of the triangle a b c.
int Area(const int (*points)[2], std::uint32_t a, std::uint32_t b, std::uint32_t c) {
    return (points[b][0] - points[a][0]) * (points[c][1] - points[a][1]) -
           (points[c][0] - points[a][0]) * (points[b][1] - points[a][1]);
}

} // namespace

int main() {
    // Whole quads only: vertices behind the last whole quad are not drawn.
    assert(TriangleIndexCount(0) == 0 && TriangleIndexCount(3) == 0);
    assert(TriangleIndexCount(4) == 6 && TriangleIndexCount(7) == 6 && TriangleIndexCount(8) == 12);

    // Without an index buffer: vertex i of the draw is index i.
    assert((Triangles<std::uint16_t>(nullptr, 4) == std::vector<std::uint16_t>{0, 1, 2, 0, 2, 3}));
    assert((Triangles<std::uint32_t>(nullptr, 9) ==
            std::vector<std::uint32_t>{0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7}));
    // More vertices than a 16-bit index reaches.
    const auto big = Triangles<std::uint32_t>(nullptr, 70000);
    assert(big.size() == 105000 && big[104994] == 69996 && big[104999] == 69999);

    // With an index buffer the quad's own indices are used, of either size.
    const std::vector<std::uint16_t> quads16{7, 3, 9, 1, 40, 41, 42, 65535, 5};
    assert((Triangles(&quads16, 9) ==
            std::vector<std::uint16_t>{7, 3, 9, 7, 9, 1, 40, 41, 42, 40, 42, 65535}));
    const std::vector<std::uint32_t> quads32{100000, 2, 300000, 4};
    assert((Triangles(&quads32, 4) == std::vector<std::uint32_t>{100000, 2, 300000, 100000, 300000, 4}));

    // The two triangles cover the quad once and are wound as the quad is, whichever way that is.
    const int square[4][2] = {{0, 0}, {4, 0}, {4, 3}, {0, 3}};
    const int reversed[4][2] = {{0, 3}, {4, 3}, {4, 0}, {0, 0}};
    const auto corners = Triangles<std::uint16_t>(nullptr, 4);
    for (const auto* points : {square, reversed}) {
        const int first = Area(points, corners[0], corners[1], corners[2]);
        const int second = Area(points, corners[3], corners[4], corners[5]);
        const int outline = Area(points, 0, 1, 2) + Area(points, 0, 2, 3);
        assert(first != 0 && (first > 0) == (second > 0) && (first > 0) == (outline > 0));
        assert(first + second == outline && (outline == 24 || outline == -24));
    }

    std::printf("quad-list-test: ok\n");
    return 0;
}

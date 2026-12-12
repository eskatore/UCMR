// SPDX-FileCopyrightText: Copyright 2026 gow3_pc
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace Vulkan::QuadList {

/// gow3 12 Dec 2026 (Mac performance): the console's quad lists (four vertices per quad) are drawn
/// with tessellation, one patch per quad, because Vulkan has no quad primitive. Metal has no
/// tessellation stages of Vulkan's kind, so MoltenVK 1.4.2 (MVKCmdDraw::encode) runs the vertex and
/// tessellation control stages of every such draw in a compute encoder. That ends the render pass
/// the draw is in: the pass before the draw stores all its attachments, and a new pass loads them
/// all again to rasterize the patches. On an Apple M5 Pro each of Uncharted 3's about 25
/// full-screen quad draws a frame cost a pass split this way (Eska's Metal trace: every gap in the
/// GPU's work sat on one), about 6.5 ms of a 27 ms frame.
///
/// A quad is two triangles of its own four vertices, so with the switch on a quad list is drawn as
/// an indexed triangle list instead, in the render pass it belongs to, with no tessellation.
/// GOW3_QUAD_TRIANGLES=1 / 0 forces it on / off; unset, it is on where the driver is MoltenVK.
[[nodiscard]] inline bool DrawnAsTriangles(bool driver_is_moltenvk) {
    const char* env = std::getenv("GOW3_QUAD_TRIANGLES");
    return env && env[0] ? env[0] != '0' : driver_is_moltenvk;
}

/// The corners of the two triangles of a quad (v0 v1 v2 v3 around its outline): v0 v1 v2 and
/// v0 v2 v3, both wound as the quad is, as the tessellated quad's triangles are.
inline constexpr std::uint32_t TriangleCorners[6] = {0, 1, 2, 0, 2, 3};

/// The number of triangle-list indices of a quad list of `quad_indices` indices (vertices left
/// over after the last whole quad are not drawn).
[[nodiscard]] constexpr std::uint32_t TriangleIndexCount(std::uint32_t quad_indices) {
    return quad_indices / 4 * 6;
}

/// Writes the triangle-list indices of a quad list to `out` (TriangleIndexCount(quad_indices)
/// indices of `index_size` bytes, 2 or 4). `quads` is the quad list's index data in the same size,
/// or null for a draw without an index buffer (vertex i of the draw is index i).
inline void WriteTriangleIndices(const void* quads, std::uint32_t quad_indices,
                                 std::uint32_t index_size, void* out) {
    const auto* in = static_cast<const unsigned char*>(quads);
    auto* to = static_cast<unsigned char*>(out);
    for (std::uint32_t quad = 0; quad < quad_indices / 4; ++quad) {
        for (const std::uint32_t corner : TriangleCorners) {
            const std::uint32_t vertex = quad * 4 + corner;
            if (in) {
                std::memcpy(to, in + std::size_t(vertex) * index_size, index_size);
            } else if (index_size == 2) {
                const auto value = static_cast<std::uint16_t>(vertex);
                std::memcpy(to, &value, 2);
            } else {
                std::memcpy(to, &vertex, 4);
            }
            to += index_size;
        }
    }
}

} // namespace Vulkan::QuadList

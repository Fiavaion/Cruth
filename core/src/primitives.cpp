// SPDX-License-Identifier: MIT
#include "cruth/primitives.hpp"

#include <algorithm>
#include <cstdint>
#include <unordered_map>

#include "cruth/subdivide.hpp"

namespace cruth {

Mesh make_cube(float size) {
    const float h = size * 0.5f;
    Mesh m;
    m.reserve(8, 6, 24);
    for (int i = 0; i < 8; ++i) {
        m.add_vertex({(i & 1) ? h : -h, (i & 2) ? h : -h, (i & 4) ? h : -h});
    }
    // Counter-clockwise when seen from outside.
    m.add_face({0, 2, 3, 1});  // -Z
    m.add_face({4, 5, 7, 6});  // +Z
    m.add_face({0, 1, 5, 4});  // -Y
    m.add_face({2, 6, 7, 3});  // +Y
    m.add_face({0, 4, 6, 2});  // -X
    m.add_face({1, 3, 7, 5});  // +X
    return m;
}

Mesh make_dense_cube(int divisions, float size) {
    const int n = std::clamp(divisions, 1, 512);
    const float step = size / float(n), h = size * 0.5f;
    Mesh m;
    m.reserve(6 * std::size_t(n) * n + 2, 6 * std::size_t(n) * n, 24 * std::size_t(n) * n);
    // Vertices are keyed by their lattice point, so the sides share their edges and corners.
    std::unordered_map<std::uint32_t, Index> lattice;
    lattice.reserve(6 * std::size_t(n) * n + 2);
    auto vertex = [&](int x, int y, int z) {
        const auto key = std::uint32_t((x * (n + 1) + y) * (n + 1) + z);
        auto [it, added] = lattice.try_emplace(key, Index(m.vertex_count()));
        if (added) m.add_vertex({float(x) * step - h, float(y) * step - h, float(z) * step - h});
        return it->second;
    };
    for (int axis = 0; axis < 3; ++axis) {
        for (int side = 0; side < 2; ++side) {
            // u × v points out of the side, so (u, v) quads wind counter-clockwise seen from outside.
            const int u = side ? (axis + 1) % 3 : (axis + 2) % 3;
            const int v = side ? (axis + 2) % 3 : (axis + 1) % 3;
            auto corner = [&](int i, int j) {
                int c[3];
                c[axis] = side ? n : 0;
                c[u] = i;
                c[v] = j;
                return vertex(c[0], c[1], c[2]);
            };
            for (int j = 0; j < n; ++j) {
                for (int i = 0; i < n; ++i) {
                    m.add_face({corner(i, j), corner(i + 1, j), corner(i + 1, j + 1), corner(i, j + 1)});
                }
            }
        }
    }
    return m;
}

Mesh make_quad_sphere(int levels, float radius) {
    levels = std::clamp(levels, 0, 9);
    Mesh m = make_cube(2.0f);
    for (int i = 0; i < levels; ++i) {
        // A closed cube is always manifold, so subdivision cannot fail here.
        m = std::move(subdivide_catmull_clark(m)).value();
        // Re-project every level so the next level subdivides a round surface.
        for (auto& p : m.positions) p = normalize(p);
    }
    for (auto& p : m.positions) p = normalize(p) * radius;
    return m;
}

Mesh make_plane(int divisions, float size) {
    divisions = std::max(divisions, 1);
    const int n = divisions + 1;
    Mesh m;
    m.reserve(std::size_t(n) * n, std::size_t(divisions) * divisions, std::size_t(divisions) * divisions * 4);
    for (int z = 0; z < n; ++z) {
        for (int x = 0; x < n; ++x) {
            m.add_vertex({(float(x) / divisions - 0.5f) * size, 0.0f, (float(z) / divisions - 0.5f) * size});
        }
    }
    for (int z = 0; z < divisions; ++z) {
        for (int x = 0; x < divisions; ++x) {
            auto i = Index(z * n + x);
            m.add_face({i, i + Index(n), i + Index(n) + 1, i + 1});  // normal +Y
        }
    }
    return m;
}

}  // namespace cruth

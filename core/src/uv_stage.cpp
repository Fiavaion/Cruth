// SPDX-License-Identifier: MIT
#include "cruth/uv_stage.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <queue>
#include <tuple>

#include "cruth/tangents.hpp"

namespace cruth {

namespace {

std::uint64_t key_of(Index a, Index b) {
    if (a > b) std::swap(a, b);
    return (std::uint64_t(a) << 32) | b;
}

float point_segment_distance_sq(Vec3 p, Vec3 a, Vec3 b) {
    const Vec3 ab = b - a;
    const float len2 = length_squared(ab);
    const float t = len2 > 0 ? std::clamp(dot(p - a, ab) / len2, 0.0f, 1.0f) : 0.0f;
    return length_squared(p - (a + ab * t));
}

}  // namespace

Index nearest_vertex(const Mesh& mesh, const TriangleBVH& bvh, Vec3 p) {
    const auto hit = bvh.closest_point(p);
    if (!hit) return kInvalidIndex;
    Index best = kInvalidIndex;
    float best_d = std::numeric_limits<float>::max();
    for (Index v : mesh.face(bvh.face_of(hit->triangle))) {
        const float d = length_squared(mesh.positions[v] - p);
        if (d < best_d) {
            best_d = d;
            best = v;
        }
    }
    return best;
}

MeshEdge nearest_edge(const Mesh& mesh, const TriangleBVH& bvh, Vec3 p) {
    const auto hit = bvh.closest_point(p);
    if (!hit) return {kInvalidIndex, kInvalidIndex};
    const auto fv = mesh.face(bvh.face_of(hit->triangle));
    MeshEdge best{kInvalidIndex, kInvalidIndex};
    float best_d = std::numeric_limits<float>::max();
    for (std::size_t i = 0; i < fv.size(); ++i) {
        const Index a = fv[i], b = fv[(i + 1) % fv.size()];
        const float d = point_segment_distance_sq(p, mesh.positions[a], mesh.positions[b]);
        if (d < best_d) {
            best_d = d;
            best = {std::min(a, b), std::max(a, b)};
        }
    }
    return best;
}

SeamPath seam_path(const Mesh& mesh, const VertexAdjacency& adjacency, const TriangleBVH& bvh,
                   std::span<const Vec3> points) {
    SeamPath out;
    const std::size_t V = mesh.vertex_count();
    if (V == 0 || points.empty() || adjacency.offsets.size() != V + 1) return out;

    std::vector<Index> snapped;
    for (const Vec3& p : points) {
        const Index v = nearest_vertex(mesh, bvh, p);
        if (v != kInvalidIndex && (snapped.empty() || snapped.back() != v)) snapped.push_back(v);
    }
    if (snapped.size() < 2) return out;

    double edge_sum = 0;
    for (Index v = 0; v < V; ++v) {
        for (Index n : adjacency.of(v)) edge_sum += distance(mesh.positions[v], mesh.positions[n]);
    }
    const float mean_edge = adjacency.neighbors.empty() ? 0.0f : float(edge_sum / double(adjacency.neighbors.size()));

    // A* with the straight-line distance (consistent for edge lengths), so
    // nearby points explore only a thin band of the mesh.
    constexpr float kInf = std::numeric_limits<float>::infinity();
    std::vector<float> g(V, kInf);
    std::vector<Index> prev(V, kInvalidIndex);
    std::vector<Index> touched;
    std::size_t budget = 4 * V + 4096;
    using Item = std::tuple<float, float, Index>;  // estimate, cost so far, vertex
    for (std::size_t s = 1; s < snapped.size(); ++s) {
        const Index from = snapped[s - 1], to = snapped[s];
        const Vec3 target = mesh.positions[to];
        const float limit = kSeamDetour * distance(mesh.positions[from], target) + 2.0f * mean_edge;
        std::priority_queue<Item, std::vector<Item>, std::greater<>> open;
        g[from] = 0;
        touched.push_back(from);
        open.push({distance(mesh.positions[from], target), 0.0f, from});
        bool found = false;
        while (!open.empty() && budget > 0) {
            const float cost_v = std::get<1>(open.top());
            const Index v = std::get<2>(open.top());
            open.pop();
            if (cost_v > g[v]) continue;  // superseded entry
            if (v == to) {
                found = true;
                break;
            }
            --budget;
            for (Index n : adjacency.of(v)) {
                const float cost = g[v] + distance(mesh.positions[v], mesh.positions[n]);
                const float estimate = cost + distance(mesh.positions[n], target);
                if (estimate > limit || cost >= g[n]) continue;
                if (g[n] == kInf) touched.push_back(n);
                g[n] = cost;
                prev[n] = v;
                open.push({estimate, cost, n});
            }
        }
        if (found) {
            const std::size_t first = out.edges.size();
            for (Index v = to; v != from; v = prev[v]) out.edges.push_back({std::min(v, prev[v]), std::max(v, prev[v])});
            std::reverse(out.edges.begin() + std::ptrdiff_t(first), out.edges.end());
        } else {
            ++out.segments_skipped;
        }
        for (Index v : touched) {
            g[v] = kInf;
            prev[v] = kInvalidIndex;
        }
        touched.clear();
    }
    return out;
}

Result<std::vector<float>> uv_corner_buffer(const Mesh& mesh, const UVSet& uv) {
    auto tangents = compute_tangents(mesh, uv);
    if (!tangents) return tangents.error();
    const CornerTangents& t = tangents.value();
    const std::vector<Vec3> normals = mesh.vertex_normals();
    std::vector<float> out;
    out.reserve(mesh.triangle_count() * 3 * kUvCornerFloats);
    std::size_t corner = 0;
    for (std::size_t f = 0; f < mesh.face_count(); ++f) {
        const auto fv = mesh.face(f);
        const float chart = uv.face_chart.size() == mesh.face_count() ? float(uv.face_chart[f]) : 0.0f;
        for (std::size_t i = 1; i + 1 < fv.size(); ++i) {
            for (const std::size_t c : {std::size_t(0), i, i + 1}) {
                const Vec3 p = mesh.positions[fv[c]], n = normals[fv[c]], tan = t.tangent[corner];
                const Vec2 st = uv.corner(mesh, f, c);
                out.insert(out.end(), {p.x, p.y, p.z, n.x, n.y, n.z, st.x, st.y, tan.x, tan.y, tan.z, t.sign[corner], chart});
                ++corner;
            }
        }
    }
    return out;
}

std::vector<float> uv_layout_segments(const Mesh& mesh, const UVSet& uv) {
    std::vector<float> out;
    if (!uv.matches(mesh)) return out;
    // (edge key, face, corner) sorted by key groups the sides of every edge.
    std::vector<std::tuple<std::uint64_t, Index, Index>> sides;
    sides.reserve(mesh.corner_count());
    for (Index f = 0; f < mesh.face_count(); ++f) {
        const auto fv = mesh.face(f);
        for (Index i = 0; i < fv.size(); ++i) sides.emplace_back(key_of(fv[i], fv[(i + 1) % fv.size()]), f, i);
    }
    std::sort(sides.begin(), sides.end());
    const bool charts = uv.face_chart.size() == mesh.face_count();
    // UV index at the corner of face f holding vertex v.
    auto side_uvs = [&](Index f, Index i) {
        const std::size_t base = mesh.face_offsets()[f], n = mesh.face_size(f);
        return std::pair{uv.corner_uv[base + i], uv.corner_uv[base + (i + 1) % n]};
    };
    auto emit = [&](Index f, Index i, bool border) {
        const auto [a, b] = side_uvs(f, i);
        const Vec2 p = uv.uvs[a], q = uv.uvs[b];
        out.insert(out.end(), {p.x, p.y, q.x, q.y, border ? 1.0f : 0.0f});
    };
    for (std::size_t s = 0; s < sides.size();) {
        std::size_t e = s + 1;
        while (e < sides.size() && std::get<0>(sides[e]) == std::get<0>(sides[s])) ++e;
        bool interior = false;
        if (e - s == 2) {
            const auto [k0, f0, i0] = sides[s];
            const auto [k1, f1, i1] = sides[s + 1];
            // Opposite windings: side 0 runs a -> b, side 1 runs b -> a.
            const auto u0 = side_uvs(f0, i0), u1 = side_uvs(f1, i1);
            interior = f0 != f1 && (!charts || uv.face_chart[f0] == uv.face_chart[f1]) &&
                       ((u0.first == u1.second && u0.second == u1.first) || (u0 == u1));
        }
        if (interior) {
            emit(std::get<1>(sides[s]), std::get<2>(sides[s]), false);
        } else {
            for (std::size_t k = s; k < e; ++k) emit(std::get<1>(sides[k]), std::get<2>(sides[k]), true);
        }
        s = e;
    }
    return out;
}

std::vector<std::uint8_t> bake_preview_rgba8(const BakedMap& map) {
    const Image& img = map.image;
    const std::size_t texels = std::size_t(img.width) * std::size_t(img.height);
    std::vector<std::uint8_t> out(texels * 4, 255);
    if (img.channels <= 0 || img.pixels.size() < texels * std::size_t(img.channels)) return out;
    const bool curvature = map.map == BakeMap::Curvature;
    const bool offset = map.map == BakeMap::Height || map.map == BakeMap::VectorDisplacement || curvature;
    float scale = curvature ? map.scale : 0;
    if (offset && !(scale > 0)) {
        for (float v : img.pixels) {
            if (std::isfinite(v)) scale = std::max(scale, std::abs(v));
        }
    }
    auto byte = [](float v) {
        if (!std::isfinite(v)) v = 0.5f;
        return std::uint8_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
    };
    for (std::size_t t = 0; t < texels; ++t) {
        const float* px = &img.pixels[t * std::size_t(img.channels)];
        std::uint8_t* o = &out[t * 4];
        for (int c = 0; c < 3; ++c) {
            float v = px[img.channels >= 3 ? c : 0];
            if (offset) v = scale > 0 ? 0.5f + v / (2.0f * scale) : 0.5f;
            o[c] = byte(v);
        }
    }
    return out;
}

}  // namespace cruth

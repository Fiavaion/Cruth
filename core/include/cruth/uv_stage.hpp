// Cruth core — the interactive UV and bake stage: seam picking on the base
// mesh and the display buffers a shell draws (PRD U-02, U-03, K-01).
//
// Seams are undirected edges (a, b) with a < b. Painting snaps each stroke
// point to its nearest mesh vertex and joins consecutive vertices by the
// shortest edge path (Dijkstra on edge length), so a seam always runs along
// edges. The search is bounded so a stray far point cannot walk the whole
// mesh: a path may be at most kSeamDetour times the straight distance (plus
// two mean edge lengths), and one stroke may visit at most 4 x vertices.
// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "cruth/bake.hpp"
#include "cruth/bvh.hpp"
#include "cruth/mesh.hpp"
#include "cruth/result.hpp"
#include "cruth/uv.hpp"

namespace cruth {

using MeshEdge = std::pair<Index, Index>;

inline constexpr float kSeamDetour = 3.0f;

struct SeamPath {
    std::vector<MeshEdge> edges;            // a < b, in stroke order, may repeat
    std::size_t segments_skipped = 0;   // consecutive points with no path within the bound
};

// Mesh vertex nearest to p: the nearest corner of the polygon under p's closest point.
Index nearest_vertex(const Mesh& mesh, const TriangleBVH& bvh, Vec3 p);
// Polygon edge nearest to p (a < b), from the polygon under p's closest point.
// {kInvalidIndex, kInvalidIndex} for an empty mesh.
MeshEdge nearest_edge(const Mesh& mesh, const TriangleBVH& bvh, Vec3 p);
SeamPath seam_path(const Mesh& mesh, const VertexAdjacency& adjacency, const TriangleBVH& bvh,
                   std::span<const Vec3> points);

// Floats per corner in uv_corner_buffer: position xyz, normal xyz, uv,
// MikkTSpace tangent xyz + sign, chart id.
inline constexpr std::size_t kUvCornerFloats = 13;
// De-indexed triangle corners for a textured draw, fan-triangulated face by
// face (the bake's triangulation). Normals are Mesh::vertex_normals().
Result<std::vector<float>> uv_corner_buffer(const Mesh& mesh, const UVSet& uv);

// Floats per segment in uv_layout_segments: u0, v0, u1, v1, border (1 or 0).
inline constexpr std::size_t kUvSegmentFloats = 5;
// Polygon edges in UV space for a 2D layout view. An edge inside a chart (same
// chart and the same UVs on both sides) appears once with border 0; a chart
// border or mesh boundary appears once per side with border 1.
std::vector<float> uv_layout_segments(const Mesh& mesh, const UVSet& uv);

// 8-bit RGBA preview of a baked map. Normals: 0.5-biased RGB as stored. AO and
// cavity: grey. Height and VDM: 0.5 + value / (2 * scale), with scale the largest
// |value| in the image (so 128 is zero offset); scale 0 gives flat 128.
// Curvature: grey, 0.5 + H / (2 * map.scale), clamped (128 is flat), with
// map.scale the bake's robust scale (99th percentile of |H|, see bake.hpp), so a
// few spikes saturate instead of flattening the rest to grey; the largest |H|
// in the image when map.scale is 0.
std::vector<std::uint8_t> bake_preview_rgba8(const BakedMap& map);

}  // namespace cruth

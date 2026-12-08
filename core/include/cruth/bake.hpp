// Cruth core — texture baking from a high-resolution mesh onto a UV-mapped
// low-resolution mesh (PRD K-01, K-02).
//
// For every texel covered by a low-poly triangle, a ray is cast from the cage
// (the low surface pushed out along its smooth normal by max_distance) back
// along the normal, and the first hit on the high mesh supplies the value.
// Uncovered texels around charts are filled by dilation so mip-mapping and
// filtering do not bleed background into the surface.
//
// The CPU is the reference. With use_gpu, ambient-occlusion rays go to the GPU
// (cruth/gpu_occlusion.hpp, PRD K-03) when it can trace them, with the same
// sample directions; anything the GPU cannot finish falls back to the CPU.
// SPDX-License-Identifier: MIT
#pragma once

#include <span>
#include <vector>

#include "cruth/image_io.hpp"
#include "cruth/mesh.hpp"
#include "cruth/result.hpp"
#include "cruth/uv.hpp"

namespace cruth {

// Tangent frames are MikkTSpace (cruth/tangents.hpp). Decode rules:
//  - TangentNormal: the engine's pixel shader, with the unnormalised interpolated tangent vT and
//    vertex normal vN, vB = sign * cross(vN, vT): normalize(tn.x * vT + tn.y * vB + tn.z * vN).
//  - VectorDisplacement: an orthonormal unit frame, n = normalize(vN), T = normalize(vT - n (n . vT)),
//    B = sign * cross(n, T): offset = d.x * T + d.y * B + d.z * n.
//  - Curvature: H, the signed mean curvature (k1 + k2) / 2 of the high surface at the hit, in 1 / object
//    units: convex > 0, concave < 0, flat 0 (a sphere of radius r gives 1 / r). Per high vertex it is the
//    cotangent Laplace-Beltrami estimate with mixed Voronoi areas (Meyer et al. 2003),
//    H = -dot(sum_j (cot a_ij + cot b_ij) (x_j - x_i), n_i) / (4 A_i), cotangents clamped to
//    +-kCurvatureMaxCot; it is interpolated barycentrically at the hit. Vertices on an open border of the
//    high mesh, or with no area, get 0. Exported as 0.5 + H / (2 * BakedMap::scale), clamped to 0..1.
//  - Cavity: 1 - clamp(-H * R, 0, 1) with R = BakeOptions::cavity_radius (0 = 0.5% of the high mesh's
//    diagonal): 1 is open or convex, and the map reaches 0 where the surface curves inward with a radius
//    of R or less. Convex and flat areas stay 1.
// Missed rays keep each map's neutral value (flat normal, zero offset, AO 1, curvature 0, cavity 1)
// and dilation fills them from their neighbours.
enum class BakeMap {
    TangentNormal,      // RGB, tangent space, OpenGL (+Y) convention, 0.5-biased
    ObjectNormal,        // RGB, object space, 0.5-biased
    Height,              // 1 channel, signed distance along the low normal (object units)
    VectorDisplacement,  // RGB, tangent-space offset low -> high (object units)
    AmbientOcclusion,    // 1 channel, 1 = fully open
    Curvature,           // 1 channel, signed mean curvature (1 / object units)
    Cavity,              // 1 channel, 0..1, 1 = open
};

// Cotangents in the curvature estimate are clamped to this magnitude (angles below ~2.9 degrees), so
// slivers and degenerate triangles cannot blow it up.
inline constexpr float kCurvatureMaxCot = 20.0f;

const char* bake_map_name(BakeMap map);

struct BakeOptions {
    int resolution = 1024;     // texels per tile side
    float max_distance = 0;    // cage offset and search range; 0 = 3% of the high mesh's diagonal
    int padding = 8;           // dilation passes around charts
    int ao_samples = 32;
    float ao_distance = 0;     // 0 = 15% of the high mesh's diagonal
    float curvature_scale = 0; // |H| that maps to white / black on export; 0 = auto: the 99th percentile
                               // of |H| over the high vertices, at least 1 / the high mesh's diagonal
    float cavity_radius = 0;   // R in the cavity formula; 0 = 0.5% of the high mesh's diagonal
    bool use_gpu = false;      // trace AO on the GPU when available (off: deterministic CPU reference)
};

struct BakedMap {
    BakeMap map;
    int tile = 0;   // UDIM tile index; file names use 1001 + tile
    Image image;
    float scale = 0;  // Curvature only: the |H| encoded as 0 or 1 on export (same for every tile)
};

struct BakeStats {
    std::size_t texels = 0;  // covered texels across tiles
    std::size_t misses = 0;  // covered texels whose ray found no high surface
    float max_distance = 0;
    bool ao_on_gpu = false;          // AO was baked and every AO texel was resolved on the GPU
    std::size_t ao_gpu_texels = 0;   // AO texels the GPU resolved
};

// Per-vertex signed mean curvature of `mesh` (the estimate described above), O(n) and parallel.
std::vector<float> vertex_mean_curvature(const Mesh& mesh);

// A Curvature map as stored in files: 0.5 + H / (2 * scale), clamped to 0..1. Other maps: an empty image.
Image encode_curvature(const BakedMap& map);

Result<std::vector<BakedMap>> bake(const Mesh& low, const UVSet& uv, const Mesh& high, std::span<const BakeMap> maps,
                                   const BakeOptions& options = {}, BakeStats* stats = nullptr);

}  // namespace cruth

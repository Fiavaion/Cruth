// SPDX-License-Identifier: MIT
#include "cruth/bake.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <system_error>
#include <thread>

#include "cruth/bvh.hpp"
#include "cruth/gpu_occlusion.hpp"
#include "cruth/parallel.hpp"
#include "cruth/tangents.hpp"

namespace cruth {

const char* bake_map_name(BakeMap map) {
    switch (map) {
        case BakeMap::TangentNormal: return "normal";
        case BakeMap::ObjectNormal: return "object_normal";
        case BakeMap::Height: return "height";
        case BakeMap::VectorDisplacement: return "vdm";
        case BakeMap::AmbientOcclusion: return "ao";
        case BakeMap::Curvature: return "curvature";
        case BakeMap::Cavity: return "cavity";
    }
    return "map";
}

namespace {

int channels_of(BakeMap map) {
    return map == BakeMap::TangentNormal || map == BakeMap::ObjectNormal || map == BakeMap::VectorDisplacement ? 3 : 1;
}

struct LowTriangle {
    Index v[3];  // mesh vertices
    Vec2 uv[3];  // tile-local uv
    int tile;
};

// What a texel sees: the low triangle covering its centre and barycentrics.
struct TexelRef {
    Index triangle = kInvalidIndex;
    float b1 = 0, b2 = 0;
};

// Small deterministic hash for per-texel AO sample rotation.
float hash01(std::uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return float(x) / 4294967296.0f;
}

// Rays of a texel's AO sample set that hit nothing: a cosine-weighted
// hemisphere, stratified and rotated per texel. The GPU kernel in
// gpu_occlusion_metal.mm ports this loop; keep the two in step.
int cpu_open_rays(const TriangleBVH& bvh, Vec3 origin, Vec3 N, std::uint32_t texel, int s, float reach) {
    const Vec3 tx = normalize(cross(N, std::abs(N.x) < 0.9f ? Vec3{1, 0, 0} : Vec3{0, 1, 0}));
    const Vec3 ty = cross(N, tx);
    const float rot = hash01(texel * 2654435761u) * 2.0f * std::numbers::pi_v<float>;
    int open = 0;
    for (int k = 0; k < s; ++k) {
        const float r1 = (float(k) + 0.5f) / float(s);
        const float phi = rot + float(k) * 2.399963f;  // golden angle
        const float r = std::sqrt(r1);
        const Vec3 dir = tx * (r * std::cos(phi)) + ty * (r * std::sin(phi)) + N * std::sqrt(std::max(0.0f, 1 - r1));
        if (!bvh.raycast(origin, dir, reach)) ++open;
    }
    return open;
}

// Rows of texels the GPU path collects before handing their AO rays over, so
// the queued points stay around 15 MB while the CPU fills the next band.
constexpr std::size_t kGpuBandTexels = std::size_t(1) << 19;

// One band's AO points, traced on a worker thread while the CPU moves on.
struct AoBand {
    std::vector<OcclusionPoint> points;
    std::vector<std::uint16_t> open;
    std::size_t done = 0;  // leading points the GPU resolved; a failure leaves the rest to the CPU
    std::jthread worker;
};

}  // namespace

std::vector<float> vertex_mean_curvature(const Mesh& mesh) {
    const std::size_t V = mesh.vertex_count();
    std::vector<float> H(V, 0.0f);
    const std::vector<Index> tri = mesh.triangulated_indices();
    const std::size_t T = tri.size() / 3;

    // Vertex -> incident triangles (compressed rows), so the pass below gathers per vertex without races.
    std::vector<Index> offsets(V + 1, 0);
    auto valid = [&](std::size_t t) { return tri[3 * t] < V && tri[3 * t + 1] < V && tri[3 * t + 2] < V; };
    for (std::size_t t = 0; t < T; ++t) {
        if (!valid(t)) continue;
        for (int k = 0; k < 3; ++k) ++offsets[tri[3 * t + k] + 1];
    }
    for (std::size_t v = 0; v < V; ++v) offsets[v + 1] += offsets[v];
    std::vector<Index> incident(offsets[V]);
    {
        std::vector<Index> cursor(offsets.begin(), offsets.end() - 1);
        for (std::size_t t = 0; t < T; ++t) {
            if (!valid(t)) continue;
            for (int k = 0; k < 3; ++k) incident[cursor[tri[3 * t + k]]++] = Index(t);
        }
    }

    parallel_for(V, [&](std::size_t begin, std::size_t end) {
        for (std::size_t v = begin; v < end; ++v) {
            Vec3 sum{0, 0, 0}, normal{0, 0, 0};
            float area = 0;
            // Each neighbour of an interior manifold vertex appears in exactly two incident triangles, so the
            // XOR of all neighbours is 0; a vertex on an open border leaves its two border neighbours.
            Index border = 0;
            for (Index r = offsets[v]; r < offsets[v + 1]; ++r) {
                const std::size_t t = incident[r];
                const int c = tri[3 * t] == v ? 0 : (tri[3 * t + 1] == v ? 1 : 2);
                const Index j = tri[3 * t + (c + 1) % 3], k = tri[3 * t + (c + 2) % 3];
                border ^= j ^ k;
                const Vec3 pi = mesh.positions[v], pj = mesh.positions[j], pk = mesh.positions[k];
                const Vec3 eij = pj - pi, eik = pk - pi, ejk = pk - pj;
                const Vec3 cr = cross(eij, eik);
                const float twice_area = length(cr);
                if (!(twice_area > 1e-30f)) continue;  // degenerate (or NaN): no contribution
                normal += cr;
                const float cot_j = std::clamp(dot(eij * -1.0f, ejk) / twice_area, -kCurvatureMaxCot, kCurvatureMaxCot);
                const float cot_k = std::clamp(dot(eik, ejk) / twice_area, -kCurvatureMaxCot, kCurvatureMaxCot);
                sum += eij * cot_k + eik * cot_j;
                // Mixed area: Voronoi for non-obtuse triangles, else half or a quarter of the triangle.
                const float tri_area = 0.5f * twice_area;
                if (dot(eij, eik) < 0) area += 0.5f * tri_area;
                else if (cot_j < 0 || cot_k < 0) area += 0.25f * tri_area;
                else area += 0.125f * (length_squared(eij) * cot_k + length_squared(eik) * cot_j);
            }
            const float nl = length(normal);
            if (border != 0 || !(area > 0) || !(nl > 0)) continue;
            const float h = -dot(sum, normal) / (4.0f * area * nl);
            H[v] = std::isfinite(h) ? h : 0.0f;
        }
    });
    return H;
}

Image encode_curvature(const BakedMap& map) {
    if (map.map != BakeMap::Curvature) return {};
    Image out = map.image;
    const float scale = map.scale > 0 ? map.scale : 1.0f;
    for (float& v : out.pixels) v = std::isfinite(v) ? std::clamp(0.5f + v / (2.0f * scale), 0.0f, 1.0f) : 0.5f;
    return out;
}

Result<std::vector<BakedMap>> bake(const Mesh& low, const UVSet& uv, const Mesh& high, std::span<const BakeMap> maps,
                                   const BakeOptions& options, BakeStats* stats) {
    if (!uv.matches(low)) return Error{ErrorCode::InvalidArgument, "bake: the low mesh has no matching UV set"};
    if (high.face_count() == 0) return Error{ErrorCode::InvalidArgument, "bake: the high mesh is empty"};
    if (maps.empty()) return Error{ErrorCode::InvalidArgument, "bake: no maps requested"};
    const int res = std::clamp(options.resolution, 16, 8192);

    const TriangleBVH bvh(high);
    const std::vector<Vec3> high_normals = high.vertex_normals();
    const std::vector<Vec3> low_normals = low.vertex_normals();
    const float diagonal = length(high.bounds().size());
    const float reach = options.max_distance > 0 ? options.max_distance : 0.03f * diagonal;
    const float ao_reach = options.ao_distance > 0 ? options.ao_distance : 0.15f * diagonal;
    const int ao_samples = std::max(1, options.ao_samples);
    const bool want_ao = std::find(maps.begin(), maps.end(), BakeMap::AmbientOcclusion) != maps.end();

    // GPU occlusion when asked and possible; on any failure the CPU takes over.
    std::unique_ptr<GpuOcclusion> gpu;
    if (options.use_gpu && want_ao) {
        auto g = GpuOcclusion::create(bvh);
        if (g) gpu = std::move(g).value();
    }
    bool ao_all_gpu = gpu != nullptr;
    std::size_t ao_gpu_texels = 0;

    // Curvature of the high surface, only when a map needs it.
    std::vector<float> curvature;
    float curvature_scale = 0;
    const float cavity_radius = options.cavity_radius > 0 ? options.cavity_radius : 0.005f * diagonal;
    if (std::find(maps.begin(), maps.end(), BakeMap::Curvature) != maps.end() ||
        std::find(maps.begin(), maps.end(), BakeMap::Cavity) != maps.end()) {
        curvature = vertex_mean_curvature(high);
        if (options.curvature_scale > 0) {
            curvature_scale = options.curvature_scale;
        } else {
            // 99th percentile, so a few spikes (creases, noise) do not flatten the map to grey.
            std::vector<float> magnitude(curvature.size());
            for (std::size_t i = 0; i < curvature.size(); ++i) magnitude[i] = std::abs(curvature[i]);
            if (!magnitude.empty()) {
                const auto nth = magnitude.begin() + std::ptrdiff_t(magnitude.size() * 99 / 100);
                std::nth_element(magnitude.begin(), nth, magnitude.end());
                curvature_scale = *nth;
            }
            curvature_scale = std::max(curvature_scale, diagonal > 0 ? 1.0f / diagonal : 1.0f);
        }
    }

    // Low triangles with tile-local UVs. The tile index is clamped so no UV,
    // however far out (or NaN), can drive the per-tile allocation.
    std::vector<LowTriangle> tris;
    const int max_tile = std::clamp(uv.tiles, 1, kMaxUvTiles) - 1;
    int tiles = max_tile + 1;
    for (std::size_t f = 0; f < low.face_count(); ++f) {
        auto fv = low.face(f);
        for (std::size_t i = 1; i + 1 < fv.size(); ++i) {
            LowTriangle t;
            const std::size_t c[3] = {0, i, i + 1};
            float min_u = 3.4e38f;
            for (int k = 0; k < 3; ++k) {
                t.v[k] = fv[c[k]];
                t.uv[k] = uv.corner(low, f, c[k]);
                min_u = std::min(min_u, t.uv[k].x);
            }
            const float tile = std::floor(min_u + 1e-6f);
            t.tile = tile >= float(max_tile) ? max_tile : (tile > 0 ? int(tile) : 0);
            for (auto& p : t.uv) p.x -= float(t.tile);
            tris.push_back(t);
        }
    }

    // Same triangulation as `tris`, so entry 3 * t + k belongs to tris[t].v[k].
    auto tangents = compute_tangents(low, uv);
    if (!tangents) return tangents.error();
    const CornerTangents& corner_tangents = tangents.value();

    std::vector<BakedMap> out;
    std::size_t covered_total = 0, miss_total = 0;
    for (int tile = 0; tile < tiles; ++tile) {
        // Rasterise the tile's triangles at texel centres (v up, rows top-down).
        std::vector<TexelRef> texels(std::size_t(res) * res);
        bool any = false;
        for (Index ti = 0; ti < tris.size(); ++ti) {
            const LowTriangle& t = tris[ti];
            if (t.tile != tile) continue;
            any = true;
            Vec2 p[3];
            for (int k = 0; k < 3; ++k) p[k] = {t.uv[k].x * res - 0.5f, (1.0f - t.uv[k].y) * res - 0.5f};
            const float area = cross(p[1] - p[0], p[2] - p[0]);
            if (!(std::abs(area) >= 1e-12f)) continue;  // degenerate or NaN
            // Clamped in float first: converting a value beyond int's range is undefined.
            auto texel = [res](float v) { return v > 0 ? (v < float(res - 1) ? int(v) : res - 1) : 0; };
            const int x0 = texel(std::floor(std::min({p[0].x, p[1].x, p[2].x})));
            const int x1 = texel(std::ceil(std::max({p[0].x, p[1].x, p[2].x})));
            const int y0 = texel(std::floor(std::min({p[0].y, p[1].y, p[2].y})));
            const int y1 = texel(std::ceil(std::max({p[0].y, p[1].y, p[2].y})));
            for (int y = y0; y <= y1; ++y) {
                for (int x = x0; x <= x1; ++x) {
                    const Vec2 q{float(x), float(y)};
                    const float b1 = cross(q - p[0], p[2] - p[0]) / area;
                    const float b2 = cross(p[1] - p[0], q - p[0]) / area;
                    const float b0 = 1 - b1 - b2;
                    const float eps = -1e-4f;
                    if (b0 < eps || b1 < eps || b2 < eps) continue;
                    texels[std::size_t(y) * res + x] = {ti, b1, b2};
                }
            }
        }
        if (!any) continue;

        // Background takes each map's neutral value: flat normal, open AO and cavity, zero offset and curvature.
        std::vector<Image> images;
        for (BakeMap m : maps) {
            Image img(res, res, channels_of(m));
            if (m == BakeMap::TangentNormal || m == BakeMap::ObjectNormal) {
                const float flat[3] = {0.5f, 0.5f, m == BakeMap::TangentNormal ? 1.0f : 0.5f};
                for (std::size_t i = 0; i < img.pixels.size(); ++i) img.pixels[i] = flat[i % 3];
            } else if (m == BakeMap::AmbientOcclusion || m == BakeMap::Cavity) {
                std::fill(img.pixels.begin(), img.pixels.end(), 1.0f);
            }
            images.push_back(std::move(img));
        }
        std::vector<char> filled(texels.size(), 0);
        std::vector<std::size_t> misses(std::size_t(res), 0), covered(std::size_t(res), 0);

        // AO resolved after the texel loop, from the GPU's counts; points the
        // GPU did not finish are traced on the CPU, with the CPU loop's result.
        auto write_ao = [&](const OcclusionPoint& q, int open) {
            for (std::size_t mi = 0; mi < maps.size(); ++mi) {
                if (maps[mi] == BakeMap::AmbientOcclusion) images[mi].pixels[q.texel] = float(open) / float(ao_samples);
            }
        };
        auto finish_band = [&](AoBand& band) {
            if (band.worker.joinable()) band.worker.join();
            for (std::size_t i = 0; i < band.done; ++i) write_ao(band.points[i], band.open[i]);
            ao_gpu_texels += band.done;
            if (band.done < band.points.size()) {
                ao_all_gpu = false;
                gpu.reset();  // a failed GPU stays failed for this bake (lost device, app in the background)
                parallel_for(
                    band.points.size() - band.done,
                    [&](std::size_t begin, std::size_t end) {
                        for (std::size_t i = band.done + begin; i < band.done + end; ++i) {
                            const OcclusionPoint& q = band.points[i];
                            write_ao(q, cpu_open_rays(bvh, {q.origin[0], q.origin[1], q.origin[2]},
                                                      {q.normal[0], q.normal[1], q.normal[2]}, q.texel, ao_samples,
                                                      ao_reach));
                        }
                    },
                    64);
            }
            band = AoBand{};
        };
        AoBand on_gpu;  // the previous band, traced while this one is filled

        // Without the GPU the whole tile is one band, as the CPU reference always was.
        const std::size_t hooked_band = gpu_occlusion_test_hooks().band_texels;
        const std::size_t band_texels = hooked_band > 0 ? hooked_band : kGpuBandTexels;
        const std::size_t band_rows = gpu ? std::max<std::size_t>(1, band_texels / std::size_t(res)) : std::size_t(res);
        for (std::size_t band_begin = 0; band_begin < std::size_t(res); band_begin += band_rows) {
            const std::size_t band_end = std::min(std::size_t(res), band_begin + band_rows);
            const bool defer_ao = gpu != nullptr && want_ao;
            std::vector<std::vector<OcclusionPoint>> row_points(defer_ao ? band_end - band_begin : 0);
            parallel_for(
                band_end - band_begin,
                [&](std::size_t row_begin, std::size_t row_end) {
                    for (std::size_t y = band_begin + row_begin; y < band_begin + row_end; ++y) {
                        for (int x = 0; x < res; ++x) {
                            const std::size_t id = y * std::size_t(res) + std::size_t(x);
                            const TexelRef& ref = texels[id];
                            if (ref.triangle == kInvalidIndex) continue;
                            ++covered[y];
                            const LowTriangle& t = tris[ref.triangle];
                            const float b0 = 1 - ref.b1 - ref.b2;
                            const Vec3 P[3] = {low.positions[t.v[0]], low.positions[t.v[1]], low.positions[t.v[2]]};
                            const Vec3 p = P[0] * b0 + P[1] * ref.b1 + P[2] * ref.b2;
                            Vec3 n = normalize(low_normals[t.v[0]] * b0 + low_normals[t.v[1]] * ref.b1 +
                                               low_normals[t.v[2]] * ref.b2);
                            if (length_squared(n) == 0) n = normalize(cross(P[1] - P[0], P[2] - P[0]));

                            // MikkTSpace frame, the exact inverse of the engine-side decode: the unnormalised
                            // interpolated tangent vT and normal vN, vB = sign * cross(vN, vT). The sign comes
                            // from the nearest corner. A direction d maps to tangent space as
                            // (d . row0, d . row1, d . row2) / det with row0 = vB x vN, row1 = vN x vT, row2 = vT x vB.
                            const std::size_t c0 = std::size_t(ref.triangle) * 3;
                            const Vec3 vN = length_squared(low_normals[t.v[0]] * b0 + low_normals[t.v[1]] * ref.b1 +
                                                           low_normals[t.v[2]] * ref.b2) == 0
                                                ? n
                                                : low_normals[t.v[0]] * b0 + low_normals[t.v[1]] * ref.b1 +
                                                      low_normals[t.v[2]] * ref.b2;
                            Vec3 vT = corner_tangents.tangent[c0] * b0 + corner_tangents.tangent[c0 + 1] * ref.b1 +
                                      corner_tangents.tangent[c0 + 2] * ref.b2;
                            if (length_squared(cross(vN, vT)) < 1e-12f) {
                                // Degenerate corner tangents: any vector perpendicular to the normal.
                                vT = cross(n, std::abs(n.x) < 0.9f ? Vec3{1, 0, 0} : Vec3{0, 1, 0});
                            }
                            const std::size_t nearest = b0 >= ref.b1 && b0 >= ref.b2 ? 0 : (ref.b1 >= ref.b2 ? 1 : 2);
                            const Vec3 vB = cross(vN, vT) * corner_tangents.sign[c0 + nearest];
                            const Vec3 row0 = cross(vB, vN), row1 = cross(vN, vT), row2 = cross(vT, vB);
                            const float det = dot(vT, row0);
                            const float inv_det = std::abs(det) > 1e-20f ? 1.0f / det : 0.0f;
                            auto to_tangent_space = [&](Vec3 d) { return Vec3{dot(d, row0), dot(d, row1), dot(d, row2)} * inv_det; };

                            // First hit from the cage inward.
                            auto hit = bvh.raycast(p + n * reach, -n, 2.0f * reach);
                            if (!hit) {
                                ++misses[y];
                                continue;
                            }
                            filled[id] = 1;
                            const auto& ht = bvh.triangle(hit->triangle);
                            const float hb0 = 1 - hit->u - hit->v;
                            Vec3 N = normalize(high_normals[ht[0]] * hb0 + high_normals[ht[1]] * hit->u +
                                               high_normals[ht[2]] * hit->v);
                            if (length_squared(N) == 0) N = hit->normal;
                            const Vec3 D = hit->position - p;
                            const float H = curvature.empty() ? 0.0f
                                                              : curvature[ht[0]] * hb0 + curvature[ht[1]] * hit->u +
                                                                    curvature[ht[2]] * hit->v;
                            bool queued = false;

                            for (std::size_t mi = 0; mi < maps.size(); ++mi) {
                                Image& img = images[mi];
                                float* px = &img.at(x, int(y), 0);
                                switch (maps[mi]) {
                                    case BakeMap::TangentNormal: {
                                        const Vec3 tn = normalize(to_tangent_space(N));
                                        px[0] = tn.x * 0.5f + 0.5f;
                                        px[1] = tn.y * 0.5f + 0.5f;
                                        px[2] = tn.z * 0.5f + 0.5f;
                                        break;
                                    }
                                    case BakeMap::ObjectNormal:
                                        px[0] = N.x * 0.5f + 0.5f;
                                        px[1] = N.y * 0.5f + 0.5f;
                                        px[2] = N.z * 0.5f + 0.5f;
                                        break;
                                    case BakeMap::Height: px[0] = dot(D, n); break;
                                    case BakeMap::VectorDisplacement: {
                                        // Orthonormal unit frame, not the exact normal-map inverse.
                                        const Vec3 ut = normalize(vT - n * dot(n, vT));
                                        const Vec3 ub = cross(n, ut) * corner_tangents.sign[c0 + nearest];
                                        px[0] = dot(D, ut);
                                        px[1] = dot(D, ub);
                                        px[2] = dot(D, n);
                                        break;
                                    }
                                    case BakeMap::AmbientOcclusion: {
                                        const Vec3 origin = hit->position + N * (1e-4f * diagonal);
                                        if (!defer_ao) {
                                            const int open =
                                                cpu_open_rays(bvh, origin, N, std::uint32_t(id), ao_samples, ao_reach);
                                            px[0] = float(open) / float(ao_samples);
                                        } else if (!queued) {  // once per texel, however many AO maps
                                            row_points[y - band_begin].push_back(
                                                {{origin.x, origin.y, origin.z}, {N.x, N.y, N.z}, std::uint32_t(id)});
                                            queued = true;
                                        }
                                        break;
                                    }
                                    case BakeMap::Curvature: px[0] = H; break;
                                    case BakeMap::Cavity:
                                        px[0] = 1.0f - std::clamp(-H * cavity_radius, 0.0f, 1.0f);
                                        break;
                                }
                            }
                        }
                    }
                },
                4);
            if (defer_ao) {
                AoBand band;
                std::size_t count = 0;
                for (const auto& row : row_points) count += row.size();
                band.points.reserve(count);
                for (auto& row : row_points) band.points.insert(band.points.end(), row.begin(), row.end());
                row_points.clear();
                band.open.assign(count, 0);
                finish_band(on_gpu);
                on_gpu = std::move(band);
                if (gpu) {
                    try {
                        on_gpu.worker = std::jthread([&g = *gpu, &b = on_gpu, ao_samples, ao_reach] {
                            try {
                                g.trace(b.points, ao_samples, ao_reach, b.open, &b.done);
                            } catch (...) {
                                // b.done counts only completed chunks; finish_band does the rest.
                            }
                        });
                    } catch (const std::system_error&) {
                        // No thread: finish_band traces this band on the CPU.
                    }
                }
            }
        }
        finish_band(on_gpu);

        // Dilate into the padding so filtering never reads background.
        for (int pass = 0; pass < options.padding; ++pass) {
            std::vector<std::size_t> grow;
            for (int y = 0; y < res; ++y) {
                for (int x = 0; x < res; ++x) {
                    const std::size_t id = std::size_t(y) * res + x;
                    if (filled[id]) continue;
                    for (int dy = -1; dy <= 1; ++dy)
                        for (int dx = -1; dx <= 1; ++dx) {
                            const int nx = x + dx, ny = y + dy;
                            if ((dx || dy) && nx >= 0 && ny >= 0 && nx < res && ny < res &&
                                filled[std::size_t(ny) * res + nx] == 1) {
                                grow.push_back(id);
                                dx = dy = 2;  // leave both loops
                            }
                        }
                }
            }
            if (grow.empty()) break;
            for (std::size_t id : grow) {
                const int x = int(id % std::size_t(res)), y = int(id / std::size_t(res));
                for (auto& img : images) {
                    for (int c = 0; c < img.channels; ++c) {
                        float sum = 0;
                        int count = 0;
                        for (int dy = -1; dy <= 1; ++dy)
                            for (int dx = -1; dx <= 1; ++dx) {
                                const int nx = x + dx, ny = y + dy;
                                if (nx < 0 || ny < 0 || nx >= res || ny >= res) continue;
                                if (filled[std::size_t(ny) * res + nx] != 1) continue;
                                sum += img.at(nx, ny, c);
                                ++count;
                            }
                        img.at(x, y, c) = count ? sum / float(count) : 0.0f;
                    }
                }
            }
            for (std::size_t id : grow) filled[id] = 2;  // usable as a source next pass
            for (auto& f : filled) {
                if (f == 2) f = 1;
            }
        }

        for (std::size_t mi = 0; mi < maps.size(); ++mi) {
            out.push_back({maps[mi], tile, std::move(images[mi]), maps[mi] == BakeMap::Curvature ? curvature_scale : 0.0f});
        }
        for (int y = 0; y < res; ++y) {
            covered_total += covered[std::size_t(y)];
            miss_total += misses[std::size_t(y)];
        }
    }

    if (stats) {
        stats->texels = covered_total;
        stats->misses = miss_total;
        stats->max_distance = reach;
        stats->ao_on_gpu = want_ao && ao_all_gpu;
        stats->ao_gpu_texels = ao_gpu_texels;
    }
    return out;
}

}  // namespace cruth

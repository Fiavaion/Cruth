// Tests for the interactive UV and bake stage: seams, unwrap and bake on the
// Document and through the C API.
// SPDX-License-Identifier: MIT
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "cruth/bvh.hpp"
#include "cruth/cruth.h"
#include "cruth/document.hpp"
#include "cruth/gpu_occlusion.hpp"
#include "cruth/primitives.hpp"
#include "cruth/tangents.hpp"
#include "cruth/uv_stage.hpp"
#include "test.hpp"

using namespace cruth;

namespace {

std::uint64_t key(Index a, Index b) { return (std::uint64_t(std::min(a, b)) << 32) | std::max(a, b); }

Index nearest_vertex_brute(const Mesh& m, Vec3 p) {
    Index best = 0;
    for (Index v = 1; v < m.vertex_count(); ++v) {
        if (length_squared(m.positions[v] - p) < length_squared(m.positions[best] - p)) best = v;
    }
    return best;
}

// Faces on each side of every polygon edge.
std::map<std::uint64_t, std::vector<Index>> edge_faces(const Mesh& m) {
    std::map<std::uint64_t, std::vector<Index>> out;
    for (Index f = 0; f < m.face_count(); ++f) {
        auto fv = m.face(f);
        for (std::size_t i = 0; i < fv.size(); ++i) out[key(fv[i], fv[(i + 1) % fv.size()])].push_back(f);
    }
    return out;
}

// A closed loop round the equator plus an open cut up the +x meridian towards the pole.
std::vector<Vec3> equator_loop() {
    std::vector<Vec3> pts;
    for (int i = 0; i <= 24; ++i) {
        const float a = float(i) * 6.2831853f / 24.0f;
        pts.push_back({std::cos(a), 0.0f, std::sin(a)});
    }
    return pts;
}

std::vector<Vec3> open_meridian() {
    std::vector<Vec3> pts;
    for (int i = 0; i <= 6; ++i) pts.push_back(normalize({1.0f, float(i) * 0.3f, 0.0f}));
    return pts;
}

void paint_test_seams(Document& doc) {
    const auto loop = equator_loop(), cut = open_meridian();
    auto a = doc.paint_seam(loop, false);
    auto b = doc.paint_seam(cut, false);
    CHECK(a.is_ok() && a.value().edges_changed > 0);
    CHECK(b.is_ok() && b.value().edges_changed > 0);
}

}  // namespace

TEST(seam_paint_follows_edges_and_erase_removes_it) {
    Document doc(make_quad_sphere(3, 1.0f));
    const Mesh base = doc.base_mesh();
    const Vec3 p0 = normalize({1, 0.3f, 0.2f}), p1 = normalize({0.2f, 0.4f, 1});
    const Index a = nearest_vertex_brute(base, p0), b = nearest_vertex_brute(base, p1);
    const Vec3 pts[] = {p0, p1};
    auto r = doc.paint_seam(pts, false);
    REQUIRE(r.is_ok());
    CHECK_EQ(r.value().segments_skipped, 0u);
    const auto seams = doc.seams();
    CHECK_EQ(r.value().edges_changed, seams.size());
    REQUIRE(seams.size() >= 2);

    // Every seam is a mesh edge, and together they form one path from a to b.
    std::set<std::uint64_t> mesh_edges;
    const auto ue = base.unique_edges();
    for (std::size_t i = 0; i < ue.size(); i += 2) mesh_edges.insert(key(ue[i], ue[i + 1]));
    std::map<Index, int> degree;
    double length_sum = 0;
    for (auto [p, q] : seams) {
        CHECK(p < q);
        CHECK(mesh_edges.count(key(p, q)) == 1);
        ++degree[p];
        ++degree[q];
        length_sum += distance(base.positions[p], base.positions[q]);
    }
    CHECK_EQ(degree[a], 1);
    CHECK_EQ(degree[b], 1);
    for (auto [v, d] : degree) {
        if (v != a && v != b) CHECK_EQ(d, 2);
    }
    // The shortest path is close to the geodesic, well under the search bound.
    CHECK(length_sum < 1.5 * double(distance(base.positions[a], base.positions[b])));
    CHECK(doc.can_undo());
    CHECK(doc.undo_label() == "Paint seam");

    // Erasing along the same stroke removes exactly those edges.
    auto e = doc.paint_seam(pts, true);
    REQUIRE(e.is_ok());
    CHECK_EQ(e.value().edges_changed, seams.size());
    CHECK(doc.seams().empty());
    CHECK(doc.undo());
    CHECK_EQ(doc.seams().size(), seams.size());
    CHECK(!doc.paint_seam(std::span<const Vec3>{}, false).is_ok());
}

TEST(seam_tap_adds_and_erases_the_nearest_edge) {
    Document doc(make_quad_sphere(3, 1.0f));
    const Mesh base = doc.base_mesh();
    const auto ue = base.unique_edges();
    const Index a = ue[10], b = ue[11];
    const Vec3 mid = (base.positions[a] + base.positions[b]) * 0.5f;
    auto r = doc.tap_seam(mid, false);
    REQUIRE(r.is_ok());
    CHECK_EQ(r.value().edges_changed, 1u);
    REQUIRE(doc.seams().size() == 1);
    CHECK(doc.seams()[0] == MeshEdge(std::min(a, b), std::max(a, b)));
    CHECK(doc.undo_label() == "Add seam");
    // Adding it again changes nothing and records nothing.
    auto again = doc.tap_seam(mid, false);
    CHECK(again.is_ok() && again.value().edges_changed == 0);
    auto erase = doc.tap_seam(mid, true);
    CHECK(erase.is_ok() && erase.value().edges_changed == 1);
    CHECK(doc.seams().empty());
    CHECK(doc.undo());  // erase
    CHECK(doc.undo());  // add
    CHECK(doc.seams().empty());
    CHECK(!doc.can_undo());
}

TEST(seam_paint_search_is_bounded_for_stray_points) {
    // Alternating antipodal points: each step would search half the sphere.
    Document doc(make_quad_sphere(4, 1.0f));
    std::vector<Vec3> pts;
    for (int i = 0; i < 400; ++i) pts.push_back(i % 2 ? normalize({-1, -0.1f, 0.05f}) : normalize({1, 0.1f, -0.05f}));
    const auto start = std::chrono::steady_clock::now();
    auto r = doc.paint_seam(pts, false);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    REQUIRE(r.is_ok());
    CHECK(r.value().segments_skipped > 0);  // the visit budget ran out
    CHECK(seconds < 1.0);
}

TEST(document_unwrap_charts_never_cross_painted_seams) {
    Document doc(make_quad_sphere(3, 1.0f));
    paint_test_seams(doc);
    UnwrapOptions o;
    o.resolution = 256;
    o.max_chart_angle_degrees = 180;  // only the seams may cut
    auto stats = doc.unwrap(o);
    REQUIRE(stats.is_ok());
    const UVSet* uv = doc.base_uv();
    REQUIRE(uv != nullptr);
    CHECK(stats.value().charts >= 2);
    const Mesh base = doc.base_mesh();
    const auto faces = edge_faces(base);
    std::size_t checked = 0;
    for (auto [p, q] : doc.seams()) {
        const auto& f = faces.at(key(p, q));
        REQUIRE(f.size() == 2);
        CHECK(uv->face_chart[f[0]] != uv->face_chart[f[1]]);
        ++checked;
    }
    CHECK(checked > 10);
    CHECK(!doc.uv_stale());
}

TEST(document_unwrap_is_undoable_and_seam_edits_mark_uvs_stale) {
    Document doc(make_quad_sphere(3, 1.0f));
    paint_test_seams(doc);
    const std::size_t seam_count = doc.seams().size();
    const std::uint64_t rev0 = doc.uv_revision();
    UnwrapOptions o;
    o.resolution = 256;
    REQUIRE(doc.unwrap(o).is_ok());
    CHECK(doc.uv_revision() != rev0);
    CHECK(doc.undo_label() == "Unwrap");
    REQUIRE(doc.base_uv() != nullptr);
    const UVSet first = *doc.base_uv();
    const std::size_t charts = doc.unwrap_stats().charts;
    CHECK(charts > 0);

    CHECK(doc.undo());
    CHECK(doc.base_uv() == nullptr);
    CHECK_EQ(doc.unwrap_stats().charts, 0u);
    CHECK_EQ(doc.seams().size(), seam_count);
    CHECK(doc.redo());
    REQUIRE(doc.base_uv() != nullptr);
    CHECK(doc.base_uv()->corner_uv == first.corner_uv);
    CHECK_EQ(doc.unwrap_stats().charts, charts);

    // Editing seams keeps the UVs but marks them stale; undo clears the flag.
    const Vec3 tap = normalize({0.3f, 0.8f, -0.5f});
    REQUIRE(doc.tap_seam(tap, false).is_ok());
    CHECK(doc.uv_stale());
    CHECK(doc.base_uv() != nullptr);
    CHECK(doc.undo());
    CHECK(!doc.uv_stale());
    doc.clear_seams();
    CHECK(doc.seams().empty());
    CHECK(doc.uv_stale());
    CHECK(doc.undo());
    CHECK_EQ(doc.seams().size(), seam_count);
}

TEST(topology_commands_clear_seams_and_uvs_and_undo_restores_them) {
    Document doc(make_quad_sphere(3, 1.0f));
    paint_test_seams(doc);
    UnwrapOptions o;
    o.resolution = 256;
    REQUIRE(doc.unwrap(o).is_ok());
    const auto seams = doc.seams();
    const UVSet uv = *doc.base_uv();
    auto intact = [&] {
        return doc.seams() == seams && doc.base_uv() && doc.base_uv()->corner_uv == uv.corner_uv && !doc.uv_stale();
    };
    auto cleared = [&] { return doc.seams().empty() && doc.base_uv() == nullptr; };

    // Subdivide and level changes keep level 0's topology, so they keep both.
    REQUIRE(doc.subdivide(1).is_ok());
    CHECK(intact());
    REQUIRE(doc.set_level(0).is_ok());
    CHECK(intact());
    REQUIRE(doc.set_level(1).is_ok());

    doc.decimate(200);
    CHECK(cleared());
    CHECK(doc.undo());
    CHECK(intact());
    CHECK_EQ(doc.level_count(), 2);

    VoxelRemeshOptions v;
    v.resolution = 16;
    REQUIRE(doc.voxel_remesh(v).is_ok());
    CHECK(cleared());
    CHECK(doc.undo());
    CHECK(intact());

    REQUIRE(doc.adopt_retopology(make_quad_sphere(2, 1.0f), 0).is_ok());
    CHECK(cleared());
    CHECK(doc.undo());
    CHECK(intact());

    doc.repair_for_print();
    CHECK(cleared());
    CHECK(doc.undo());
    CHECK(intact());

    doc.set_mesh(make_cube(), "Replace");
    CHECK(cleared());
    CHECK(doc.undo());
    CHECK(intact());
    CHECK(doc.redo());
    CHECK(cleared());
}

TEST(uv_corner_buffer_has_unit_orthogonal_tangents) {
    Document doc(make_quad_sphere(3, 1.0f));
    paint_test_seams(doc);
    UnwrapOptions o;
    o.resolution = 256;
    REQUIRE(doc.unwrap(o).is_ok());
    const Mesh base = doc.base_mesh();
    auto buffer = uv_corner_buffer(base, *doc.base_uv());
    REQUIRE(buffer.is_ok());
    const auto& b = buffer.value();
    REQUIRE(b.size() == base.triangle_count() * 3 * kUvCornerFloats);
    float worst_len = 0, worst_dot = 0;
    bool signs = true, charts = true, positions = true;
    for (std::size_t c = 0; c < b.size() / kUvCornerFloats; ++c) {
        const float* v = &b[c * kUvCornerFloats];
        const Vec3 n{v[3], v[4], v[5]}, t{v[8], v[9], v[10]};
        worst_len = std::max(worst_len, std::abs(length(t) - 1.0f));
        worst_dot = std::max(worst_dot, std::abs(dot(normalize(n), t)));
        signs &= v[11] == 1.0f || v[11] == -1.0f;
        charts &= v[12] >= 0 && v[12] < float(doc.unwrap_stats().charts);
        positions &= std::abs(length(Vec3{v[0], v[1], v[2]}) - 1.0f) < 0.05f;
    }
    CHECK(worst_len < 1e-3f);
    CHECK(worst_dot < 1e-3f);
    CHECK(signs);
    CHECK(charts);
    CHECK(positions);
}

TEST(uv_layout_flags_chart_borders) {
    Document doc(make_quad_sphere(3, 1.0f));
    paint_test_seams(doc);
    UnwrapOptions o;
    o.resolution = 256;
    REQUIRE(doc.unwrap(o).is_ok());
    const Mesh base = doc.base_mesh();
    const UVSet& uv = *doc.base_uv();
    const auto& seg = doc.uv_layout();
    REQUIRE(seg.size() % kUvSegmentFloats == 0);
    std::size_t interior = 0, border = 0;
    for (std::size_t s = 0; s < seg.size(); s += kUvSegmentFloats) (seg[s + 4] == 1.0f ? border : interior) += 1;
    // A closed mesh: every edge is drawn once inside a chart, or once per side on a border.
    CHECK_EQ(border % 2, 0u);
    CHECK_EQ(interior + border / 2, base.unique_edges().size() / 2);
    CHECK(border / 2 >= doc.seams().size());
    // Interior segments have both sides in one chart; seams are borders.
    const auto faces = edge_faces(base);
    std::size_t chart_edges = 0;
    for (const auto& [k, f] : faces) {
        if (f.size() == 2 && uv.face_chart[f[0]] != uv.face_chart[f[1]]) ++chart_edges;
    }
    CHECK(border / 2 >= chart_edges);
    CHECK(interior > 0);
    // Cached per uv revision; a seam edit invalidates it only by revision.
    const auto* before = seg.data();
    CHECK(doc.uv_layout().data() == before);
}

TEST(document_bake_of_displaced_multires_matches_the_displacement) {
    Document doc(make_quad_sphere(3, 1.0f));
    REQUIRE(doc.subdivide(2).is_ok());
    BrushSettings brush;
    brush.radius = 0.35f;
    brush.strength = 1.0f;
    // Three passes over the top: a ridge well above the base.
    for (int pass = 0; pass < 3; ++pass) {
        doc.begin_stroke(brush);
        for (int i = 0; i <= 40; ++i) doc.add_stroke_sample({normalize({-0.5f + float(i) / 40.0f, 1, 0}), 1});
        doc.end_stroke();
    }
    UnwrapOptions o;
    o.resolution = 128;
    REQUIRE(doc.unwrap(o).is_ok());

    DocumentBakeOptions b;
    b.resolution = 128;
    b.maps = {BakeMap::TangentNormal, BakeMap::Height};
    auto baked = doc.bake(b);
    REQUIRE(baked.is_ok());
    const BakedAsset& asset = baked.value();
    CHECK(!asset.self_bake);
    CHECK(!asset.uv_stale);
    CHECK_EQ(asset.stats.misses, 0u);

    // Expected range: signed distance of the sculpt's vertices from the base.
    const Mesh low = doc.base_mesh();
    const Mesh high = doc.sculpt_reference();
    const TriangleBVH tree(low);
    float want_lo = 1e9f, want_hi = -1e9f;
    for (const Vec3& p : high.positions) {
        const auto cp = tree.closest_point(p);
        REQUIRE(cp.has_value());
        const float side = dot(p - cp->point, low.face_normal(tree.face_of(cp->triangle))) >= 0 ? 1.0f : -1.0f;
        want_lo = std::min(want_lo, side * cp->distance);
        want_hi = std::max(want_hi, side * cp->distance);
    }
    float lo = 1e9f, hi = -1e9f, tilt = 0;
    for (const auto& m : asset.maps) {
        for (int y = 0; y < m.image.height; ++y) {
            for (int x = 0; x < m.image.width; ++x) {
                if (m.map == BakeMap::Height) {
                    lo = std::min(lo, m.image.at(x, y, 0));
                    hi = std::max(hi, m.image.at(x, y, 0));
                } else {
                    tilt = std::max(tilt, 1.0f - m.image.at(x, y, 2));
                }
            }
        }
    }
    CHECK(want_hi > 0.02f);  // the stroke really raised the surface
    CHECK_NEAR(hi, want_hi, 0.05f * want_hi);
    CHECK_NEAR(lo, want_lo, 0.05f * (want_hi - want_lo));
    CHECK(tilt > 0.02f);  // the normal map is not flat
}

TEST(c_api_uv_stage_round_trip) {
    CruthDocument* doc = nullptr;
    REQUIRE(cruth_document_create_sphere(3, 1.0f, &doc) == CRUTH_OK);

    // No UVs yet: display data is empty and baking fails with a clear message.
    CHECK(!cruth_document_has_uv(doc));
    CHECK_EQ(cruth_uv_corner_count(doc), 0u);
    CHECK_EQ(cruth_uv_edge_count(doc), 0u);
    float probe[16];
    CHECK(cruth_uv_copy_corners(doc, probe, 16) == CRUTH_ERROR_INVALID_ARGUMENT);
    CruthBake* bake = nullptr;
    CHECK(cruth_document_bake(doc, nullptr, &bake) == CRUTH_ERROR_INVALID_ARGUMENT);
    CHECK(bake == nullptr);
    CHECK(std::strstr(cruth_last_error(), "unwrap") != nullptr);

    // Seams.
    const auto loop = equator_loop();
    std::vector<CruthVec3> pts;
    for (const Vec3& p : loop) pts.push_back({p.x, p.y, p.z});
    CruthSeamEdit edit{};
    CHECK(cruth_seam_paint(doc, pts.data(), 0, false, &edit) == CRUTH_ERROR_INVALID_ARGUMENT);
    CHECK(cruth_seam_paint(doc, nullptr, 3, false, &edit) == CRUTH_ERROR_INVALID_ARGUMENT);
    REQUIRE(cruth_seam_paint(doc, pts.data(), uint32_t(pts.size()), false, &edit) == CRUTH_OK);
    const std::size_t seams = cruth_seam_count(doc);
    CHECK(seams > 0 && edit.edges_changed == seams);
    CHECK_EQ(cruth_seam_copy_segments(doc, nullptr, 0), seams);
    std::vector<float> segs(seams * 6);
    CHECK_EQ(cruth_seam_copy_segments(doc, segs.data(), segs.size()), seams);
    CHECK_NEAR(segs[1], 0.0f, 1e-4f);  // on the equator
    std::vector<uint32_t> idx(seams * 2);
    CHECK(cruth_seam_copy_indices(doc, idx.data(), idx.size() - 1) == CRUTH_ERROR_INVALID_ARGUMENT);
    CHECK(cruth_seam_copy_indices(doc, idx.data(), idx.size()) == CRUTH_OK);
    CHECK(idx[0] < idx[1]);

    // Unwrap.
    CruthUnwrapOptions uo = cruth_unwrap_options_default();
    uo.tiles = 5;
    CHECK(cruth_document_unwrap(doc, &uo, nullptr) == CRUTH_ERROR_INVALID_ARGUMENT);
    uo.tiles = 2;
    uo.resolution = 256;
    const uint64_t rev = cruth_document_uv_revision(doc);
    CruthUnwrapStats us{};
    REQUIRE(cruth_document_unwrap(doc, &uo, &us) == CRUTH_OK);
    CHECK(us.charts >= 2 && us.tiles == 2);
    CHECK(cruth_document_uv_revision(doc) != rev);
    CHECK(cruth_document_has_uv(doc) && !cruth_document_uv_stale(doc));
    CHECK_EQ(cruth_document_unwrap_stats(doc).charts, us.charts);
    const std::size_t corners = cruth_uv_corner_count(doc);
    CHECK_EQ(corners, cruth_document_triangle_count(doc) * 3);
    std::vector<float> cbuf(corners * CRUTH_UV_CORNER_FLOATS);
    CHECK(cruth_uv_copy_corners(doc, cbuf.data(), cbuf.size() - 1) == CRUTH_ERROR_INVALID_ARGUMENT);
    CHECK(cruth_uv_copy_corners(doc, cbuf.data(), cbuf.size()) == CRUTH_OK);
    float max_u = 0;
    for (std::size_t c = 0; c < corners; ++c) max_u = std::max(max_u, cbuf[c * CRUTH_UV_CORNER_FLOATS + 6]);
    CHECK(max_u > 1.0f);  // the second UDIM tile is used
    const std::size_t edges = cruth_uv_edge_count(doc);
    CHECK(edges > 0);
    std::vector<float> ebuf(edges * CRUTH_UV_EDGE_FLOATS);
    CHECK(cruth_uv_copy_edges(doc, ebuf.data(), ebuf.size()) == CRUTH_OK);

    // A single-level bake works but is flagged.
    CruthBakeOptions bo = cruth_bake_options_default();
    bo.texture_size = 32;
    CHECK(cruth_document_bake(doc, &bo, &bake) == CRUTH_ERROR_INVALID_ARGUMENT);
    bo.texture_size = 64;
    bo.maps = 0;
    CHECK(cruth_document_bake(doc, &bo, &bake) == CRUTH_ERROR_INVALID_ARGUMENT);
    bo.maps = 1u << 7;
    CHECK(cruth_document_bake(doc, &bo, &bake) == CRUTH_ERROR_INVALID_ARGUMENT);
    bo.maps = CRUTH_BAKE_MAP_NORMAL | CRUTH_BAKE_MAP_HEIGHT | CRUTH_BAKE_MAP_AO;
    bo.ao_samples = 0;
    CHECK(cruth_document_bake(doc, &bo, &bake) == CRUTH_ERROR_INVALID_ARGUMENT);
    bo.ao_samples = 4;
    CHECK(cruth_document_bake(doc, &bo, nullptr) == CRUTH_ERROR_INVALID_ARGUMENT);
    REQUIRE(cruth_document_bake(doc, &bo, &bake) == CRUTH_OK);
    REQUIRE(bake != nullptr);
    const CruthBakeReport report = cruth_bake_report(bake);
    CHECK(report.self_bake);
    CHECK(!report.uv_stale);
    CHECK_EQ(report.tiles, 2);
    CHECK_EQ(report.texture_size, 64);
    CHECK_EQ(report.maps, bo.maps);
    CHECK_EQ(report.charts, us.charts);
    CHECK(report.texels > 0);
    CHECK_EQ(report.triangles, cruth_document_triangle_count(doc));
    CHECK(!report.ao_on_gpu);  // the default is the CPU reference

    std::vector<uint8_t> rgba(64 * 64 * 4);
    CHECK(cruth_bake_copy_rgba8(bake, CRUTH_BAKE_MAP_NORMAL | CRUTH_BAKE_MAP_AO, 0, rgba.data(), rgba.size()) ==
          CRUTH_ERROR_INVALID_ARGUMENT);
    CHECK(cruth_bake_copy_rgba8(bake, CRUTH_BAKE_MAP_VDM, 0, rgba.data(), rgba.size()) == CRUTH_ERROR_INVALID_ARGUMENT);
    CHECK(cruth_bake_copy_rgba8(bake, CRUTH_BAKE_MAP_NORMAL, 2, rgba.data(), rgba.size()) == CRUTH_ERROR_INVALID_ARGUMENT);
    CHECK(cruth_bake_copy_rgba8(bake, CRUTH_BAKE_MAP_NORMAL, 0, rgba.data(), rgba.size() - 1) ==
          CRUTH_ERROR_INVALID_ARGUMENT);
    REQUIRE(cruth_bake_copy_rgba8(bake, CRUTH_BAKE_MAP_NORMAL, 1, rgba.data(), rgba.size()) == CRUTH_OK);
    bool alpha = true;
    int bluish = 0;
    for (std::size_t i = 0; i < rgba.size(); i += 4) {
        alpha &= rgba[i + 3] == 255;
        bluish += rgba[i + 2] > 200;
    }
    CHECK(alpha);
    CHECK(bluish > 64 * 64 / 2);  // a self-bake is close to flat (0.5, 0.5, 1)

    uint64_t files = 0;
    CHECK(cruth_bake_export(bake, ".", "", &files) == CRUTH_ERROR_INVALID_ARGUMENT);
    REQUIRE(cruth_bake_export(bake, ".", "uvstage_test", &files) == CRUTH_OK);
    CHECK_EQ(files, 1u + 3u * 2u);  // OBJ plus three maps on two tiles
    for (const char* f : {"uvstage_test.obj", "uvstage_test_normal.1001.png", "uvstage_test_normal.1002.png",
                          "uvstage_test_height.1001.exr", "uvstage_test_height.1002.exr", "uvstage_test_ao.1001.png",
                          "uvstage_test_ao.1002.png"}) {
        CHECK(std::remove((std::string("./") + f).c_str()) == 0);
    }
    CHECK_EQ(report.curvature_scale, 0.0f);  // not baked
    cruth_bake_destroy(bake);
    cruth_bake_destroy(nullptr);

    // Asked for the GPU, the report says whether occlusion ran there.
    const bool gpu_available = GpuOcclusion::create(TriangleBVH(make_cube())).is_ok();
    bo.use_gpu = true;
    REQUIRE(cruth_document_bake(doc, &bo, &bake) == CRUTH_OK);
    const CruthBakeReport gpu_report = cruth_bake_report(bake);
    CHECK(gpu_report.ao_on_gpu == gpu_available);
    CHECK_EQ(gpu_report.texels, report.texels);
    cruth_bake_destroy(bake);
    bo.use_gpu = false;
    // Curvature and cavity: opt-in bits, previews and PNGs; the next bit up is still unknown.
    bo.maps = CRUTH_BAKE_MAP_CURVATURE | (1u << 6);
    CHECK(cruth_document_bake(doc, &bo, &bake) == CRUTH_ERROR_INVALID_ARGUMENT);
    bo.maps = CRUTH_BAKE_MAP_CURVATURE | CRUTH_BAKE_MAP_CAVITY;
    REQUIRE(cruth_document_bake(doc, &bo, &bake) == CRUTH_OK);
    const CruthBakeReport curv_report = cruth_bake_report(bake);
    CHECK_EQ(curv_report.maps, bo.maps);
    CHECK(curv_report.curvature_scale > 0);
    CHECK(cruth_bake_copy_rgba8(bake, 1u << 6, 0, rgba.data(), rgba.size()) == CRUTH_ERROR_INVALID_ARGUMENT);
    CHECK(cruth_bake_copy_rgba8(bake, CRUTH_BAKE_MAP_NORMAL, 0, rgba.data(), rgba.size()) == CRUTH_ERROR_INVALID_ARGUMENT);
    for (uint32_t bit : {uint32_t(CRUTH_BAKE_MAP_CURVATURE), uint32_t(CRUTH_BAKE_MAP_CAVITY)}) {
        REQUIRE(cruth_bake_copy_rgba8(bake, bit, 0, rgba.data(), rgba.size()) == CRUTH_OK);
        int bright = 0;
        for (std::size_t i = 0; i < rgba.size(); i += 4) bright += rgba[i] > 128 && rgba[i] == rgba[i + 2];
        CHECK(bright > 64 * 64 / 4);  // a convex sphere: curvature above flat grey, cavity open white
    }
    REQUIRE(cruth_bake_export(bake, ".", "uvstage_curv", &files) == CRUTH_OK);
    CHECK_EQ(files, 1u + 2u * 2u);
    for (const char* f : {"uvstage_curv.obj", "uvstage_curv_curvature.1001.png", "uvstage_curv_curvature.1002.png",
                          "uvstage_curv_cavity.1001.png", "uvstage_curv_cavity.1002.png"}) {
        CHECK(std::remove((std::string("./") + f).c_str()) == 0);
    }
    cruth_bake_destroy(bake);

    // The C undo steps the UV history too.
    CHECK(cruth_undo(doc));
    CHECK(!cruth_document_has_uv(doc));
    CHECK(cruth_undo(doc));
    CHECK_EQ(cruth_seam_count(doc), 0u);
    CHECK(cruth_seam_clear(nullptr) == CRUTH_ERROR_INVALID_ARGUMENT);
    CHECK_EQ(cruth_seam_count(nullptr), 0u);
    CHECK(!cruth_document_has_uv(nullptr));
    cruth_document_destroy(doc);
}

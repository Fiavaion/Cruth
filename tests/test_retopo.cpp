// SPDX-License-Identifier: MIT
#include <algorithm>
#include <cmath>
#include <unordered_set>

#include "cruth/cruth.h"
#include "cruth/document.hpp"
#include "cruth/half_edge.hpp"
#include "cruth/primitives.hpp"
#include "cruth/print_check.hpp"
#include "cruth/quad_remesh.hpp"
#include "cruth/retopo.hpp"
#include "cruth/uv.hpp"
#include "test.hpp"

using namespace cruth;

namespace {

// A smooth capsule-like reference: an ellipsoid stretched along Y.
Mesh capsule() {
    Mesh m = make_quad_sphere(5, 1.0f);
    for (auto& p : m.positions) p = {p.x * 0.5f, p.y * 2.0f, p.z * 0.5f};
    return m;
}

double max_gap(const RetopoMesh& r, const Mesh& reference) {
    TriangleBVH bvh(reference);
    double worst = 0;
    for (const auto& p : r.mesh().positions) worst = std::max(worst, double(bvh.closest_point(p)->distance));
    return worst;
}

}  // namespace

TEST(slice_and_resample) {
    const Mesh sphere = make_quad_sphere(4, 1.0f);
    auto loops = slice_mesh(sphere, {0, 1, 0}, 0.0f);
    CHECK_EQ(loops.size(), 1u);
    REQUIRE(!loops.empty());
    CHECK(loops[0].closed);
    for (const auto& p : loops[0].points) CHECK_NEAR(p.y, 0.0, 1e-5);
    auto ring = resample_polyline(loops[0].points, 12, true);
    CHECK_EQ(ring.size(), 12u);
    const double step = distance(ring[0], ring[1]);
    for (std::size_t i = 0; i < ring.size(); ++i) CHECK_NEAR(distance(ring[i], ring[(i + 1) % ring.size()]), step, 0.02);

    const std::vector<Vec3> line{{0, 0, 0}, {1, 0, 0}, {1, 1, 0}};
    auto pts = resample_polyline(line, 5, false);
    CHECK_EQ(pts.size(), 5u);
    CHECK_NEAR(pts[2].x, 1.0, 1e-6);  // midpoint by arc length is the corner
    CHECK_NEAR(pts[4].y, 1.0, 1e-6);
}

TEST(contours_build_a_tube_of_quads_on_the_surface) {
    const Mesh ref = capsule();
    RetopoMesh r(ref);
    // Strokes across the capsule, seen from +Z.
    for (int i = 0; i < 7; ++i) {
        const float y = -1.5f + 0.5f * float(i);
        const std::vector<Vec3> stroke{{-0.6f, y, 0.4f}, {0.0f, y, 0.55f}, {0.6f, y, 0.4f}};
        auto ring = r.add_contour(stroke, 8, {0, 0, -1});
        REQUIRE(ring.is_ok());
        CHECK_EQ(ring.value().size(), 8u);
    }
    const RetopoStats s = r.stats();
    CHECK_EQ(s.quads, 6u * 8u);
    CHECK_EQ(s.triangles + s.ngons, 0u);
    CHECK_EQ(s.boundary_edges, 16u);  // the two open ends
    CHECK_EQ(s.poles, 0u);
    CHECK(max_gap(r, ref) < 1e-4);
    // Every quad faces outward, along the reference normal.
    for (std::size_t f = 0; f < r.mesh().face_count(); ++f) {
        CHECK(dot(r.mesh().face_normal(f), r.normal_at(r.mesh().face_centroid(f))) > 0.5f);
    }
}

TEST(strip_quad_pen_and_relax) {
    const Mesh sphere = make_quad_sphere(5, 1.0f);
    RetopoMesh r(sphere);
    const std::vector<Vec3> stroke{{-0.5f, 0.86f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.5f, 0.86f, 0.0f}};
    REQUIRE(r.add_strip(stroke, 0.2f, 6).is_ok());
    CHECK_EQ(r.mesh().face_count(), 6u);
    CHECK_EQ(r.mesh().vertex_count(), 14u);
    CHECK(max_gap(r, sphere) < 1e-4);

    // A quad sharing two corners with the strip's end welds onto them.
    // Strip vertices alternate left/right; 12/13 are the last pair, 10 precedes 12.
    const Vec3 a = r.mesh().positions[12], b = r.mesh().positions[13];
    const Vec3 along = normalize(a - r.mesh().positions[10]);
    REQUIRE(r.add_quad({a, b, b + along * 0.15f, a + along * 0.15f}).is_ok());
    CHECK_EQ(r.mesh().vertex_count(), 16u);
    CHECK_EQ(r.mesh().face_count(), 7u);
    CHECK(!r.add_quad({a, a, b, b}).is_ok());

    r.move_vertex(0, {0.0f, 3.0f, 0.0f});  // snaps back onto the sphere
    CHECK_NEAR(length(r.mesh().positions[0]), 1.0, 1e-3);
    r.relax(5, true);
    CHECK(max_gap(r, sphere) < 1e-4);
    r.delete_face(0);
    CHECK_EQ(r.mesh().face_count(), 6u);
}

TEST(adopt_retopology_keeps_detail) {
    Document doc(capsule());
    BrushSettings b;
    b.type = BrushType::Standard;
    b.radius = 0.2f;
    b.strength = 1.0f;
    b.symmetry = {};
    doc.begin_stroke(b);
    doc.add_stroke_sample({{0.0f, 0.0f, 0.5f}, 1});
    doc.end_stroke();
    const Mesh sculpt = doc.mesh();
    auto front_of = [](const Mesh& m) {
        double z = -1e9;
        for (const auto& p : m.positions) z = std::max(z, double(p.z));
        return z;
    };

    RetopoMesh r(sculpt);
    for (int i = 0; i < 9; ++i) {
        const float y = -1.6f + 0.4f * float(i);
        const std::vector<Vec3> stroke{{-0.6f, y, 0.4f}, {0.6f, y, 0.4f}};
        REQUIRE(r.add_contour(stroke, 12, {0, 0, -1}).is_ok());
    }
    REQUIRE(doc.adopt_retopology(r.mesh(), 2).is_ok());
    CHECK_EQ(doc.level_count(), 3);
    CHECK_EQ(doc.level(), 2);
    // The top level follows the sculpt far more closely than the 12-sided base.
    auto mean_gap = [&](const Mesh& m) {
        TriangleBVH bvh(m);
        double sum = 0;
        int n = 0;
        for (const auto& p : sculpt.positions) {
            if (std::abs(p.y) > 1.4f) continue;  // the tube is open past the outer contours
            sum += bvh.closest_point(p)->distance;
            ++n;
        }
        return sum / double(n);
    };
    CHECK_NEAR(front_of(doc.mesh()), front_of(sculpt), 0.003);
    const double top_gap = mean_gap(doc.mesh());
    REQUIRE(doc.set_level(0).is_ok());
    const double base_gap = mean_gap(doc.mesh());
    CHECK(top_gap < base_gap * 0.25);
    CHECK(top_gap < 0.002);
    CHECK(!doc.adopt_retopology(Mesh{}, 1).is_ok());
}

TEST(c_api_retopology_and_guided_remesh) {
    CruthDocument* doc = nullptr;
    REQUIRE(cruth_document_create_sphere(4, 1.0f, &doc) == CRUTH_OK);
    CruthRetopo* retopo = nullptr;
    REQUIRE(cruth_retopo_begin(doc, &retopo) == CRUTH_OK);
    for (int i = 0; i < 3; ++i) {
        const float y = -0.3f + 0.3f * float(i);
        const CruthVec3 stroke[2] = {{-1.2f, y, 0.5f}, {1.2f, y, 0.5f}};
        CHECK(cruth_retopo_add_contour(retopo, stroke, 2, 10, {0, 0, -1}) == CRUTH_OK);
    }
    const CruthRetopoStats s = cruth_retopo_stats(retopo);
    CHECK_EQ(s.quads, 20u);
    CHECK_EQ(s.vertices, 30u);
    const size_t edges = cruth_retopo_copy_edges(retopo, nullptr, 0);
    CHECK_EQ(edges, 10u * 3u + 10u * 2u);
    std::vector<float> seg(edges * 6);
    CHECK_EQ(cruth_retopo_copy_edges(retopo, seg.data(), seg.size()), edges);
    cruth_retopo_relax(retopo, 2);
    const CruthVec3 bad[1] = {{0, 0, 0}};
    CHECK(cruth_retopo_add_contour(retopo, bad, 1, 10, {0, 0, -1}) == CRUTH_ERROR_INVALID_ARGUMENT);
    CHECK(cruth_retopo_apply(retopo, doc, 1) == CRUTH_OK);
    CHECK_EQ(cruth_document_level_count(doc), 2);
    cruth_retopo_destroy(retopo);
    CHECK(cruth_undo(doc));

    const CruthVec3 guide[3] = {{-1, 0, 0}, {0, 0, 1}, {1, 0, 0}};
    const uint32_t sizes[1] = {3};
    CruthQuadRemeshOptions o{};
    o.target_faces = 300;
    o.detail_levels = 1;
    o.guide_points = guide;
    o.guide_stroke_sizes = sizes;
    o.guide_stroke_count = 1;
    CHECK(cruth_document_quad_remesh_ex(doc, &o) == CRUTH_OK);
    CHECK_EQ(cruth_document_level_count(doc), 2);
    o.guide_points = nullptr;
    CHECK(cruth_document_quad_remesh_ex(doc, &o) == CRUTH_ERROR_INVALID_ARGUMENT);
    cruth_document_destroy(doc);
}

TEST(insert_loop_across_a_quad_ring) {
    // A 4x4 grid on the unit sphere's top cap, as quads.
    const Mesh sphere = make_quad_sphere(4, 1.0f);
    Mesh cap;
    std::vector<Index> remap(sphere.vertex_count(), kInvalidIndex);
    for (std::size_t f = 0; f < sphere.face_count(); ++f) {
        if (sphere.face_centroid(f).y < 0.85f) continue;
        std::vector<Index> c;
        for (Index v : sphere.face(f)) {
            if (remap[v] == kInvalidIndex) remap[v] = cap.add_vertex(sphere.positions[v]);
            c.push_back(remap[v]);
        }
        cap.add_face(c);
    }
    RetopoMesh r(sphere, cap);
    const std::size_t faces_before = r.mesh().face_count();
    const auto [a, b] = r.nearest_edge({0.0f, 1.0f, 0.0f});
    REQUIRE(a != kInvalidIndex);
    auto loop = r.insert_loop(a, b, 0.5f);
    REQUIRE(loop.is_ok());
    const std::size_t ring = loop.value().size() - 1;  // an open ring: n faces, n + 1 cut edges
    CHECK(ring >= 2);
    CHECK_EQ(r.mesh().face_count(), faces_before + ring);
    CHECK_EQ(r.stats().triangles + r.stats().ngons, 0u);
    // New vertices sit on the surface, halfway along their edges (not zigzagging).
    // (the reference is faceted, so snapped points sit up to ~0.1% inside the sphere)
    for (Index v : loop.value()) CHECK_NEAR(length(r.mesh().positions[v]), 1.0, 2e-3);
    // A closed ring (around a capsule) gains exactly one face per ring face.
    RetopoMesh tube(capsule());
    for (int i = 0; i < 3; ++i) {
        const float y = -0.5f + 0.5f * float(i);
        const std::vector<Vec3> stroke{{-0.6f, y, 0.4f}, {0.6f, y, 0.4f}};
        REQUIRE(tube.add_contour(stroke, 8, {0, 0, -1}).is_ok());
    }
    const auto [c, d] = tube.nearest_edge({0.0f, -0.25f, 0.5f});
    auto ring_loop = tube.insert_loop(c, d, 0.5f);
    REQUIRE(ring_loop.is_ok());
    CHECK_EQ(ring_loop.value().size(), 8u);
    CHECK_EQ(tube.stats().quads, 24u);
    CHECK(!tube.insert_loop(0, 9999).is_ok());
}

TEST(insert_loop_keeps_a_closed_quad_mesh_closed) {
    // Rings on an irregular quad mesh wind around poles and can cross
    // themselves; every loop must still leave a watertight all-quad mesh.
    const Mesh sphere = make_quad_sphere(4, 1.0f);
    QuadRemeshOptions options;
    options.target_faces = 300;
    auto low = quad_remesh(sphere, options);
    REQUIRE(low.is_ok());
    REQUIRE(RetopoMesh(sphere, low.value()).stats().boundary_edges == 0);
    std::size_t tried = 0;
    for (std::size_t f = 0; f < low.value().face_count(); f += 11) {
        RetopoMesh r(sphere, low.value());
        const auto fv = low.value().face(f);
        auto loop = r.insert_loop(fv[0], fv[1], 0.3f);
        REQUIRE(loop.is_ok());
        const RetopoStats s = r.stats();
        CHECK_EQ(s.boundary_edges, 0u);
        CHECK_EQ(s.triangles + s.ngons, 0u);
        CHECK(check_printability(r.mesh()).watertight());
        ++tried;
    }
    CHECK(tried >= 20);
}

TEST(seams_split_unwrap_charts) {
    const Mesh sphere = make_quad_sphere(3, 1.0f);
    // Paint a seam along the x = 0 meridian: every edge whose endpoints straddle it.
    std::vector<std::pair<Index, Index>> seams;
    for (std::size_t f = 0; f < sphere.face_count(); ++f) {
        auto fv = sphere.face(f);
        for (std::size_t i = 0; i < fv.size(); ++i) {
            const Index p = fv[i], q = fv[(i + 1) % fv.size()];
            if (std::abs(sphere.positions[p].x) < 1e-5f && std::abs(sphere.positions[q].x) < 1e-5f) seams.push_back({p, q});
        }
    }
    REQUIRE(!seams.empty());
    const auto groups = face_groups_from_seams(sphere, seams);
    CHECK_EQ(*std::max_element(groups.begin(), groups.end()), 1);  // two halves
    for (std::size_t f = 0; f < sphere.face_count(); ++f) {
        // Each half of the sphere is one group.
        CHECK_EQ(groups[f] == groups[0], (sphere.face_centroid(f).x > 0) == (sphere.face_centroid(0).x > 0));
    }
    UnwrapOptions o;
    o.face_groups = groups;
    o.tiles = 2;
    auto uv = auto_unwrap(sphere, o);
    REQUIRE(uv.is_ok());
    for (std::size_t f = 0; f < sphere.face_count(); ++f) {
        for (std::size_t g = 0; g < sphere.face_count(); ++g) {
            if (uv.value().face_chart[f] == uv.value().face_chart[g]) CHECK_EQ(groups[f], groups[g]);
        }
    }
}

namespace {

// A point on the unit sphere's top cap.
Vec3 cap_point(float x, float z) { return {x, std::sqrt(1.0f - x * x - z * z), z}; }

}  // namespace

TEST(quad_pen_taps_build_chained_quads) {
    const Mesh sphere = make_quad_sphere(5, 1.0f);
    RetopoMesh r(sphere);
    r.weld_radius = 0.03f;
    const Vec3 a = cap_point(-0.1f, -0.1f), b = cap_point(0.1f, -0.1f);
    const Vec3 c = cap_point(-0.1f, 0.1f), d = cap_point(0.1f, 0.1f);
    // Tapped in a crossed (Z) order: the quad still goes round its corners.
    for (const Vec3& p : {a, b, c}) {
        auto t = r.quad_pen_tap(p);
        REQUIRE(t.is_ok());
        CHECK(!t.value().face_added);
    }
    CHECK_EQ(r.quad_pen_pending().size(), 3u);
    auto t = r.quad_pen_tap(d);
    REQUIRE(t.is_ok());
    CHECK(t.value().face_added);
    CHECK_EQ(t.value().pending, 2u);  // the chain continues from the c-d edge
    REQUIRE(r.mesh().face_count() == 1u);
    CHECK_NEAR(r.mesh().face_area(0), 0.04, 0.004);  // not a bowtie
    const auto pending = r.quad_pen_pending();
    REQUIRE(pending.size() == 2u);
    CHECK(distance(pending[0], c) + distance(pending[1], d) < 1e-3f ||
          distance(pending[0], d) + distance(pending[1], c) < 1e-3f);

    // Two more taps extend the strip across the shared edge.
    REQUIRE(r.quad_pen_tap(cap_point(0.1f, 0.3f)).is_ok());
    t = r.quad_pen_tap(cap_point(-0.1f, 0.3f));
    REQUIRE(t.is_ok());
    CHECK(t.value().face_added);
    CHECK_EQ(r.mesh().face_count(), 2u);
    CHECK_EQ(r.mesh().vertex_count(), 6u);
    CHECK_EQ(r.stats().boundary_edges, 6u);
    CHECK(max_gap(r, sphere) < 1e-4);
    for (std::size_t f = 0; f < r.mesh().face_count(); ++f) {
        CHECK(dot(r.mesh().face_normal(f), r.normal_at(r.mesh().face_centroid(f))) > 0.5f);
    }

    // A tap onto a pending corner is rejected and the chain is kept.
    CHECK(!r.quad_pen_tap(cap_point(0.1f, 0.3f)).is_ok());
    CHECK_EQ(r.quad_pen_pending().size(), 2u);
    r.quad_pen_lift();
    CHECK(r.quad_pen_pending().empty());

    // Re-tapping an existing quad, or a quad on an edge with two faces, is rejected at the 4th tap.
    for (const Vec3& p : {a, b, d}) REQUIRE(r.quad_pen_tap(p).is_ok());
    CHECK(!r.quad_pen_tap(c).is_ok());
    CHECK_EQ(r.quad_pen_pending().size(), 3u);
    r.quad_pen_lift();
    for (const Vec3& p : {c, d, cap_point(0.1f, -0.3f)}) REQUIRE(r.quad_pen_tap(p).is_ok());
    CHECK(!r.quad_pen_tap(cap_point(-0.1f, -0.3f)).is_ok());
    CHECK_EQ(r.mesh().face_count(), 2u);
    r.quad_pen_lift();

    // A quad whose last edge closes onto the cage shares it, and the chain
    // ends because that edge has no free side left.
    const Vec3 g = cap_point(0.3f, -0.1f), h = cap_point(0.3f, 0.1f);
    for (const Vec3& p : {g, h, d}) REQUIRE(r.quad_pen_tap(p).is_ok());
    t = r.quad_pen_tap(b);
    REQUIRE(t.is_ok());
    CHECK(t.value().face_added);
    CHECK_EQ(t.value().pending, 0u);
    CHECK_EQ(r.mesh().face_count(), 3u);
    CHECK_EQ(r.mesh().vertex_count(), 8u);
    CHECK_EQ(r.stats().boundary_edges, 8u);
    CHECK_EQ(r.stats().quads, 3u);
}

// A convex quad tapped across a crease is valid even though the surface
// normal at its centre belongs to one side of the crease only.
TEST(quad_pen_accepts_a_quad_across_a_crease) {
    const Mesh cube = make_cube(2.0f);  // faces at +-1; the y = 1, z = 1 edge runs along x
    RetopoMesh r(cube);
    for (const Vec3& p : {Vec3{0.3f, 1, 1}, Vec3{0, 1, 0.7f}, Vec3{-0.3f, 1, 1}, Vec3{0, 0.7f, 1}}) {
        REQUIRE(r.quad_pen_tap(p).is_ok());
    }
    CHECK_EQ(r.mesh().face_count(), 1u);
}

TEST(quad_pen_rejects_folded_crossed_and_repeated_quads) {
    const Mesh sphere = make_quad_sphere(5, 1.0f);
    const Vec3 a = cap_point(-0.1f, -0.1f), b = cap_point(0.1f, -0.1f);
    const Vec3 c = cap_point(-0.1f, 0.1f), d = cap_point(0.1f, 0.1f);
    // Quad 1, leaving the chain pending on its z = +0.1 edge.
    auto start = [&](RetopoMesh& r) {
        r.weld_radius = 0.03f;
        for (const Vec3& p : {a, b, d, c}) REQUIRE(r.quad_pen_tap(p).is_ok());
        REQUIRE(r.mesh().face_count() == 1u);
        REQUIRE(r.quad_pen_pending().size() == 2u);
    };
    auto still_one_quad = [&](const RetopoMesh& r) {
        CHECK_EQ(r.mesh().face_count(), 1u);
        CHECK(HalfEdgeMesh::build(r.mesh()).is_ok());
    };

    // Chained taps back over quad 1 would fold the new quad onto it.
    RetopoMesh fold(sphere);
    start(fold);
    REQUIRE(fold.quad_pen_tap(cap_point(0.1f, -0.05f)).is_ok());
    CHECK(!fold.quad_pen_tap(cap_point(-0.1f, -0.05f)).is_ok());
    CHECK_EQ(fold.quad_pen_pending().size(), 3u);  // the rejected tap is dropped, the rest kept
    still_one_quad(fold);

    // The same without a chain: two taps welded onto a border edge, two on that face's own side.
    fold.quad_pen_lift();
    for (const Vec3& p : {c, d, cap_point(0.1f, 0.0f)}) REQUIRE(fold.quad_pen_tap(p).is_ok());
    CHECK(!fold.quad_pen_tap(cap_point(-0.1f, 0.0f)).is_ok());
    still_one_quad(fold);

    // Re-tapping all four corners of a lone quad repeats it.
    fold.quad_pen_lift();
    for (const Vec3& p : {a, b, d}) REQUIRE(fold.quad_pen_tap(p).is_ok());
    CHECK(!fold.quad_pen_tap(c).is_ok());
    still_one_quad(fold);

    // Chained taps that cross the shared edge leave no non-crossing order: a bow-tie.
    RetopoMesh bow(sphere);
    start(bow);
    REQUIRE(bow.quad_pen_tap(cap_point(0.0f, 0.3f)).is_ok());
    CHECK(!bow.quad_pen_tap(cap_point(0.0f, 0.0f)).is_ok());
    still_one_quad(bow);
}

TEST(c_api_quad_pen) {
    CruthDocument* doc = nullptr;
    REQUIRE(cruth_document_create_sphere(4, 1.0f, &doc) == CRUTH_OK);
    CruthRetopo* retopo = nullptr;
    REQUIRE(cruth_retopo_begin(doc, &retopo) == CRUTH_OK);
    const float s = 0.15f;
    const CruthVec3 taps[4] = {{-s, 1, -s}, {s, 1, -s}, {s, 1, s}, {-s, 1, s}};
    CruthQuadPenResult res{};
    for (int i = 0; i < 3; ++i) {
        CHECK(cruth_retopo_quad_pen_tap(retopo, taps[i], &res) == CRUTH_OK);
        CHECK_EQ(res.pending, uint32_t(i + 1));
    }
    CruthVec3 pending[4];
    CHECK_EQ(cruth_retopo_quad_pen_pending(retopo, pending, 4), 3u);
    CHECK_EQ(cruth_retopo_quad_pen_pending(retopo, nullptr, 0), 3u);
    CHECK(cruth_retopo_quad_pen_tap(retopo, taps[0], &res) == CRUTH_ERROR_INVALID_ARGUMENT);
    CHECK_EQ(res.pending, 3u);
    CHECK(cruth_retopo_quad_pen_tap(retopo, taps[3], &res) == CRUTH_OK);
    CHECK(res.face_added);
    CHECK_EQ(res.pending, 2u);
    CHECK_EQ(cruth_retopo_stats(retopo).quads, 1u);
    cruth_retopo_quad_pen_lift(retopo);
    CHECK_EQ(cruth_retopo_quad_pen_pending(retopo, nullptr, 0), 0u);
    CHECK(cruth_retopo_quad_pen_tap(nullptr, taps[0], nullptr) == CRUTH_ERROR_INVALID_ARGUMENT);
    cruth_retopo_destroy(retopo);
    cruth_document_destroy(doc);
}

namespace {

// Five 8-vertex contour rings round the capsule at y = -1, -0.5, 0, 0.5, 1.
std::vector<std::vector<Index>> capsule_tube(RetopoMesh& r) {
    std::vector<std::vector<Index>> rings;
    for (int i = 0; i < 5; ++i) {
        const float y = -1.0f + 0.5f * float(i);
        const std::vector<Vec3> stroke{{-0.6f, y, 0.4f}, {0.6f, y, 0.4f}};
        auto ring = r.add_contour(stroke, 8, {0, 0, -1});
        if (ring) rings.push_back(ring.value());
    }
    return rings;
}

}  // namespace

TEST(slide_loop_between_neighbouring_rings) {
    const Mesh ref = capsule();
    RetopoMesh r(ref);
    const auto rings = capsule_tube(r);
    REQUIRE(rings.size() == 5u);
    const std::vector<Vec3> before = r.mesh().positions;
    const auto& mid = rings[2];

    auto loop = r.edge_loop(mid[0], mid[1]);
    REQUIRE(loop.is_ok());
    CHECK(loop.value().closed);
    CHECK_EQ(loop.value().vertices.size(), 8u);
    CHECK(std::is_permutation(mid.begin(), mid.end(), loop.value().vertices.begin()));

    // The neighbouring rings are 0.5 away along y: t = +-0.5 moves the loop a quarter.
    auto axis = r.begin_slide(mid[0], mid[1]);
    REQUIRE(axis.is_ok());
    CHECK(r.sliding());
    CHECK_NEAR(std::abs(axis.value().y), 0.5, 0.02);
    const float up = axis.value().y > 0 ? 1.0f : -1.0f;
    r.update_slide(0.5f);
    for (Index v : mid) CHECK_NEAR(r.mesh().positions[v].y, 0.25f * up, 0.01);
    r.update_slide(-0.5f);
    for (Index v : mid) CHECK_NEAR(r.mesh().positions[v].y, -0.25f * up, 0.01);
    r.update_slide(0.0f);
    for (Index v : mid) CHECK(r.mesh().positions[v] == before[v]);  // t = 0 restores exactly
    // t is clamped to +-0.99, and a non-finite t is ignored.
    r.update_slide(0.99f);
    const std::vector<Vec3> at_limit = r.mesh().positions;
    r.update_slide(5.0f);
    CHECK(r.mesh().positions == at_limit);
    r.update_slide(std::nanf(""));
    CHECK(r.mesh().positions == at_limit);
    r.update_slide(0.5f);
    r.end_slide();
    CHECK(!r.sliding());
    CHECK(max_gap(r, ref) < 1e-4);
    for (Index v : rings[1]) CHECK(r.mesh().positions[v] == before[v]);  // only the loop moves

    // One undo step for the whole slide.
    REQUIRE(r.undo());
    CHECK(r.mesh().positions == before);
    REQUIRE(r.redo());
    for (Index v : mid) CHECK_NEAR(r.mesh().positions[v].y, 0.25f * up, 0.01);
    REQUIRE(r.undo());

    // An open loop along the tube runs from border to border; its ends slide along the borders.
    auto rail = r.edge_loop(rings[1][0], rings[2][0]);
    REQUIRE(rail.is_ok());
    CHECK(!rail.value().closed);
    CHECK_EQ(rail.value().vertices.size(), 5u);
    CHECK_EQ(rail.value().vertices.front(), rings[0][0]);
    CHECK_EQ(rail.value().vertices.back(), rings[4][0]);
    REQUIRE(r.slide_loop(rings[1][0], rings[2][0], 0.3f).is_ok());
    for (Index v : rail.value().vertices) CHECK(distance(r.mesh().positions[v], before[v]) > 0.05f);
    // (contours sit where the stroke snapped, so the end rings are near y = -0.96)
    const float end_y = before[rings[0][0]].y, next_y = before[rings[1][0]].y;
    CHECK_NEAR(r.mesh().positions[rings[0][0]].y, end_y, 0.05);  // slides along its border ring
    CHECK(max_gap(r, ref) < 1e-4);
    CHECK_EQ(r.stats().boundary_edges, 16u);
    REQUIRE(r.undo());

    // A border loop has faces on one side only: the axis points toward them
    // either way, and sliding the other way leaves the loop put.
    auto end_loop = r.edge_loop(rings[0][0], rings[0][1]);
    REQUIRE(end_loop.is_ok());
    CHECK(end_loop.value().closed);
    CHECK_EQ(end_loop.value().vertices.size(), 8u);
    auto end_axis = r.begin_slide(rings[0][0], rings[0][1]);
    REQUIRE(end_axis.is_ok());
    CHECK_NEAR(end_axis.value().y * (end_axis.value().y > 0 ? 1.0f : -1.0f), next_y - end_y, 0.02);
    const float inward = end_axis.value().y > 0 ? 0.5f : -0.5f;
    r.update_slide(-inward);
    for (Index v : rings[0]) CHECK(distance(r.mesh().positions[v], before[v]) < 1e-4f);
    r.update_slide(inward);
    for (Index v : rings[0]) CHECK_NEAR(r.mesh().positions[v].y, 0.5f * (end_y + next_y), 0.02);
    r.end_slide();

    CHECK(!r.begin_slide(mid[0], mid[0]).is_ok());
    CHECK(!r.begin_slide(mid[0], mid[4]).is_ok());  // not an edge
}

TEST(edge_loops_stop_at_poles) {
    // Level 1 cube sphere: 2x2 quads per cube face; the cube corners are valence-3 poles.
    const Mesh sphere = make_quad_sphere(4, 1.0f);
    RetopoMesh r(sphere, make_quad_sphere(1, 1.0f));
    const VertexAdjacency adj = VertexAdjacency::build(r.mesh());
    Index corner = kInvalidIndex, centre = kInvalidIndex;
    for (Index v = 0; v < r.mesh().vertex_count(); ++v) {
        if (adj.of(v).size() == 3 && corner == kInvalidIndex) corner = v;
    }
    REQUIRE(corner != kInvalidIndex);
    const Index edge_mid = adj.of(corner)[0];
    auto open = r.edge_loop(corner, edge_mid);
    REQUIRE(open.is_ok());
    CHECK(!open.value().closed);
    REQUIRE(open.value().vertices.size() == 3u);  // corner, edge midpoint, next corner
    CHECK_EQ(adj.of(open.value().vertices[2]).size(), 3u);
    // From an edge midpoint toward a face centre, the loop goes round the cube.
    for (Index v : adj.of(edge_mid)) {
        if (v != corner && adj.of(v).size() == 4) centre = v;
    }
    REQUIRE(centre != kInvalidIndex);
    auto round = r.edge_loop(edge_mid, centre);
    REQUIRE(round.is_ok());
    CHECK(round.value().closed);
    CHECK_EQ(round.value().vertices.size(), 8u);
    REQUIRE(r.slide_loop(edge_mid, centre, 0.4f).is_ok());
    CHECK(max_gap(r, sphere) < 1e-4);
    CHECK_EQ(r.stats().quads, 24u);
}

TEST(retopology_undo_history) {
    RetopoMesh r(capsule());
    CHECK(!r.can_undo());
    capsule_tube(r);
    const RetopoStats tube = r.stats();
    CHECK_EQ(tube.quads, 32u);
    const auto [a, b] = r.nearest_edge({0.0f, -0.25f, 0.5f});
    REQUIRE(r.insert_loop(a, b).is_ok());
    CHECK_EQ(r.stats().quads, 40u);
    REQUIRE(r.undo());
    CHECK_EQ(r.stats().quads, 32u);
    CHECK(r.can_redo());
    REQUIRE(r.redo());
    CHECK_EQ(r.stats().quads, 40u);
    REQUIRE(r.undo());
    // Edits that change nothing leave the history and its redo branch alone.
    r.relax(0);
    CHECK(r.can_redo());
    const auto [ra, rb] = r.nearest_edge({0.0f, 0.0f, 0.5f});
    REQUIRE(r.begin_slide(ra, rb).is_ok());
    r.update_slide(std::nanf(""));
    r.update_slide(0.0f);
    r.end_slide();
    CHECK(r.can_redo());
    REQUIRE(r.slide_loop(ra, rb, 0.3f).is_ok());  // a slide that moves is a step
    CHECK(!r.can_redo());
    REQUIRE(r.undo());
    CHECK(r.redo());
    REQUIRE(r.undo());
    REQUIRE(r.redo());
    REQUIRE(r.undo());
    // Non-finite input is rejected before anything changes.
    CHECK(!r.insert_loop(a, b, std::nanf("")).is_ok());
    std::vector<Vec3> bad{{0, 0, 0.5f}, {0.1f, 0, 0.5f}, {0, std::nanf(""), 0.5f}};
    auto nan_stroke = r.insert_loop_around(bad);
    REQUIRE(!nan_stroke.is_ok());
    CHECK(nan_stroke.error().message.find("finite") != std::string::npos);
    bad[2] = {0, 3.0e38f, 0.5f};
    CHECK(!r.insert_loop_around(bad).is_ok());
    CHECK(r.can_redo());
    CHECK_EQ(r.stats().quads, 32u);
    r.relax(1);  // a new edit drops the redo branch
    CHECK(!r.can_redo());
    for (int i = 0; i < 6; ++i) REQUIRE(r.undo());
    CHECK_EQ(r.mesh().vertex_count(), 0u);
    CHECK(!r.undo());
    // A failed edit leaves no step behind.
    CHECK(!r.add_quad({Vec3{0, 0, 0.5f}, Vec3{0, 0, 0.5f}, Vec3{0, 0.1f, 0.5f}, Vec3{0, 0.1f, 0.5f}}).is_ok());
    CHECK(!r.can_undo());
    CHECK_EQ(r.mesh().vertex_count(), 0u);
    // The history is capped.
    r.undo_limit = 2;
    for (int i = 0; i < 4; ++i) r.relax(1);
    CHECK(r.undo());
    CHECK(r.undo());
    CHECK(!r.undo());
}

TEST(c_api_slide_loop_and_undo) {
    CruthDocument* doc = nullptr;
    REQUIRE(cruth_document_create_sphere(4, 1.0f, &doc) == CRUTH_OK);
    CruthRetopo* retopo = nullptr;
    REQUIRE(cruth_retopo_begin(doc, &retopo) == CRUTH_OK);
    uint32_t a = 0, b = 0;
    CHECK(!cruth_retopo_nearest_edge(retopo, {0, 0, 1}, &a, &b));
    for (int i = 0; i < 3; ++i) {
        const float y = -0.3f + 0.3f * float(i);
        const CruthVec3 stroke[2] = {{-1.2f, y, 0.5f}, {1.2f, y, 0.5f}};
        REQUIRE(cruth_retopo_add_contour(retopo, stroke, 2, 10, {0, 0, -1}) == CRUTH_OK);
    }
    CHECK(cruth_retopo_can_undo(retopo));
    // The middle ring: its edge nearest a point on it.
    REQUIRE(cruth_retopo_nearest_edge(retopo, {0.0f, 0.0f, 1.0f}, &a, &b));
    std::vector<float> before(cruth_retopo_copy_edges(retopo, nullptr, 0) * 6);
    cruth_retopo_copy_edges(retopo, before.data(), before.size());
    CruthVec3 axis{};
    REQUIRE(cruth_retopo_slide_loop_begin(retopo, a, b, &axis) == CRUTH_OK);
    CHECK(std::abs(axis.y) > 0.2f);
    cruth_retopo_slide_loop_update(retopo, 0.5f);
    cruth_retopo_slide_loop_end(retopo);
    std::vector<float> after(before.size());
    cruth_retopo_copy_edges(retopo, after.data(), after.size());
    CHECK(after != before);
    CHECK(cruth_retopo_undo(retopo));
    cruth_retopo_copy_edges(retopo, after.data(), after.size());
    CHECK(after == before);
    CHECK(cruth_retopo_can_redo(retopo));
    CHECK(cruth_retopo_redo(retopo));
    CHECK(cruth_retopo_slide_loop(retopo, a, b, -0.25f) == CRUTH_OK);
    CHECK(cruth_retopo_slide_loop(retopo, a, a, 0.5f) == CRUTH_ERROR_INVALID_ARGUMENT);
    CHECK(cruth_retopo_slide_loop_begin(nullptr, a, b, nullptr) == CRUTH_ERROR_INVALID_ARGUMENT);
    CHECK(!cruth_retopo_undo(nullptr));
    cruth_retopo_destroy(retopo);
    cruth_document_destroy(doc);
}

namespace {

// A closed stroke of `n` points on the unit sphere's top cap, radius r round
// (cx, cz), optionally with a spike out to radius r + spike and back.
std::vector<Vec3> circle_on_cap(float r, int n, float spike = 0, float cx = 0, float cz = 0) {
    std::vector<Vec3> pts;
    for (int i = 0; i < n; ++i) {
        const float a = 6.2831853f * float(i) / float(n);
        pts.push_back(cap_point(cx + r * std::cos(a), cz + r * std::sin(a)));
        if (i == n / 2 && spike > 0) {
            pts.push_back(cap_point(cx + (r + spike) * std::cos(a), cz + (r + spike) * std::sin(a)));
            pts.push_back(cap_point(cx + r * std::cos(a), cz + r * std::sin(a)));
        }
    }
    return pts;
}

// Largest distance from the given vertices to the reference.
double gap_of(const RetopoMesh& r, const Mesh& reference, const std::vector<Index>& vertices) {
    TriangleBVH bvh(reference);
    double worst = 0;
    for (Index v : vertices) worst = std::max(worst, double(bvh.closest_point(r.mesh().positions[v])->distance));
    return worst;
}

// Checks the loop is closed through mesh edges and the cage stays all-quad and watertight.
void check_closed_loop(const RetopoMesh& r, const std::vector<Index>& loop) {
    std::unordered_set<std::uint64_t> edges;
    const Mesh& m = r.mesh();
    for (std::size_t f = 0; f < m.face_count(); ++f) {
        auto fv = m.face(f);
        for (std::size_t i = 0; i < fv.size(); ++i) {
            Index p = fv[i], q = fv[(i + 1) % fv.size()];
            if (p > q) std::swap(p, q);
            edges.insert((std::uint64_t(p) << 32) | q);
        }
    }
    for (std::size_t i = 0; i < loop.size(); ++i) {
        Index p = loop[i], q = loop[(i + 1) % loop.size()];
        if (p > q) std::swap(p, q);
        CHECK(edges.count((std::uint64_t(p) << 32) | q));
    }
    const RetopoStats s = r.stats();
    CHECK_EQ(s.triangles + s.ngons, 0u);
    CHECK_EQ(s.boundary_edges, 0u);
    CHECK(check_printability(m).watertight());
}

}  // namespace

TEST(insert_loop_around_a_feature) {
    // Level-2 cube sphere (4x4 quads per side); (0, 1, 0) is a vertex in the middle of the top side.
    const Mesh sphere = make_quad_sphere(5, 1.0f);
    const Mesh cage = make_quad_sphere(2, 1.0f);
    RetopoMesh r(sphere, cage);
    const std::size_t faces = cage.face_count();

    // Round the middle vertex: four quads, each turning a corner.
    auto small = r.insert_loop_around(circle_on_cap(0.12f, 24));
    REQUIRE(small.is_ok());
    CHECK_EQ(small.value().size(), 8u);  // four cuts and four centres
    CHECK_EQ(r.mesh().face_count(), faces + 8u);
    check_closed_loop(r, small.value());
    CHECK(gap_of(r, sphere, small.value()) < 1e-4);  // new vertices sit on the reference
    for (Index v : small.value()) CHECK(length(r.mesh().positions[v] - Vec3{0, 1, 0}) < 0.3f);
    REQUIRE(r.undo());
    CHECK(r.mesh().positions == cage.positions);
    CHECK_EQ(r.mesh().face_count(), faces);

    // A spike off the stroke into a neighbouring face is dropped.
    auto spiked = r.insert_loop_around(circle_on_cap(0.12f, 24, 0.25f));
    REQUIRE(spiked.is_ok());
    CHECK_EQ(spiked.value().size(), 8u);
    REQUIRE(r.undo());

    // Round the middle 2x2 block: straight quads along the sides, corners turning.
    // Each straight quad adds one face and each corner two, one per loop vertex.
    auto wide = r.insert_loop_around(circle_on_cap(0.4f, 48));
    REQUIRE(wide.is_ok());
    CHECK(wide.value().size() >= 12u);
    CHECK_EQ(r.mesh().face_count(), faces + wide.value().size());
    check_closed_loop(r, wide.value());
    CHECK(gap_of(r, sphere, wide.value()) < 1e-4);
    // A second loop inside the first one also works on the new topology.
    auto inner = r.insert_loop_around(circle_on_cap(0.12f, 24));
    REQUIRE(inner.is_ok());
    check_closed_loop(r, inner.value());

    // Failures leave the cage and its history alone.
    RetopoMesh fresh(sphere, cage);
    CHECK(!fresh.insert_loop_around(std::vector<Vec3>{{0, 1, 0}, {0.1f, 1, 0}}).is_ok());
    CHECK(!fresh.insert_loop_around(circle_on_cap(0.01f, 8, 0, 0.13f, 0.13f)).is_ok());  // inside one face
    std::vector<Vec3> far = circle_on_cap(0.12f, 24);
    for (auto& p : far) p = p * 3.0f;
    CHECK(!fresh.insert_loop_around(far).is_ok());
    CHECK(!fresh.can_undo());
    // A triangle in the ring.
    Mesh mixed;
    mixed.positions = cage.positions;
    for (std::size_t f = 0; f < cage.face_count(); ++f) {
        auto fv = cage.face(f);
        const Vec3 c = cage.face_centroid(f);
        if (c.y > 0.8f && c.x > 0 && c.z > 0 && c.x < 0.3f && c.z < 0.3f) {
            mixed.add_face({fv[0], fv[1], fv[2]});
            mixed.add_face({fv[0], fv[2], fv[3]});
        } else {
            mixed.add_face(fv);
        }
    }
    RetopoMesh tri(sphere, mixed);
    REQUIRE(tri.stats().triangles == 2u);
    CHECK(!tri.insert_loop_around(circle_on_cap(0.12f, 24)).is_ok());
    CHECK_EQ(tri.mesh().face_count(), mixed.face_count());
}

TEST(c_api_insert_loops) {
    CruthDocument* doc = nullptr;
    REQUIRE(cruth_document_create_sphere(4, 1.0f, &doc) == CRUTH_OK);
    CruthRetopo* retopo = nullptr;
    REQUIRE(cruth_retopo_begin(doc, &retopo) == CRUTH_OK);
    for (int i = 0; i < 4; ++i) {
        const float y = -0.45f + 0.3f * float(i);
        const CruthVec3 stroke[2] = {{-1.2f, y, 0.5f}, {1.2f, y, 0.5f}};
        REQUIRE(cruth_retopo_add_contour(retopo, stroke, 2, 12, {0, 0, -1}) == CRUTH_OK);
    }
    CHECK_EQ(cruth_retopo_stats(retopo).quads, 36u);
    uint32_t a = 0, b = 0, made = 0;
    REQUIRE(cruth_retopo_nearest_edge(retopo, {0.0f, -0.3f, 1.0f}, &a, &b));
    CHECK(cruth_retopo_insert_loop(retopo, a, b, 0.5f, &made) == CRUTH_OK);
    CHECK(made >= 2u);
    CHECK(cruth_retopo_undo(retopo));
    CHECK(cruth_retopo_insert_loop(retopo, a, a, 0.5f, &made) == CRUTH_ERROR_INVALID_ARGUMENT);
    CHECK(cruth_retopo_insert_loop(retopo, a, b, std::nanf(""), &made) == CRUTH_ERROR_INVALID_ARGUMENT);
    CHECK_EQ(cruth_retopo_stats(retopo).quads, 36u);
    CHECK_EQ(made, 0u);

    // Round the vertex nearest the front of the tube: the four quads around it.
    std::vector<CruthVec3> ring;
    for (int i = 0; i < 16; ++i) {
        const float t = 6.2831853f * float(i) / 16.0f;
        const Vec3 p = normalize(Vec3{0.12f * std::cos(t), 0.12f * std::sin(t), 1.0f});
        ring.push_back({p.x, p.y, p.z});
    }
    // Centre the stroke on a cage vertex near (0, 0, 1) so it circles exactly that vertex.
    std::vector<float> seg(cruth_retopo_copy_edges(retopo, nullptr, 0) * 6);
    cruth_retopo_copy_edges(retopo, seg.data(), seg.size());
    Vec3 hub{0, 0, 1};
    float best = 1e9f;
    for (std::size_t i = 0; i < seg.size(); i += 3) {
        const Vec3 p{seg[i], seg[i + 1], seg[i + 2]};
        if (std::abs(p.y) < 0.2f && distance(p, {0, 0, 1}) < best) {
            best = distance(p, {0, 0, 1});
            hub = p;
        }
    }
    for (auto& p : ring) {
        const Vec3 q = normalize(Vec3{p.x, p.y, p.z} + hub - Vec3{0, 0, 1});
        p = {q.x, q.y, q.z};
    }
    CHECK(cruth_retopo_insert_loop_around(retopo, ring.data(), uint32_t(ring.size()), &made) == CRUTH_OK);
    CHECK_EQ(made, 8u);
    CHECK_EQ(cruth_retopo_stats(retopo).quads, 36u + 8u);
    CHECK_EQ(cruth_retopo_stats(retopo).triangles + cruth_retopo_stats(retopo).ngons, 0u);
    CHECK(cruth_retopo_insert_loop_around(retopo, ring.data(), 2, &made) == CRUTH_ERROR_INVALID_ARGUMENT);
    CHECK(cruth_retopo_insert_loop_around(retopo, nullptr, 0, nullptr) == CRUTH_ERROR_INVALID_ARGUMENT);
    cruth_retopo_destroy(retopo);
    cruth_document_destroy(doc);
}

namespace {

// A cols x rows grid of unit quads on the y = 0 plane from (x0, 0, 0), wound
// like make_plane (normal +Y), appended to m.
void add_grid(Mesh& m, float x0, int cols, int rows) {
    const Index first = Index(m.vertex_count());
    for (int z = 0; z <= rows; ++z) {
        for (int x = 0; x <= cols; ++x) m.add_vertex({x0 + float(x), 0.0f, float(z)});
    }
    const Index n = Index(cols + 1);
    for (int z = 0; z < rows; ++z) {
        for (int x = 0; x < cols; ++x) {
            const Index i = first + Index(z) * n + Index(x);
            m.add_face({i, i + n, i + n + 1, i + 1});
        }
    }
}

// Drags vertex v to p in two moves and drops it, welding within merge_radius.
Result<RetopoMesh::TweakEnd> drag_vertex(RetopoMesh& r, Index v, Vec3 p, float merge_radius) {
    auto s = r.begin_tweak(v);
    if (!s) return s.error();
    r.update_tweak(lerp(r.mesh().positions[v], p, 0.5f));
    r.update_tweak(p);
    return r.end_tweak(merge_radius);
}

}  // namespace

TEST(tweak_drags_a_vertex_as_one_undo_step) {
    const Mesh ref = make_quad_sphere(4, 1.0f);
    RetopoMesh r(ref);
    REQUIRE(r.add_strip(std::vector<Vec3>{{-0.3f, 0, 1}, {0.3f, 0, 1}}, 0.2f, 3).is_ok());
    const Mesh strip = r.mesh();
    const Index v = r.nearest_vertex({0.1f, 0.1f, 1}, 1.0f);
    REQUIRE(v != kInvalidIndex);
    CHECK(r.nearest_vertex({0.1f, 0.1f, 3}, 0.5f) == kInvalidIndex);  // nothing that close

    // A tweak that never moves records nothing; nor does a non-finite point.
    REQUIRE(r.begin_tweak(v).is_ok());
    r.update_tweak({std::nanf(""), 0, 1});
    auto still = r.end_tweak(0.1f);
    REQUIRE(still.is_ok());
    CHECK(!still.value().moved);
    CHECK(!r.can_redo());
    CHECK(r.mesh().positions == strip.positions);
    CHECK(!r.begin_tweak(Index(strip.vertex_count())).is_ok());

    // The vertex follows the drag on the surface.
    REQUIRE(r.begin_tweak(v).is_ok());
    CHECK(r.tweaking());
    for (int i = 1; i <= 5; ++i) r.update_tweak({0.1f + 0.02f * float(i), 0.25f, 1.2f});
    auto moved = r.end_tweak(0);
    REQUIRE(moved.is_ok());
    CHECK(moved.value().moved);
    CHECK(!moved.value().merged);
    CHECK(!r.tweaking());
    CHECK(max_gap(r, ref) < 1e-4);
    CHECK(distance(r.mesh().positions[v], strip.positions[v]) > 0.05f);
    CHECK_EQ(r.stats().quads, 3u);

    // One step for the whole drag.
    const Vec3 dropped = r.mesh().positions[v];
    REQUIRE(r.undo());
    CHECK(r.mesh().positions == strip.positions);
    REQUIRE(r.redo());
    CHECK(r.mesh().positions[v] == dropped);

    // Cancel puts the cage back and keeps the redo branch it started with.
    REQUIRE(r.undo());
    REQUIRE(r.begin_tweak(v).is_ok());
    r.update_tweak({0.0f, -0.3f, 1.0f});
    CHECK(!(r.mesh().positions == strip.positions));
    r.cancel_tweak();
    CHECK(r.mesh().positions == strip.positions);
    CHECK(r.can_redo());
    REQUIRE(r.redo());
    CHECK(r.mesh().positions[v] == dropped);

    // Another edit ends a tweak in progress, keeping the move as its own step.
    REQUIRE(r.begin_tweak(v).is_ok());
    r.update_tweak({0.0f, -0.3f, 1.0f});
    r.relax(1);
    CHECK(!r.tweaking());
    REQUIRE(r.undo());
    REQUIRE(r.undo());
    CHECK(r.mesh().positions[v] == dropped);
}

TEST(tweak_welds_on_drop) {
    const Mesh ref = make_plane(8, 8.0f);
    // Two unit quads with a gap: dropping the right one's left corners onto
    // the left one's right corners joins them along an edge.
    Mesh start;
    add_grid(start, 0.0f, 1, 1);   // 0 (0,0) 1 (1,0) 2 (0,1) 3 (1,1)
    add_grid(start, 1.25f, 1, 1);  // 4 (1.25,0) 5 6 (1.25,1) 7
    RetopoMesh r(ref, start);
    REQUIRE(r.begin_tweak(4).is_ok());
    r.update_tweak({1.05f, 0, 0.02f});
    CHECK(r.tweak_candidate(0.1f) == 1u);
    CHECK(r.tweak_candidate(0.01f) == kInvalidIndex);
    auto first = r.end_tweak(0.1f);
    REQUIRE(first.is_ok());
    CHECK(first.value().merged);
    CHECK_EQ(r.mesh().vertex_count(), 7u);
    CHECK(r.nearest_vertex({1, 0, 0}, 1e-6f) != kInvalidIndex);  // the target keeps its place
    const Index right = r.nearest_vertex({1.25f, 0, 1}, 1e-6f);
    REQUIRE(right != kInvalidIndex);
    auto second = drag_vertex(r, right, {1.0f, 0, 0.97f}, 0.1f);
    REQUIRE(second.is_ok());
    CHECK(second.value().merged);
    RetopoStats s = r.stats();
    CHECK_EQ(s.vertices, 6u);
    CHECK_EQ(s.quads, 2u);
    CHECK_EQ(s.boundary_edges, 6u);  // one shared edge
    CHECK(HalfEdgeMesh::build(r.mesh()).is_ok());

    // Each drag and its weld are one undo step.
    REQUIRE(r.undo());
    CHECK_EQ(r.mesh().vertex_count(), 7u);
    CHECK(r.nearest_vertex({1.25f, 0, 1}, 1e-6f) != kInvalidIndex);
    REQUIRE(r.undo());
    CHECK_EQ(r.mesh().vertex_count(), 8u);
    CHECK(!r.can_undo());
    REQUIRE(r.redo());
    REQUIRE(r.redo());
    CHECK_EQ(r.mesh().vertex_count(), 6u);

    // Welding along an edge collapses that corner: the quad becomes a triangle.
    Mesh strip;
    add_grid(strip, 0.0f, 2, 1);  // 0 1 2 / 3 4 5
    RetopoMesh e(ref, strip);
    auto collapse = drag_vertex(e, 2, {1.03f, 0, 0}, 0.1f);
    REQUIRE(collapse.is_ok());
    CHECK(collapse.value().merged);
    s = e.stats();
    CHECK_EQ(s.quads, 1u);
    CHECK_EQ(s.triangles, 1u);
    CHECK_EQ(s.vertices, 5u);

    // A face that welds onto a copy of another is dropped, not kept twice.
    Mesh twins;
    twins.add_vertex({0, 0, 0});
    twins.add_vertex({0, 0, 1});
    twins.add_vertex({1, 0, 0});
    twins.add_vertex({0.05f, 0, 1});
    twins.add_face({0, 1, 2});
    twins.add_face({0, 3, 2});
    RetopoMesh d(ref, twins);
    auto dup = drag_vertex(d, 3, {0.02f, 0, 1}, 0.1f);
    REQUIRE(dup.is_ok());
    CHECK(dup.value().merged);
    CHECK_EQ(d.mesh().face_count(), 1u);
    CHECK_EQ(d.mesh().vertex_count(), 3u);
}

TEST(tweak_refuses_a_weld_that_breaks_the_cage) {
    const Mesh ref = make_plane(8, 8.0f);
    // Non-manifold: quads A and B share edge 1-4; quad C touches only vertex 4.
    // Welding C's free corner 8 onto 1 would give edge 1-4 a third face.
    Mesh fan;
    add_grid(fan, 0.0f, 2, 1);        // A (0 3 4 1), B (1 4 5 2)
    fan.add_vertex({1.0f, 0, 2.0f});  // 6
    fan.add_vertex({0.0f, 0, 2.0f});  // 7
    fan.add_vertex({0.5f, 0, 0.3f});  // 8
    fan.add_face({8, 4, 6, 7});       // C
    REQUIRE(HalfEdgeMesh::build(fan).is_ok());
    RetopoMesh r(ref, fan);
    auto bad = drag_vertex(r, 8, {0.97f, 0, 0.02f}, 0.1f);
    REQUIRE(!bad.is_ok());
    CHECK(bad.error().message.find("non-manifold") != std::string::npos);
    // The vertex stays where it was dropped, and that drop is one undo step.
    CHECK_EQ(r.mesh().vertex_count(), 9u);
    CHECK(distance(r.mesh().positions[8], Vec3{0.97f, 0, 0.02f}) < 1e-5f);
    REQUIRE(r.undo());
    CHECK(r.mesh().positions == fan.positions);
    CHECK(!r.can_undo());

    // Fold: corner 2 of B dragged over A onto 0 would turn B inside out.
    Mesh strip;
    add_grid(strip, 0.0f, 2, 1);
    RetopoMesh f(ref, strip);
    auto fold = drag_vertex(f, 2, {0.03f, 0, 0.02f}, 0.1f);
    REQUIRE(!fold.is_ok());
    CHECK(fold.error().message.find("fold") != std::string::npos);
    CHECK_EQ(f.mesh().vertex_count(), 6u);
    CHECK(distance(f.mesh().positions[2], Vec3{0.03f, 0, 0.02f}) < 1e-5f);
    REQUIRE(f.undo());
    CHECK(f.mesh().positions == strip.positions);
}

TEST(delete_face_removes_the_face_and_its_orphans) {
    const Mesh ref = make_plane(8, 8.0f);
    Mesh strip;
    add_grid(strip, 0.0f, 2, 1);
    RetopoMesh r(ref, strip);
    CHECK(r.nearest_face({1.5f, 0.1f, 0.5f}, 0.2f) == 1u);
    CHECK(r.nearest_face({0.25f, 0, 0.5f}, 0.2f) == 0u);
    CHECK(r.nearest_face({5.0f, 0, 0.5f}, 0.2f) == kInvalidIndex);
    r.delete_face(r.nearest_face({1.5f, 0, 0.5f}, 0.2f));
    CHECK_EQ(r.mesh().face_count(), 1u);
    CHECK_EQ(r.mesh().vertex_count(), 4u);  // the far corners went with it
    REQUIRE(r.undo());
    CHECK_EQ(r.mesh().face_count(), 2u);
    CHECK_EQ(r.mesh().vertex_count(), 6u);
    REQUIRE(r.redo());
    CHECK_EQ(r.mesh().face_count(), 1u);
}

TEST(mirror_x_welds_a_half_sphere_shut) {
    // The +x half of a level-2 quad sphere, its centre-line vertices nudged off
    // the plane by less than the tolerance.
    const Mesh sphere = make_quad_sphere(2, 1.0f);
    Mesh half;
    half.positions = sphere.positions;
    for (std::size_t f = 0; f < sphere.face_count(); ++f) {
        bool right = true;
        for (Index v : sphere.face(f)) right = right && sphere.positions[v].x > -1e-6f;
        if (right) half.add_face(sphere.face(f));
    }
    for (Index v = 0; v < half.vertex_count(); ++v) {
        if (std::abs(half.positions[v].x) < 1e-6f) half.positions[v].x = (v % 2 ? 3e-4f : -3e-4f);
    }
    RetopoMesh r(sphere, half);
    CHECK(r.stats().boundary_edges > 0u);
    const MirrorResult m = mirrored_x(r.mesh(), 1e-3f);
    CHECK_EQ(m.crossing_faces, 0u);
    CHECK_EQ(m.source_faces, half.face_count());
    CHECK_EQ(m.mesh.face_count(), sphere.face_count());
    // Watertight and consistently wound: every half-edge has a twin.
    auto he = HalfEdgeMesh::build(m.mesh);
    REQUIRE(he.is_ok());
    for (const auto& h : he.value().half_edges) CHECK(h.twin != kInvalidIndex);
    // Outward everywhere, the mirrored half included.
    for (std::size_t f = 0; f < m.mesh.face_count(); ++f) CHECK(dot(m.mesh.face_normal(f), m.mesh.face_centroid(f)) > 0);
    const RetopoStats s = retopo_stats(m.mesh);
    CHECK_EQ(s.boundary_edges, 0u);
    CHECK_EQ(s.quads, sphere.face_count());
    CHECK_EQ(s.poles, 8u);

    // Through RetopoMesh: stats and output follow the toggle; the cage stays one-sided.
    r.mirror_x = true;
    r.mirror_tolerance = 1e-3f;
    CHECK_EQ(r.stats().quads, sphere.face_count());
    CHECK_EQ(r.stats().boundary_edges, 0u);
    CHECK_EQ(r.output().face_count(), sphere.face_count());
    CHECK_EQ(r.mesh().face_count(), half.face_count());
    // A tolerance too small to reach the nudged vertices leaves a seam of crossing faces.
    r.mirror_tolerance = 1e-5f;
    CHECK(r.stats().mirror_crossing_faces > 0u);
    r.mirror_x = false;
    CHECK_EQ(r.stats().mirror_crossing_faces, 0u);

    // Faces across the plane or in it are reported and kept once, not copied.
    Mesh across;
    across.add_vertex({-0.5f, 0, 0});
    across.add_vertex({-0.5f, 0, 1});
    across.add_vertex({0.5f, 0, 1});
    across.add_vertex({0.5f, 0, 0});
    across.add_face({0, 1, 2, 3});
    across.add_vertex({0, 1, 0});
    across.add_vertex({0, 1, 1});
    across.add_vertex({0, 2, 1});
    across.add_face({4, 5, 6});
    const MirrorResult c = mirrored_x(across, 1e-3f);
    CHECK_EQ(c.crossing_faces, 2u);
    CHECK_EQ(c.mesh.face_count(), 2u);
}

TEST(problem_markers_find_poles_and_non_quads) {
    // A level-1 quad sphere: its 8 cube corners are valence-3 poles.
    const Mesh cube = make_quad_sphere(1, 1.0f);
    RetopoProblems p = retopo_problems(cube);
    CHECK_EQ(p.poles.size(), 8u);
    CHECK_EQ(p.non_quads.size(), 0u);
    for (const Vec3& q : p.poles) CHECK_NEAR(std::abs(q.x), std::abs(q.y), 1e-5);

    // A fan of six triangles: one valence-6 pole at its centre; the rim is border, never a pole.
    Mesh fan;
    fan.add_vertex({0, 0, 0});
    for (int i = 0; i < 6; ++i) {
        const float t = 6.2831853f * float(i) / 6.0f;
        fan.add_vertex({std::cos(t), 0, std::sin(t)});
    }
    for (Index i = 0; i < 6; ++i) fan.add_face({0, 1 + (i + 1) % 6, 1 + i});
    p = retopo_problems(fan);
    REQUIRE(p.poles.size() == 1u);
    CHECK_NEAR(length(p.poles[0]), 0.0, 1e-6);
    CHECK_EQ(p.non_quads.size(), 6u);
    CHECK_EQ(retopo_stats(fan).poles, 1u);
    RetopoMesh r(make_plane(8, 8.0f), fan);
    CHECK_EQ(r.problems().non_quads.size(), 6u);
}

TEST(c_api_tweak_delete_mirror_and_markers) {
    CruthDocument* doc = nullptr;
    REQUIRE(cruth_document_create_sphere(4, 1.0f, &doc) == CRUTH_OK);
    CruthRetopo* retopo = nullptr;
    REQUIRE(cruth_retopo_begin(doc, &retopo) == CRUTH_OK);
    // A strip down the +x side, clear of the centre line.
    const CruthVec3 stroke[2] = {{0.5f, -0.4f, 0.9f}, {0.5f, 0.4f, 0.9f}};
    REQUIRE(cruth_retopo_add_strip(retopo, stroke, 2, 0.2f, 4) == CRUTH_OK);
    CHECK_EQ(cruth_retopo_stats(retopo).quads, 4u);

    uint32_t v = 0;
    CruthVec3 at{};
    CHECK(!cruth_retopo_nearest_vertex(retopo, {0, 0, 5}, 0.5f, &v, &at));
    CHECK(!cruth_retopo_nearest_vertex(retopo, {0, 0, 5}, 0.5f, nullptr, nullptr));
    REQUIRE(cruth_retopo_nearest_vertex(retopo, {0.4f, 0.4f, 0.9f}, 0.5f, &v, &at));
    CHECK(cruth_retopo_tweak_begin(retopo, 9999) == CRUTH_ERROR_INVALID_ARGUMENT);
    REQUIRE(cruth_retopo_tweak_begin(retopo, v) == CRUTH_OK);
    cruth_retopo_tweak_update(retopo, {at.x - 0.05f, at.y + 0.05f, at.z});
    CHECK(!cruth_retopo_tweak_candidate(retopo, 0.01f, nullptr));
    bool merged = true;
    CHECK(cruth_retopo_tweak_end(retopo, 0.01f, &merged) == CRUTH_OK);
    CHECK(!merged);
    CHECK(cruth_retopo_can_undo(retopo));
    CHECK_EQ(cruth_retopo_stats(retopo).quads, 4u);
    CHECK(cruth_retopo_tweak_end(retopo, 0.01f, nullptr) == CRUTH_OK);  // no tweak: nothing to do
    cruth_retopo_tweak_cancel(retopo);

    // Mirror X doubles the strip; its mirrored edges and markers come with it.
    CHECK(!cruth_retopo_mirror_x(retopo));
    const size_t edges = cruth_retopo_copy_edges(retopo, nullptr, 0);
    CHECK_EQ(cruth_retopo_copy_mirror_edges(retopo, nullptr, 0), 0u);
    cruth_retopo_set_mirror_x(retopo, true, 0);
    CHECK(cruth_retopo_mirror_x(retopo));
    const CruthRetopoStats s = cruth_retopo_stats(retopo);
    CHECK_EQ(s.quads, 8u);
    CHECK_EQ(s.mirror_crossing_faces, 0u);
    CHECK_EQ(cruth_retopo_copy_mirror_edges(retopo, nullptr, 0), edges);
    std::vector<float> mirror(edges * 6);
    CHECK_EQ(cruth_retopo_copy_mirror_edges(retopo, mirror.data(), mirror.size()), edges);
    for (std::size_t i = 0; i < mirror.size(); i += 3) CHECK(mirror[i] < 0);
    CHECK_EQ(cruth_retopo_copy_edges(retopo, nullptr, 0), edges);  // the cage itself is unchanged
    CHECK_EQ(cruth_retopo_copy_poles(retopo, nullptr, 0), 0u);
    CHECK_EQ(cruth_retopo_copy_non_quads(retopo, nullptr, 0), 0u);

    // Delete a face by a point on it; a point off the cage deletes nothing.
    CHECK(cruth_retopo_delete_face_near(retopo, {-0.5f, 0, 0.9f}, 0.05f) == CRUTH_ERROR_INVALID_ARGUMENT);
    CHECK(cruth_retopo_delete_face_near(retopo, {0.5f, 0.0f, 0.866f}, 0.1f) == CRUTH_OK);
    CHECK_EQ(cruth_retopo_stats(retopo).quads, 6u);  // mirrored: one face gone on each side
    CHECK(cruth_retopo_undo(retopo));
    CHECK_EQ(cruth_retopo_stats(retopo).quads, 8u);

    // Apply takes the mirrored cage.
    CHECK(cruth_retopo_apply(retopo, doc, 0) == CRUTH_OK);
    CHECK_EQ(cruth_document_triangle_count(doc), 16u);
    CruthVec3 none[1] = {};
    CHECK_EQ(cruth_retopo_copy_poles(nullptr, none, 1), 0u);
    CHECK(cruth_retopo_delete_face_near(nullptr, {0, 0, 0}, 1) == CRUTH_ERROR_INVALID_ARGUMENT);
    cruth_retopo_set_mirror_x(nullptr, true, 0);
    cruth_retopo_tweak_update(nullptr, {0, 0, 0});
    cruth_retopo_destroy(retopo);
    cruth_document_destroy(doc);
}

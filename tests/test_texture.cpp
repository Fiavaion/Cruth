// SPDX-License-Identifier: MIT
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <sstream>
#include <vector>

#include "cruth/bake.hpp"
#include "cruth/bvh.hpp"
#include "cruth/document.hpp"
#include "cruth/gpu_occlusion.hpp"
#include "cruth/image_io.hpp"
#include "cruth/mesh_io.hpp"
#include "cruth/primitives.hpp"
#include "cruth/tangents.hpp"
#include "cruth/uv.hpp"
#include "test.hpp"

using namespace cruth;

namespace {

// Low-poly sphere with a raised band, as the high mesh for bakes.
Mesh bumpy_sphere() {
    Mesh m = make_quad_sphere(5, 1.0f);
    for (auto& p : m.positions) {
        if (std::abs(p.y) < 0.2f) p = p * 1.03f;
    }
    return m;
}

// Unit quad in the XY plane facing +Z, mapped so that u = x (or 1 - x when mirrored) and v = y.
Mesh unit_quad(UVSet* uv, bool mirror_u, float lift_per_x = 0.0f) {
    Mesh m;
    const Vec2 corners[4] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    for (const Vec2& c : corners) m.add_vertex({c.x, c.y, c.x * lift_per_x});
    m.add_face({0, 1, 2, 3});
    if (uv) {
        *uv = UVSet{};
        for (const Vec2& c : corners) uv->uvs.push_back({mirror_u ? 1 - c.x : c.x, c.y});
        uv->corner_uv = {0, 1, 2, 3};
        uv->face_chart = {0};
        uv->chart_count = 1;
    }
    return m;
}

}  // namespace

TEST(unwrap_cube_gives_six_flat_charts) {
    Mesh cube = make_cube(2.0f);
    UnwrapStats stats;
    UnwrapOptions o;
    o.max_chart_angle_degrees = 30;
    auto r = auto_unwrap(cube, o, &stats);
    REQUIRE(r.is_ok());
    const UVSet& uv = r.value();
    CHECK_EQ(stats.charts, 6u);
    CHECK(uv.matches(cube));
    CHECK_EQ(count_flipped_uv_faces(cube, uv), 0u);
    for (const auto& t : uv.uvs) {
        CHECK(t.x >= 0 && t.x <= 1);
        CHECK(t.y >= 0 && t.y <= 1);
    }
    // Flat squares map without distortion.
    for (float d : uv_area_distortion(cube, uv)) CHECK_NEAR(d, 1.0, 1e-3);
}

TEST(unwrap_sphere_low_distortion_no_flips) {
    Mesh sphere = make_quad_sphere(4, 1.0f);
    UnwrapStats stats;
    auto r = auto_unwrap(sphere, {}, &stats);
    REQUIRE(r.is_ok());
    CHECK(stats.charts >= 2);
    CHECK_EQ(count_flipped_uv_faces(sphere, r.value()), 0u);
    CHECK(stats.max_stretch < 2.0f);
    CHECK(stats.utilisation > 0.2f);
    // Charts do not overlap: total uv area equals the sum of chart areas and
    // stays below the unit square.
    double area = 0;
    for (std::size_t f = 0; f < sphere.face_count(); ++f) {
        for (std::size_t i = 1; i + 1 < sphere.face_size(f); ++i) {
            area += 0.5 * std::abs(cross(r.value().corner(sphere, f, i) - r.value().corner(sphere, f, 0),
                                         r.value().corner(sphere, f, i + 1) - r.value().corner(sphere, f, 0)));
        }
    }
    CHECK(area < 1.0);
}

TEST(unwrap_respects_seam_groups_and_udim_tiles) {
    Mesh sphere = make_quad_sphere(3, 1.0f);
    UnwrapOptions o;
    o.tiles = 2;
    o.face_groups.resize(sphere.face_count());
    for (std::size_t f = 0; f < sphere.face_count(); ++f) o.face_groups[f] = sphere.face_centroid(f).x > 0 ? 1 : 0;
    auto r = auto_unwrap(sphere, o);
    REQUIRE(r.is_ok());
    const UVSet& uv = r.value();
    CHECK_EQ(uv.tiles, 2);
    bool used[2] = {false, false};
    for (std::size_t f = 0; f < sphere.face_count(); ++f) {
        // A chart never mixes groups.
        for (std::size_t g = 0; g < sphere.face_count(); ++g) {
            if (uv.face_chart[g] == uv.face_chart[f]) CHECK_EQ(o.face_groups[g], o.face_groups[f]);
        }
        const int tile = int(std::floor(uv.corner(sphere, f, 0).x));
        REQUIRE(tile >= 0 && tile < 2);
        used[tile] = true;
    }
    CHECK(used[0] && used[1]);
    UnwrapOptions bad;
    bad.face_groups = {1, 2, 3};  // wrong size
    CHECK(!auto_unwrap(sphere, bad).is_ok());
}

TEST(obj_roundtrip_keeps_uvs) {
    Mesh cube = make_cube();
    UnwrapOptions o;
    o.max_chart_angle_degrees = 30;
    auto r = auto_unwrap(cube, o);
    REQUIRE(r.is_ok());
    UVSet back;
    auto m = read_obj(write_obj(cube, &r.value()), &back);
    REQUIRE(m.is_ok());
    REQUIRE(back.matches(m.value()));
    CHECK_EQ(back.uvs.size(), r.value().uvs.size());
    for (std::size_t f = 0; f < cube.face_count(); ++f) {
        for (std::size_t i = 0; i < 4; ++i) {
            CHECK_NEAR(back.corner(m.value(), f, i).x, r.value().corner(cube, f, i).x, 1e-6);
        }
    }
    UVSet none;
    REQUIRE(read_obj("v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n", &none).is_ok());
    CHECK(none.uvs.empty());
}

TEST(half_float_conversion) {
    CHECK_EQ(float_to_half(0.0f), 0u);
    CHECK_EQ(float_to_half(1.0f), 0x3C00u);
    CHECK_EQ(float_to_half(-2.0f), 0xC000u);
    CHECK_EQ(float_to_half(0.5f), 0x3800u);
    CHECK_EQ(float_to_half(65504.0f), 0x7BFFu);
    CHECK_EQ(float_to_half(1e6f), 0x7C00u);       // overflow to infinity
    CHECK_EQ(float_to_half(5.960464e-8f), 1u);    // smallest subnormal
    CHECK_EQ(float_to_half(1.0009765625f), 0x3C01u);
}

TEST(png_and_exr_structure) {
    Image img(37, 21, 3);
    for (int y = 0; y < img.height; ++y)
        for (int x = 0; x < img.width; ++x)
            for (int c = 0; c < 3; ++c) img.at(x, y, c) = float((x * 7 + y * 3 + c * 11) % 50) / 49.0f;
    for (int bits : {8, 16}) {
        const std::string png = encode_png(img, bits);
        CHECK(png.compare(0, 8, "\x89PNG\r\n\x1a\n", 8) == 0);
        CHECK(png.find("IHDR") == 12);
        CHECK(png.find("IEND") != std::string::npos);
    }
    for (bool half : {true, false}) {
        const std::string exr = encode_exr(img, half);
        std::uint32_t magic = 0;
        std::memcpy(&magic, exr.data(), 4);
        CHECK_EQ(magic, 20000630u);
        CHECK(exr.find("channels") != std::string::npos);
        CHECK(exr.find("dataWindow") != std::string::npos);
    }
    // zlib framing and a compressible payload actually shrinks.
    std::vector<std::uint8_t> zeros(10000, 0);
    const std::string z = zlib_compress(zeros);
    CHECK_EQ(std::uint8_t(z[0]), 0x78u);
    CHECK_EQ((std::uint8_t(z[0]) * 256 + std::uint8_t(z[1])) % 31, 0);
    CHECK(z.size() < 200);
}

TEST(bake_sphere_onto_itself_is_flat) {
    Mesh low = make_quad_sphere(3, 1.0f);
    UnwrapOptions uo;
    uo.resolution = 128;
    auto uv = auto_unwrap(low, uo);
    REQUIRE(uv.is_ok());
    const BakeMap maps[] = {BakeMap::TangentNormal, BakeMap::Height};
    BakeStats stats;
    auto r = bake(low, uv.value(), low, maps, {.resolution = 128, .padding = 2}, &stats);
    REQUIRE(r.is_ok());
    CHECK_EQ(r.value().size(), 2u);
    CHECK(stats.texels > 2000);
    CHECK(stats.misses * 100 < stats.texels);  // < 1% misses (seam texels)
    const Image& n = r.value()[0].image;
    const Image& h = r.value()[1].image;
    double worst_normal = 0, worst_height = 0;
    for (int y = 0; y < n.height; ++y) {
        for (int x = 0; x < n.width; ++x) {
            worst_normal = std::max(worst_normal, double(std::abs(n.at(x, y, 2) - 1.0f)));
            worst_height = std::max(worst_height, double(std::abs(h.at(x, y, 0))));
        }
    }
    // Baking a mesh onto itself: smooth vs flat normals differ only slightly.
    CHECK(worst_normal < 0.05);
    CHECK(worst_height < 1e-3);
}

TEST(bake_detail_shows_up_in_height_and_normal) {
    Mesh low = make_quad_sphere(3, 1.0f);
    Mesh high = bumpy_sphere();
    UnwrapOptions uo;
    uo.resolution = 128;
    auto uv = auto_unwrap(low, uo);
    REQUIRE(uv.is_ok());
    const BakeMap maps[] = {BakeMap::Height, BakeMap::TangentNormal, BakeMap::AmbientOcclusion,
                            BakeMap::VectorDisplacement};
    auto r = bake(low, uv.value(), high, maps, {.resolution = 128, .ao_samples = 8});
    REQUIRE(r.is_ok());
    float max_h = -1, min_ao = 2;
    double tilt = 0, sideways = 0;
    for (const auto& m : r.value()) {
        for (int y = 0; y < 128; ++y) {
            for (int x = 0; x < 128; ++x) {
                if (m.map == BakeMap::Height) max_h = std::max(max_h, m.image.at(x, y, 0));
                if (m.map == BakeMap::AmbientOcclusion) min_ao = std::min(min_ao, m.image.at(x, y, 0));
                if (m.map == BakeMap::TangentNormal) {
                    tilt = std::max(tilt, double(1.0f - m.image.at(x, y, 2)));
                    sideways = std::max(sideways, double(std::abs(m.image.at(x, y, 1) - 0.5f)));
                }
            }
        }
    }
    // The band is raised 3%; flat low-poly faces sit up to ~1% inside the sphere.
    CHECK(max_h > 0.03f && max_h < 0.045f);
    CHECK(tilt > 0.015);      // band edges tilt the normal (~19 degrees)
    CHECK(sideways > 0.1);    // ...visibly in the tangent-plane channels
    CHECK(min_ao > 0.5);             // a convex shape is mostly unoccluded
    CHECK(std::string(bake_map_name(BakeMap::VectorDisplacement)) == "vdm");
}

namespace {

// Fine grid over the unit square facing +Z (the unit_quad's footprint), with z = depth(x).
template <typename Depth>
Mesh unit_grid(int divisions, Depth depth) {
    Mesh m = make_plane(divisions, 1.0f);
    for (auto& p : m.positions) {
        const float x = p.x + 0.5f, y = 0.5f - p.z;  // rotate +Y up to +Z, keeping the winding
        p = {x, y, depth(x)};
    }
    return m;
}

}  // namespace

TEST(curvature_of_a_sphere_is_one_over_r) {
    const float r = 2.0f;
    Mesh high = make_quad_sphere(5, r);
    const std::vector<float> H = vertex_mean_curvature(high);
    REQUIRE(H.size() == high.vertex_count());
    double worst = 0, mean = 0;
    for (float h : H) {
        worst = std::max(worst, double(std::abs(h * r - 1.0f)));
        mean += double(std::abs(h * r - 1.0f)) / double(H.size());
    }
    // Fan-split quads make the estimate slightly anisotropic: within 1% on average, 15% at worst
    // (the valence-3 cube corners).
    CHECK(mean < 0.01);
    CHECK(worst < 0.15);

    Mesh low = make_quad_sphere(3, r);
    UnwrapOptions uo;
    uo.resolution = 64;
    auto uv = auto_unwrap(low, uo);
    REQUIRE(uv.is_ok());
    const BakeMap maps[] = {BakeMap::Curvature, BakeMap::Cavity};
    auto baked = bake(low, uv.value(), high, maps, {.resolution = 64, .padding = 2});
    REQUIRE(baked.is_ok());
    REQUIRE(baked.value().size() == 2u);
    const BakedMap& curv = baked.value()[0];
    const BakedMap& cav = baked.value()[1];
    CHECK(std::string(bake_map_name(curv.map)) == "curvature");
    CHECK(std::string(bake_map_name(cav.map)) == "cavity");
    CHECK_EQ(curv.image.channels, 1);
    CHECK_NEAR(curv.scale, 1.0f / r, 0.05f / r);  // the 99th percentile of a uniform field
    CHECK_EQ(cav.scale, 0.0f);
    int covered = 0;
    double worst_texel = 0, min_cavity = 1;
    for (std::size_t i = 0; i < curv.image.pixels.size(); ++i) {
        const float h = curv.image.pixels[i];
        min_cavity = std::min(min_cavity, double(cav.image.pixels[i]));
        if (h == 0) continue;  // background
        ++covered;
        worst_texel = std::max(worst_texel, double(std::abs(h * r - 1.0f)));
    }
    CHECK(covered > 64 * 64 / 3);
    CHECK(worst_texel < 0.15);
    CHECK(min_cavity > 0.999);  // convex everywhere: no cavity
    // Exported as 0.5 + H / (2 scale): a sphere at its own scale is close to white.
    const Image encoded = encode_curvature(curv);
    float max_encoded = 0;
    for (float v : encoded.pixels) max_encoded = std::max(max_encoded, v);
    CHECK(max_encoded > 0.95f && max_encoded <= 1.0f);
    CHECK(encode_curvature(cav).pixels.empty());
}

// A fan of triangles around one interior vertex (index 0) at (0, 0, height); the ring lies in
// the z = 0 plane at the given radii, evenly spaced, wound so +z is outward.
static Mesh fan(float height, std::initializer_list<float> radii) {
    Mesh m;
    m.positions.push_back({0, 0, height});
    const auto n = Index(radii.size());
    Index i = 0;
    for (float r : radii) {
        const float t = 6.2831853f * float(i++) / float(n);
        m.positions.push_back({r * std::cos(t), r * std::sin(t), 0});
    }
    for (Index j = 0; j < n; ++j) {
        const std::array<Index, 3> face{0, 1 + j, 1 + (j + 1) % n};
        m.add_face(face);
    }
    return m;
}

TEST(curvature_uses_mixed_areas_on_obtuse_triangles_and_reads_zero_on_borders) {
    // Three triangles, each obtuse at the centre (116 degrees), so the centre takes half of each
    // area: worked by hand, H = 20 / 29. Plain Voronoi areas would give 5 / 13.
    const std::vector<float> at_centre = vertex_mean_curvature(fan(0.2f, {1, 1, 1}));
    REQUIRE(at_centre.size() == 4);
    CHECK_NEAR(at_centre[0], 20.0f / 29.0f, 1e-4f);
    // The ring is an open border, where the estimate has half a neighbourhood: it reads flat.
    for (std::size_t v = 1; v < at_centre.size(); ++v) CHECK_EQ(at_centre[v], 0.0f);

    // Six triangles, each obtuse (100 degrees) at its near ring vertex, so the centre takes a
    // quarter of each area: H = 14 / 17. Plain Voronoi areas would give 28 / 19.
    const std::vector<float> elsewhere = vertex_mean_curvature(fan(0.5f, {1, 3, 1, 3, 1, 3}));
    REQUIRE(elsewhere.size() == 7);
    CHECK_NEAR(elsewhere[0], 14.0f / 17.0f, 1e-4f);
    for (std::size_t v = 1; v < elsewhere.size(); ++v) CHECK_EQ(elsewhere[v], 0.0f);
}

TEST(curvature_of_a_flat_surface_is_zero) {
    UVSet uv;
    Mesh low = unit_quad(&uv, false);
    Mesh high = unit_grid(32, [](float) { return 0.0f; });
    const BakeMap maps[] = {BakeMap::Curvature, BakeMap::Cavity};
    BakeStats stats;
    auto baked = bake(low, uv, high, maps, {.resolution = 32, .padding = 1}, &stats);
    REQUIRE(baked.is_ok());
    CHECK(stats.texels > 900 && stats.misses == 0);
    float worst = 0, min_cavity = 1;
    for (float h : baked.value()[0].image.pixels) worst = std::max(worst, std::abs(h));
    for (float c : baked.value()[1].image.pixels) min_cavity = std::min(min_cavity, c);
    CHECK(worst < 1e-3f);
    CHECK_EQ(min_cavity, 1.0f);
    CHECK(baked.value()[0].scale > 0);  // the 1 / diagonal floor, so noise stays grey
}

TEST(cavity_darkens_a_groove_only) {
    // A Gaussian groove along x = 0.5: depth d, width sigma, so H = -d / (2 sigma^2) = -11.1 at its floor.
    const float d = 0.02f, sigma = 0.03f;
    UVSet uv;
    Mesh low = unit_quad(&uv, false);
    Mesh high = unit_grid(160, [&](float x) { return -d * std::exp(-(x - 0.5f) * (x - 0.5f) / (2 * sigma * sigma)); });
    const std::vector<float> H = vertex_mean_curvature(high);
    float floor_h = 0;
    for (std::size_t v = 0; v < H.size(); ++v) {
        if (std::abs(high.positions[v].x - 0.5f) < 1e-4f && std::abs(high.positions[v].y - 0.5f) < 0.3f) {
            floor_h = std::min(floor_h, H[v]);
        }
    }
    CHECK_NEAR(floor_h, -d / (2 * sigma * sigma), 1.5f);

    const BakeMap maps[] = {BakeMap::Curvature, BakeMap::Cavity};
    const float radius = 0.05f;
    const int res = 64;
    auto baked = bake(low, uv, high, maps, {.resolution = res, .padding = 1, .cavity_radius = radius});
    REQUIRE(baked.is_ok());
    const Image& curv = baked.value()[0].image;
    const Image& cav = baked.value()[1].image;
    float centre_h = 0, centre_cavity = 1, far_cavity = 1, far_h = 0;
    double formula_error = 0;
    for (int y = 4; y < res - 4; ++y) {
        for (int x = 0; x < res; ++x) {
            const float u = (float(x) + 0.5f) / float(res);
            const float h = curv.at(x, y, 0), c = cav.at(x, y, 0);
            formula_error = std::max(formula_error, double(std::abs(c - (1 - std::clamp(-h * radius, 0.0f, 1.0f)))));
            if (std::abs(u - 0.5f) < 0.01f) {
                centre_h = std::min(centre_h, h);
                centre_cavity = std::min(centre_cavity, c);
            }
            if (std::abs(u - 0.5f) > 0.2f && x > 2 && x < res - 3) {
                far_cavity = std::min(far_cavity, c);
                far_h = std::max(far_h, std::abs(h));
            }
        }
    }
    CHECK(centre_h < -8.0f);           // concave: negative, near -11
    CHECK(centre_cavity < 0.6f);       // 1 - 11 * 0.05 = 0.44
    CHECK_EQ(far_cavity, 1.0f);        // flat well away from the groove
    CHECK(far_h < 0.05f);
    CHECK(formula_error < 1e-5);       // cavity = 1 - clamp(-H R, 0, 1) texel by texel

    // The auto radius (0.5% of the diagonal, ~0.007) still marks the groove floor, more lightly.
    auto auto_r = bake(low, uv, high, maps, {.resolution = res, .padding = 1});
    REQUIRE(auto_r.is_ok());
    float auto_centre = 1;
    for (int y = 4; y < res - 4; ++y) auto_centre = std::min(auto_centre, auto_r.value()[1].image.at(res / 2, y, 0));
    CHECK(auto_centre < 0.97f && auto_centre > 0.8f);
}

TEST(bake_rejects_bad_input) {
    Mesh low = make_cube();
    const BakeMap maps[] = {BakeMap::Height};
    CHECK(!bake(low, UVSet{}, low, maps).is_ok());  // no UVs
    auto uv = auto_unwrap(low);
    REQUIRE(uv.is_ok());
    CHECK(!bake(low, uv.value(), Mesh{}, maps).is_ok());
    CHECK(!bake(low, uv.value(), low, std::span<const BakeMap>{}).is_ok());
}

TEST(unwrap_never_uses_more_tiles_than_charts) {
    // A flat plane is one chart: asked for three tiles it uses one, so no tile is empty.
    Mesh plane = make_plane(8, 2.0f);
    UnwrapOptions o;
    o.tiles = 3;
    UnwrapStats stats;
    auto one = auto_unwrap(plane, o, &stats);
    REQUIRE(one.is_ok());
    CHECK_EQ(stats.charts, std::size_t(1));
    CHECK_EQ(one.value().tiles, 1);
    for (std::size_t f = 0; f < plane.face_count(); ++f) {
        const float u = one.value().corner(plane, f, 0).x;
        CHECK(u >= 0.0f && u <= 1.0f);
    }

    // A cube is six charts: four tiles all hold one.
    Mesh cube = make_cube();
    o.tiles = 4;
    auto four = auto_unwrap(cube, o);
    REQUIRE(four.is_ok());
    CHECK_EQ(four.value().tiles, 4);
    bool used[4] = {false, false, false, false};
    for (std::size_t f = 0; f < cube.face_count(); ++f) {
        const int tile = int(std::floor(four.value().corner(cube, f, 0).x));
        REQUIRE(tile >= 0 && tile < 4);
        used[tile] = true;
    }
    CHECK(used[0] && used[1] && used[2] && used[3]);
}

TEST(bake_clamps_tiles_whatever_the_uvs) {
    // UVs far outside their tiles (from any source) must not make Bake write a
    // tile per unit of u, nor convert an out-of-range float to int.
    Mesh low = make_cube();
    auto unwrapped = auto_unwrap(low);
    REQUIRE(unwrapped.is_ok());
    const BakeMap maps[] = {BakeMap::Height};
    for (float shift : {1e6f, 3e9f, -1e30f, std::numeric_limits<float>::quiet_NaN()}) {
        UVSet uv = unwrapped.value();
        for (Vec2& t : uv.uvs) t.x += shift;
        uv.uvs[1].y = shift;
        auto r = bake(low, uv, low, maps, {.resolution = 16, .padding = 1});
        REQUIRE(r.is_ok());
        for (const BakedMap& m : r.value()) CHECK(m.tile >= 0 && m.tile < uv.tiles);
    }
}

TEST(game_asset_export_writes_obj_and_maps) {
    Document doc(make_quad_sphere(3, 1.0f));
    REQUIRE(doc.subdivide(2).is_ok());
    BrushSettings b;
    b.radius = 0.3f;
    b.strength = 1.0f;
    doc.begin_stroke(b);
    doc.add_stroke_sample({{0, 1, 0}, 1});
    doc.end_stroke();
    GameAssetOptions o;
    o.name = "asset_test";
    o.target_triangles = 500;
    o.texture_size = 64;
    o.ao_samples = 4;
    const std::string dir = ".";
    auto r = doc.export_game_asset(dir, o);
    REQUIRE(r.is_ok());
    CHECK(r.value().triangles <= 500);
    CHECK_EQ(r.value().files.size(), 4u);
    UVSet uv;
    auto low = load_mesh("./asset_test.obj", &uv);
    REQUIRE(low.is_ok());
    CHECK(uv.matches(low.value()));
    {
        // Triangles with vn, so engines see the geometry and normals the bake assumed.
        std::ifstream in("./asset_test.obj");
        std::string line;
        std::size_t vn = 0, faces = 0;
        bool all_triangles_with_vn = true;
        while (std::getline(in, line)) {
            if (line.rfind("vn ", 0) == 0) ++vn;
            if (line.rfind("f ", 0) == 0) {
                ++faces;
                std::istringstream corners(line.substr(2));
                std::string c;
                int n = 0;
                for (; corners >> c; ++n) all_triangles_with_vn &= std::count(c.begin(), c.end(), '/') == 2;
                all_triangles_with_vn &= n == 3;
            }
        }
        CHECK_EQ(vn, low.value().vertex_count());
        CHECK_EQ(faces, low.value().triangle_count());
        CHECK(all_triangles_with_vn);
    }
    CHECK_EQ(doc.level_count(), 3);  // the document is unchanged
    for (const auto& f : r.value().files) std::remove(f.c_str());
}

TEST(mikktspace_tangents_follow_u_axis_and_flag_mirroring) {
    UVSet uv;
    const Mesh plane = unit_quad(&uv, false);
    auto t = compute_tangents(plane, uv);
    REQUIRE(t.is_ok());
    CHECK_EQ(t.value().tangent.size(), 6u);  // two triangles
    for (std::size_t i = 0; i < 6; ++i) {
        CHECK_NEAR(t.value().tangent[i].x, 1.0f, 1e-5f);
        CHECK_NEAR(t.value().tangent[i].y, 0.0f, 1e-5f);
        CHECK_NEAR(t.value().tangent[i].z, 0.0f, 1e-5f);
        CHECK_NEAR(t.value().sign[i], 1.0f, 1e-6f);
    }

    UVSet mirrored_uv;
    const Mesh mirrored = unit_quad(&mirrored_uv, true);
    auto m = compute_tangents(mirrored, mirrored_uv);
    REQUIRE(m.is_ok());
    for (std::size_t i = 0; i < 6; ++i) {
        CHECK_NEAR(m.value().tangent[i].x, -1.0f, 1e-5f);  // still follows +u, which now runs along -x
        CHECK_NEAR(m.value().sign[i], -1.0f, 1e-6f);
    }
    CHECK(!compute_tangents(plane, UVSet{}).is_ok());
}

TEST(bake_tangent_normal_uses_the_uv_frame) {
    // The high surface rises along +x, so its normal leans toward -x. In tangent space that is
    // -T.x, and mirroring u flips which way T points.
    const BakeMap maps[] = {BakeMap::TangentNormal};
    const BakeOptions options{.resolution = 32, .max_distance = 0.5f, .padding = 0};
    for (bool mirror : {false, true}) {
        UVSet uv;
        const Mesh low = unit_quad(&uv, mirror);
        const Mesh high = unit_quad(nullptr, false, 0.25f);
        auto r = bake(low, uv, high, maps, options);
        REQUIRE(r.is_ok());
        const Image& n = r.value()[0].image;
        const float lean = 0.25f / std::sqrt(1.0f + 0.25f * 0.25f);
        const float expected_r = 0.5f + 0.5f * (mirror ? lean : -lean);
        CHECK_NEAR(n.at(16, 16, 0), expected_r, 0.01f);
        CHECK_NEAR(n.at(16, 16, 1), 0.5f, 0.01f);
    }
}

// Decodes baked tangent-space normals the way an engine does (MikkTSpace pixel shader: unnormalised
// interpolated vT and vN, vB = sign * cross(vN, vT)) and compares them with the object-space normal
// baked from the same hits. This pins the red/green channels, the mirror sign and the corner order.
TEST(bake_tangent_normal_decodes_to_object_normal_like_an_engine) {
    Mesh high = make_quad_sphere(4, 1.0f);
    for (auto& p : high.positions) {
        // Tilts the surface along every direction on the sphere, so u and v both see slopes.
        p = p * (1.0f + 0.06f * std::sin(5.0f * p.x + 1.0f) * std::cos(4.0f * p.y + 2.0f * p.z));
    }
    const Mesh low = make_quad_sphere(1, 1.0f);
    UnwrapOptions uo;
    uo.resolution = 128;
    auto unwrapped = auto_unwrap(low, uo);
    REQUIRE(unwrapped.is_ok());

    for (bool mirror : {false, true}) {
        UVSet uv = unwrapped.value();
        if (mirror) {
            for (Vec2& t : uv.uvs) t.x = 1.0f - t.x;
        }
        const BakeMap maps[] = {BakeMap::TangentNormal, BakeMap::ObjectNormal};
        constexpr int kRes = 128;
        auto baked = bake(low, uv, high, maps, {.resolution = kRes, .max_distance = 0.4f, .padding = 0});
        REQUIRE(baked.is_ok());
        auto tangents = compute_tangents(low, uv);
        REQUIRE(tangents.is_ok());
        const auto normals = low.vertex_normals();
        const Image& tn_map = baked.value()[0].image;
        const Image& obj_map = baked.value()[1].image;

        // Fan triangles in the baker's order, as (vertex, uv) per corner.
        std::vector<std::array<Index, 3>> tri_vertices;
        std::vector<std::array<Vec2, 3>> tri_uv;
        for (std::size_t f = 0; f < low.face_count(); ++f) {
            const auto fv = low.face(f);
            for (std::size_t i = 1; i + 1 < fv.size(); ++i) {
                const std::size_t c[3] = {0, i, i + 1};
                tri_vertices.push_back({fv[c[0]], fv[c[1]], fv[c[2]]});
                tri_uv.push_back({uv.corner(low, f, c[0]), uv.corner(low, f, c[1]), uv.corner(low, f, c[2])});
            }
        }

        // Each corner's tangent is perpendicular to that corner's vertex normal: this pins the order
        // of the per-corner results (decoding below is self-consistent even with shuffled corners).
        for (std::size_t t = 0; t < tri_vertices.size(); ++t) {
            for (std::size_t k = 0; k < 3; ++k) {
                const Vec3& tangent = tangents.value().tangent[t * 3 + k];
                CHECK_NEAR(length(tangent), 1.0f, 1e-3f);
                CHECK_NEAR(dot(tangent, normalize(normals[tri_vertices[t][k]])), 0.0f, 1e-3f);
            }
        }

        int checked = 0;
        float worst_degrees = 0, max_red = 0, max_green = 0;
        for (int y = 0; y < kRes; y += 2) {
            for (int x = 0; x < kRes; x += 2) {
                const Vec2 q{(float(x) + 0.5f) / kRes, 1.0f - (float(y) + 0.5f) / kRes};
                for (std::size_t t = 0; t < tri_uv.size(); ++t) {
                    const auto& u = tri_uv[t];
                    const float area = cross(u[1] - u[0], u[2] - u[0]);
                    if (std::abs(area) < 1e-12f) continue;
                    const float b1 = cross(q - u[0], u[2] - u[0]) / area;
                    const float b2 = cross(u[1] - u[0], q - u[0]) / area;
                    const float b0 = 1 - b1 - b2;
                    if (std::min({b0, b1, b2}) < 0.05f) continue;  // skip edges, where triangles tie
                    const Vec3 obj{obj_map.at(x, y, 0) * 2 - 1, obj_map.at(x, y, 1) * 2 - 1, obj_map.at(x, y, 2) * 2 - 1};
                    if (length(obj) < 0.5f) continue;  // the ray missed the high mesh
                    const std::size_t c0 = t * 3;
                    const auto& v = tri_vertices[t];
                    const Vec3 vN = normals[v[0]] * b0 + normals[v[1]] * b1 + normals[v[2]] * b2;
                    const Vec3 vT = tangents.value().tangent[c0] * b0 + tangents.value().tangent[c0 + 1] * b1 +
                                    tangents.value().tangent[c0 + 2] * b2;
                    const std::size_t nearest = b0 >= b1 && b0 >= b2 ? 0 : (b1 >= b2 ? 1 : 2);
                    const Vec3 vB = cross(vN, vT) * tangents.value().sign[c0 + nearest];
                    const Vec3 tn{tn_map.at(x, y, 0) * 2 - 1, tn_map.at(x, y, 1) * 2 - 1, tn_map.at(x, y, 2) * 2 - 1};
                    const Vec3 decoded = normalize(vT * tn.x + vB * tn.y + vN * tn.z);
                    const float cosine = std::clamp(dot(decoded, normalize(obj)), -1.0f, 1.0f);
                    worst_degrees = std::max(worst_degrees, std::acos(cosine) * 180.0f / 3.14159265f);
                    max_red = std::max(max_red, std::abs(tn.x));
                    max_green = std::max(max_green, std::abs(tn.y));
                    ++checked;
                    break;
                }
            }
        }
        CHECK(checked > 300);
        CHECK(worst_degrees < 0.5f);
        CHECK(max_red > 0.1f);    // the test really tilts along u ...
        CHECK(max_green > 0.1f);  // ... and along v
    }
}

// Vector displacement uses an orthonormal unit frame (see bake.hpp): decoding it must give back the
// offset from the low surface point to the high hit, and its z must equal the height map.
TEST(bake_vdm_decodes_to_the_hit_offset_in_a_unit_frame) {
    Mesh high = make_quad_sphere(4, 1.0f);
    for (auto& p : high.positions) {
        p = p * (1.0f + 0.06f * std::sin(5.0f * p.x + 1.0f) * std::cos(4.0f * p.y + 2.0f * p.z));
    }
    const Mesh low = make_quad_sphere(1, 1.0f);
    UnwrapOptions uo;
    uo.resolution = 128;
    auto unwrapped = auto_unwrap(low, uo);
    REQUIRE(unwrapped.is_ok());
    const TriangleBVH bvh(high);
    constexpr float kReach = 0.4f;

    for (bool mirror : {false, true}) {
        UVSet uv = unwrapped.value();
        if (mirror) {
            for (Vec2& t : uv.uvs) t.x = 1.0f - t.x;
        }
        const BakeMap maps[] = {BakeMap::VectorDisplacement, BakeMap::Height};
        constexpr int kRes = 128;
        auto baked = bake(low, uv, high, maps, {.resolution = kRes, .max_distance = kReach, .padding = 0});
        REQUIRE(baked.is_ok());
        auto tangents = compute_tangents(low, uv);
        REQUIRE(tangents.is_ok());
        const auto normals = low.vertex_normals();
        const Image& vdm = baked.value()[0].image;
        const Image& height = baked.value()[1].image;

        int checked = 0;
        float worst_offset = 0, worst_height = 0, max_tangential = 0;
        std::size_t t = 0;
        for (std::size_t f = 0; f < low.face_count(); ++f) {
            const auto fv = low.face(f);
            for (std::size_t i = 1; i + 1 < fv.size(); ++i, ++t) {
                const std::size_t c[3] = {0, i, i + 1};
                const Vec2 u[3] = {uv.corner(low, f, c[0]), uv.corner(low, f, c[1]), uv.corner(low, f, c[2])};
                const float area = cross(u[1] - u[0], u[2] - u[0]);
                if (std::abs(area) < 1e-12f) continue;
                for (int y = 0; y < kRes; y += 2) {
                    for (int x = 0; x < kRes; x += 2) {
                        const Vec2 q{(float(x) + 0.5f) / kRes, 1.0f - (float(y) + 0.5f) / kRes};
                        const float b1 = cross(q - u[0], u[2] - u[0]) / area;
                        const float b2 = cross(u[1] - u[0], q - u[0]) / area;
                        const float b0 = 1 - b1 - b2;
                        if (std::min({b0, b1, b2}) < 0.05f) continue;
                        const Vec3 p = low.positions[fv[c[0]]] * b0 + low.positions[fv[c[1]]] * b1 +
                                       low.positions[fv[c[2]]] * b2;
                        const Vec3 n = normalize(normals[fv[c[0]]] * b0 + normals[fv[c[1]]] * b1 + normals[fv[c[2]]] * b2);
                        auto hit = bvh.raycast(p + n * kReach, -n, 2.0f * kReach);
                        if (!hit) continue;
                        const Vec3 vT = tangents.value().tangent[t * 3] * b0 + tangents.value().tangent[t * 3 + 1] * b1 +
                                        tangents.value().tangent[t * 3 + 2] * b2;
                        const std::size_t nearest = b0 >= b1 && b0 >= b2 ? 0 : (b1 >= b2 ? 1 : 2);
                        const Vec3 T = normalize(vT - n * dot(n, vT));
                        const Vec3 B = cross(n, T) * tangents.value().sign[t * 3 + nearest];
                        const Vec3 d{vdm.at(x, y, 0), vdm.at(x, y, 1), vdm.at(x, y, 2)};
                        const Vec3 decoded = T * d.x + B * d.y + n * d.z;
                        worst_offset = std::max(worst_offset, length(decoded - (hit->position - p)));
                        worst_height = std::max(worst_height, std::abs(d.z - height.at(x, y, 0)));
                        max_tangential = std::max(max_tangential, std::max(std::abs(d.x), std::abs(d.y)));
                        ++checked;
                    }
                }
            }
        }
        CHECK(checked > 300);
        CHECK(worst_offset < 1e-3f);
        CHECK(worst_height < 1e-4f);
        CHECK(max_tangential < 1e-3f);  // rays run along the normal, so the offset has no tangent part
    }
}

TEST(baked_asset_obj_triangulates_quads_with_normals) {
    UVSet uv;
    const Mesh quad = unit_quad(&uv, false);
    const std::string text = write_baked_asset_obj(quad, uv);
    CHECK(text.find("\nf 1/1/1 2/2/2 3/3/3\n") != std::string::npos);
    CHECK(text.find("\nf 1/1/1 3/3/3 4/4/4\n") != std::string::npos);
    CHECK(text.find("vn 0 0 1\n") != std::string::npos);
    UVSet back;
    auto read = read_obj(text, &back);
    REQUIRE(read.is_ok());
    CHECK_EQ(read.value().face_count(), 2u);
    CHECK(back.matches(read.value()));
    // Plain OBJ export of a sculpt stays as it was: quads, no normals.
    const std::string plain = write_obj(quad, &uv);
    CHECK(plain.find("vn ") == std::string::npos);
    CHECK(plain.find("f 1/1 2/2 3/3 4/4") != std::string::npos);
}

namespace {

UnwrapOptions per_face_groups(const Mesh& m) {
    UnwrapOptions o;
    o.face_groups.resize(m.face_count());
    for (std::size_t f = 0; f < m.face_count(); ++f) o.face_groups[f] = int(f);
    return o;
}

std::vector<int> cell_groups(const Mesh& m, float cell) {
    std::vector<int> g(m.face_count());
    for (std::size_t f = 0; f < m.face_count(); ++f) {
        const Vec3 c = m.face_centroid(f);
        const int x = int(std::floor(c.x / cell)), y = int(std::floor(c.y / cell)), z = int(std::floor(c.z / cell));
        g[f] = (x + 20) * 1600 + (y + 20) * 40 + (z + 20);
    }
    return g;
}

}  // namespace

namespace {

// Packing efficiency (chart UV area / tile area) of the shelf packer this
// replaced, measured on these exact inputs, and what the MaxRects packer must
// now reach. Tile 0 of the two-tile case is what `old_utilisation` records.
struct PackCase {
    const char* name;
    Mesh mesh;
    UnwrapOptions options;
    float old_utilisation;
    float min_utilisation;
};

std::vector<PackCase> pack_cases() {
    std::vector<PackCase> cases;
    cases.push_back({"sphere4", make_quad_sphere(4, 1.0f), {}, 0.3955f, 0.52f});
    cases.push_back({"sphere5", make_quad_sphere(5, 1.0f), {}, 0.3853f, 0.58f});
    {
        Mesh m = make_quad_sphere(5, 1.0f);
        UnwrapOptions o;
        o.face_groups = cell_groups(m, 0.35f);  // ~150 charts of mixed size and shape
        cases.push_back({"many_charts", std::move(m), o, 0.6446f, 0.67f});
    }
    {
        Mesh m = make_quad_sphere(5, 1.0f);
        UnwrapOptions o;
        o.face_groups = cell_groups(m, 0.2f);
        o.tiles = 2;
        cases.push_back({"many_charts_two_tiles", std::move(m), o, 0.6239f, 0.64f});
    }
    cases.push_back({"chart_per_face", make_quad_sphere(4, 1.0f), per_face_groups(make_quad_sphere(4, 1.0f)), 0.5846f,
                     0.62f});  // 1,536 charts: the skyline packer
    return cases;
}

}  // namespace

TEST(unwrap_packing_beats_shelf_baseline) {
    for (auto& c : pack_cases()) {
        UnwrapStats stats;
        auto r = auto_unwrap(c.mesh, c.options, &stats);
        REQUIRE(r.is_ok());
        const auto tiles = uv_tile_utilisation(c.mesh, r.value());
        REQUIRE(tiles.size() == std::size_t(c.options.tiles));
        REQUIRE(stats.tile_utilisation.size() == tiles.size());
        float mean = 0;
        for (std::size_t t = 0; t < tiles.size(); ++t) {
            CHECK_NEAR(tiles[t], stats.tile_utilisation[t], 1e-6);
            CHECK(tiles[t] >= c.min_utilisation);
            CHECK(tiles[t] >= c.old_utilisation);
            mean += tiles[t] / float(tiles.size());
        }
        CHECK_NEAR(mean, stats.utilisation, 1e-4);
        CHECK_EQ(count_flipped_uv_faces(c.mesh, r.value()), 0u);
        if (cruth_test::failures() != 0) std::fprintf(stderr, "  case %s: utilisation %.4f\n", c.name, mean);
    }
}

TEST(unwrap_charts_do_not_overlap_and_keep_padding) {
    for (auto& c : pack_cases()) {
        auto r = auto_unwrap(c.mesh, c.options);
        REQUIRE(r.is_ok());
        const UVSet& uv = r.value();
        struct Box { float x0, y0, x1, y1; int tile; };
        std::vector<Box> box(uv.chart_count, {1e30f, 1e30f, -1e30f, -1e30f, 0});
        for (std::size_t f = 0; f < c.mesh.face_count(); ++f) {
            Box& b = box[uv.face_chart[f]];
            b.tile = int(std::floor(uv.corner(c.mesh, f, 0).x));
            for (std::size_t i = 0; i < c.mesh.face_size(f); ++i) {
                const Vec2 p = uv.corner(c.mesh, f, i);
                b.x0 = std::min(b.x0, p.x - float(b.tile));
                b.x1 = std::max(b.x1, p.x - float(b.tile));
                b.y0 = std::min(b.y0, p.y);
                b.y1 = std::max(b.y1, p.y);
            }
        }
        // Texel padding: padding_texels on each side of a chart, so charts sit
        // 2 * padding_texels apart and padding_texels from the tile edge.
        const float pad = float(c.options.padding_texels) / float(c.options.resolution) * 0.99f;
        for (std::size_t a = 0; a < box.size(); ++a) {
            CHECK(box[a].x0 >= pad && box[a].y0 >= pad);
            CHECK(box[a].x1 <= 1 - pad && box[a].y1 <= 1 - pad);
            for (std::size_t b = a + 1; b < box.size(); ++b) {
                if (box[a].tile != box[b].tile) continue;
                const float gap_x = std::max(box[a].x0 - box[b].x1, box[b].x0 - box[a].x1);
                const float gap_y = std::max(box[a].y0 - box[b].y1, box[b].y0 - box[a].y1);
                // Separated on at least one axis by the full padding. Boxes
                // are of the (rotated) charts, so disjoint boxes mean no overlap.
                CHECK(std::max(gap_x, gap_y) >= 2 * pad);
            }
        }
    }
}

TEST(unwrap_is_deterministic) {
    auto cases = pack_cases();
    for (auto& c : cases) {
        auto a = auto_unwrap(c.mesh, c.options);
        auto b = auto_unwrap(c.mesh, c.options);
        REQUIRE(a.is_ok() && b.is_ok());
        REQUIRE(a.value().uvs.size() == b.value().uvs.size());
        CHECK(std::memcmp(a.value().uvs.data(), b.value().uvs.data(), a.value().uvs.size() * sizeof(Vec2)) == 0);
        CHECK(a.value().corner_uv == b.value().corner_uv);
        CHECK(a.value().face_chart == b.value().face_chart);
    }
}

// Zero-area charts (all corners on one line) have a zero short side; the
// packer must still finish and keep every UV finite and inside the tile.
TEST(unwrap_degenerate_faces_terminate) {
    Mesh quad;
    for (int i = 0; i < 4; ++i) quad.add_vertex({float(i), 0, 0});
    quad.add_face({0, 1, 2, 3});
    Mesh tri;
    for (int i = 0; i < 3; ++i) tri.add_vertex({float(i), 0, 0});
    tri.add_face({0, 1, 2});
    for (const Mesh* m : {&quad, &tri}) {
        UnwrapStats stats;
        auto r = auto_unwrap(*m, {}, &stats);
        REQUIRE(r.is_ok());
        CHECK_EQ(stats.charts, 1u);
        CHECK(r.value().matches(*m));
        for (const auto& t : r.value().uvs) {
            CHECK(std::isfinite(t.x) && std::isfinite(t.y));
            CHECK(t.x >= 0 && t.x <= 1 && t.y >= 0 && t.y <= 1);
        }
    }
}

// A NaN vertex must not leak NaN UVs: min/max skip NaN, so the chart's box alone looks finite.
TEST(unwrap_nan_vertex_gives_finite_uvs) {
    Mesh m = make_quad_sphere(2, 1.0f);
    m.positions[0].x = std::numeric_limits<float>::quiet_NaN();
    auto r = auto_unwrap(m, {});
    REQUIRE(r.is_ok());
    for (const auto& t : r.value().uvs) CHECK(std::isfinite(t.x) && std::isfinite(t.y));
}

// Packing cost must not explode with chart count (it once took 40 s here).
TEST(unwrap_many_charts_is_fast) {
    const Mesh m = make_quad_sphere(4, 1.0f);
    for (int tiles : {1, 4}) {
        UnwrapOptions o = per_face_groups(m);
        o.tiles = tiles;
        UnwrapStats stats;
        const auto start = std::chrono::steady_clock::now();
        auto r = auto_unwrap(m, o, &stats);
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        REQUIRE(r.is_ok());
        CHECK_EQ(stats.charts, m.face_count());
#ifdef NDEBUG
        CHECK(seconds < 0.5);  // optimised builds only. MaxRects alone takes ~5 s here, so this pins the skyline path
#else
        (void)seconds;
#endif
        CHECK(stats.utilisation >= (tiles == 1 ? 0.62f : 0.72f));  // shelf packer: 0.585, 0.702
    }
}

TEST(uv_queries_ignore_a_mismatched_uv_set) {
    const Mesh cube = make_cube(2.0f);
    UnwrapOptions o;
    o.tiles = 3;
    auto r = auto_unwrap(cube, o);
    REQUIRE(r.is_ok());
    const Mesh sphere = make_quad_sphere(2, 1.0f);  // more corners than the cube's UVs cover
    REQUIRE(!r.value().matches(sphere));
    CHECK(uv_tile_utilisation(sphere, r.value()) == std::vector<float>(3, 0.0f));
    CHECK(uv_tile_utilisation(sphere, UVSet{}) == std::vector<float>(1, 0.0f));
    CHECK_EQ(count_flipped_uv_faces(sphere, r.value()), 0u);
    CHECK(uv_area_distortion(sphere, r.value()) == std::vector<float>(sphere.face_count(), 0.0f));
}

// 1,536 charts at 64 texels cannot keep 4 texels each side (about 40 charts
// a row would need 320 texels of gaps); the unwrap says so instead of
// silently shrinking the padding.
TEST(unwrap_reports_unmet_padding) {
    const Mesh m = make_quad_sphere(4, 1.0f);
    UnwrapOptions o = per_face_groups(m);
    o.resolution = 64;
    UnwrapStats stats;
    REQUIRE(auto_unwrap(m, o, &stats).is_ok());
    CHECK(!stats.padding_met);
    CHECK(stats.padding_texels > 0 && stats.padding_texels < float(o.padding_texels));

    UnwrapStats ok;
    REQUIRE(auto_unwrap(make_quad_sphere(4, 1.0f), {}, &ok).is_ok());
    CHECK(ok.padding_met);
    CHECK(ok.padding_texels >= float(UnwrapOptions{}.padding_texels) * 0.999f);
}

namespace {

// A grooved sphere under a plate: the plate shades the top, the groove its
// walls. Real occlusion over a wide range of values, to compare the AO paths.
struct OcclusionScene {
    Mesh low = make_quad_sphere(3, 1.0f);
    Mesh high;
    UVSet uv;
};

OcclusionScene occlusion_scene() {
    OcclusionScene s;
    s.high = make_quad_sphere(5, 1.0f);
    for (auto& p : s.high.positions) {
        if (std::abs(p.y) < 0.12f) p = p * 0.85f;  // a deep groove round the equator
    }
    const Index base = Index(s.high.positions.size());
    const int n = 8;
    for (int j = 0; j <= n; ++j) {
        for (int i = 0; i <= n; ++i) {
            s.high.add_vertex({-1.5f + 3.0f * float(i) / n, 1.25f, -1.5f + 3.0f * float(j) / n});
        }
    }
    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < n; ++i) {
            const Index a = base + Index(j * (n + 1) + i);
            s.high.add_face({a, a + Index(n + 1), a + Index(n + 2), a + 1});
        }
    }
    UnwrapOptions uo;
    uo.resolution = 128;
    auto uv = auto_unwrap(s.low, uo);
    if (uv) s.uv = std::move(uv).value();
    return s;
}

bool gpu_occlusion_available() {
    static const bool available = GpuOcclusion::create(TriangleBVH(make_cube())).is_ok();
    return available;
}

struct AoDifference {
    double mean = 0, max = 0;
    std::size_t differing = 0;
};

AoDifference ao_difference(const Image& a, const Image& b) {
    AoDifference d;
    for (std::size_t i = 0; i < a.pixels.size(); ++i) {
        const double e = std::abs(double(a.pixels[i]) - double(b.pixels[i]));
        d.mean += e;
        d.max = std::max(d.max, e);
        d.differing += e > 0;
    }
    if (!a.pixels.empty()) d.mean /= double(a.pixels.size());
    return d;
}

}  // namespace

// The GPU traces the CPU's sample directions, so the two AO maps agree up to
// rays that graze an edge (rounding in the directions and the intersectors).
TEST(bake_ao_on_gpu_agrees_with_the_cpu) {
    const OcclusionScene s = occlusion_scene();
    REQUIRE(s.uv.matches(s.low));
    const BakeMap maps[] = {BakeMap::AmbientOcclusion};
    BakeOptions o{.resolution = 128, .padding = 0, .ao_samples = 32};
    BakeStats cpu_stats;
    auto cpu = bake(s.low, s.uv, s.high, maps, o, &cpu_stats);
    REQUIRE(cpu.is_ok());
    CHECK(!cpu_stats.ao_on_gpu);
    CHECK_EQ(cpu_stats.ao_gpu_texels, 0u);
    const Image& ref = cpu.value()[0].image;
    float lowest = 1;
    for (float v : ref.pixels) lowest = std::min(lowest, v);
    CHECK(lowest < 0.5f);  // the scene really is occluded

    o.use_gpu = true;
    BakeStats gpu_stats;
    auto gpu = bake(s.low, s.uv, s.high, maps, o, &gpu_stats);
    REQUIRE(gpu.is_ok());
    if (!gpu_occlusion_available()) {
        std::printf("  note: no GPU occlusion backend here; only the CPU fallback was checked\n");
        CHECK(!gpu_stats.ao_on_gpu);
        CHECK(gpu.value()[0].image.pixels == ref.pixels);
        return;
    }
    CHECK(gpu_stats.ao_on_gpu);
    CHECK_EQ(gpu_stats.ao_gpu_texels, cpu_stats.texels - cpu_stats.misses);
    const AoDifference d = ao_difference(gpu.value()[0].image, ref);
    std::printf("  GPU vs CPU AO: mean |diff| %.6f, max %.4f, %zu of %zu texels differ\n", d.mean, d.max, d.differing,
                ref.pixels.size());
    // Measured on an M5 Pro: identical. A mistake in the direction port (sin and cos
    // swapped) gives a mean of 0.004, so the bound keeps a clear margin both ways.
    CHECK(d.mean < 0.0005);
    CHECK(d.max <= 0.1251);  // at most 4 of 32 rays

    // In bands, as every bake of 1024 or more runs: the GPU traces one band
    // while the CPU fills the next. The map is the same as in one band.
    set_gpu_occlusion_test_hooks({.band_texels = 2048});  // 8 bands of 16 rows
    BakeStats banded_stats;
    auto banded = bake(s.low, s.uv, s.high, maps, o, &banded_stats);
    set_gpu_occlusion_test_hooks({});
    REQUIRE(banded.is_ok());
    CHECK(banded_stats.ao_on_gpu);
    CHECK_EQ(banded_stats.ao_gpu_texels, gpu_stats.ao_gpu_texels);
    CHECK(banded.value()[0].image.pixels == gpu.value()[0].image.pixels);
}

// iOS ends an app that runs out of memory, so the backend asks how much is
// free before it builds its ray-tracing structure and stays on the CPU when
// the sculpt would not fit.
TEST(bake_ao_stays_on_the_cpu_when_the_gpu_structure_would_not_fit) {
    const OcclusionScene s = occlusion_scene();
    REQUIRE(s.uv.matches(s.low));
    const BakeMap maps[] = {BakeMap::AmbientOcclusion};
    BakeOptions o{.resolution = 64, .padding = 0, .ao_samples = 8};
    auto cpu = bake(s.low, s.uv, s.high, maps, o);
    REQUIRE(cpu.is_ok());
    o.use_gpu = true;
    set_gpu_occlusion_test_hooks({.available_memory = std::uint64_t(300) << 20});  // 44 MB over the headroom
    BakeStats roomy_stats;
    auto roomy = bake(s.low, s.uv, s.high, maps, o, &roomy_stats);
    set_gpu_occlusion_test_hooks({.available_memory = std::uint64_t(200) << 20});  // under the headroom
    BakeStats tight_stats;
    auto tight = bake(s.low, s.uv, s.high, maps, o, &tight_stats);
    set_gpu_occlusion_test_hooks({});
    REQUIRE(roomy.is_ok() && tight.is_ok());
    CHECK(roomy_stats.ao_on_gpu == gpu_occlusion_available());
    CHECK(!tight_stats.ao_on_gpu);
    CHECK_EQ(tight_stats.ao_gpu_texels, 0u);
    CHECK(tight.value()[0].image.pixels == cpu.value()[0].image.pixels);
}

// A GPU that fails part-way (a command buffer ending in error, as when iOS
// sends the app to the background) leaves the rest to the CPU.
TEST(bake_ao_falls_back_to_the_cpu_when_the_gpu_fails) {
    const OcclusionScene s = occlusion_scene();
    REQUIRE(s.uv.matches(s.low));
    const BakeMap maps[] = {BakeMap::TangentNormal, BakeMap::AmbientOcclusion};
    BakeOptions o{.resolution = 128, .ao_samples = 16};
    BakeStats cpu_stats;
    auto cpu = bake(s.low, s.uv, s.high, maps, o, &cpu_stats);
    REQUIRE(cpu.is_ok());
    o.use_gpu = true;

    // Failing at the first chunk: nothing is traced on the GPU, so the maps are the CPU's exactly.
    set_gpu_occlusion_test_hooks({.max_chunk_points = 512, .fail_after_chunks = 0});
    BakeStats first;
    auto at_once = bake(s.low, s.uv, s.high, maps, o, &first);
    REQUIRE(at_once.is_ok());
    CHECK(!first.ao_on_gpu);
    CHECK_EQ(first.ao_gpu_texels, 0u);
    CHECK(at_once.value()[0].image.pixels == cpu.value()[0].image.pixels);
    CHECK(at_once.value()[1].image.pixels == cpu.value()[1].image.pixels);

    // Failing after two chunks: those texels come from the GPU, all the rest from the CPU.
    set_gpu_occlusion_test_hooks({.max_chunk_points = 512, .fail_after_chunks = 2});
    BakeStats part;
    auto partway = bake(s.low, s.uv, s.high, maps, o, &part);
    set_gpu_occlusion_test_hooks({});
    REQUIRE(partway.is_ok());
    CHECK(!part.ao_on_gpu);
    CHECK(partway.value()[0].image.pixels == cpu.value()[0].image.pixels);
    if (!gpu_occlusion_available()) {
        std::printf("  note: no GPU occlusion backend here; the part-way failure was not exercised\n");
        CHECK(partway.value()[1].image.pixels == cpu.value()[1].image.pixels);
        return;
    }
    CHECK_EQ(part.ao_gpu_texels, 1024u);
    const AoDifference d = ao_difference(partway.value()[1].image, cpu.value()[1].image);
    CHECK(d.mean < 0.0005);
    CHECK(d.max <= 0.25);

    // Failing in a later band, while the CPU is already filling the one after it.
    set_gpu_occlusion_test_hooks({.max_chunk_points = 512, .fail_after_chunks = 6, .band_texels = 2048});
    BakeStats late;
    auto later = bake(s.low, s.uv, s.high, maps, o, &late);
    set_gpu_occlusion_test_hooks({});
    REQUIRE(later.is_ok());
    CHECK(!late.ao_on_gpu);
    // Six chunks reach into the third band (a band's last chunk is a short one).
    CHECK(late.ao_gpu_texels > 1024u && late.ao_gpu_texels < cpu_stats.texels - cpu_stats.misses);
    CHECK(later.value()[0].image.pixels == cpu.value()[0].image.pixels);
    const AoDifference dl = ao_difference(later.value()[1].image, cpu.value()[1].image);
    CHECK(dl.mean < 0.0005);
    CHECK(dl.max <= 0.25);
}

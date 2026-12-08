// Tests for project files (.cruth): bit-exact round trips of every part of a
// session, forward compatibility, and robustness against truncated, damaged
// and hostile files.
// SPDX-License-Identifier: MIT
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

#include "cruth/cruth.h"
#include "cruth/document.hpp"
#include "cruth/primitives.hpp"
#include "cruth/half_edge.hpp"
#include "cruth/project.hpp"
#include "cruth/retopo.hpp"
#include "test.hpp"

using namespace cruth;

namespace {

template <typename T>
bool same_bits(const std::vector<T>& a, const std::vector<T>& b) {
    return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(T)) == 0);
}

// Is ok, printing the error otherwise.
template <typename T>
bool ok(const Result<T>& r) {
    if (!r) std::fprintf(stderr, "    error: %s\n", r.error().message.c_str());
    return r.is_ok();
}

bool same_topology(const Mesh& a, const Mesh& b) {
    return a.face_offsets() == b.face_offsets() && a.face_indices() == b.face_indices();
}

void stroke(Document& doc, BrushType type, Vec3 from, Vec3 to, float radius = 0.4f) {
    BrushSettings b;
    b.type = type;
    b.radius = radius;
    b.strength = 1.0f;
    doc.begin_stroke(b);
    for (int i = 0; i <= 8; ++i) doc.add_stroke_sample({from + (to - from) * (float(i) / 8), 1.0f});
    doc.end_stroke();
}

// A sculpt with every part a project keeps: three levels sculpted at two of
// them (the strokes at the current level not folded into the stack yet), a
// mask, base lock on, seams with stale UVs, two guide strokes, and a cage
// with Mirror X on and quad-pen taps pending in a chain.
struct Session {
    std::unique_ptr<Document> doc = std::make_unique<Document>(make_quad_sphere(2, 1.0f));
    std::vector<std::vector<Vec3>> guides{{{0, 1, 0}, {0.5f, 0.8f, 0.1f}}, {{1, 0, 0}, {0.9f, 0.1f, 0.3f}, {0.7f, 0.7f, 0}}};
    std::unique_ptr<RetopoMesh> cage;

    Session() {
        REQUIRE(doc->subdivide(2).is_ok());
        stroke(*doc, BrushType::Standard, {-0.3f, 0.95f, 0}, {0.3f, 0.95f, 0});
        doc->tap_seam({0.7f, 0.7f, 0}, false);
        doc->tap_seam({0, 0.7f, 0.7f}, false);
        UnwrapOptions o;
        o.resolution = 256;
        REQUIRE(doc->unwrap(o).is_ok());
        doc->tap_seam({-0.7f, 0, 0.7f}, false);  // UVs stale
        REQUIRE(doc->set_level(1).is_ok());
        doc->set_base_locked(true);
        stroke(*doc, BrushType::Clay, {0.95f, -0.3f, 0}, {0.95f, 0.3f, 0});
        stroke(*doc, BrushType::Mask, {0, 0, 1}, {0, 0.4f, 0.9f});

        cage = std::make_unique<RetopoMesh>(doc->sculpt_reference());
        for (Vec3 p : {Vec3{0.2f, 0.2f, 1}, Vec3{0.5f, 0.2f, 0.9f}, Vec3{0.5f, 0.5f, 0.8f}, Vec3{0.2f, 0.5f, 0.9f},
                       Vec3{0.2f, 0.8f, 0.6f}}) {
            REQUIRE(cage->quad_pen_tap(p).is_ok());
        }
        cage->mirror_x = true;
        cage->mirror_tolerance = 0.02f;
        // The level-1 strokes are still unfolded so capture() carries them as pending.
        stroke(*doc, BrushType::Inflate, {0.6f, 0.6f, 0.5f}, {0.6f, 0.4f, 0.7f});
    }

    ProjectSnapshot snapshot() const { return {doc->capture(), guides, cage->state()}; }
};

Result<ProjectSnapshot> round_trip(const ProjectSnapshot& s) { return decode_project(encode_project(s)); }

// Offsets of every chunk (its tag) in an encoded project.
std::vector<std::size_t> chunk_offsets(const std::string& bytes) {
    std::vector<std::size_t> out;
    std::size_t at = 16;
    while (at + 16 <= bytes.size()) {
        out.push_back(at);
        std::uint64_t length = 0;
        std::memcpy(&length, bytes.data() + at + 8, 8);
        at += 16 + std::size_t(length) + 4;
    }
    return out;
}

std::uint32_t crc32_bytes(const char* data, std::size_t n) {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < n; ++i) {
        crc ^= std::uint8_t(data[i]);
        for (int k = 0; k < 8; ++k) crc = (crc & 1) ? 0xEDB88320u ^ (crc >> 1) : crc >> 1;
    }
    return ~crc;
}

// Recomputes every chunk's checksum, as a hostile file would carry valid ones.
void fix_checksums(std::string& bytes) {
    for (std::size_t at : chunk_offsets(bytes)) {
        std::uint64_t length = 0;
        std::memcpy(&length, bytes.data() + at + 8, 8);
        if (at + 16 + length + 4 > bytes.size()) return;
        // The checksum covers tag, flags, length and payload.
        const std::uint32_t crc = crc32_bytes(bytes.data() + at, 16 + std::size_t(length));
        std::memcpy(bytes.data() + at + 16 + length, &crc, 4);
    }
}

std::string make_chunk(const char tag[4], std::uint32_t flags, const std::string& payload) {
    std::string c(tag, 4);
    c.append(reinterpret_cast<const char*>(&flags), 4);
    const std::uint64_t length = payload.size();
    c.append(reinterpret_cast<const char*>(&length), 8);
    c += payload;
    const std::uint32_t crc = crc32_bytes(c.data(), c.size());
    c.append(reinterpret_cast<const char*>(&crc), 4);
    return c;
}

std::string insert_chunk(const std::string& bytes, const char tag[4], std::uint32_t flags, const std::string& payload) {
    const std::size_t end = chunk_offsets(bytes).back();  // before END
    return bytes.substr(0, end) + make_chunk(tag, flags, payload) + bytes.substr(end);
}

std::string u32s(std::initializer_list<std::uint32_t> values) {
    std::string out;
    for (std::uint32_t v : values) out.append(reinterpret_cast<const char*>(&v), 4);
    return out;
}

std::string floats(std::initializer_list<float> values) {
    std::string out;
    for (float v : values) out.append(reinterpret_cast<const char*>(&v), 4);
    return out;
}

// A minimal file from hand-made META, BASE and LEVL 0 payloads.
std::string hand_made(const std::string& base, const std::string& level0) {
    std::string out("CRUTHPRJ", 8);
    out += std::string("\0\0\1\0\0\0\0\0", 8);
    out += make_chunk("META", 0, u32s({1, 0, 0, 0}));
    out += make_chunk("BASE", 0, base);
    out += make_chunk("LEVL", 0, u32s({0}) + level0);
    out += make_chunk("END ", 0, "");
    return out;
}

// A decoded project must also make a document (or say why not): never crash.
void open_fully(const Result<ProjectSnapshot>& p) {
    if (!p) return;
    auto doc = Document::from_capture(p.value().document);
    if (doc && p.value().cage && check_retopo_state(*p.value().cage)) {
        RetopoMesh cage(doc.value()->sculpt_reference(), *p.value().cage);
        (void)cage.stats();
    }
}

std::string small_project() {
    Document doc(make_cube(1.0f));
    CHECK(doc.subdivide(1).is_ok());
    stroke(doc, BrushType::Mask, {0, 0, 0.5f}, {0.2f, 0, 0.5f}, 0.5f);
    doc.tap_seam({0.5f, 0.5f, 0}, false);
    UnwrapOptions o;
    o.resolution = 64;
    CHECK(doc.unwrap(o).is_ok());
    RetopoMesh cage(doc.sculpt_reference());
    CHECK(cage.add_quad({Vec3{0.1f, 0.1f, 0.5f}, Vec3{0.3f, 0.1f, 0.5f}, Vec3{0.3f, 0.3f, 0.5f}, Vec3{0.1f, 0.3f, 0.5f}})
                .is_ok());
    return encode_project({doc.capture(), {{{0, 0.5f, 0}, {0.2f, 0.5f, 0}}}, cage.state()});
}

}  // namespace

TEST(project_round_trip_is_bit_exact) {
    Session s;
    const ProjectSnapshot saved = s.snapshot();
    REQUIRE(!saved.document.pending.empty());  // the unfolded strokes are part of the test
    REQUIRE(!saved.document.mask.empty());
    const std::string bytes = encode_project(saved);
    auto loaded = decode_project(bytes);
    REQUIRE(ok(loaded));
    auto made = Document::from_capture(loaded.value().document);
    REQUIRE(made.is_ok());
    Document& doc = *made.value();
    Document& orig = *s.doc;

    CHECK_EQ(doc.level_count(), 3);
    CHECK_EQ(doc.level(), 1);
    CHECK(doc.base_locked());
    CHECK(!doc.can_undo());
    CHECK(same_bits(doc.mesh().positions, orig.mesh().positions));
    CHECK(same_bits(doc.mask(), orig.mask()));
    // Fold the original's strokes the way editing does, and compare every level.
    (void)orig.base_mesh();
    const Document::Capture a = orig.capture(), b = doc.capture();
    REQUIRE(a.pending.empty() && b.pending.empty());
    for (int k = 0; k < 3; ++k) {
        CHECK(same_bits(a.stack->level(k).positions, b.stack->level(k).positions));
        CHECK(same_topology(a.stack->level(k), b.stack->level(k)));
    }

    CHECK(doc.seams() == orig.seams());
    CHECK_EQ(doc.seams().size(), std::size_t(3));
    CHECK(doc.uv_stale() && orig.uv_stale());
    REQUIRE(doc.base_uv() && orig.base_uv());
    CHECK(same_bits(doc.base_uv()->uvs, orig.base_uv()->uvs));
    CHECK(doc.base_uv()->corner_uv == orig.base_uv()->corner_uv);
    CHECK(doc.base_uv()->face_chart == orig.base_uv()->face_chart);
    CHECK_EQ(doc.base_uv()->chart_count, orig.base_uv()->chart_count);
    CHECK_EQ(doc.base_uv()->tiles, orig.base_uv()->tiles);
    CHECK_EQ(doc.unwrap_stats().charts, orig.unwrap_stats().charts);
    CHECK_EQ(doc.unwrap_stats().texels_per_unit, orig.unwrap_stats().texels_per_unit);
    CHECK(same_bits(doc.unwrap_stats().tile_utilisation, orig.unwrap_stats().tile_utilisation));

    REQUIRE(loaded.value().guides.size() == 2);
    for (std::size_t i = 0; i < 2; ++i) CHECK(same_bits(loaded.value().guides[i], s.guides[i]));

    REQUIRE(loaded.value().cage.has_value());
    const RetopoState& c = *loaded.value().cage;
    const RetopoState want = s.cage->state();
    CHECK(same_bits(c.mesh.positions, want.mesh.positions));
    CHECK(same_topology(c.mesh, want.mesh));
    CHECK(c.last_contour == want.last_contour);
    CHECK(same_bits(c.pen_positions, want.pen_positions));
    CHECK(c.pen_vertices == want.pen_vertices);
    CHECK_EQ(c.pen_fixed, std::size_t(2));
    CHECK(c.mirror_x);
    CHECK_EQ(c.mirror_tolerance, 0.02f);
    CHECK_EQ(c.weld_radius, want.weld_radius);
    RetopoMesh reopened(doc.sculpt_reference(), c);
    CHECK_EQ(reopened.stats().quads, s.cage->stats().quads);
    CHECK_EQ(reopened.quad_pen_pending().size(), std::size_t(3));
    CHECK(!reopened.can_undo());

    // Saving the loaded document again writes the same bytes.
    CHECK(encode_project({doc.capture(), loaded.value().guides, loaded.value().cage}) == bytes);
}

TEST(project_round_trip_without_mask_uvs_guides_or_cage) {
    Document orig(make_quad_sphere(2, 1.0f));
    auto loaded = round_trip({orig.capture(), {}, {}});
    REQUIRE(ok(loaded));
    CHECK(!loaded.value().document.uv);
    CHECK(loaded.value().document.mask.empty());
    CHECK(loaded.value().guides.empty());
    CHECK(!loaded.value().cage);
    auto doc = Document::from_capture(loaded.value().document);
    REQUIRE(doc.is_ok());
    CHECK_EQ(doc.value()->level_count(), 1);
    CHECK(doc.value()->seams().empty());
    CHECK(!doc.value()->base_uv());
    CHECK(same_bits(doc.value()->mesh().positions, orig.mesh().positions));
    CHECK(same_topology(doc.value()->mesh(), orig.mesh()));
    CHECK_EQ(doc.value()->mask().size(), orig.mesh().vertex_count());
}

TEST(project_capture_shares_the_stack_and_edits_copy_it) {
    Document doc(make_quad_sphere(2, 1.0f));
    REQUIRE(doc.subdivide(2).is_ok());
    const Document::Capture c = doc.capture();
    CHECK(c.pending.empty());
    const std::vector<Vec3> before = c.stack->level(2).positions;
    stroke(doc, BrushType::Standard, {-0.3f, 0.95f, 0}, {0.3f, 0.95f, 0});
    (void)doc.base_mesh();  // folds the stroke into the stack
    CHECK(same_bits(c.stack->level(2).positions, before));  // the capture did not change
    CHECK(doc.capture().stack != c.stack);
}

TEST(project_skips_unknown_chunks_and_refuses_newer_formats) {
    const std::string bytes = small_project();
    REQUIRE(ok(decode_project(bytes)));
    CHECK(decode_project(insert_chunk(bytes, "XTRA", 0, "from a newer minor version")).is_ok());
    auto required = decode_project(insert_chunk(bytes, "XTRA", 1, "must be understood"));
    CHECK(!required.is_ok() && required.error().code == ErrorCode::UnsupportedFormat);

    std::string newer = bytes;
    newer[8] = 1;  // major version 1
    auto refused = decode_project(newer);
    REQUIRE(!refused.is_ok());
    CHECK(refused.error().code == ErrorCode::UnsupportedFormat);
    CHECK(refused.error().message.find("newer Cruth") != std::string::npos);
    std::string minor = bytes;
    minor[10] = 9;  // a newer minor version still opens
    CHECK(decode_project(minor).is_ok());
    CHECK(!decode_project("OBJ file").is_ok());
}

TEST(project_every_truncation_is_an_error) {
    const std::string bytes = small_project();
    std::size_t accepted = 0;
    for (std::size_t n = 0; n < bytes.size(); ++n) {
        auto p = decode_project(std::string_view(bytes).substr(0, n));
        if (p) ++accepted;
    }
    CHECK_EQ(accepted, std::size_t(0));
}

TEST(project_damaged_bytes_are_detected) {
    const std::string bytes = small_project();
    const auto chunks = chunk_offsets(bytes);
    // A changed position inside a level fails its checksum.
    std::string flipped = bytes;
    flipped[chunks[2] + 16 + 8 + 5] ^= 0x10;  // first LEVL chunk: past its level and count
    auto damaged = decode_project(flipped);
    CHECK(!damaged.is_ok() && damaged.error().message.find("checksum") != std::string::npos);

    // A damaged tag no longer passes as an unknown chunk to skip: the checksum covers it.
    for (std::size_t i = 0; i < chunks.size(); ++i) {
        std::string c = bytes;
        c[chunks[i]] ^= 0x01;
        CHECK(!decode_project(c).is_ok());
    }

    // Every single-byte corruption is refused, except in the header's minor
    // version and reserved word (bytes 10..15), which a reader does not depend on.
    std::size_t loaded = 0;
    for (std::size_t at = 0; at < bytes.size(); ++at) {
        if (at >= 10 && at < 16) continue;
        for (int bits : {0x01, 0x80, 0xFF}) {
            std::string c = bytes;
            c[at] ^= char(bits);
            auto p = decode_project(c);
            if (p) {
                ++loaded;
                std::fprintf(stderr, "    byte %zu ^ 0x%02x loaded\n", at, bits);
            }
        }
    }
    CHECK_EQ(loaded, 0u);
}

TEST(project_hostile_bytes_with_valid_checksums_never_crash) {
    // Corruptions with the checksums recomputed reach the validators: counts,
    // indices, NaNs, sizes. Each must be refused or give a usable document.
    const std::string bytes = small_project();
    std::uint32_t seed = 777;
    auto next = [&] { return seed = seed * 1664525u + 1013904223u; };
    const float nan = std::numeric_limits<float>::quiet_NaN();
    for (int i = 0; i < 400; ++i) {
        std::string c = bytes;
        const std::size_t at = 16 + next() % (c.size() - 16);
        switch (next() % 4) {
            case 0: c[at] ^= char(1 + next() % 255); break;
            case 1: c[at] = char(0xFF); break;  // big counts and kInvalidIndex
            case 2: if (at + 4 <= c.size()) std::memcpy(c.data() + at, &nan, 4); break;
            default: if (at + 4 <= c.size()) { const std::uint32_t big = 0x7FFFFFF0u; std::memcpy(c.data() + at, &big, 4); } break;
        }
        fix_checksums(c);
        open_fully(decode_project(c));
    }
    // Targeted: a NaN level position and an out-of-range face index are refused.
    const auto chunks = chunk_offsets(bytes);
    std::string bad = bytes;
    std::memcpy(bad.data() + chunks[2] + 16 + 8, &nan, 4);
    fix_checksums(bad);
    CHECK(!decode_project(bad).is_ok());
    bad = bytes;
    const std::uint32_t far = 1000000;
    std::memcpy(bad.data() + chunks[1] + 16 + 12 + 6 * 4, &far, 4);  // BASE: first face index
    fix_checksums(bad);
    CHECK(!decode_project(bad).is_ok());
}

TEST(project_refuses_uvs_outside_their_tiles) {
    // Bake allocates a texture per tile, and tiles follow u: a UV shifted by a
    // million (or a huge tile count) must be refused at load, quickly.
    auto loaded = decode_project(small_project());
    REQUIRE(loaded.is_ok());
    const ProjectSnapshot good = loaded.value();
    auto with_uv = [&](auto&& change) {
        ProjectSnapshot s = good;
        Document::UvState uv = *s.document.uv;
        change(*uv.uv);
        s.document.uv = std::make_shared<const Document::UvState>(std::move(uv));
        return decode_project(encode_project(s));
    };
    CHECK(with_uv([](UVSet&) {}).is_ok());
    for (float shift : {1e6f, 1e30f, -1.0f}) {
        auto r = with_uv([&](UVSet& uv) { uv.uvs[0].x += shift; });
        CHECK(!r.is_ok() && r.error().message.find("outside its tiles") != std::string::npos);
    }
    auto high_v = with_uv([](UVSet& uv) { uv.uvs[0].y = 1.5f; });
    CHECK(!high_v.is_ok());
    for (int tiles : {0, kMaxUvTiles + 1, 1000}) {
        auto r = with_uv([&](UVSet& uv) { uv.tiles = tiles; });
        CHECK(!r.is_ok() && r.error().message.find("tile count") != std::string::npos);
    }
}

TEST(project_refuses_mask_values_outside_0_to_1) {
    auto loaded = decode_project(small_project());
    REQUIRE(loaded.is_ok());
    REQUIRE(!loaded.value().document.mask.empty());
    for (float bad : {1.5f, -0.25f, std::numeric_limits<float>::quiet_NaN()}) {
        ProjectSnapshot s = loaded.value();
        s.document.mask[0] = bad;
        auto r = decode_project(encode_project(s));
        CHECK(!r.is_ok() && r.error().message.find("mask") != std::string::npos);
    }
}

TEST(project_refuses_a_base_with_no_faces) {
    // Three vertices and no faces would open as a blank sculpt.
    const std::string level0 = u32s({3}) + floats({0, 0, 0, 1, 0, 0, 0, 1, 0});
    auto empty = decode_project(hand_made(u32s({3, 0, 0}), level0));
    CHECK(!empty.is_ok() && empty.error().message.find("no faces") != std::string::npos);
    auto nothing = decode_project(hand_made(u32s({0, 0, 0}), u32s({0})));
    CHECK(!nothing.is_ok());
    // The same file with one triangle opens: the hand-made layout is right.
    CHECK(ok(decode_project(hand_made(u32s({3, 1, 3, 3, 0, 1, 2}), level0))));
}

TEST(project_base_vertex_count_is_not_trusted_before_it_is_checked) {
    // A huge BASE vertex count with a real triangle must give an error, not
    // reserve tens of gigabytes (bad_alloc on an iPad) before the count is checked.
    const std::string level0 = u32s({3}) + floats({0, 0, 0, 1, 0, 0, 0, 1, 0});
    auto r = decode_project(hand_made(u32s({0xFFFFFFF0u, 1, 3, 3, 0, 1, 2}), level0));
    CHECK(!r.is_ok() && r.error().message.find("vertex counts differ") != std::string::npos);
}

TEST(project_files_save_atomically_and_load_through_the_c_api) {
    const auto dir = std::filesystem::temp_directory_path() / "cruth_project_test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const std::string path = (dir / "session.cruth").string();

    CruthDocument* doc = nullptr;
    REQUIRE(cruth_document_create_sphere(2, 1.0f, &doc) == CRUTH_OK);
    REQUIRE(cruth_document_subdivide(doc, 1) == CRUTH_OK);
    CruthRetopo* retopo = nullptr;
    REQUIRE(cruth_retopo_begin(doc, &retopo) == CRUTH_OK);
    const CruthVec3 corners[4] = {{0.2f, 0.2f, 1}, {0.5f, 0.2f, 0.9f}, {0.5f, 0.5f, 0.8f}, {0.2f, 0.5f, 0.9f}};
    REQUIRE(cruth_retopo_add_quad(retopo, corners) == CRUTH_OK);
    cruth_retopo_set_mirror_x(retopo, true, 0);
    cruth_document_set_base_locked(doc, true);
    const CruthVec3 points[5] = {{0, 1, 0}, {0.1f, 0.9f, 0}, {1, 0, 0}, {0.9f, 0.1f, 0}, {0.8f, 0.2f, 0}};
    const uint32_t sizes[2] = {2, 3};

    CruthProject* project = nullptr;
    CHECK(cruth_project_capture(nullptr, nullptr, nullptr, 0, nullptr, &project) == CRUTH_ERROR_INVALID_ARGUMENT);
    CHECK(cruth_project_capture(doc, nullptr, nullptr, 2, nullptr, &project) == CRUTH_ERROR_INVALID_ARGUMENT);
    REQUIRE(cruth_project_capture(doc, points, sizes, 2, retopo, &project) == CRUTH_OK);
    REQUIRE(cruth_project_save(project, path.c_str()) == CRUTH_OK);
    REQUIRE(cruth_project_save(project, path.c_str()) == CRUTH_OK);  // replaces the file
    cruth_project_destroy(project);
    std::size_t files = 0;
    for ([[maybe_unused]] const auto& e : std::filesystem::directory_iterator(dir)) ++files;
    CHECK_EQ(files, std::size_t(1));  // no temp file left behind

    CruthProject* loaded = nullptr;
    REQUIRE(cruth_project_load(path.c_str(), &loaded) == CRUTH_OK);
    CHECK_EQ(cruth_project_level_count(loaded), 2);
    CHECK_EQ(cruth_project_level(loaded), 1);
    CHECK_EQ(cruth_project_guide_stroke_count(loaded), 2u);
    REQUIRE(cruth_project_guide_point_count(loaded) == 5);
    CruthVec3 got[5];
    uint32_t got_sizes[2];
    CHECK(cruth_project_copy_guides(loaded, got, 4, got_sizes, 2) == CRUTH_ERROR_INVALID_ARGUMENT);
    REQUIRE(cruth_project_copy_guides(loaded, got, 5, got_sizes, 2) == CRUTH_OK);
    CHECK(got_sizes[0] == 2 && got_sizes[1] == 3);
    CHECK(got[4].x == 0.8f && got[4].y == 0.2f);
    CruthDocument* reopened = nullptr;
    REQUIRE(cruth_project_make_document(loaded, &reopened) == CRUTH_OK);
    CHECK_EQ(cruth_document_level_count(reopened), 2);
    CHECK(!cruth_can_undo(reopened));
    CHECK(cruth_document_base_locked(reopened));
    REQUIRE(cruth_project_has_retopo(loaded));
    CruthRetopo* cage = nullptr;
    REQUIRE(cruth_project_make_retopo(loaded, reopened, &cage) == CRUTH_OK);
    CHECK_EQ(cruth_retopo_stats(cage).quads, cruth_retopo_stats(retopo).quads);
    CHECK(cruth_retopo_mirror_x(cage));
    cruth_retopo_destroy(cage);
    cruth_document_destroy(reopened);
    cruth_project_destroy(loaded);

    // cruth_document_load opens a project as its document.
    CruthDocument* plain = nullptr;
    REQUIRE(cruth_document_load(path.c_str(), &plain) == CRUTH_OK);
    CHECK_EQ(cruth_document_level_count(plain), 2);
    cruth_document_destroy(plain);

    // A damaged file is a parse error, not a crash.
    {
        std::FILE* f = std::fopen(path.c_str(), "r+b");
        REQUIRE(f);
        std::fseek(f, 40, SEEK_SET);
        std::fputc(0x5A, f);
        std::fclose(f);
    }
    CruthProject* broken = nullptr;
    CHECK(cruth_project_load(path.c_str(), &broken) == CRUTH_ERROR_PARSE);
    CHECK(!broken);
    CHECK(std::string(cruth_last_error()).find("project file") != std::string::npos);
    CHECK(cruth_project_load((dir / "missing.cruth").string().c_str(), &broken) == CRUTH_ERROR_IO);
    CHECK(cruth_project_make_document(nullptr, &plain) == CRUTH_ERROR_INVALID_ARGUMENT);
    CHECK(cruth_project_guide_stroke_count(nullptr) == 0);
    cruth_project_destroy(nullptr);

    cruth_retopo_destroy(retopo);
    cruth_document_destroy(doc);
    std::filesystem::remove_all(dir);
}

namespace {

// What a dense (format 0.1) file would spend on these levels: one LEVL chunk each.
std::size_t dense_level_bytes(const MultiresStack& st) {
    std::size_t total = 0;
    for (int k = 0; k < st.level_count(); ++k) total += 16 + 8 + st.level(k).vertex_count() * sizeof(Vec3) + 4;
    return total;
}

bool same_stack(const MultiresStack& a, const MultiresStack& b) {
    if (a.level_count() != b.level_count()) return false;
    for (int k = 0; k < a.level_count(); ++k) {
        if (!same_bits(a.level(k).positions, b.level(k).positions) || !same_topology(a.level(k), b.level(k))) return false;
    }
    return true;
}

std::string read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

}  // namespace

TEST(project_sparse_levels_round_trip_bit_exact_and_small) {
    Document doc(make_quad_sphere(2, 1.0f));
    REQUIRE(doc.subdivide(3).is_ok());
    stroke(doc, BrushType::Standard, {-0.1f, 0.99f, 0}, {0.1f, 0.99f, 0}, 0.15f);  // a local edit at the top level
    const ProjectSnapshot saved{doc.capture(), {}, {}};
    const auto stack = Document::folded_stack(saved.document);
    const std::string bytes = encode_project(saved);
    std::uint16_t minor = 0;
    std::memcpy(&minor, bytes.data() + 10, 2);
    CHECK_EQ(minor, kProjectFormatMinor);

    auto storage = project_level_storage(bytes);
    REQUIRE(ok(storage) && storage.value().size() == 4);
    for (int k = 0; k < 4; ++k) {
        const ProjectLevelStorage& s = storage.value()[std::size_t(k)];
        CHECK_EQ(s.vertices, std::uint32_t(stack->level(k).vertex_count()));
        CHECK(s.sparse == (k > 0));  // level 0 is always dense
    }
    const ProjectLevelStorage& top = storage.value()[3];
    CHECK(top.stored > 0 && top.stored * 10 < top.vertices);
    CHECK(bytes.size() * 4 < dense_level_bytes(*stack));

    auto loaded = decode_project(bytes);
    REQUIRE(ok(loaded));
    CHECK(same_stack(*stack, *loaded.value().document.stack));
    CHECK(encode_project({loaded.value().document, {}, {}}) == bytes);
}

TEST(project_levels_stay_sparse_after_an_edit_at_a_lower_level) {
    // Detail at the top, then a reshape at level 0 on the far side: the finer
    // levels follow in tangent space, and what was never displaced is still
    // exactly the subdivision, so it is not stored.
    Document doc(make_quad_sphere(2, 1.0f));
    REQUIRE(doc.subdivide(3).is_ok());
    stroke(doc, BrushType::Standard, {-0.1f, 0.99f, 0}, {0.1f, 0.99f, 0}, 0.15f);
    REQUIRE(doc.set_level(0).is_ok());
    stroke(doc, BrushType::Standard, {-0.2f, -0.99f, 0}, {0.2f, -0.99f, 0}, 0.6f);
    const ProjectSnapshot saved{doc.capture(), {}, {}};
    const auto stack = Document::folded_stack(saved.document);
    const std::string bytes = encode_project(saved);

    auto storage = project_level_storage(bytes);
    REQUIRE(ok(storage) && storage.value().size() == 4);
    const ProjectLevelStorage& top = storage.value()[3];
    CHECK(top.sparse && top.stored > 0 && top.stored * 10 < top.vertices);

    auto loaded = decode_project(bytes);
    REQUIRE(ok(loaded));
    CHECK(same_stack(*stack, *loaded.value().document.stack));
}

TEST(project_level_with_every_vertex_moved_is_written_dense) {
    Document doc(make_quad_sphere(2, 1.0f));
    REQUIRE(doc.subdivide(2).is_ok());
    MultiresStack moved = *doc.capture().stack;
    std::vector<Vec3> p = moved.level(2).positions;
    for (Vec3& v : p) v = v * 1.01f;
    moved.restore_positions(2, p);
    Document::Capture c = doc.capture();
    c.stack = Document::share_stack(std::move(moved));
    const std::string bytes = encode_project({c, {}, {}});

    auto storage = project_level_storage(bytes);
    REQUIRE(ok(storage) && storage.value().size() == 3);
    CHECK(storage.value()[1].sparse && storage.value()[1].stored == 0);  // untouched: nothing stored
    CHECK(!storage.value()[2].sparse && storage.value()[2].stored == storage.value()[2].vertices);
    // The top level is the format 0.1 LEVL chunk: flags 0, level, count, every position.
    bool found = false;
    for (std::size_t at : chunk_offsets(bytes)) {
        std::uint32_t flags = 0, k = 0;
        std::uint64_t length = 0;
        std::memcpy(&flags, bytes.data() + at + 4, 4);
        std::memcpy(&length, bytes.data() + at + 8, 8);
        std::memcpy(&k, bytes.data() + at + 16, 4);
        if (std::memcmp(bytes.data() + at, "LEVL", 4) == 0 && k == 2) {
            found = flags == 0 && length == 8 + p.size() * sizeof(Vec3);
        }
    }
    CHECK(found);
    CHECK(bytes.size() <= dense_level_bytes(*c.stack) + 16 + 1024);  // no larger than an all-dense file
    auto loaded = decode_project(bytes);
    REQUIRE(ok(loaded));
    CHECK(same_stack(*c.stack, *loaded.value().document.stack));
}

TEST(project_format_0_1_file_still_loads_bit_exactly) {
    // tests/data/project_minor1.cruth was written by format 0.1, before sparse
    // levels: a cube, two levels added, sculpted at levels 2 and 1.
    const std::string bytes = read_file(std::string(CRUTH_TEST_DATA_DIR) + "/project_minor1.cruth");
    REQUIRE(bytes.size() > 16);
    std::uint16_t minor = 0;
    std::memcpy(&minor, bytes.data() + 10, 2);
    CHECK_EQ(minor, std::uint16_t(1));
    auto loaded = decode_project(bytes);
    REQUIRE(ok(loaded));
    const MultiresStack& st = *loaded.value().document.stack;
    REQUIRE(st.level_count() == 3);
    int levels = 0;
    for (std::size_t at : chunk_offsets(bytes)) {
        if (std::memcmp(bytes.data() + at, "LEVL", 4) != 0) continue;
        std::uint32_t k = 0, n = 0;
        std::memcpy(&k, bytes.data() + at + 16, 4);
        std::memcpy(&n, bytes.data() + at + 20, 4);
        REQUIRE(k < 3 && n == st.level(int(k)).vertex_count());
        CHECK(std::memcmp(bytes.data() + at + 24, st.level(int(k)).positions.data(), n * sizeof(Vec3)) == 0);
        ++levels;
    }
    CHECK_EQ(levels, 3);
    // Saved again, the top level's untouched vertices are left out, and it all comes back exactly.
    const std::string resaved = encode_project({loaded.value().document, {}, {}});
    CHECK(resaved.size() < bytes.size());
    auto again = decode_project(resaved);
    REQUIRE(ok(again));
    CHECK(same_stack(st, *again.value().document.stack));
}

// A sparse level with no runs is a few bytes whatever its size, so a small file
// can claim levels of billions of vertices: refused before anything is built.
TEST(project_refuses_levels_too_large_to_hold) {
    Document doc(make_quad_sphere(6, 1.0f));  // 24,576 faces
    REQUIRE(doc.subdivide(1).is_ok());
    std::string bytes = encode_project({doc.capture(), {}, {}});
    REQUIRE(ok(decode_project(bytes)));

    // Claim 8 levels: each further one as an empty SLVL with the vertex count its topology needs.
    const Mesh& base = doc.capture().stack->level(0);
    auto he = HalfEdgeMesh::build(base);
    REQUIRE(he.is_ok());
    std::uint64_t v = base.vertex_count(), f = base.face_count(), e = he.value().edge_count(), c = base.corner_count();
    for (std::uint32_t k = 1; k < 8; ++k) {
        const std::uint64_t next_v = v + f + e, next_e = 2 * e + c, next_f = c;
        v = next_v, e = next_e, f = next_f, c = 4 * next_f;
        REQUIRE(v <= 0xFFFFFFFFu);
        if (k >= 2) bytes = insert_chunk(bytes, "SLVL", 1, u32s({k, std::uint32_t(v), 0}));
    }
    for (std::size_t at : chunk_offsets(bytes)) {
        if (std::memcmp(bytes.data() + at, "META", 4) != 0) continue;
        const std::uint32_t levels = 8;
        std::memcpy(bytes.data() + at + 16, &levels, 4);
    }
    fix_checksums(bytes);
    CHECK(bytes.size() < (std::size_t(4) << 20));  // a few MB on disk, 536M vertices claimed
    auto r = decode_project(bytes);
    REQUIRE(!r.is_ok());
    CHECK(r.error().message.find("larger than a project can hold") != std::string::npos);
}

TEST(project_refuses_bad_sparse_levels) {
    // A cube with one untouched level: level 1 (26 vertices) is an SLVL with no runs.
    Document doc(make_cube(1.0f));
    REQUIRE(doc.subdivide(1).is_ok());
    const std::string bytes = encode_project({doc.capture(), {}, {}});
    const MultiresStack& want = *doc.capture().stack;
    std::size_t slvl = 0, slvl_end = 0;
    for (std::size_t at : chunk_offsets(bytes)) {
        if (std::memcmp(bytes.data() + at, "SLVL", 4) != 0) continue;
        std::uint64_t length = 0;
        std::memcpy(&length, bytes.data() + at + 8, 8);
        slvl = at;
        slvl_end = at + 16 + std::size_t(length) + 4;
    }
    REQUIRE(slvl > 0);
    auto with_level1 = [&](const std::string& payload) {
        return decode_project(bytes.substr(0, slvl) + make_chunk("SLVL", 1, payload) + bytes.substr(slvl_end));
    };
    auto refused = [&](const std::string& payload, const char* why) {
        auto r = with_level1(payload);
        const bool ok_refusal = !r.is_ok() && r.error().message.find(why) != std::string::npos;
        if (!ok_refusal) std::fprintf(stderr, "    expected '%s', got: %s\n", why, r ? "loaded" : r.error().message.c_str());
        return ok_refusal;
    };

    // A well-formed run overwrites exactly its vertices; the rest stay the subdivision.
    auto good = with_level1(u32s({1, 26, 1, 5, 2}) + floats({1, 2, 3, 4, 5, 6}));
    REQUIRE(ok(good));
    std::vector<Vec3> expect = want.level(1).positions;
    expect[5] = {1, 2, 3};
    expect[6] = {4, 5, 6};
    CHECK(same_bits(good.value().document.stack->level(1).positions, expect));

    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    CHECK(refused(u32s({1, 26, 3, 0, 1}), "run table is cut short"));
    CHECK(refused(u32s({1, 26, 0xFFFFFFFFu}), "run table is cut short"));
    CHECK(refused(u32s({1, 26, 1, 25, 2}) + floats({0, 0, 0, 0, 0, 0}), "beyond its vertex count"));
    CHECK(refused(u32s({1, 26, 1, 0xFFFFFFF0u, 0x20}), "beyond its vertex count"));
    CHECK(refused(u32s({1, 26, 2, 0, 3, 2, 2}) + floats({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}), "overlap"));
    CHECK(refused(u32s({1, 26, 2, 5, 1, 2, 1}) + floats({0, 0, 0, 0, 0, 0}), "out of order"));
    CHECK(refused(u32s({1, 26, 1, 3, 0}), "empty run"));
    CHECK(refused(u32s({1, 26, 1, 5, 1}) + floats({0, nan, 0}), "not finite"));
    CHECK(refused(u32s({1, 26, 1, 5, 1}) + floats({inf, 0, 0}), "not finite"));
    CHECK(refused(u32s({1, 26, 1, 0, 4}) + floats({0, 0, 0, 0, 0, 0, 0, 0, 0}), "stored positions are cut short"));
    CHECK(refused(u32s({1, 26, 1, 0, 26}), "stored positions are cut short"));
    CHECK(refused(u32s({1, 25, 0}), "has 25 vertices"));
    CHECK(refused(u32s({1}), "SLVL is cut short"));
    // Level 0 is always dense, and a level is stored once.
    auto base = decode_project(insert_chunk(bytes, "SLVL", 1, u32s({0, 8, 0})));
    CHECK(!base.is_ok() && base.error().message.find("level 0") != std::string::npos);
    auto twice = decode_project(insert_chunk(bytes, "LEVL", 0, u32s({1, 0})));
    CHECK(!twice.is_ok() && twice.error().message.find("appears twice") != std::string::npos);
}

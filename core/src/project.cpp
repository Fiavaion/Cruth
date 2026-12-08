// SPDX-License-Identifier: MIT
#include "cruth/project.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>

#include "cruth/half_edge.hpp"
#include "cruth/subdivide.hpp"

#if defined(__unix__) || defined(__APPLE__)
#include <unistd.h>
#endif

namespace cruth {

static_assert(std::endian::native == std::endian::little, "project files are written in host byte order");
static_assert(sizeof(Vec3) == 12 && sizeof(Vec2) == 8, "positions are written as packed floats");

namespace {

constexpr char kMagic[8] = {'C', 'R', 'U', 'T', 'H', 'P', 'R', 'J'};
constexpr std::size_t kHeaderBytes = 16;
constexpr std::size_t kChunkHeaderBytes = 16;  // tag, flags, u64 length
constexpr std::uint32_t kChunkRequired = 1;    // a reader that does not know the tag must refuse the file
constexpr std::uint64_t kMaxFileBytes = std::uint64_t(2) << 30;

using Tag = std::array<char, 4>;
constexpr Tag kMeta{'M', 'E', 'T', 'A'}, kBase{'B', 'A', 'S', 'E'}, kLevel{'L', 'E', 'V', 'L'},
    kSparseLevel{'S', 'L', 'V', 'L'}, kMask{'M', 'A', 'S', 'K'}, kUv{'U', 'V', 'S', 'T'}, kGuides{'G', 'U', 'I', 'D'},
    kCage{'C', 'A', 'G', 'E'}, kEnd{'E', 'N', 'D', ' '};

// A run of consecutive vertices a sparse level stores: [first, first + count).
struct Run {
    std::uint32_t first = 0, count = 0;
};
static_assert(sizeof(Run) == 8, "runs are written as two packed u32");

// CRC-32 (IEEE, as zlib and PNG), slicing by 8: dense stacks run to tens of megabytes.
struct CrcTables {
    std::uint32_t t[8][256];
    CrcTables() {
        for (std::uint32_t n = 0; n < 256; ++n) {
            std::uint32_t c = n;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[0][n] = c;
        }
        for (std::uint32_t n = 0; n < 256; ++n) {
            for (int k = 1; k < 8; ++k) t[k][n] = (t[k - 1][n] >> 8) ^ t[0][t[k - 1][n] & 0xFF];
        }
    }
};

std::uint32_t crc32(std::string_view data) {
    static const CrcTables tables;
    const auto& t = tables.t;
    std::uint32_t crc = 0xFFFFFFFFu;
    const auto* p = reinterpret_cast<const unsigned char*>(data.data());
    std::size_t n = data.size();
    while (n >= 8) {
        std::uint32_t lo;
        std::memcpy(&lo, p, 4);
        lo ^= crc;
        crc = t[7][lo & 0xFF] ^ t[6][(lo >> 8) & 0xFF] ^ t[5][(lo >> 16) & 0xFF] ^ t[4][lo >> 24] ^ t[3][p[4]] ^
              t[2][p[5]] ^ t[1][p[6]] ^ t[0][p[7]];
        p += 8;
        n -= 8;
    }
    while (n--) crc = t[0][(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

bool finite(Vec3 p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); }

// ------------------------------------------------------------------ writing

class Writer {
public:
    explicit Writer(std::string& out) : out_(out) {}

    void u32(std::uint32_t v) { raw(&v, 4); }
    void u64(std::uint64_t v) { raw(&v, 8); }
    void i32(std::int32_t v) { raw(&v, 4); }
    void f32(float v) { raw(&v, 4); }
    template <typename T>
    void array(const std::vector<T>& v) {  // count, then the elements as they are in memory
        u32(static_cast<std::uint32_t>(v.size()));
        raw(v.data(), v.size() * sizeof(T));
    }
    void raw(const void* data, std::size_t bytes) {
        if (bytes) out_.append(static_cast<const char*>(data), bytes);
    }

private:
    std::string& out_;
};

// Appends a chunk whose payload `fill` writes, then its length and checksum. The
// checksum covers tag, flags and length too, so a damaged tag cannot turn a
// known chunk into an unknown one that is silently skipped.
template <typename Fill>
void chunk(std::string& out, const Tag& tag, Fill&& fill, std::uint32_t flags = 0) {
    const std::size_t chunk_at = out.size();
    out.append(tag.data(), 4);
    Writer w(out);
    w.u32(flags);
    const std::size_t length_at = out.size();
    w.u64(0);
    const std::size_t start = out.size();
    fill(w);
    const std::uint64_t length = out.size() - start;
    std::memcpy(out.data() + length_at, &length, 8);
    w.u32(crc32(std::string_view(out).substr(chunk_at)));
}

void write_topology(Writer& w, const Mesh& m) {
    w.u32(static_cast<std::uint32_t>(m.face_count()));
    w.u32(static_cast<std::uint32_t>(m.corner_count()));
    for (std::size_t f = 0; f < m.face_count(); ++f) w.u32(static_cast<std::uint32_t>(m.face_size(f)));
    w.raw(m.face_indices().data(), m.corner_count() * sizeof(Index));
}

// The vertices of `level` whose positions differ bitwise from `subdivided`
// (what the reader rebuilds), as maximal runs; nullopt when writing them
// sparse would not be smaller than writing the level dense.
std::optional<std::vector<Run>> sparse_runs(const std::vector<Vec3>& level, const std::vector<Vec3>& subdivided) {
    if (level.size() != subdivided.size()) return std::nullopt;
    const std::uint64_t dense_bytes = 8 + std::uint64_t(level.size()) * sizeof(Vec3);
    std::uint64_t sparse_bytes = 12;  // level, vertex count, run count
    std::vector<Run> runs;
    for (std::size_t i = 0; i < level.size(); ++i) {
        if (std::memcmp(&level[i], &subdivided[i], sizeof(Vec3)) == 0) continue;
        if (!runs.empty() && runs.back().first + runs.back().count == i) {
            ++runs.back().count;
        } else {
            runs.push_back({static_cast<std::uint32_t>(i), 1});
            sparse_bytes += sizeof(Run);
        }
        sparse_bytes += sizeof(Vec3);
        if (sparse_bytes >= dense_bytes) return std::nullopt;  // stop early: dense it is
    }
    return runs;
}

// ------------------------------------------------------------------ reading

Error parse_error(const std::string& what) { return Error{ErrorCode::Parse, "project file: " + what}; }

// Bounds-checked reads from one chunk's payload. Every count is checked
// against the bytes left before anything is allocated for it.
class Reader {
public:
    explicit Reader(std::string_view bytes) : bytes_(bytes) {}

    bool u32(std::uint32_t& v) { return raw(&v, 4); }
    bool u64(std::uint64_t& v) { return raw(&v, 8); }
    bool i32(std::int32_t& v) { return raw(&v, 4); }
    bool f32(float& v) { return raw(&v, 4); }
    bool raw(void* out, std::size_t bytes) {
        if (bytes > left()) return false;
        if (bytes) std::memcpy(out, bytes_.data() + at_, bytes);
        at_ += bytes;
        return true;
    }
    template <typename T>
    bool elements(std::vector<T>& v, std::uint64_t count) {
        if (count > left() / sizeof(T)) return false;
        v.resize(static_cast<std::size_t>(count));
        return raw(v.data(), v.size() * sizeof(T));
    }
    template <typename T>
    bool array(std::vector<T>& v) {
        std::uint32_t n = 0;
        return u32(n) && elements(v, n);
    }
    std::size_t left() const { return bytes_.size() - at_; }

private:
    std::string_view bytes_;
    std::size_t at_ = 0;
};

// Faces as written by write_topology, checked: >= 3 corners, sizes adding up,
// indices below `vertices`.
Result<Mesh> read_topology(Reader& r, std::size_t vertices, const char* what) {
    std::uint32_t faces = 0, corners = 0;
    if (!r.u32(faces) || !r.u32(corners)) return parse_error(std::string(what) + " is cut short");
    std::vector<std::uint32_t> sizes;
    std::vector<Index> indices;
    if (!r.elements(sizes, faces) || !r.elements(indices, corners)) return parse_error(std::string(what) + " is cut short");
    std::uint64_t total = 0;
    for (std::uint32_t s : sizes) {
        if (s < 3) return parse_error(std::string(what) + " has a face with fewer than 3 corners");
        total += s;
    }
    if (total != corners) return parse_error(std::string(what) + " face sizes do not add up");
    for (Index i : indices) {
        if (i >= vertices) return parse_error(std::string(what) + " face index out of range");
    }
    Mesh m;
    m.reserve(0, faces, corners);  // faces and corners are read already; `vertices` is unchecked, positions come later
    std::size_t at = 0;
    for (std::uint32_t s : sizes) {
        m.add_face(std::span<const Index>(indices.data() + at, s));
        at += s;
    }
    return m;
}

// One level as read: LEVL stores every vertex, SLVL only the runs that differ
// from the subdivision of the level below.
struct StoredLevel {
    bool present = false, sparse = false;
    std::uint32_t vertices = 0;   // the level's vertex count
    std::vector<Run> runs;        // sparse only
    std::vector<Vec3> positions;  // every vertex, or (sparse) the runs' vertices in order
};

struct Parsed {
    bool meta = false, base = false, mask = false, uv = false, guides = false, cage = false, end = false;
    std::uint32_t level_count = 0, level = 0, flags = 0;
    std::uint32_t base_vertices = 0;
    Mesh base_mesh;
    std::vector<StoredLevel> levels;
    std::vector<float> mask_values;
    Document::UvState uv_state;
    std::vector<std::vector<Vec3>> guide_strokes;
    RetopoState cage_state;
};

Status parse_meta(Reader& r, Parsed& p) {
    std::uint32_t reserved = 0;
    if (!r.u32(p.level_count) || !r.u32(p.level) || !r.u32(p.flags) || !r.u32(reserved)) return parse_error("META is cut short");
    if (p.level_count < 1 || p.level_count > std::uint32_t(MultiresStack::kMaxLevels)) {
        return parse_error("level count " + std::to_string(p.level_count) + " is out of range");
    }
    if (p.level >= p.level_count) return parse_error("current level out of range");
    p.levels.resize(p.level_count);
    return Status::ok();
}

Status parse_base(Reader& r, Parsed& p) {
    if (!r.u32(p.base_vertices)) return parse_error("BASE is cut short");
    auto m = read_topology(r, p.base_vertices, "BASE");
    if (!m) return m.error();
    p.base_mesh = std::move(m).value();
    return Status::ok();
}

Status parse_level(Reader& r, Parsed& p) {
    if (!p.meta) return parse_error("LEVL before META");
    std::uint32_t k = 0, n = 0;
    if (!r.u32(k) || !r.u32(n)) return parse_error("LEVL is cut short");
    if (k >= p.level_count) return parse_error("LEVL for a level beyond the level count");
    if (p.levels[k].present) return parse_error("level " + std::to_string(k) + " appears twice");
    StoredLevel& level = p.levels[k];
    if (!r.elements(level.positions, n)) return parse_error("level " + std::to_string(k) + " is cut short");
    for (Vec3 v : level.positions) {
        if (!finite(v)) return parse_error("level " + std::to_string(k) + " has a position that is not finite");
    }
    level.present = true;
    level.vertices = n;
    return Status::ok();
}

Status parse_sparse_level(Reader& r, Parsed& p) {
    if (!p.meta) return parse_error("SLVL before META");
    std::uint32_t k = 0, n = 0, run_count = 0;
    if (!r.u32(k) || !r.u32(n) || !r.u32(run_count)) return parse_error("SLVL is cut short");
    const std::string name = "level " + std::to_string(k);
    if (k == 0) return parse_error("level 0 is stored sparse; it must be stored in full");
    if (k >= p.level_count) return parse_error("SLVL for a level beyond the level count");
    if (p.levels[k].present) return parse_error(name + " appears twice");
    StoredLevel& level = p.levels[k];
    if (!r.elements(level.runs, run_count)) return parse_error(name + " run table is cut short");
    std::uint64_t end = 0, stored = 0;  // end of the previous run
    for (const Run& run : level.runs) {
        if (run.count == 0) return parse_error(name + " has an empty run");
        if (run.first < end) return parse_error(name + " runs overlap or are out of order");
        end = std::uint64_t(run.first) + run.count;
        if (end > n) return parse_error(name + " has a run beyond its vertex count");
        stored += run.count;
    }
    if (!r.elements(level.positions, stored)) return parse_error(name + " stored positions are cut short");
    for (Vec3 v : level.positions) {
        if (!finite(v)) return parse_error(name + " has a position that is not finite");
    }
    level.present = true;
    level.sparse = true;
    level.vertices = n;
    return Status::ok();
}

Status parse_mask(Reader& r, Parsed& p) {
    if (!r.array(p.mask_values)) return parse_error("MASK is cut short");
    for (float m : p.mask_values) {
        // The mask brush clamps to [0, 1] and invert maps it onto itself, so anything else is damage.
        if (!(m >= 0.0f && m <= 1.0f)) return parse_error("mask value outside 0..1");
    }
    return Status::ok();
}

Status parse_uv(Reader& r, Parsed& p) {
    Document::UvState& s = p.uv_state;
    std::uint32_t flags = 0, seams = 0;
    if (!r.u32(flags) || !r.u32(seams)) return parse_error("UVST is cut short");
    std::vector<Index> pairs;
    if (!r.elements(pairs, std::uint64_t(seams) * 2)) return parse_error("UVST seams are cut short");
    s.seams.reserve(seams);
    for (std::size_t i = 0; i < seams; ++i) s.seams.emplace_back(pairs[2 * i], pairs[2 * i + 1]);
    s.stale = flags & 1;
    if (flags & 2) {
        UVSet uv;
        std::uint64_t charts = 0;
        if (!r.array(uv.uvs) || !r.array(uv.corner_uv) || !r.array(uv.face_chart) || !r.u64(charts) || !r.i32(uv.tiles)) {
            return parse_error("UVST layout is cut short");
        }
        if (charts > std::uint64_t(uv.face_chart.size())) return parse_error("UV chart count out of range");
        uv.chart_count = static_cast<std::size_t>(charts);
        UnwrapStats& st = s.stats;
        std::uint64_t stat_charts = 0;
        std::uint32_t padding_met = 0;
        if (!r.u64(stat_charts) || !r.f32(st.texels_per_unit) || !r.f32(st.utilisation) || !r.f32(st.max_stretch) ||
            !r.f32(st.padding_texels) || !r.u32(padding_met) || !r.array(st.tile_utilisation)) {
            return parse_error("UVST stats are cut short");
        }
        st.charts = static_cast<std::size_t>(stat_charts);
        st.padding_met = padding_met != 0;
        s.uv = std::move(uv);
    }
    return Status::ok();
}

Status parse_guides(Reader& r, Parsed& p) {
    std::uint32_t strokes = 0;
    if (!r.u32(strokes)) return parse_error("GUID is cut short");
    if (strokes > r.left() / 4) return parse_error("GUID is cut short");  // each stroke has a u32 count at least
    p.guide_strokes.resize(strokes);
    for (auto& stroke : p.guide_strokes) {
        if (!r.array(stroke)) return parse_error("GUID is cut short");
        for (Vec3 v : stroke) {
            if (!finite(v)) return parse_error("guide point is not finite");
        }
    }
    return Status::ok();
}

Status parse_cage(Reader& r, Parsed& p) {
    RetopoState& s = p.cage_state;
    if (!r.array(s.mesh.positions)) return parse_error("CAGE is cut short");
    auto topology = read_topology(r, s.mesh.vertex_count(), "CAGE");
    if (!topology) return topology.error();
    topology.value().positions = std::move(s.mesh.positions);
    s.mesh = std::move(topology).value();
    std::uint32_t taps = 0, fixed = 0, mirror = 0;
    if (!r.array(s.last_contour) || !r.u32(taps) || taps > 3) return parse_error("CAGE contour or taps are bad");
    for (std::uint32_t i = 0; i < taps; ++i) {
        Vec3 pos;
        Index v = 0;
        if (!r.f32(pos.x) || !r.f32(pos.y) || !r.f32(pos.z) || !r.u32(v)) return parse_error("CAGE taps are cut short");
        s.pen_positions.push_back(pos);
        s.pen_vertices.push_back(v);
    }
    if (!r.u32(fixed) || !r.f32(s.weld_radius) || !r.u32(mirror) || !r.f32(s.mirror_tolerance)) {
        return parse_error("CAGE settings are cut short");
    }
    s.pen_fixed = fixed;
    s.mirror_x = mirror != 0;
    auto checked = check_retopo_state(s);
    if (!checked) return parse_error(checked.error().message);
    return Status::ok();
}

// Vertex counts the stack's levels must have: Catmull-Clark adds a vertex per
// face and per edge, splits every edge in two and adds one edge and one quad
// per corner. Checked against the file before anything is subdivided.
Status check_level_counts(const Parsed& p) {
    std::uint64_t v = p.base_mesh.vertex_count(), f = p.base_mesh.face_count(), c = p.base_mesh.corner_count();
    std::uint64_t e = 0, total = v;
    if (p.level_count > 1) {
        auto he = HalfEdgeMesh::build(p.base_mesh);
        if (!he) return parse_error("the base level cannot be subdivided: " + he.error().message);
        e = he.value().edge_count();
    }
    for (std::uint32_t k = 1; k < p.level_count; ++k) {  // level 0 is the base itself
        const std::uint64_t next_v = v + f + e, next_e = 2 * e + c, next_f = c;
        v = next_v;
        e = next_e;
        f = next_f;
        c = 4 * next_f;
        if (p.levels[k].vertices != v) {
            return parse_error("level " + std::to_string(k) + " has " + std::to_string(p.levels[k].vertices) +
                               " vertices, its topology needs " + std::to_string(v));
        }
        // A sparse level costs a few bytes in the file whatever its size, so the
        // file's length no longer bounds what loading it allocates: hold the
        // levels to what a file of full levels could have held, and to 32-bit
        // corner indices.
        total += v;
        if (total * sizeof(Vec3) > kMaxFileBytes || c > std::numeric_limits<std::uint32_t>::max()) {
            return parse_error("level " + std::to_string(k) + " is larger than a project can hold");
        }
    }
    return Status::ok();
}

Result<ProjectSnapshot> assemble(Parsed& p) {
    if (!p.meta || !p.base) return parse_error("META or BASE chunk missing");
    for (std::uint32_t k = 0; k < p.level_count; ++k) {
        if (!p.levels[k].present) return parse_error("level " + std::to_string(k) + " is missing");
    }
    if (p.base_mesh.face_count() == 0) return parse_error("the base level has no faces");
    if (p.base_vertices != p.levels[0].vertices) return parse_error("BASE and level 0 vertex counts differ");
    p.base_mesh.positions = std::move(p.levels[0].positions);
    auto counts = check_level_counts(p);
    if (!counts) return counts.error();

    MultiresStack stack(std::move(p.base_mesh));
    for (std::uint32_t k = 1; k < p.level_count; ++k) {
        // add_level gives the subdivision of the level below as restored, which
        // is what the writer compared a sparse level against.
        auto added = stack.add_level();
        if (!added) return parse_error("level " + std::to_string(k) + ": " + added.error().message);
        StoredLevel& level = p.levels[k];
        if (stack.level(int(k)).vertex_count() != level.vertices) return parse_error("level vertex count mismatch");
        if (level.sparse) {
            std::vector<Vec3> positions = stack.level(int(k)).positions;
            std::size_t at = 0;
            for (const Run& run : level.runs) {
                std::copy_n(level.positions.begin() + std::ptrdiff_t(at), run.count,
                            positions.begin() + std::ptrdiff_t(run.first));
                at += run.count;
            }
            level.positions = std::move(positions);
        }
        stack.restore_positions(int(k), std::move(level.positions));
    }
    const Mesh& base = stack.level(0);
    const Mesh& current = stack.level(int(p.level));
    if (p.mask && !p.mask_values.empty() && p.mask_values.size() != current.vertex_count()) {
        return parse_error("the mask does not match the current level");
    }

    ProjectSnapshot out;
    if (p.uv) {
        Document::UvState& s = p.uv_state;
        std::vector<std::uint64_t> edges;
        const std::vector<Index> flat = base.unique_edges();
        for (std::size_t i = 0; i + 1 < flat.size(); i += 2) edges.push_back((std::uint64_t(flat[i]) << 32) | flat[i + 1]);
        std::sort(edges.begin(), edges.end());
        for (std::size_t i = 0; i < s.seams.size(); ++i) {
            const auto [a, b] = s.seams[i];
            if (!(a < b) || (i > 0 && !(s.seams[i - 1] < s.seams[i]))) return parse_error("seams are not sorted pairs");
            if (!std::binary_search(edges.begin(), edges.end(), (std::uint64_t(a) << 32) | b)) {
                return parse_error("a seam is not an edge of the base level");
            }
        }
        if (s.uv) {
            const UVSet& uv = *s.uv;
            if (uv.corner_uv.size() != base.corner_count() || uv.face_chart.size() != base.face_count()) {
                return parse_error("the UVs do not match the base level");
            }
            if (uv.tiles < 1 || uv.tiles > kMaxUvTiles) return parse_error("UV tile count out of range");
            // Unwrap packs inside the tiles; a UV far outside would make Bake allocate a tile per unit of u.
            constexpr float kSlack = 1e-3f;
            for (Vec2 t : uv.uvs) {
                if (!(t.x >= -kSlack && t.x <= float(uv.tiles) + kSlack && t.y >= -kSlack && t.y <= 1.0f + kSlack)) {
                    return parse_error("a UV lies outside its tiles");
                }
            }
            for (Index i : uv.corner_uv) {
                if (i >= uv.uvs.size()) return parse_error("UV index out of range");
            }
            for (Index c : uv.face_chart) {
                if (c >= uv.chart_count) return parse_error("UV chart id out of range");
            }
        }
        out.document.uv = std::make_shared<const Document::UvState>(std::move(s));
    }
    out.document.stack = Document::share_stack(std::move(stack));
    out.document.level = int(p.level);
    out.document.base_locked = p.flags & 1;
    out.document.mask = std::move(p.mask_values);
    out.guides = std::move(p.guide_strokes);
    if (p.cage) out.cage = std::move(p.cage_state);
    return out;
}

std::string temp_suffix() {
    static std::atomic<unsigned> counter{0};
    return ".tmp-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
           std::to_string(counter++);
}

}  // namespace

bool is_project_path(std::string_view path) {
    if (path.size() < 6) return false;
    std::string ext(path.substr(path.size() - 6));
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return ext == ".cruth";
}

std::string encode_project(const ProjectSnapshot& project) {
    const Document::Capture& d = project.document;
    const std::shared_ptr<const MultiresStack> stack = Document::folded_stack(d);
    // Which levels go sparse: compare each level with the subdivision of the
    // one below, one subdivided level in memory at a time. Level 0 is dense.
    std::vector<std::optional<std::vector<Run>>> runs(std::size_t(stack->level_count()));
    for (int k = 1; k < stack->level_count(); ++k) {
        // The positions add_level gives on load, without building the level's faces again.
        auto he = HalfEdgeMesh::build(stack->level(k - 1));
        if (he) runs[k] = sparse_runs(stack->level(k).positions, catmull_clark_positions(he.value(), he.value().positions));
    }
    std::size_t estimate = 1024;
    for (int k = 0; k < stack->level_count(); ++k) {
        std::size_t stored = stack->level(k).vertex_count();
        if (runs[k]) {
            stored = 0;
            for (const Run& run : *runs[k]) stored += run.count;
            estimate += runs[k]->size() * sizeof(Run);
        }
        estimate += stored * sizeof(Vec3) + 40;
    }
    estimate += stack->level(0).corner_count() * 8 + stack->level(0).face_count() * 4 + d.mask.size() * 4;
    std::string out;
    out.reserve(estimate);
    out.append(kMagic, 8);
    Writer header(out);
    header.raw(&kProjectFormatMajor, 2);
    header.raw(&kProjectFormatMinor, 2);
    header.u32(0);

    chunk(out, kMeta, [&](Writer& w) {
        w.u32(static_cast<std::uint32_t>(stack->level_count()));
        w.u32(static_cast<std::uint32_t>(d.level));
        w.u32(d.base_locked ? 1 : 0);
        w.u32(0);
    });
    const Mesh& base = stack->level(0);
    chunk(out, kBase, [&](Writer& w) {
        w.u32(static_cast<std::uint32_t>(base.vertex_count()));
        write_topology(w, base);
    });
    for (int k = 0; k < stack->level_count(); ++k) {
        const std::vector<Vec3>& positions = stack->level(k).positions;
        if (!runs[k]) {
            chunk(out, kLevel, [&](Writer& w) {
                w.u32(static_cast<std::uint32_t>(k));
                w.array(positions);
            });
            continue;
        }
        // Required, so a reader that does not know SLVL refuses the file as one from a newer Cruth.
        chunk(
            out, kSparseLevel,
            [&](Writer& w) {
                w.u32(static_cast<std::uint32_t>(k));
                w.u32(static_cast<std::uint32_t>(positions.size()));
                w.array(*runs[k]);
                for (const Run& run : *runs[k]) w.raw(&positions[run.first], run.count * sizeof(Vec3));
            },
            kChunkRequired);
    }
    if (!d.mask.empty()) chunk(out, kMask, [&](Writer& w) { w.array(d.mask); });
    if (d.uv) {
        chunk(out, kUv, [&](Writer& w) {
            const Document::UvState& s = *d.uv;
            w.u32((s.stale ? 1u : 0u) | (s.uv ? 2u : 0u));
            w.u32(static_cast<std::uint32_t>(s.seams.size()));
            for (auto [a, b] : s.seams) {
                w.u32(a);
                w.u32(b);
            }
            if (s.uv) {
                const UVSet& uv = *s.uv;
                w.array(uv.uvs);
                w.array(uv.corner_uv);
                w.array(uv.face_chart);
                w.u64(uv.chart_count);
                w.i32(uv.tiles);
                w.u64(s.stats.charts);
                w.f32(s.stats.texels_per_unit);
                w.f32(s.stats.utilisation);
                w.f32(s.stats.max_stretch);
                w.f32(s.stats.padding_texels);
                w.u32(s.stats.padding_met ? 1 : 0);
                w.array(s.stats.tile_utilisation);
            }
        });
    }
    if (!project.guides.empty()) {
        chunk(out, kGuides, [&](Writer& w) {
            w.u32(static_cast<std::uint32_t>(project.guides.size()));
            for (const auto& stroke : project.guides) w.array(stroke);
        });
    }
    if (project.cage) {
        chunk(out, kCage, [&](Writer& w) {
            const RetopoState& s = *project.cage;
            w.array(s.mesh.positions);
            write_topology(w, s.mesh);
            w.array(s.last_contour);
            w.u32(static_cast<std::uint32_t>(s.pen_positions.size()));
            for (std::size_t i = 0; i < s.pen_positions.size(); ++i) {
                w.f32(s.pen_positions[i].x);
                w.f32(s.pen_positions[i].y);
                w.f32(s.pen_positions[i].z);
                w.u32(i < s.pen_vertices.size() ? s.pen_vertices[i] : kInvalidIndex);
            }
            w.u32(static_cast<std::uint32_t>(s.pen_fixed));
            w.f32(s.weld_radius);
            w.u32(s.mirror_x ? 1 : 0);
            w.f32(s.mirror_tolerance);
        });
    }
    chunk(out, kEnd, [](Writer&) {});
    return out;
}

namespace {

// The header and every chunk, each checked on its own; assemble() checks how they fit together.
Status parse_file(std::string_view bytes, Parsed& p) {
    if (bytes.size() < kHeaderBytes || std::memcmp(bytes.data(), kMagic, 8) != 0) {
        return Error{ErrorCode::UnsupportedFormat, "not a Cruth project file"};
    }
    std::uint16_t major = 0, minor = 0;
    std::memcpy(&major, bytes.data() + 8, 2);
    std::memcpy(&minor, bytes.data() + 10, 2);
    if (major > kProjectFormatMajor) {
        return Error{ErrorCode::UnsupportedFormat,
                     "this project was saved by a newer Cruth (format " + std::to_string(major) + "." +
                         std::to_string(minor) + "); this version opens format " +
                         std::to_string(kProjectFormatMajor) + ".x. Update Cruth to open it."};
    }

    std::size_t at = kHeaderBytes;
    while (!p.end) {
        if (bytes.size() - at < kChunkHeaderBytes) return parse_error("cut short (no END chunk)");
        Tag tag;
        std::uint32_t flags = 0;
        std::uint64_t length = 0;
        std::memcpy(tag.data(), bytes.data() + at, 4);
        std::memcpy(&flags, bytes.data() + at + 4, 4);
        std::memcpy(&length, bytes.data() + at + 8, 8);
        const std::size_t chunk_at = at;
        at += kChunkHeaderBytes;
        if (length > bytes.size() - at || bytes.size() - at - length < 4) return parse_error("a chunk is cut short");
        const std::string_view payload = bytes.substr(at, static_cast<std::size_t>(length));
        std::uint32_t stored = 0;
        std::memcpy(&stored, bytes.data() + at + length, 4);
        at += static_cast<std::size_t>(length) + 4;
        const std::string name(tag.data(), 4);
        if (crc32(bytes.substr(chunk_at, kChunkHeaderBytes + payload.size())) != stored) {
            return parse_error("chunk " + name + " is damaged (checksum mismatch)");
        }

        Reader r(payload);
        auto once = [&](bool& seen) -> Status {
            if (seen) return parse_error("chunk " + name + " appears twice");
            seen = true;
            return Status::ok();
        };
        Status s;
        if (tag == kMeta) {
            s = once(p.meta);
            if (s) s = parse_meta(r, p);
        } else if (tag == kBase) {
            s = once(p.base);
            if (s) s = parse_base(r, p);
        } else if (tag == kLevel) {
            s = parse_level(r, p);
        } else if (tag == kSparseLevel) {
            s = parse_sparse_level(r, p);
        } else if (tag == kMask) {
            s = once(p.mask);
            if (s) s = parse_mask(r, p);
        } else if (tag == kUv) {
            s = once(p.uv);
            if (s) s = parse_uv(r, p);
        } else if (tag == kGuides) {
            s = once(p.guides);
            if (s) s = parse_guides(r, p);
        } else if (tag == kCage) {
            s = once(p.cage);
            if (s) s = parse_cage(r, p);
        } else if (tag == kEnd) {
            p.end = true;
        } else if (flags & kChunkRequired) {
            return Error{ErrorCode::UnsupportedFormat,
                         "this project needs a newer Cruth (it uses chunk " + name + ")"};
        }  // else: an optional chunk from a newer minor version, skipped
        if (!s) return s;
    }
    return Status::ok();
}

}  // namespace

Result<ProjectSnapshot> decode_project(std::string_view bytes) {
    Parsed p;
    auto parsed = parse_file(bytes, p);
    if (!parsed) return parsed.error();
    return assemble(p);
}

Result<std::vector<ProjectLevelStorage>> project_level_storage(std::string_view bytes) {
    Parsed p;
    auto parsed = parse_file(bytes, p);
    if (!parsed) return parsed.error();
    if (!p.meta) return parse_error("META chunk missing");
    std::vector<ProjectLevelStorage> out;
    for (const StoredLevel& level : p.levels) {
        if (!level.present) return parse_error("level " + std::to_string(out.size()) + " is missing");
        out.push_back({level.vertices, static_cast<std::uint32_t>(level.positions.size()), level.sparse});
    }
    return out;
}

Status save_project(const ProjectSnapshot& project, const std::string& path) {
    const std::string bytes = encode_project(project);
    const std::string temp = path + temp_suffix();
    std::FILE* f = std::fopen(temp.c_str(), "wb");
    if (!f) return Error{ErrorCode::Io, "cannot write " + temp};
    bool ok = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size() && std::fflush(f) == 0;
#if defined(__unix__) || defined(__APPLE__)
    ok = ok && ::fsync(fileno(f)) == 0;  // on disk before the rename makes it the project
#endif
    ok = std::fclose(f) == 0 && ok;
    std::error_code ec;
    if (ok) std::filesystem::rename(temp, path, ec);
    if (!ok || ec) {
        std::filesystem::remove(temp, ec);
        return Error{ErrorCode::Io, "write failed: " + path};
    }
    return Status::ok();
}

Result<ProjectSnapshot> load_project(const std::string& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return Error{ErrorCode::Io, "cannot open " + path};
    const std::streamoff size = f.tellg();
    if (size < 0) return Error{ErrorCode::Io, "cannot read " + path};
    if (std::uint64_t(size) > kMaxFileBytes) return Error{ErrorCode::InvalidArgument, "project file is larger than 2 GB"};
    std::string bytes(static_cast<std::size_t>(size), '\0');
    f.seekg(0);
    if (!f.read(bytes.data(), size)) return Error{ErrorCode::Io, "cannot read " + path};
    return decode_project(bytes);
}

}  // namespace cruth

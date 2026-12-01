// SPDX-License-Identifier: MIT
#include "cruth/retopo.hpp"

#include "cruth/half_edge.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace cruth {

namespace {

std::uint64_t edge_key(Index a, Index b) {
    if (a > b) std::swap(a, b);
    return (std::uint64_t(a) << 32) | b;
}

float polyline_length(std::span<const Vec3> pts, bool closed) {
    float len = 0;
    for (std::size_t i = 0; i + 1 < pts.size(); ++i) len += distance(pts[i], pts[i + 1]);
    if (closed && pts.size() > 1) len += distance(pts.back(), pts.front());
    return len;
}

// Newell's (unnormalised) normal of a polygon, twice its vector area.
Vec3 newell_normal(const std::vector<Vec3>& positions, std::span<const Index> c) {
    Vec3 n;
    for (std::size_t i = 0; i < c.size(); ++i) n += cross(positions[c[i]], positions[c[(i + 1) % c.size()]]);
    return n;
}

// Interior vertices whose valence is not 4 (border vertices never count).
std::vector<char> pole_flags(const Mesh& mesh, std::size_t* boundary_edges) {
    std::unordered_map<std::uint64_t, int> uses;
    for (std::size_t f = 0; f < mesh.face_count(); ++f) {
        auto fv = mesh.face(f);
        for (std::size_t i = 0; i < fv.size(); ++i) ++uses[edge_key(fv[i], fv[(i + 1) % fv.size()])];
    }
    std::vector<char> boundary(mesh.vertex_count(), 0);
    for (const auto& [key, count] : uses) {
        if (count == 1) {
            if (boundary_edges) ++*boundary_edges;
            boundary[key >> 32] = boundary[key & 0xFFFFFFFFu] = 1;
        }
    }
    const VertexAdjacency adj = VertexAdjacency::build(mesh);
    std::vector<char> pole(mesh.vertex_count(), 0);
    for (Index v = 0; v < mesh.vertex_count(); ++v) {
        pole[v] = !boundary[v] && !adj.of(v).empty() && adj.of(v).size() != 4;
    }
    return pole;
}

}  // namespace

RetopoStats retopo_stats(const Mesh& mesh) {
    RetopoStats s;
    s.vertices = mesh.vertex_count();
    for (std::size_t f = 0; f < mesh.face_count(); ++f) {
        const std::size_t n = mesh.face_size(f);
        if (n == 3) ++s.triangles;
        else if (n == 4) ++s.quads;
        else ++s.ngons;
    }
    for (char p : pole_flags(mesh, &s.boundary_edges)) s.poles += p ? 1 : 0;
    return s;
}

RetopoProblems retopo_problems(const Mesh& mesh) {
    RetopoProblems out;
    const auto pole = pole_flags(mesh, nullptr);
    for (Index v = 0; v < mesh.vertex_count(); ++v) {
        if (pole[v]) out.poles.push_back(mesh.positions[v]);
    }
    for (std::size_t f = 0; f < mesh.face_count(); ++f) {
        if (mesh.face_size(f) != 4) out.non_quads.push_back(mesh.face_centroid(f));
    }
    return out;
}

MirrorResult mirrored_x(const Mesh& mesh, float tolerance) {
    tolerance = std::isfinite(tolerance) ? std::max(tolerance, 0.0f) : 0.0f;
    MirrorResult out;
    Mesh& m = out.mesh;
    m.positions = mesh.positions;
    // Which side of the plane each vertex is on; those within the tolerance
    // move onto it, so both halves share them.
    std::vector<int> side(mesh.vertex_count(), 0);
    for (Index v = 0; v < mesh.vertex_count(); ++v) {
        Vec3& p = m.positions[v];
        if (std::abs(p.x) <= tolerance) p.x = 0;
        else side[v] = p.x > 0 ? 1 : -1;
    }
    std::vector<char> mirrorable(mesh.face_count(), 0);
    for (std::size_t f = 0; f < mesh.face_count(); ++f) {
        bool positive = false, negative = false;
        for (Index v : mesh.face(f)) {
            positive |= side[v] > 0;
            negative |= side[v] < 0;
        }
        // On one side only. Across the plane, or in it, a copy would overlap.
        mirrorable[f] = positive != negative;
        if (!mirrorable[f]) ++out.crossing_faces;
        m.add_face(mesh.face(f));
    }
    out.source_faces = mesh.face_count();
    std::vector<Index> twin(mesh.vertex_count(), kInvalidIndex), c;
    for (std::size_t f = 0; f < mesh.face_count(); ++f) {
        if (!mirrorable[f]) continue;
        auto fv = mesh.face(f);
        c.clear();
        // Reversed: the reflection turns the winding inside out, so undo that.
        for (std::size_t i = fv.size(); i-- > 0;) {
            const Index v = fv[i];
            if (side[v] == 0) {
                c.push_back(v);
                continue;
            }
            if (twin[v] == kInvalidIndex) {
                const Vec3 p = m.positions[v];
                twin[v] = m.add_vertex({-p.x, p.y, p.z});
            }
            c.push_back(twin[v]);
        }
        m.add_face(c);
    }
    return out;
}

std::vector<Vec3> resample_polyline(std::span<const Vec3> pts, int count, bool closed) {
    std::vector<Vec3> out;
    if (pts.empty() || count <= 0) return out;
    if (pts.size() == 1) return std::vector<Vec3>(std::size_t(count), pts[0]);
    const float total = polyline_length(pts, closed);
    const int steps = closed ? count : std::max(1, count - 1);
    const float spacing = total / float(steps);
    std::size_t seg = 0;
    float seg_start = 0;
    const std::size_t nseg = closed ? pts.size() : pts.size() - 1;
    for (int i = 0; i < count; ++i) {
        const float target = std::min(total, spacing * float(i));
        while (seg + 1 < nseg) {
            const float l = distance(pts[seg], pts[(seg + 1) % pts.size()]);
            if (seg_start + l >= target) break;
            seg_start += l;
            ++seg;
        }
        const Vec3 a = pts[seg], b = pts[(seg + 1) % pts.size()];
        const float l = distance(a, b);
        out.push_back(l > 0 ? lerp(a, b, std::clamp((target - seg_start) / l, 0.0f, 1.0f)) : a);
    }
    return out;
}

std::vector<Polyline> slice_mesh(const Mesh& mesh, Vec3 n, float d) {
    // One crossing point per cut edge; triangles link their two crossings.
    std::unordered_map<std::uint64_t, Vec3> point;
    std::unordered_map<std::uint64_t, std::vector<std::uint64_t>> links;
    const auto tris = mesh.triangulated_indices();
    for (std::size_t t = 0; t < tris.size(); t += 3) {
        std::uint64_t cut[3];
        int k = 0;
        for (int e = 0; e < 3; ++e) {
            const Index a = tris[t + e], b = tris[t + (e + 1) % 3];
            const float sa = dot(n, mesh.positions[a]) - d, sb = dot(n, mesh.positions[b]) - d;
            if ((sa < 0) == (sb < 0)) continue;
            const std::uint64_t key = edge_key(a, b);
            point.emplace(key, lerp(mesh.positions[a], mesh.positions[b], sa / (sa - sb)));
            cut[k++] = key;
        }
        if (k == 2) {
            links[cut[0]].push_back(cut[1]);
            links[cut[1]].push_back(cut[0]);
        }
    }
    std::vector<Polyline> loops;
    std::unordered_set<std::uint64_t> used;
    // Start open chains at their ends first, then closed loops anywhere.
    std::vector<std::uint64_t> starts;
    for (const auto& [key, nb] : links) {
        if (nb.size() == 1) starts.push_back(key);
    }
    for (const auto& [key, nb] : links) {
        if (nb.size() != 1) starts.push_back(key);
    }
    for (std::uint64_t start : starts) {
        if (used.count(start)) continue;
        Polyline loop;
        std::uint64_t cur = start, prev = ~std::uint64_t(0);
        while (true) {
            used.insert(cur);
            loop.points.push_back(point[cur]);
            std::uint64_t next = ~std::uint64_t(0);
            for (std::uint64_t c : links[cur]) {
                if (c != prev && !used.count(c)) {
                    next = c;
                    break;
                }
            }
            if (next == ~std::uint64_t(0)) {
                // Closed when the last crossing links back to the first.
                const auto& nb = links[cur];
                loop.closed = loop.points.size() > 2 && std::find(nb.begin(), nb.end(), start) != nb.end();
                break;
            }
            prev = cur;
            cur = next;
        }
        if (loop.points.size() >= 2) loops.push_back(std::move(loop));
    }
    return loops;
}

RetopoMesh::RetopoMesh(const Mesh& reference) : reference_(reference) {
    weld_radius = 0.01f * length(reference.bounds().size());
}

RetopoMesh::RetopoMesh(const Mesh& reference, Mesh start) : RetopoMesh(reference) { mesh_ = std::move(start); }

Status check_retopo_state(const RetopoState& s) {
    auto bad = [](const std::string& what) { return Error{ErrorCode::Parse, "retopology cage: " + what}; };
    const Mesh& m = s.mesh;
    for (Vec3 p : m.positions) {
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return bad("position is not finite");
    }
    if (!m.is_valid()) return bad("face index out of range or face with < 3 corners");
    const std::size_t n = m.vertex_count();
    for (Index v : s.last_contour) {
        if (v >= n) return bad("contour vertex out of range");
    }
    if (s.pen_positions.size() != s.pen_vertices.size() || s.pen_positions.size() > 3) return bad("bad quad-pen taps");
    for (std::size_t i = 0; i < s.pen_positions.size(); ++i) {
        const Vec3 p = s.pen_positions[i];
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return bad("quad-pen tap is not finite");
        if (s.pen_vertices[i] != kInvalidIndex && s.pen_vertices[i] >= n) return bad("quad-pen vertex out of range");
    }
    if (!(s.pen_fixed == 1 || (s.pen_fixed == 2 && s.pen_positions.size() >= 2))) return bad("bad quad-pen chain");
    if (!std::isfinite(s.weld_radius) || s.weld_radius < 0) return bad("bad weld radius");
    if (!std::isfinite(s.mirror_tolerance) || s.mirror_tolerance < 0) return bad("bad mirror tolerance");
    return Status::ok();
}

RetopoMesh::RetopoMesh(const Mesh& reference, const RetopoState& state) : RetopoMesh(reference) {
    mesh_ = state.mesh;
    last_contour_ = state.last_contour;
    for (std::size_t i = 0; i < state.pen_positions.size() && i < state.pen_vertices.size(); ++i) {
        pen_.push_back({state.pen_positions[i], state.pen_vertices[i]});
    }
    pen_fixed_ = state.pen_fixed;
    weld_radius = state.weld_radius;
    mirror_x = state.mirror_x;
    mirror_tolerance = state.mirror_tolerance;
}

RetopoState RetopoMesh::state() const {
    RetopoState s;
    s.mesh = mesh_;
    s.last_contour = last_contour_;
    for (const PenTap& t : pen_) {
        s.pen_positions.push_back(t.position);
        s.pen_vertices.push_back(t.vertex);
    }
    s.pen_fixed = pen_fixed_;
    s.weld_radius = weld_radius;
    s.mirror_x = mirror_x;
    s.mirror_tolerance = mirror_tolerance;
    return s;
}

Vec3 RetopoMesh::snap(Vec3 p) const {
    auto cp = reference_.closest_point(p);
    return cp ? cp->point : p;
}

Vec3 RetopoMesh::normal_at(Vec3 p) const {
    auto cp = reference_.closest_point(p);
    if (!cp) return {0, 1, 0};
    const auto& t = reference_.triangle(cp->triangle);
    const auto& P = reference_.positions();
    return normalize(cross(P[t[1]] - P[t[0]], P[t[2]] - P[t[0]]));
}

Index RetopoMesh::nearest_vertex(Vec3 p, float radius) const {
    Index best = kInvalidIndex;
    float best_d = radius * radius;
    for (Index v = 0; v < mesh_.vertex_count(); ++v) {
        const float d = length_squared(mesh_.positions[v] - p);
        if (d <= best_d) {
            best_d = d;
            best = v;
        }
    }
    return best;
}

Index RetopoMesh::add_vertex_welded(Vec3 p) {
    p = snap(p);
    const Index v = nearest_vertex(p, weld_radius);
    return v != kInvalidIndex ? v : mesh_.add_vertex(p);
}

// Adds a face wound so its normal agrees with the reference surface.
void RetopoMesh::add_face_outward(std::vector<Index> c) {
    c.erase(std::unique(c.begin(), c.end()), c.end());
    while (c.size() > 1 && c.front() == c.back()) c.pop_back();
    if (c.size() < 3) return;
    Mesh probe;
    for (Index v : c) probe.add_vertex(mesh_.positions[v]);
    std::vector<Index> local(c.size());
    for (Index i = 0; i < c.size(); ++i) local[i] = i;
    probe.add_face(local);
    if (dot(probe.face_normal(0), normal_at(probe.face_centroid(0))) < 0) std::reverse(c.begin(), c.end());
    mesh_.add_face(c);
}

Status RetopoMesh::add_strip(std::span<const Vec3> stroke, float width, int segments) {
    if (stroke.size() < 2 || segments < 1 || !(width > 0)) {
        return Error{ErrorCode::InvalidArgument, "strip needs a stroke of 2+ points, segments >= 1 and width > 0"};
    }
    checkpoint();
    const auto spine = resample_polyline(stroke, segments + 1, false);
    std::vector<Index> left, right;
    for (std::size_t i = 0; i < spine.size(); ++i) {
        const Vec3 p = snap(spine[i]);
        const Vec3 n = normal_at(p);
        const Vec3 along = normalize(spine[std::min(i + 1, spine.size() - 1)] - spine[i > 0 ? i - 1 : 0]);
        Vec3 side = normalize(cross(n, along));
        if (length_squared(side) == 0) side = normalize(cross(n, Vec3{1, 0, 0}));
        left.push_back(add_vertex_welded(p + side * (width * 0.5f)));
        right.push_back(add_vertex_welded(p - side * (width * 0.5f)));
    }
    for (int i = 0; i < segments; ++i) add_face_outward({left[i], left[i + 1], right[i + 1], right[i]});
    return Status::ok();
}

Result<std::vector<Index>> RetopoMesh::add_contour(std::span<const Vec3> stroke, int count, Vec3 view_direction,
                                                    bool bridge_previous) {
    if (stroke.size() < 2 || count < 3) return Error{ErrorCode::InvalidArgument, "contour needs a stroke and count >= 3"};
    const Vec3 s0 = snap(stroke.front()), s1 = snap(stroke.back());
    const Vec3 mid = snap(stroke[stroke.size() / 2]);
    const Vec3 across = s1 - s0;
    if (length_squared(across) == 0) return Error{ErrorCode::InvalidArgument, "contour stroke has no length"};
    // The cutting plane holds the stroke and the line of sight, so it runs
    // around the form the stroke crosses.
    const Vec3 sight = length_squared(view_direction) > 0 ? normalize(view_direction) : normal_at(mid);
    Vec3 plane_n = normalize(cross(across, sight));
    if (length_squared(plane_n) == 0) return Error{ErrorCode::InvalidArgument, "contour stroke is parallel to the surface normal"};
    const float plane_d = dot(plane_n, mid);

    Mesh ref;
    ref.positions = reference_.positions();
    for (Index t = 0; t < reference_.triangle_count(); ++t) {
        const auto& tri = reference_.triangle(t);
        ref.add_face({tri[0], tri[1], tri[2]});
    }
    auto loops = slice_mesh(ref, plane_n, plane_d);
    if (loops.empty()) return Error{ErrorCode::InvalidArgument, "contour plane does not cut the surface"};
    // The loop passing nearest the stroke's middle.
    std::size_t best = 0;
    float best_d = 3.4e38f;
    for (std::size_t i = 0; i < loops.size(); ++i) {
        for (const auto& p : loops[i].points) {
            const float dd = distance(p, mid);
            if (dd < best_d) {
                best_d = dd;
                best = i;
            }
        }
    }
    std::vector<Vec3> loop = std::move(loops[best].points);
    const bool closed = loops[best].closed;
    // Start the loop at the point nearest the stroke start for stable seams.
    std::size_t start = 0;
    for (std::size_t i = 0; i < loop.size(); ++i) {
        if (distance(loop[i], s0) < distance(loop[start], s0)) start = i;
    }
    std::rotate(loop.begin(), loop.begin() + std::ptrdiff_t(start), loop.end());
    const auto samples = resample_polyline(loop, count, closed);

    checkpoint();
    std::vector<Index> ring;
    for (const Vec3& p : samples) ring.push_back(mesh_.add_vertex(snap(p)));
    if (bridge_previous && last_contour_.size() == ring.size()) {
        auto s = bridge_chains(last_contour_, ring, closed);
        if (!s) return s.error();
    }
    last_contour_ = ring;
    return ring;
}

Status RetopoMesh::bridge(std::span<const Index> a, std::span<const Index> b, bool closed) {
    if (a.size() != b.size() || a.size() < 2) return Error{ErrorCode::InvalidArgument, "bridge needs two chains of equal length >= 2"};
    checkpoint();
    return bridge_chains(a, b, closed);
}

Status RetopoMesh::bridge_chains(std::span<const Index> a, std::span<const Index> b, bool closed) {
    const std::size_t n = a.size();
    std::vector<Index> bb(b.begin(), b.end());
    if (closed) {
        // Choose the rotation and direction of b that lines up best with a.
        double best = 1e300;
        std::vector<Index> best_order = bb;
        for (int dir = 0; dir < 2; ++dir) {
            std::vector<Index> cand = bb;
            if (dir) std::reverse(cand.begin(), cand.end());
            for (std::size_t r = 0; r < n; ++r) {
                double cost = 0;
                for (std::size_t i = 0; i < n; ++i) {
                    cost += length_squared(mesh_.positions[a[i]] - mesh_.positions[cand[(i + r) % n]]);
                }
                if (cost < best) {
                    best = cost;
                    best_order.clear();
                    for (std::size_t i = 0; i < n; ++i) best_order.push_back(cand[(i + r) % n]);
                }
            }
        }
        bb = best_order;
    } else {
        // Open chains: reverse b if its ends are closer to a's ends that way.
        const double same = distance(mesh_.positions[a.front()], mesh_.positions[bb.front()]) +
                            distance(mesh_.positions[a.back()], mesh_.positions[bb.back()]);
        const double flip = distance(mesh_.positions[a.front()], mesh_.positions[bb.back()]) +
                            distance(mesh_.positions[a.back()], mesh_.positions[bb.front()]);
        if (flip < same) std::reverse(bb.begin(), bb.end());
    }
    const std::size_t quads = closed ? n : n - 1;
    for (std::size_t i = 0; i < quads; ++i) {
        const std::size_t j = (i + 1) % n;
        add_face_outward({a[i], a[j], bb[j], bb[i]});
    }
    return Status::ok();
}

Status RetopoMesh::add_quad(const std::array<Vec3, 4>& corners) {
    Snapshot before{mesh_, last_contour_};
    std::vector<Index> c;
    for (const Vec3& p : corners) c.push_back(add_vertex_welded(p));
    std::vector<Index> unique = c;
    std::sort(unique.begin(), unique.end());
    if (std::unique(unique.begin(), unique.end()) != unique.end()) {
        mesh_ = std::move(before.mesh);
        return Error{ErrorCode::InvalidArgument, "quad corners weld onto the same vertex"};
    }
    commit(std::move(before));
    add_face_outward(c);
    return Status::ok();
}

Result<RetopoMesh::QuadPenTap> RetopoMesh::quad_pen_tap(Vec3 p) {
    PenTap tap{snap(p), kInvalidIndex};
    tap.vertex = nearest_vertex(tap.position, weld_radius);
    if (tap.vertex != kInvalidIndex) tap.position = mesh_.positions[tap.vertex];
    for (const PenTap& q : pen_) {
        if ((tap.vertex != kInvalidIndex && q.vertex == tap.vertex) || distance(q.position, tap.position) <= weld_radius) {
            return Error{ErrorCode::InvalidArgument, "quad pen: tap repeats a pending corner"};
        }
    }
    pen_.push_back(tap);
    QuadPenTap out;
    if (pen_.size() < 4) {
        out.pending = pen_.size();
        return out;
    }

    // Taps need not go round the quad: the shortest closed path through them
    // does (a crossed order is always longer), keeping the fixed taps first so
    // a chained quad keeps the shared edge.
    std::array<std::size_t, 4> order{0, 1, 2, 3}, best = order;
    float best_len = 3.4e38f;
    do {
        float len = 0;
        for (std::size_t i = 0; i < 4; ++i) len += distance(pen_[order[i]].position, pen_[order[(i + 1) % 4]].position);
        // Only a clearly shorter order replaces an earlier one: ties (a square
        // and its reverse) keep the order closest to the taps on every
        // compiler, whatever its floating-point contraction.
        if (len < best_len * (1.0f - 1e-5f)) {
            best_len = len;
            best = order;
        }
    } while (std::next_permutation(order.begin() + std::ptrdiff_t(pen_fixed_), order.end()));

    std::unordered_map<std::uint64_t, int> uses;
    std::unordered_set<std::uint64_t> directed;  // u -> v for every face edge
    for (std::size_t f = 0; f < mesh_.face_count(); ++f) {
        auto fv = mesh_.face(f);
        for (std::size_t i = 0; i < fv.size(); ++i) {
            const Index u = fv[i], v = fv[(i + 1) % fv.size()];
            ++uses[edge_key(u, v)];
            directed.insert((std::uint64_t(u) << 32) | v);
        }
    }
    auto reject = [&](const char* why) -> Error {
        pen_.pop_back();
        return Error{ErrorCode::InvalidArgument, why};
    };
    std::array<Index, 4> existing{};
    std::array<Vec3, 4> position{};
    for (std::size_t i = 0; i < 4; ++i) {
        existing[i] = pen_[best[i]].vertex;
        position[i] = pen_[best[i]].position;
    }
    // Wind the quad outward; it must then turn the same way at every corner
    // seen along the surface normal, or it is crossed or folded (concave).
    const Vec3 n = normal_at((position[0] + position[1] + position[2] + position[3]) * 0.25f);
    Vec3 newell;
    for (std::size_t i = 0; i < 4; ++i) newell += cross(position[i], position[(i + 1) % 4]);
    const std::array<std::size_t, 4> wind = dot(newell, n) < 0 ? std::array<std::size_t, 4>{0, 3, 2, 1}
                                                                : std::array<std::size_t, 4>{0, 1, 2, 3};
    // Test the turns against the quad's own normal, not the surface normal at
    // its centre: across a crease that belongs to one side only. A few degrees
    // of slack keep nearly straight corners on saddles.
    const Vec3 quad_normal = dot(newell, n) < 0 ? -newell : newell;
    const float slack = std::sin(5.0f * std::numbers::pi_v<float> / 180.0f) * length(quad_normal);
    for (std::size_t i = 0; i < 4; ++i) {
        const Vec3 p0 = position[wind[(i + 3) % 4]], p1 = position[wind[i]], p2 = position[wind[(i + 1) % 4]];
        const Vec3 e1 = p1 - p0, e2 = p2 - p1;
        if (!(dot(cross(e1, e2), quad_normal) > -slack * length(e1) * length(e2))) {
            return reject("quad pen: the quad is crossed or not convex");
        }
    }
    // A face edge u -> v that already exists means the quad would fold over
    // a neighbour or repeat a face; an edge with two faces has no free side.
    for (std::size_t i = 0; i < 4; ++i) {
        const Index u = existing[wind[i]], v = existing[wind[(i + 1) % 4]];
        if (u == kInvalidIndex || v == kInvalidIndex) continue;
        const auto used = uses.find(edge_key(u, v));
        if (used != uses.end() && used->second >= 2) return reject("quad pen: an edge of the quad already has two faces");
        if (directed.count((std::uint64_t(u) << 32) | v)) return reject("quad pen: the quad would fold over a face or repeat it");
    }

    checkpoint();  // ends the chain; it is restarted below
    std::array<Index, 4> corners{};
    for (std::size_t i = 0; i < 4; ++i) corners[i] = existing[i] != kInvalidIndex ? existing[i] : mesh_.add_vertex(position[i]);
    mesh_.add_face({corners[wind[0]], corners[wind[1]], corners[wind[2]], corners[wind[3]]});
    out.face_added = true;
    // Continue the strip from the quad's last edge in tap order, unless that
    // edge is now shared by two faces and so has no free side.
    const Index c2 = corners[2], c3 = corners[3];
    const auto last = uses.find(edge_key(c2, c3));
    if ((last == uses.end() ? 0 : last->second) + 1 < 2) {
        pen_.push_back({mesh_.positions[c3], c3});
        pen_.push_back({mesh_.positions[c2], c2});
        pen_fixed_ = 2;
    }
    out.pending = pen_.size();
    return out;
}

void RetopoMesh::quad_pen_lift() {
    pen_.clear();
    pen_fixed_ = 1;
}

std::vector<Vec3> RetopoMesh::quad_pen_pending() const {
    std::vector<Vec3> out;
    for (const PenTap& t : pen_) out.push_back(t.vertex != kInvalidIndex ? mesh_.positions[t.vertex] : t.position);
    return out;
}

std::pair<Index, Index> RetopoMesh::nearest_edge(Vec3 p) const {
    std::pair<Index, Index> best{kInvalidIndex, kInvalidIndex};
    float best_d = 3.4e38f;
    for (std::size_t f = 0; f < mesh_.face_count(); ++f) {
        auto fv = mesh_.face(f);
        for (std::size_t i = 0; i < fv.size(); ++i) {
            const Vec3 a = mesh_.positions[fv[i]], b = mesh_.positions[fv[(i + 1) % fv.size()]];
            const Vec3 ab = b - a;
            const float t = std::clamp(dot(p - a, ab) / std::max(dot(ab, ab), 1e-20f), 0.0f, 1.0f);
            const float d = length_squared(a + ab * t - p);
            if (d < best_d) {
                best_d = d;
                best = {fv[i], fv[(i + 1) % fv.size()]};
            }
        }
    }
    return best;
}

Result<std::vector<Index>> RetopoMesh::insert_loop(Index a, Index b, float t) {
    if (!std::isfinite(t)) return Error{ErrorCode::InvalidArgument, "insert loop: t must be finite"};
    auto built = HalfEdgeMesh::build(mesh_);
    if (!built) return built.error();
    const HalfEdgeMesh& he = built.value();
    Index start = kInvalidIndex;
    for (Index h = 0; h < he.half_edges.size(); ++h) {
        if (he.half_edges[h].origin == a && he.target(h) == b) start = h;
    }
    if (start == kInvalidIndex) return Error{ErrorCode::InvalidArgument, "insert loop: (a, b) is not an edge"};
    t = std::clamp(t, 0.01f, 0.99f);
    checkpoint();

    // Walk the ring of quads, recording each cut edge as (a-side vertex,
    // other vertex) so every cut sits at t from the same side of the ring and
    // the new loop runs parallel to its neighbours. A ring may cross itself:
    // each quad can be passed once per pair of opposite edges (bit 0 = edges
    // 0/2, bit 1 = edges 1/3), and a quad passed both ways becomes four quads.
    using Cut = std::pair<Index, Index>;
    std::unordered_map<Index, int> pairs;  // quad -> pairs crossed
    auto local_index = [&](Index h) {
        const Index f = he.half_edges[h].face;
        int i = 0;
        for (Index g = he.face_half_edge[f]; g != h; g = he.half_edges[g].next) ++i;
        return i;
    };
    auto walk = [&](Index h, bool a_side_is_origin, std::vector<Cut>& cuts) {
        while (true) {
            const Index f = he.half_edges[h].face;
            if (he.face_size(f) != 4) return;  // ends on a non-quad: it gains the cut vertex
            const int bit = 1 << (local_index(h) & 1);
            int& crossed = pairs[f];
            if (crossed & bit) return;  // back where the ring started
            crossed |= bit;
            const Index opp = he.half_edges[he.half_edges[h].next].next;
            // In quad (a, b, c, d) with h = a->b, the opposite edge is c->d and
            // d is on a's side; walking from the reversed edge flips that.
            cuts.push_back(a_side_is_origin ? Cut{he.target(opp), he.half_edges[opp].origin}
                                            : Cut{he.half_edges[opp].origin, he.target(opp)});
            const Index twin = he.half_edges[opp].twin;
            if (twin == kInvalidIndex) return;
            h = twin;
        }
    };
    std::vector<Cut> forward{{a, b}}, backward;
    walk(start, true, forward);
    if (forward.size() > 1 && edge_key(forward.back().first, forward.back().second) == edge_key(a, b)) {
        forward.pop_back();  // closed ring: back at the start edge
    } else if (he.half_edges[start].twin != kInvalidIndex) {
        walk(he.half_edges[start].twin, false, backward);
    }
    std::vector<Cut> cuts(backward.rbegin(), backward.rend());
    cuts.insert(cuts.end(), forward.begin(), forward.end());

    // One new vertex per cut edge.
    std::unordered_map<std::uint64_t, Index> new_vertex;
    std::vector<Index> loop;
    for (const auto& [u, v] : cuts) {
        const std::uint64_t key = edge_key(u, v);
        if (new_vertex.count(key)) continue;
        const Index nv = mesh_.add_vertex(snap(lerp(mesh_.positions[u], mesh_.positions[v], t)));
        new_vertex.emplace(key, nv);
        loop.push_back(nv);
    }
    auto cut_of = [&](Index u, Index v) {
        const auto it = new_vertex.find(edge_key(u, v));
        return it == new_vertex.end() ? kInvalidIndex : it->second;
    };
    Mesh out;
    for (Index f = 0; f < he.face_count(); ++f) {
        std::vector<Index> c;
        const Index h0 = he.face_half_edge[f];
        Index h = h0;
        do {
            c.push_back(he.half_edges[h].origin);
            h = he.half_edges[h].next;
        } while (h != h0);
        const auto it = pairs.find(f);
        const int crossed = it == pairs.end() ? 0 : it->second;
        if (crossed == 3) {
            // Crossed both ways: four quads around a centre vertex.
            std::array<Index, 4> m{};
            Vec3 centre;
            for (int i = 0; i < 4; ++i) {
                m[i] = cut_of(c[i], c[(i + 1) % 4]);
                centre += mesh_.positions[m[i]] * 0.25f;
            }
            const Index centre_vertex = mesh_.add_vertex(snap(centre));
            for (int i = 0; i < 4; ++i) out.add_face({c[i], m[i], centre_vertex, m[(i + 3) % 4]});
        } else if (crossed != 0) {
            // Crossed once: split between the cuts on edges k and k + 2.
            const int k = crossed == 1 ? 0 : 1;
            const Index qa = c[k], qb = c[k + 1], qc = c[(k + 2) % 4], qd = c[(k + 3) % 4];
            const Index p = cut_of(qa, qb), q = cut_of(qc, qd);
            out.add_face({qa, p, q, qd});
            out.add_face({p, qb, qc, q});
        } else {
            // Untouched, or a non-quad where the ring ended: keep it, adding
            // any cut vertex on its edges so the mesh stays watertight.
            std::vector<Index> poly;
            for (std::size_t i = 0; i < c.size(); ++i) {
                poly.push_back(c[i]);
                const Index m = cut_of(c[i], c[(i + 1) % c.size()]);
                if (m != kInvalidIndex) poly.push_back(m);
            }
            out.add_face(poly);
        }
    }
    out.positions = mesh_.positions;
    mesh_ = std::move(out);
    return loop;
}

Result<std::vector<Index>> RetopoMesh::insert_loop_around(std::span<const Vec3> stroke) {
    if (stroke.size() < 3) return Error{ErrorCode::InvalidArgument, "loop around needs a stroke of 3+ points"};
    for (const Vec3& p : stroke) {
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) {
            return Error{ErrorCode::InvalidArgument, "loop around: stroke points must be finite"};
        }
    }
    if (mesh_.face_count() == 0) return Error{ErrorCode::InvalidArgument, "loop around: the cage has no faces"};
    std::unordered_map<std::uint64_t, std::vector<Index>> edge_faces;
    double edge_sum = 0;
    for (std::size_t f = 0; f < mesh_.face_count(); ++f) {
        auto fv = mesh_.face(f);
        for (std::size_t i = 0; i < fv.size(); ++i) {
            const Index p = fv[i], q = fv[(i + 1) % fv.size()];
            edge_faces[edge_key(p, q)].push_back(Index(f));
            edge_sum += distance(mesh_.positions[p], mesh_.positions[q]);
        }
    }
    const float mean_edge = float(edge_sum / double(mesh_.corner_count()));
    // Local index i of the edge (fv[i], fv[i + 1]) that faces f and g share, or -1.
    auto shared_edge = [&](Index f, Index g) {
        auto fv = mesh_.face(f);
        for (std::size_t i = 0; i < fv.size(); ++i) {
            const auto& on = edge_faces.at(edge_key(fv[i], fv[(i + 1) % fv.size()]));
            if (std::find(on.begin(), on.end(), g) != on.end()) return int(i);
        }
        return -1;
    };
    // Shortest run of faces from `from` (excluded) to `to` (included) across
    // edges, avoiding `avoid` except for `to`; empty if there is none.
    auto shortest = [&](Index from, Index to, const std::unordered_map<Index, std::size_t>& avoid) {
        std::unordered_map<Index, Index> parent{{from, from}};
        std::vector<Index> queue{from};
        for (std::size_t head = 0; head < queue.size() && !parent.count(to); ++head) {
            auto fv = mesh_.face(queue[head]);
            for (std::size_t i = 0; i < fv.size(); ++i) {
                for (Index g : edge_faces.at(edge_key(fv[i], fv[(i + 1) % fv.size()]))) {
                    if (parent.count(g) || (g != to && avoid.count(g))) continue;
                    parent.emplace(g, queue[head]);
                    queue.push_back(g);
                }
            }
        }
        std::vector<Index> run;
        if (!parent.count(to)) return run;
        for (Index f = to; f != from; f = parent.at(f)) run.push_back(f);
        std::reverse(run.begin(), run.end());
        return run;
    };

    // The faces under the stroke, sampled finer than the cage's edges, as a
    // simple path: revisiting a face drops the detour since its first visit.
    TriangleBVH cage(mesh_);
    // Clamped as a float: a degenerate cage (mean_edge 0) gives infinity, and int(inf) is undefined.
    const float wanted = polyline_length(stroke, true) / (0.25f * mean_edge) + 1;
    const int count = std::isfinite(wanted) ? int(std::clamp(wanted, 3.0f, 20000.0f)) : 20000;
    std::vector<Index> ring;
    std::unordered_map<Index, std::size_t> at;
    bool closed = false;
    auto visit = [&](Index f) {
        const auto it = at.find(f);
        if (it == at.end()) {
            at.emplace(f, ring.size());
            ring.push_back(f);
        } else if (it->second == 0 && ring.size() >= 3) {
            closed = true;  // back where the stroke started
        } else {
            for (std::size_t i = it->second + 1; i < ring.size(); ++i) at.erase(ring[i]);
            ring.resize(it->second + 1);
        }
    };
    for (const Vec3& p : resample_polyline(stroke, count, true)) {
        const auto hit = cage.closest_point(p);
        if (!hit || !(hit->distance <= 2 * mean_edge)) return Error{ErrorCode::InvalidArgument, "loop around: the stroke strays off the cage"};
        const Index f = cage.face_of(hit->triangle);
        if (ring.empty()) {
            visit(f);
            continue;
        }
        if (f == ring.back()) continue;
        const std::vector<Index> run = shared_edge(ring.back(), f) >= 0 ? std::vector<Index>{f} : shortest(ring.back(), f, {});
        if (run.empty()) return Error{ErrorCode::InvalidArgument, "loop around: the stroke crosses between unconnected parts"};
        for (Index g : run) {
            visit(g);
            if (closed) break;
        }
        if (closed) break;
    }
    if (!closed && ring.size() >= 2 && !(ring.size() >= 3 && shared_edge(ring.back(), ring.front()) >= 0)) {
        // The stroke ended short of its start: close the ring the shortest way round.
        std::vector<Index> run = shortest(ring.back(), ring.front(), at);
        if (run.empty()) return Error{ErrorCode::InvalidArgument, "loop around: the stroke does not close round a feature"};
        run.pop_back();  // the start face
        for (Index g : run) visit(g);
    }
    const std::size_t n = ring.size();
    if (n < 3) return Error{ErrorCode::InvalidArgument, "loop around: the stroke must go round at least three faces"};

    // Where the ring enters and leaves each face (local edge indices).
    std::vector<int> in(n), out(n);
    for (std::size_t i = 0; i < n; ++i) {
        const Index f = ring[i];
        if (mesh_.face_size(f) != 4) return Error{ErrorCode::InvalidArgument, "loop around: the ring crosses a face that is not a quad"};
        in[i] = shared_edge(f, ring[(i + n - 1) % n]);
        out[i] = shared_edge(f, ring[(i + 1) % n]);
        if (in[i] < 0 || out[i] < 0 || in[i] == out[i]) return Error{ErrorCode::InvalidArgument, "loop around: the ring turns back on itself"};
        auto fv = mesh_.face(f);
        if (edge_faces.at(edge_key(fv[out[i]], fv[(out[i] + 1) % 4])).size() != 2) {
            return Error{ErrorCode::InvalidArgument, "loop around: the ring crosses a non-manifold edge"};
        }
    }
    auto edge_at = [&](std::size_t i, int e) {
        auto fv = mesh_.face(ring[i]);
        return edge_key(fv[e], fv[(e + 1) % 4]);
    };
    for (std::size_t i = 0; i < n; ++i) {
        if (edge_at(i, out[i]) != edge_at((i + 1) % n, in[(i + 1) % n])) {
            return Error{ErrorCode::InvalidArgument, "loop around: neighbouring ring faces share more than one edge"};
        }
    }

    checkpoint();
    // One vertex in the middle of each edge between ring faces.
    std::unordered_map<std::uint64_t, Index> cut;
    for (std::size_t i = 0; i < n; ++i) {
        auto fv = mesh_.face(ring[i]);
        const Index p = fv[out[i]], q = fv[(out[i] + 1) % 4];
        cut.emplace(edge_key(p, q), mesh_.add_vertex(snap(lerp(mesh_.positions[p], mesh_.positions[q], 0.5f))));
    }
    auto cut_of = [&](Index p, Index q) { return cut.at(edge_key(p, q)); };
    std::vector<Index> loop, centre(n, kInvalidIndex);
    Mesh rebuilt;
    for (Index f = 0; f < mesh_.face_count(); ++f) {
        const auto it = at.find(f);
        if (it == at.end()) {
            rebuilt.add_face(mesh_.face(f));
            continue;
        }
        const std::size_t i = it->second;
        std::array<Index, 4> c{};
        std::copy_n(mesh_.face(f).begin(), 4, c.begin());
        if ((out[i] - in[i] + 4) % 4 == 2) {
            // Straight across: two quads either side of the cut.
            const int k = in[i];
            const Index qa = c[k], qb = c[(k + 1) % 4], qc = c[(k + 2) % 4], qd = c[(k + 3) % 4];
            const Index p = cut_of(qa, qb), q = cut_of(qc, qd);
            rebuilt.add_face({qa, p, q, qd});
            rebuilt.add_face({p, qb, qc, q});
        } else {
            // Round the corner at c[k + 1]: three quads about a centre, which
            // the loop passes through (the quarter at the corner, two halves).
            const int k = (in[i] + 1) % 4 == out[i] ? in[i] : out[i];
            const Index c0 = c[k], c1 = c[(k + 1) % 4], c2 = c[(k + 2) % 4], c3 = c[(k + 3) % 4];
            const Index m = cut_of(c0, c1), e = cut_of(c1, c2);
            centre[i] = mesh_.add_vertex(snap(mesh_.positions[m] + mesh_.positions[e] - mesh_.positions[c1]));
            rebuilt.add_face({m, c1, e, centre[i]});
            rebuilt.add_face({e, c2, c3, centre[i]});
            rebuilt.add_face({c3, c0, m, centre[i]});
        }
    }
    rebuilt.positions = mesh_.positions;
    // The loop in ring order: each face's entry cut, then its centre if it turns.
    for (std::size_t i = 0; i < n; ++i) {
        auto fv = mesh_.face(ring[i]);
        loop.push_back(cut_of(fv[in[i]], fv[(in[i] + 1) % 4]));
        if (centre[i] != kInvalidIndex) loop.push_back(centre[i]);
    }
    mesh_ = std::move(rebuilt);
    return loop;
}

void RetopoMesh::move_vertex(Index v, Vec3 p) {
    if (v >= mesh_.vertex_count()) return;
    checkpoint();
    mesh_.positions[v] = snap(p);
}

void RetopoMesh::relax(int iterations, bool include_boundary) {
    if (iterations <= 0) return;
    checkpoint();
    std::unordered_map<std::uint64_t, int> uses;
    for (std::size_t f = 0; f < mesh_.face_count(); ++f) {
        auto fv = mesh_.face(f);
        for (std::size_t i = 0; i < fv.size(); ++i) ++uses[edge_key(fv[i], fv[(i + 1) % fv.size()])];
    }
    std::vector<char> boundary(mesh_.vertex_count(), 0);
    for (const auto& [key, count] : uses) {
        if (count == 1) boundary[key >> 32] = boundary[key & 0xFFFFFFFFu] = 1;
    }
    const VertexAdjacency adj = VertexAdjacency::build(mesh_);
    std::vector<Vec3> next(mesh_.vertex_count());
    for (int it = 0; it < iterations; ++it) {
        for (Index v = 0; v < mesh_.vertex_count(); ++v) {
            next[v] = mesh_.positions[v];
            auto nb = adj.of(v);
            if (nb.empty() || (boundary[v] && !include_boundary)) continue;
            Vec3 avg;
            for (Index u : nb) avg += mesh_.positions[u];
            Vec3 d = avg / float(nb.size()) - mesh_.positions[v];
            const Vec3 n = normal_at(mesh_.positions[v]);
            d -= n * dot(d, n);
            next[v] = snap(mesh_.positions[v] + d * 0.5f);
        }
        mesh_.positions.swap(next);
    }
}

void RetopoMesh::delete_face(Index f) {
    if (f >= mesh_.face_count()) return;
    checkpoint();
    Mesh out;
    out.positions = mesh_.positions;
    for (std::size_t g = 0; g < mesh_.face_count(); ++g) {
        if (g != f) out.add_face(mesh_.face(g));
    }
    mesh_ = std::move(out);
    compact();
}

void RetopoMesh::compact() {
    std::vector<Index> remap(mesh_.vertex_count(), kInvalidIndex);
    Mesh out;
    std::vector<Index> c;
    for (std::size_t f = 0; f < mesh_.face_count(); ++f) {
        c.clear();
        for (Index v : mesh_.face(f)) {
            if (remap[v] == kInvalidIndex) remap[v] = out.add_vertex(mesh_.positions[v]);
            c.push_back(remap[v]);
        }
        out.add_face(c);
    }
    for (Index& v : last_contour_) v = v < remap.size() ? remap[v] : kInvalidIndex;
    if (std::find(last_contour_.begin(), last_contour_.end(), kInvalidIndex) != last_contour_.end()) last_contour_.clear();
    mesh_ = std::move(out);
}

void RetopoMesh::commit(Snapshot before) {
    undo_.push_back(std::move(before));  // the only step that can throw: nothing has changed yet
    while (undo_.size() > undo_limit) undo_.erase(undo_.begin());
    redo_.clear();
    quad_pen_lift();
    end_slide();
    tweak_.reset();
}

// Moves the live cage onto `to` and the newest step of `from` into its place.
// The slot is made first, so a failed allocation leaves both histories intact.
bool RetopoMesh::step_history(std::vector<Snapshot>& from, std::vector<Snapshot>& to) {
    if (from.empty()) return false;
    to.emplace_back();
    quad_pen_lift();
    end_slide();
    tweak_.reset();
    std::swap(to.back().mesh, mesh_);
    std::swap(to.back().last_contour, last_contour_);
    mesh_ = std::move(from.back().mesh);
    last_contour_ = std::move(from.back().last_contour);
    from.pop_back();
    return true;
}

bool RetopoMesh::undo() { return step_history(undo_, redo_); }
bool RetopoMesh::redo() { return step_history(redo_, undo_); }

Result<RetopoMesh::EdgeLoop> RetopoMesh::edge_loop(Index a, Index b) const {
    std::unordered_map<std::uint64_t, std::vector<Index>> edge_faces;
    for (std::size_t f = 0; f < mesh_.face_count(); ++f) {
        auto fv = mesh_.face(f);
        for (std::size_t i = 0; i < fv.size(); ++i) edge_faces[edge_key(fv[i], fv[(i + 1) % fv.size()])].push_back(Index(f));
    }
    if (a == b || !edge_faces.count(edge_key(a, b))) return Error{ErrorCode::InvalidArgument, "edge loop: (a, b) is not an edge"};
    const VertexAdjacency adj = VertexAdjacency::build(mesh_);
    std::vector<char> border(mesh_.vertex_count(), 0);
    for (const auto& [key, faces] : edge_faces) {
        if (faces.size() == 1) border[key >> 32] = border[key & 0xFFFFFFFFu] = 1;
    }
    // The vertex after u -> v: v's one neighbour that is neither u nor next to
    // v in a face beside edge (u, v). Defined across interior valence-4
    // vertices, and along a border across valence-3 border vertices.
    auto next = [&](Index u, Index v) {
        const auto& faces = edge_faces.at(edge_key(u, v));
        const auto nb = adj.of(v);
        const bool straight = border[v] ? nb.size() == 3 && faces.size() == 1 : nb.size() == 4 && faces.size() == 2;
        if (!straight) return kInvalidIndex;
        Index w = kInvalidIndex;
        for (Index x : nb) {
            bool beside = x == u;
            for (Index f : faces) {
                auto fv = mesh_.face(f);
                const std::size_t m = fv.size();
                for (std::size_t i = 0; i < m; ++i) {
                    if (fv[i] == v && (fv[(i + 1) % m] == x || fv[(i + m - 1) % m] == x)) beside = true;
                }
            }
            if (beside) continue;
            if (w != kInvalidIndex) return kInvalidIndex;  // ambiguous
            w = x;
        }
        return w;
    };
    EdgeLoop loop;
    std::vector<Index>& v = loop.vertices;
    v = {a, b};
    std::unordered_set<Index> seen{a, b};
    for (Index u = a, cur = b;;) {
        const Index w = next(u, cur);
        if (w == a && v.size() > 2 && next(cur, a) == b) {
            loop.closed = true;
            break;
        }
        if (w == kInvalidIndex || !seen.insert(w).second) break;
        v.push_back(w);
        u = cur;
        cur = w;
    }
    if (!loop.closed) {
        std::vector<Index> back;
        for (Index u = b, cur = a;;) {
            const Index w = next(u, cur);
            if (w == kInvalidIndex || !seen.insert(w).second) break;
            back.push_back(w);
            u = cur;
            cur = w;
        }
        v.insert(v.begin(), back.rbegin(), back.rend());
    }
    return loop;
}

Result<Vec3> RetopoMesh::begin_slide(Index a, Index b) {
    auto found = edge_loop(a, b);
    if (!found) return found.error();
    const EdgeLoop& loop = found.value();
    const std::size_t n = loop.vertices.size();
    std::unordered_map<Index, std::size_t> slot;
    for (std::size_t i = 0; i < n; ++i) slot.emplace(loop.vertices[i], i);
    // The loop runs a -> b. A face winding p -> q along it lies on the positive
    // side, a face winding q -> p on the negative side; each loop vertex slides
    // toward its other neighbour in those faces.
    std::vector<Index> positive(n, kInvalidIndex), negative(n, kInvalidIndex);
    for (std::size_t f = 0; f < mesh_.face_count(); ++f) {
        auto fv = mesh_.face(f);
        const std::size_t m = fv.size();
        for (std::size_t i = 0; i < m; ++i) {
            const auto ip = slot.find(fv[i]), iq = slot.find(fv[(i + 1) % m]);
            if (ip == slot.end() || iq == slot.end()) continue;
            const std::size_t sp = ip->second, sq = iq->second;
            const bool forward = sq == sp + 1 || (loop.closed && sp == n - 1 && sq == 0);
            const bool backward = sp == sq + 1 || (loop.closed && sq == n - 1 && sp == 0);
            if (!forward && !backward) continue;
            auto& side = forward ? positive : negative;
            if (side[sp] == kInvalidIndex) side[sp] = fv[(i + m - 1) % m];
            if (side[sq] == kInvalidIndex) side[sq] = fv[(i + 2) % m];
        }
    }
    Slide slide;
    slide.vertices = loop.vertices;
    for (std::size_t i = 0; i < n; ++i) {
        const Vec3 o = mesh_.positions[loop.vertices[i]];
        slide.origin.push_back(o);
        slide.positive.push_back(positive[i] != kInvalidIndex ? mesh_.positions[positive[i]] : o);
        slide.negative.push_back(negative[i] != kInvalidIndex ? mesh_.positions[negative[i]] : o);
    }
    // How far t = 1 moves the middle of edge (a, b).
    const std::size_t sa = slot.at(a), sb = slot.at(b);
    Vec3 axis = (slide.positive[sa] - slide.origin[sa] + slide.positive[sb] - slide.origin[sb]) * 0.5f;
    if (length_squared(axis) == 0) axis = (slide.origin[sa] - slide.negative[sa] + slide.origin[sb] - slide.negative[sb]) * 0.5f;
    // The undo step is taken on the first real move, so a slide that never
    // moves leaves the history (and its redo branch) alone.
    quad_pen_lift();
    slide_ = std::move(slide);
    return axis;
}

void RetopoMesh::update_slide(float t) {
    if (!slide_ || !std::isfinite(t)) return;  // a NaN from the shell moves nothing
    t = std::clamp(t, -0.99f, 0.99f);
    if (t != 0 && !slide_->recorded) {
        Slide s = *slide_;  // copy, so a failed checkpoint leaves the slide intact
        checkpoint();       // ends the slide, so carry it over
        s.recorded = true;
        slide_ = std::move(s);
    }
    if (!slide_->recorded) return;
    const Slide& s = *slide_;
    for (std::size_t i = 0; i < s.vertices.size(); ++i) {
        const Vec3 target = t >= 0 ? s.positive[i] : s.negative[i];
        mesh_.positions[s.vertices[i]] = t == 0 ? s.origin[i] : snap(lerp(s.origin[i], target, std::abs(t)));
    }
}

Status RetopoMesh::slide_loop(Index a, Index b, float t) {
    auto axis = begin_slide(a, b);
    if (!axis) return axis.error();
    update_slide(t);
    end_slide();
    return Status::ok();
}

RetopoStats RetopoMesh::stats() const {
    if (!mirror_x) return retopo_stats(mesh_);
    const MirrorResult m = mirrored();
    RetopoStats s = retopo_stats(m.mesh);
    s.mirror_crossing_faces = m.crossing_faces;
    return s;
}

MirrorResult RetopoMesh::mirrored() const {
    return mirrored_x(mesh_, mirror_tolerance > 0 ? mirror_tolerance : weld_radius);
}

Mesh RetopoMesh::output() const { return mirror_x ? mirrored().mesh : mesh_; }

Index RetopoMesh::nearest_face(Vec3 p, float radius) const {
    if (mesh_.face_count() == 0 || !(radius >= 0)) return kInvalidIndex;
    const TriangleBVH cage(mesh_);
    const auto hit = cage.closest_point(p);
    if (!hit || !(hit->distance <= radius)) return kInvalidIndex;
    return cage.face_of(hit->triangle);
}

Status RetopoMesh::begin_tweak(Index v) {
    if (v >= mesh_.vertex_count()) return Error{ErrorCode::InvalidArgument, "tweak: no such cage vertex"};
    quad_pen_lift();
    end_slide();
    tweak_ = Tweak{v, mesh_.positions[v], false, {}};
    return Status::ok();
}

void RetopoMesh::update_tweak(Vec3 p) {
    if (!tweak_ || !std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return;
    const Vec3 q = snap(p);
    if (!tweak_->recorded) {
        if (q == mesh_.positions[tweak_->vertex]) return;  // nothing moved yet: record nothing
        // The undo step clears the redo history; keep it for cancel_tweak.
        Tweak t{tweak_->vertex, tweak_->origin, true, {}};
        t.redo.swap(redo_);
        try {
            checkpoint();  // ends the tweak, so carry it over
        } catch (...) {
            redo_.swap(t.redo);
            throw;
        }
        tweak_ = std::move(t);
    }
    mesh_.positions[tweak_->vertex] = q;
}

Index RetopoMesh::tweak_candidate(float merge_radius) const {
    if (!tweak_ || !(merge_radius > 0)) return kInvalidIndex;
    const Index v = tweak_->vertex;
    Index best = kInvalidIndex;
    float best_d = merge_radius * merge_radius;
    for (Index u = 0; u < mesh_.vertex_count(); ++u) {
        const float d = length_squared(mesh_.positions[u] - mesh_.positions[v]);
        if (u != v && d <= best_d) {
            best_d = d;
            best = u;
        }
    }
    return best;
}

Result<RetopoMesh::TweakEnd> RetopoMesh::end_tweak(float merge_radius) {
    if (!tweak_) return TweakEnd{};
    TweakEnd out;
    out.moved = tweak_->recorded;
    const Index v = tweak_->vertex;
    const Vec3 origin = tweak_->origin;
    const Index onto = out.moved ? tweak_candidate(merge_radius) : kInvalidIndex;
    tweak_.reset();
    if (onto == kInvalidIndex) return out;
    auto s = weld(v, onto, origin);  // part of the drag's undo step
    if (!s) return s.error();
    out.merged = true;
    return out;
}

void RetopoMesh::cancel_tweak() {
    if (!tweak_) return;
    Tweak t = std::move(*tweak_);
    tweak_.reset();
    if (!t.recorded || undo_.empty()) return;
    mesh_ = std::move(undo_.back().mesh);
    last_contour_ = std::move(undo_.back().last_contour);
    undo_.pop_back();
    redo_ = std::move(t.redo);
}

Status RetopoMesh::weld(Index from, Index onto, Vec3 from_origin) {
    Mesh out;
    out.positions = mesh_.positions;
    std::vector<Vec3> before = mesh_.positions;  // the cage as it was before the drag
    before[from] = from_origin;
    std::set<std::vector<Index>> seen;  // each face's sorted corners, to drop duplicates
    std::vector<Index> c, sorted;
    for (std::size_t f = 0; f < mesh_.face_count(); ++f) {
        auto fv = mesh_.face(f);
        c.assign(fv.begin(), fv.end());
        const bool touched = std::find(c.begin(), c.end(), from) != c.end();
        std::replace(c.begin(), c.end(), from, onto);
        c.erase(std::unique(c.begin(), c.end()), c.end());
        while (c.size() > 1 && c.front() == c.back()) c.pop_back();
        if (c.size() < 3) continue;  // collapsed onto an edge or a point
        sorted = c;
        std::sort(sorted.begin(), sorted.end());
        if (std::adjacent_find(sorted.begin(), sorted.end()) != sorted.end()) {
            return Error{ErrorCode::InvalidArgument, "tweak: welding there would pinch a face; the vertex stays where it was dropped"};
        }
        if (!seen.insert(sorted).second) continue;
        // A face that the drag and weld turn over (or flatten to nothing)
        // folds across its neighbours.
        if (touched && !(dot(newell_normal(mesh_.positions, c), newell_normal(before, fv)) > 0)) {
            return Error{ErrorCode::InvalidArgument, "tweak: welding there would fold a face over; the vertex stays where it was dropped"};
        }
        out.add_face(c);
    }
    // Only a weld that breaks the cage is refused: an already broken one may still be mended.
    if (HalfEdgeMesh::build(mesh_).is_ok() && !HalfEdgeMesh::build(out).is_ok()) {
        return Error{ErrorCode::InvalidArgument, "tweak: welding there would make the cage non-manifold; the vertex stays where it was dropped"};
    }
    for (Index& v : last_contour_) {
        if (v == from) v = onto;
    }
    mesh_ = std::move(out);
    compact();  // drops the welded-away vertex
    return Status::ok();
}

}  // namespace cruth

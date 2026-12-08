// SPDX-License-Identifier: MIT
#include "cruth/cruth.h"

#include <algorithm>
#include <cmath>
#include <exception>
#include <memory>
#include <new>
#include <string>

#include "cruth/document.hpp"
#include "cruth/mesh_io.hpp"
#include "cruth/primitives.hpp"
#include "cruth/project.hpp"
#include "cruth/retopo.hpp"

struct CruthRetopo {
    cruth::RetopoMesh retopo;
    explicit CruthRetopo(const cruth::Mesh& reference) : retopo(reference) {}
    CruthRetopo(const cruth::Mesh& reference, const cruth::RetopoState& state) : retopo(reference, state) {}
};

// Owns its document; a document made from a capture is held by pointer.
struct CruthDocument {
    std::unique_ptr<cruth::Document> owned;
    cruth::Document& doc;
    explicit CruthDocument(cruth::Mesh mesh) : owned(std::make_unique<cruth::Document>(std::move(mesh))), doc(*owned) {}
    explicit CruthDocument(std::unique_ptr<cruth::Document> d) : owned(std::move(d)), doc(*owned) {}
};

struct CruthMesh {
    cruth::Mesh mesh;
};

struct CruthProject {
    cruth::ProjectSnapshot project;
};

namespace {

thread_local std::string g_last_error;

CruthStatus fail(CruthStatus status, std::string message) {
    g_last_error = std::move(message);
    return status;
}

CruthStatus from_error(const cruth::Error& e) {
    switch (e.code) {
        case cruth::ErrorCode::InvalidArgument: return fail(CRUTH_ERROR_INVALID_ARGUMENT, e.message);
        case cruth::ErrorCode::Io: return fail(CRUTH_ERROR_IO, e.message);
        case cruth::ErrorCode::Parse: return fail(CRUTH_ERROR_PARSE, e.message);
        case cruth::ErrorCode::UnsupportedFormat: return fail(CRUTH_ERROR_UNSUPPORTED_FORMAT, e.message);
        case cruth::ErrorCode::NonManifold: return fail(CRUTH_ERROR_NON_MANIFOLD, e.message);
        case cruth::ErrorCode::OutOfMemory: return fail(CRUTH_ERROR_OUT_OF_MEMORY, e.message);
        case cruth::ErrorCode::Internal: return fail(CRUTH_ERROR_INTERNAL, e.message);
    }
    return fail(CRUTH_ERROR_INTERNAL, e.message);
}

// Runs fn and converts any escaping C++ exception into a status.
template <typename Fn>
CruthStatus guarded(Fn&& fn) {
    try {
        g_last_error.clear();
        return fn();
    } catch (const std::bad_alloc&) {
        return fail(CRUTH_ERROR_OUT_OF_MEMORY, "out of memory");
    } catch (const std::exception& e) {
        return fail(CRUTH_ERROR_INTERNAL, e.what());
    } catch (...) {
        return fail(CRUTH_ERROR_INTERNAL, "unknown error");
    }
}

template <typename T, typename Fn>
T guarded_value(T fallback, Fn&& fn) noexcept {
    try {
        return fn();
    } catch (...) {
        return fallback;
    }
}

cruth::Vec3 to_core(CruthVec3 v) { return {v.x, v.y, v.z}; }
CruthVec3 to_c(cruth::Vec3 v) { return {v.x, v.y, v.z}; }

cruth::Curve falloff_curve(CruthFalloff f) {
    switch (f) {
        case CRUTH_FALLOFF_SPHERE: return cruth::Curve::sphere_falloff();
        case CRUTH_FALLOFF_LINEAR: return cruth::Curve::linear_falloff();
        case CRUTH_FALLOFF_SHARP: return cruth::Curve::sharp_falloff();
        case CRUTH_FALLOFF_CONSTANT: return cruth::Curve::constant(1.0f);
        case CRUTH_FALLOFF_SMOOTH: break;
    }
    return cruth::Curve::smooth_falloff();
}

std::vector<cruth::Vec3> to_points(const CruthVec3* pts, uint32_t count) {
    std::vector<cruth::Vec3> out;
    out.reserve(count);
    for (uint32_t i = 0; i < count; ++i) out.push_back(to_core(pts[i]));
    return out;
}

// Unique polygon edges of faces first_face onward, as 6 floats each; returns the edge count.
size_t copy_edge_segments(const cruth::Mesh& m, std::size_t first_face, float* out, size_t float_capacity) {
    std::vector<std::uint64_t> keys;
    for (std::size_t f = first_face; f < m.face_count(); ++f) {
        auto fv = m.face(f);
        for (std::size_t i = 0; i < fv.size(); ++i) {
            cruth::Index a = fv[i], b = fv[(i + 1) % fv.size()];
            if (a > b) std::swap(a, b);
            keys.push_back((std::uint64_t(a) << 32) | b);
        }
    }
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    const std::size_t room = out ? float_capacity / 6 : 0;
    for (std::size_t e = 0; e < keys.size() && e < room; ++e) {
        const cruth::Vec3 a = m.positions[keys[e] >> 32], b = m.positions[keys[e] & 0xFFFFFFFFu];
        float* o = out + e * 6;
        o[0] = a.x; o[1] = a.y; o[2] = a.z;
        o[3] = b.x; o[4] = b.y; o[5] = b.z;
    }
    return keys.size();
}

size_t copy_points(const std::vector<cruth::Vec3>& points, CruthVec3* out, size_t capacity) {
    for (std::size_t i = 0; out && i < points.size() && i < capacity; ++i) out[i] = to_c(points[i]);
    return points.size();
}

bool valid_brush_type(CruthBrushType t) { return t >= CRUTH_BRUSH_STANDARD && t <= CRUTH_BRUSH_MASK; }

CruthStatus make_document(cruth::Mesh mesh, CruthDocument** out) {
    *out = new CruthDocument(std::move(mesh));
    return CRUTH_OK;
}

}  // namespace

extern "C" {

const char* cruth_version(void) { return "0.1.0"; }

const char* cruth_status_string(CruthStatus status) {
    switch (status) {
        case CRUTH_OK: return "ok";
        case CRUTH_ERROR_INVALID_ARGUMENT: return "invalid argument";
        case CRUTH_ERROR_IO: return "i/o error";
        case CRUTH_ERROR_PARSE: return "parse error";
        case CRUTH_ERROR_UNSUPPORTED_FORMAT: return "unsupported format";
        case CRUTH_ERROR_NON_MANIFOLD: return "non-manifold mesh";
        case CRUTH_ERROR_OUT_OF_MEMORY: return "out of memory";
        case CRUTH_ERROR_INTERNAL: return "internal error";
    }
    return "unknown status";
}

const char* cruth_last_error(void) { return g_last_error.c_str(); }

CruthBrush cruth_brush_default(CruthBrushType type) {
    CruthBrush b{};
    b.type = valid_brush_type(type) ? type : CRUTH_BRUSH_STANDARD;
    b.falloff = CRUTH_FALLOFF_SMOOTH;
    b.radius = 0.15f;
    b.strength = 0.5f;
    b.spacing = 0.15f;
    b.invert = false;
    b.pressure_affects_radius = false;
    b.pressure_affects_strength = true;
    b.respect_mask = true;
    b.symmetry = CRUTH_SYMMETRY_X;
    b.radial_count = 1;
    b.radial_axis = 1;
    if (b.type == CRUTH_BRUSH_SMOOTH) b.strength = 0.7f;
    if (b.type == CRUTH_BRUSH_GRAB) b.radius = 0.3f;
    return b;
}

CruthStatus cruth_document_create_sphere(int32_t levels, float radius, CruthDocument** out) {
    if (!out || radius <= 0) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "out must be non-null and radius > 0");
    *out = nullptr;
    return guarded([&] { return make_document(cruth::make_quad_sphere(levels, radius), out); });
}

CruthStatus cruth_document_create_cube(int32_t divisions, float size, CruthDocument** out) {
    if (!out || size <= 0) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "out must be non-null and size > 0");
    *out = nullptr;
    return guarded([&] { return make_document(cruth::make_dense_cube(divisions, size), out); });
}

CruthStatus cruth_document_create_plane(int32_t divisions, float size, CruthDocument** out) {
    if (!out || size <= 0) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "out must be non-null and size > 0");
    *out = nullptr;
    return guarded([&] { return make_document(cruth::make_plane(divisions, size), out); });
}

CruthStatus cruth_document_load(const char* path, CruthDocument** out) {
    if (!out || !path) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    *out = nullptr;
    return guarded([&] {
        auto doc = cruth::Document::load(path);  // meshes and .cruth projects
        if (!doc) return from_error(doc.error());
        *out = new CruthDocument(std::move(doc).value());
        return CRUTH_OK;
    });
}

CruthStatus cruth_document_save(const CruthDocument* doc, const char* path) {
    if (!doc || !path) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    return guarded([&] {
        auto status = doc->doc.save(path);
        return status ? CRUTH_OK : from_error(status.error());
    });
}

void cruth_document_destroy(CruthDocument* doc) { delete doc; }

CruthStatus cruth_document_snapshot(const CruthDocument* doc, CruthMesh** out) {
    if (!out) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    *out = nullptr;
    if (!doc) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    return guarded([&] {
        *out = new CruthMesh{doc->doc.mesh()};
        return CRUTH_OK;
    });
}

CruthStatus cruth_mesh_save(const CruthMesh* mesh, const char* path) {
    if (!mesh || !path) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    return guarded([&] {
        auto status = cruth::save_mesh(mesh->mesh, path);
        return status ? CRUTH_OK : from_error(status.error());
    });
}

void cruth_mesh_destroy(CruthMesh* mesh) { delete mesh; }

size_t cruth_document_vertex_count(const CruthDocument* doc) { return doc ? doc->doc.mesh().vertex_count() : 0; }

size_t cruth_document_triangle_count(const CruthDocument* doc) {
    return doc ? doc->doc.mesh().triangle_count() : 0;
}

uint64_t cruth_document_geometry_revision(const CruthDocument* doc) { return doc ? doc->doc.geometry_revision() : 0; }
uint64_t cruth_document_topology_revision(const CruthDocument* doc) { return doc ? doc->doc.topology_revision() : 0; }

CruthStatus cruth_document_copy_vertices(const CruthDocument* doc, float* out, size_t float_capacity) {
    if (!doc || !out) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    const auto& mesh = doc->doc.mesh();
    const auto& normals = doc->doc.normals();
    const auto& mask = doc->doc.mask();
    if (float_capacity < mesh.vertex_count() * 7) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "buffer too small");
    for (std::size_t i = 0; i < mesh.vertex_count(); ++i) {
        float* o = out + i * 7;
        o[0] = mesh.positions[i].x;
        o[1] = mesh.positions[i].y;
        o[2] = mesh.positions[i].z;
        o[3] = normals[i].x;
        o[4] = normals[i].y;
        o[5] = normals[i].z;
        o[6] = mask[i];
    }
    return CRUTH_OK;
}

CruthStatus cruth_document_copy_triangles(const CruthDocument* doc, uint32_t* out, size_t index_capacity) {
    if (!doc || !out) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    return guarded([&] {
        const auto& mesh = doc->doc.mesh();
        if (index_capacity < mesh.triangle_count() * 3) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "buffer too small");
        std::size_t k = 0;
        for (std::size_t f = 0; f < mesh.face_count(); ++f) {
            auto fv = mesh.face(f);
            for (std::size_t i = 1; i + 1 < fv.size(); ++i) {
                out[k++] = fv[0];
                out[k++] = fv[i];
                out[k++] = fv[i + 1];
            }
        }
        return CRUTH_OK;
    });
}

size_t cruth_document_edge_count(const CruthDocument* doc) {
    if (!doc) return 0;
    return guarded_value<size_t>(0, [&] { return doc->doc.edges().size() / 2; });
}

CruthStatus cruth_document_copy_edges(const CruthDocument* doc, uint32_t* out, size_t index_capacity) {
    if (!doc || !out) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    return guarded([&] {
        const auto& edges = doc->doc.edges();
        if (index_capacity < edges.size()) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "buffer too small");
        std::copy(edges.begin(), edges.end(), out);
        return CRUTH_OK;
    });
}

void cruth_document_bounds(const CruthDocument* doc, CruthVec3* min, CruthVec3* max) {
    cruth::Bounds b;
    if (doc) b = doc->doc.mesh().bounds();
    if (b.empty()) b.lo = b.hi = {};
    if (min) *min = to_c(b.lo);
    if (max) *max = to_c(b.hi);
}

bool cruth_document_raycast(const CruthDocument* doc, CruthVec3 origin, CruthVec3 direction, CruthRayHit* hit) {
    if (!doc) return false;
    return guarded_value(false, [&] {
        auto h = doc->doc.raycast(to_core(origin), to_core(direction));
        if (!h) return false;
        if (hit) *hit = {to_c(h->position), to_c(h->normal), h->distance};
        return true;
    });
}

CruthStatus cruth_stroke_begin(CruthDocument* doc, const CruthBrush* brush) {
    if (!doc || !brush) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    if (!valid_brush_type(brush->type)) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "unknown brush type");
    if (!(brush->radius > 0)) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "radius must be > 0");
    return guarded([&] {
        cruth::BrushSettings s;
        s.type = static_cast<cruth::BrushType>(brush->type);
        s.radius = brush->radius;
        s.strength = std::clamp(brush->strength, 0.0f, 1.0f);
        s.spacing = brush->spacing > 0 ? brush->spacing : 0.15f;
        s.invert = brush->invert;
        s.falloff = falloff_curve(brush->falloff);
        s.pressure_affects_radius = brush->pressure_affects_radius;
        s.pressure_affects_strength = brush->pressure_affects_strength;
        s.respect_mask = brush->respect_mask;
        s.symmetry.x = brush->symmetry & CRUTH_SYMMETRY_X;
        s.symmetry.y = brush->symmetry & CRUTH_SYMMETRY_Y;
        s.symmetry.z = brush->symmetry & CRUTH_SYMMETRY_Z;
        s.symmetry.radial_count = std::clamp(brush->radial_count, 1, 64);
        s.symmetry.radial_axis = std::clamp(brush->radial_axis, 0, 2);
        doc->doc.begin_stroke(s);
        return CRUTH_OK;
    });
}

CruthStatus cruth_stroke_add_sample(CruthDocument* doc, const CruthStrokeSample* sample) {
    if (!doc || !sample) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    return guarded([&] {
        doc->doc.add_stroke_sample({to_core(sample->position), std::clamp(sample->pressure, 0.0f, 1.0f)});
        return CRUTH_OK;
    });
}

CruthStatus cruth_stroke_end(CruthDocument* doc) {
    if (!doc) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    return guarded([&] {
        doc->doc.end_stroke();
        return CRUTH_OK;
    });
}

void cruth_mask_clear(CruthDocument* doc) {
    if (doc) doc->doc.clear_mask();
}

void cruth_mask_invert(CruthDocument* doc) {
    if (doc) doc->doc.invert_mask();
}

CruthStatus cruth_document_subdivide(CruthDocument* doc, int32_t levels) {
    if (!doc || levels < 1 || levels > 4) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "levels must be 1..4");
    return guarded([&] {
        auto status = doc->doc.subdivide(levels);
        return status ? CRUTH_OK : from_error(status.error());
    });
}

int32_t cruth_document_level_count(const CruthDocument* doc) { return doc ? doc->doc.level_count() : 0; }
int32_t cruth_document_level(const CruthDocument* doc) { return doc ? doc->doc.level() : 0; }

CruthStatus cruth_document_set_level(CruthDocument* doc, int32_t level) {
    if (!doc) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    return guarded([&] {
        auto status = doc->doc.set_level(level);
        return status ? CRUTH_OK : from_error(status.error());
    });
}

void cruth_document_set_base_locked(CruthDocument* doc, bool locked) {
    if (doc) doc->doc.set_base_locked(locked);
}

bool cruth_document_base_locked(const CruthDocument* doc) { return doc && doc->doc.base_locked(); }

CruthStatus cruth_document_voxel_remesh(CruthDocument* doc, int32_t resolution) {
    if (!doc || resolution < 8 || resolution > 512) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "resolution must be 8..512");
    return guarded([&] {
        cruth::VoxelRemeshOptions options;
        options.resolution = resolution;
        auto result = doc->doc.voxel_remesh(options);
        return result ? CRUTH_OK : from_error(result.error());
    });
}

CruthStatus cruth_document_quad_remesh(CruthDocument* doc, uint64_t target_faces, bool preserve_sharp) {
    if (!doc || target_faces < 8) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "target must be >= 8 faces");
    return guarded([&] {
        cruth::QuadRemeshOptions options;
        options.target_faces = static_cast<std::size_t>(target_faces);
        options.preserve_sharp = preserve_sharp;
        auto result = doc->doc.quad_remesh(options);
        return result ? CRUTH_OK : from_error(result.error());
    });
}

CruthStatus cruth_document_quad_remesh_ex(CruthDocument* doc, const CruthQuadRemeshOptions* options) {
    if (!doc || !options || options->target_faces < 8) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "target must be >= 8 faces");
    if (options->guide_stroke_count && (!options->guide_points || !options->guide_stroke_sizes)) {
        return fail(CRUTH_ERROR_INVALID_ARGUMENT, "guide strokes need points and sizes");
    }
    return guarded([&] {
        cruth::QuadRemeshOptions o;
        o.target_faces = static_cast<std::size_t>(options->target_faces);
        o.preserve_sharp = options->preserve_sharp;
        std::size_t offset = 0;
        for (uint32_t s = 0; s < options->guide_stroke_count; ++s) {
            std::vector<cruth::Vec3> stroke;
            for (uint32_t i = 0; i < options->guide_stroke_sizes[s]; ++i) stroke.push_back(to_core(options->guide_points[offset + i]));
            offset += options->guide_stroke_sizes[s];
            if (stroke.size() >= 2) o.guide_strokes.push_back(std::move(stroke));
        }
        auto result = doc->doc.quad_remesh(o, options->detail_levels);
        return result ? CRUTH_OK : from_error(result.error());
    });
}

CruthStatus cruth_retopo_begin(CruthDocument* doc, CruthRetopo** out) {
    if (!doc || !out) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    *out = nullptr;
    return guarded([&] {
        *out = new CruthRetopo(doc->doc.sculpt_reference());
        return CRUTH_OK;
    });
}

void cruth_retopo_destroy(CruthRetopo* retopo) { delete retopo; }

CruthStatus cruth_retopo_add_strip(CruthRetopo* retopo, const CruthVec3* stroke, uint32_t count, float width,
                                   int32_t segments) {
    if (!retopo || !stroke) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    return guarded([&] {
        auto s = retopo->retopo.add_strip(to_points(stroke, count), width, segments);
        return s ? CRUTH_OK : from_error(s.error());
    });
}

CruthStatus cruth_retopo_add_contour(CruthRetopo* retopo, const CruthVec3* stroke, uint32_t count, int32_t loop_vertices,
                                     CruthVec3 view_direction) {
    if (!retopo || !stroke) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    return guarded([&] {
        auto r = retopo->retopo.add_contour(to_points(stroke, count), loop_vertices, to_core(view_direction));
        return r ? CRUTH_OK : from_error(r.error());
    });
}

CruthStatus cruth_retopo_add_quad(CruthRetopo* retopo, const CruthVec3 corners[4]) {
    if (!retopo || !corners) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    return guarded([&] {
        auto s = retopo->retopo.add_quad({to_core(corners[0]), to_core(corners[1]), to_core(corners[2]), to_core(corners[3])});
        return s ? CRUTH_OK : from_error(s.error());
    });
}

CruthStatus cruth_retopo_quad_pen_tap(CruthRetopo* retopo, CruthVec3 point, CruthQuadPenResult* result) {
    if (!retopo) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    if (result) *result = {};
    return guarded([&] {
        auto r = retopo->retopo.quad_pen_tap(to_core(point));
        if (!r) {
            if (result) result->pending = static_cast<uint32_t>(retopo->retopo.quad_pen_pending().size());
            return from_error(r.error());
        }
        if (result) {
            result->pending = static_cast<uint32_t>(r.value().pending);
            result->face_added = r.value().face_added;
        }
        return CRUTH_OK;
    });
}

void cruth_retopo_quad_pen_lift(CruthRetopo* retopo) {
    if (retopo) guarded([&] {
            retopo->retopo.quad_pen_lift();
            return CRUTH_OK;
        });
}

size_t cruth_retopo_quad_pen_pending(const CruthRetopo* retopo, CruthVec3* out, size_t capacity) {
    if (!retopo) return 0;
    return guarded_value<size_t>(0, [&] {
        const auto pending = retopo->retopo.quad_pen_pending();
        for (std::size_t i = 0; out && i < pending.size() && i < capacity; ++i) out[i] = to_c(pending[i]);
        return pending.size();
    });
}

void cruth_retopo_relax(CruthRetopo* retopo, int32_t iterations) {
    if (retopo) guarded([&] {
            retopo->retopo.relax(std::clamp(iterations, 0, 100));
            return CRUTH_OK;
        });
}

bool cruth_retopo_nearest_edge(const CruthRetopo* retopo, CruthVec3 point, uint32_t* a, uint32_t* b) {
    if (!retopo || !a || !b) return false;
    return guarded_value(false, [&] {
        const auto [ea, eb] = retopo->retopo.nearest_edge(to_core(point));
        if (ea == cruth::kInvalidIndex) return false;
        *a = ea;
        *b = eb;
        return true;
    });
}

CruthStatus cruth_retopo_slide_loop_begin(CruthRetopo* retopo, uint32_t a, uint32_t b, CruthVec3* axis) {
    if (!retopo) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    return guarded([&] {
        auto r = retopo->retopo.begin_slide(a, b);
        if (!r) return from_error(r.error());
        if (axis) *axis = to_c(r.value());
        return CRUTH_OK;
    });
}

void cruth_retopo_slide_loop_update(CruthRetopo* retopo, float t) {
    if (retopo) guarded([&] {
            retopo->retopo.update_slide(t);  // the first move records the undo step, which allocates
            return CRUTH_OK;
        });
}

void cruth_retopo_slide_loop_end(CruthRetopo* retopo) {
    if (retopo) guarded([&] {
            retopo->retopo.end_slide();
            return CRUTH_OK;
        });
}

CruthStatus cruth_retopo_slide_loop(CruthRetopo* retopo, uint32_t a, uint32_t b, float t) {
    if (!retopo) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    return guarded([&] {
        auto s = retopo->retopo.slide_loop(a, b, t);
        return s ? CRUTH_OK : from_error(s.error());
    });
}

CruthStatus cruth_retopo_insert_loop(CruthRetopo* retopo, uint32_t a, uint32_t b, float t, uint32_t* loop_vertices) {
    if (!retopo) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    if (loop_vertices) *loop_vertices = 0;
    return guarded([&] {
        auto r = retopo->retopo.insert_loop(a, b, t);
        if (!r) return from_error(r.error());
        if (loop_vertices) *loop_vertices = static_cast<uint32_t>(r.value().size());
        return CRUTH_OK;
    });
}

CruthStatus cruth_retopo_insert_loop_around(CruthRetopo* retopo, const CruthVec3* stroke, uint32_t count,
                                            uint32_t* loop_vertices) {
    if (!retopo || !stroke) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    if (loop_vertices) *loop_vertices = 0;
    return guarded([&] {
        auto r = retopo->retopo.insert_loop_around(to_points(stroke, count));
        if (!r) return from_error(r.error());
        if (loop_vertices) *loop_vertices = static_cast<uint32_t>(r.value().size());
        return CRUTH_OK;
    });
}

bool cruth_retopo_nearest_vertex(const CruthRetopo* retopo, CruthVec3 point, float radius, uint32_t* vertex,
                                 CruthVec3* position) {
    if (!retopo || !vertex) return false;
    return guarded_value(false, [&] {
        const cruth::Index v = retopo->retopo.nearest_vertex(to_core(point), radius);
        if (v == cruth::kInvalidIndex) return false;
        *vertex = v;
        if (position) *position = to_c(retopo->retopo.mesh().positions[v]);
        return true;
    });
}

CruthStatus cruth_retopo_tweak_begin(CruthRetopo* retopo, uint32_t vertex) {
    if (!retopo) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    return guarded([&] {
        auto s = retopo->retopo.begin_tweak(vertex);
        return s ? CRUTH_OK : from_error(s.error());
    });
}

void cruth_retopo_tweak_update(CruthRetopo* retopo, CruthVec3 point) {
    if (retopo) guarded([&] {
            retopo->retopo.update_tweak(to_core(point));  // the first move records the undo step, which allocates
            return CRUTH_OK;
        });
}

bool cruth_retopo_tweak_candidate(const CruthRetopo* retopo, float merge_radius, CruthVec3* position) {
    if (!retopo) return false;
    return guarded_value(false, [&] {
        const cruth::Index v = retopo->retopo.tweak_candidate(merge_radius);
        if (v == cruth::kInvalidIndex) return false;
        if (position) *position = to_c(retopo->retopo.mesh().positions[v]);
        return true;
    });
}

CruthStatus cruth_retopo_tweak_end(CruthRetopo* retopo, float merge_radius, bool* merged) {
    if (merged) *merged = false;
    if (!retopo) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    return guarded([&] {
        auto r = retopo->retopo.end_tweak(merge_radius);
        if (!r) return from_error(r.error());
        if (merged) *merged = r.value().merged;
        return CRUTH_OK;
    });
}

void cruth_retopo_tweak_cancel(CruthRetopo* retopo) {
    if (retopo) guarded([&] {
            retopo->retopo.cancel_tweak();
            return CRUTH_OK;
        });
}

CruthStatus cruth_retopo_delete_face_near(CruthRetopo* retopo, CruthVec3 point, float radius) {
    if (!retopo) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    return guarded([&] {
        const cruth::Index f = retopo->retopo.nearest_face(to_core(point), radius);
        if (f == cruth::kInvalidIndex) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "delete: no cage face there");
        retopo->retopo.delete_face(f);
        return CRUTH_OK;
    });
}

void cruth_retopo_set_mirror_x(CruthRetopo* retopo, bool enabled, float tolerance) {
    if (!retopo) return;
    retopo->retopo.mirror_x = enabled;
    retopo->retopo.mirror_tolerance = std::isfinite(tolerance) && tolerance > 0 ? tolerance : 0.0f;
}

bool cruth_retopo_mirror_x(const CruthRetopo* retopo) { return retopo && retopo->retopo.mirror_x; }

size_t cruth_retopo_copy_mirror_edges(const CruthRetopo* retopo, float* out, size_t float_capacity) {
    if (!retopo || !retopo->retopo.mirror_x) return 0;
    return guarded_value<size_t>(0, [&] {
        const cruth::MirrorResult m = retopo->retopo.mirrored();
        return copy_edge_segments(m.mesh, m.source_faces, out, float_capacity);
    });
}

size_t cruth_retopo_copy_poles(const CruthRetopo* retopo, CruthVec3* out, size_t capacity) {
    if (!retopo) return 0;
    return guarded_value<size_t>(0, [&] { return copy_points(retopo->retopo.problems().poles, out, capacity); });
}

size_t cruth_retopo_copy_non_quads(const CruthRetopo* retopo, CruthVec3* out, size_t capacity) {
    if (!retopo) return 0;
    return guarded_value<size_t>(0, [&] { return copy_points(retopo->retopo.problems().non_quads, out, capacity); });
}

bool cruth_retopo_undo(CruthRetopo* retopo) {
    return retopo && guarded_value(false, [&] { return retopo->retopo.undo(); });
}

bool cruth_retopo_redo(CruthRetopo* retopo) {
    return retopo && guarded_value(false, [&] { return retopo->retopo.redo(); });
}

bool cruth_retopo_can_undo(const CruthRetopo* retopo) { return retopo && retopo->retopo.can_undo(); }
bool cruth_retopo_can_redo(const CruthRetopo* retopo) { return retopo && retopo->retopo.can_redo(); }

CruthRetopoStats cruth_retopo_stats(const CruthRetopo* retopo) {
    CruthRetopoStats out{};
    if (!retopo) return out;
    const auto s = retopo->retopo.stats();
    out.vertices = s.vertices;
    out.quads = s.quads;
    out.triangles = s.triangles;
    out.ngons = s.ngons;
    out.poles = s.poles;
    out.boundary_edges = s.boundary_edges;
    out.mirror_crossing_faces = s.mirror_crossing_faces;
    return out;
}

size_t cruth_retopo_copy_edges(const CruthRetopo* retopo, float* out, size_t float_capacity) {
    if (!retopo) return 0;
    return guarded_value<size_t>(0, [&] { return copy_edge_segments(retopo->retopo.mesh(), 0, out, float_capacity); });
}

CruthStatus cruth_retopo_apply(const CruthRetopo* retopo, CruthDocument* doc, int32_t detail_levels) {
    if (!retopo || !doc) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    return guarded([&] {
        auto s = doc->doc.adopt_retopology(retopo->retopo.output(), detail_levels);
        return s ? CRUTH_OK : from_error(s.error());
    });
}

CruthStatus cruth_document_decimate(CruthDocument* doc, uint64_t target_triangles) {
    if (!doc || target_triangles < 4) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "target must be >= 4 triangles");
    return guarded([&] {
        doc->doc.decimate(static_cast<std::size_t>(target_triangles));
        return CRUTH_OK;
    });
}

// Projects -------------------------------------------------------------------

CruthStatus cruth_project_capture(const CruthDocument* doc, const CruthVec3* guide_points,
                                  const uint32_t* guide_stroke_sizes, uint32_t guide_stroke_count,
                                  const CruthRetopo* retopo, CruthProject** out) {
    if (!out) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    *out = nullptr;
    if (!doc) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    if (guide_stroke_count && (!guide_points || !guide_stroke_sizes)) {
        return fail(CRUTH_ERROR_INVALID_ARGUMENT, "guide strokes need points and sizes");
    }
    return guarded([&] {
        auto project = std::make_unique<CruthProject>();
        project->project.document = doc->doc.capture();
        std::size_t offset = 0;
        project->project.guides.reserve(guide_stroke_count);
        for (uint32_t s = 0; s < guide_stroke_count; ++s) {
            project->project.guides.push_back(to_points(guide_points + offset, guide_stroke_sizes[s]));
            offset += guide_stroke_sizes[s];
        }
        if (retopo) project->project.cage = retopo->retopo.state();
        *out = project.release();
        return CRUTH_OK;
    });
}

CruthStatus cruth_project_save(const CruthProject* project, const char* path) {
    if (!project || !path) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    return guarded([&] {
        auto s = cruth::save_project(project->project, path);
        return s ? CRUTH_OK : from_error(s.error());
    });
}

CruthStatus cruth_project_load(const char* path, CruthProject** out) {
    if (!out) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    *out = nullptr;
    if (!path) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    return guarded([&] {
        auto loaded = cruth::load_project(path);
        if (!loaded) return from_error(loaded.error());
        *out = new CruthProject{std::move(loaded).value()};
        return CRUTH_OK;
    });
}

void cruth_project_destroy(CruthProject* project) { delete project; }

CruthStatus cruth_project_make_document(const CruthProject* project, CruthDocument** out) {
    if (!out) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    *out = nullptr;
    if (!project) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    return guarded([&] {
        auto doc = cruth::Document::from_capture(project->project.document);
        if (!doc) return from_error(doc.error());
        *out = new CruthDocument(std::move(doc).value());
        return CRUTH_OK;
    });
}

int32_t cruth_project_level_count(const CruthProject* project) {
    return project && project->project.document.stack ? project->project.document.stack->level_count() : 0;
}

int32_t cruth_project_level(const CruthProject* project) { return project ? project->project.document.level : 0; }

uint32_t cruth_project_guide_stroke_count(const CruthProject* project) {
    return project ? static_cast<uint32_t>(project->project.guides.size()) : 0;
}

size_t cruth_project_guide_point_count(const CruthProject* project) {
    if (!project) return 0;
    std::size_t n = 0;
    for (const auto& stroke : project->project.guides) n += stroke.size();
    return n;
}

CruthStatus cruth_project_copy_guides(const CruthProject* project, CruthVec3* points, size_t point_capacity,
                                      uint32_t* stroke_sizes, size_t size_capacity) {
    if (!project) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    const auto& guides = project->project.guides;
    const std::size_t total = cruth_project_guide_point_count(project);
    if (point_capacity < total || size_capacity < guides.size()) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "buffer too small");
    if ((total && !points) || (!guides.empty() && !stroke_sizes)) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    std::size_t k = 0;
    for (std::size_t s = 0; s < guides.size(); ++s) {
        stroke_sizes[s] = static_cast<uint32_t>(guides[s].size());
        for (const auto& p : guides[s]) points[k++] = to_c(p);
    }
    return CRUTH_OK;
}

bool cruth_project_has_retopo(const CruthProject* project) { return project && project->project.cage.has_value(); }

CruthStatus cruth_project_make_retopo(const CruthProject* project, CruthDocument* doc, CruthRetopo** out) {
    if (!out) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    *out = nullptr;
    if (!project || !doc) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    if (!project->project.cage) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "the project has no retopology cage");
    return guarded([&] {
        auto checked = cruth::check_retopo_state(*project->project.cage);
        if (!checked) return from_error(checked.error());
        *out = new CruthRetopo(doc->doc.sculpt_reference(), *project->project.cage);
        return CRUTH_OK;
    });
}

CruthStatus cruth_document_check_print(const CruthDocument* doc, CruthPrintReport* report) {
    if (!doc || !report) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    return guarded([&] {
        auto r = doc->doc.check_printability();
        *report = {};
        report->vertices = r.vertices;
        report->faces = r.faces;
        report->triangles = r.triangles;
        report->shells = r.shells;
        report->boundary_edges = r.boundary_edges;
        report->holes = r.holes;
        report->non_manifold_edges = r.non_manifold_edges;
        report->non_manifold_vertices = r.non_manifold_vertices;
        report->inconsistent_edges = r.inconsistent_edges;
        report->degenerate_faces = r.degenerate_faces;
        report->unreferenced_vertices = r.unreferenced_vertices;
        report->self_intersections = r.self_intersections;
        report->volume = r.volume;
        report->surface_area = r.surface_area;
        cruth::Bounds b = r.bounds;
        if (b.empty()) b.lo = b.hi = {};
        report->bounds_min = to_c(b.lo);
        report->bounds_max = to_c(b.hi);
        report->watertight = r.watertight();
        report->printable = r.printable();
        return CRUTH_OK;
    });
}

CruthStatus cruth_document_repair_print(CruthDocument* doc, CruthRepairLog* log) {
    if (!doc) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    return guarded([&] {
        auto r = doc->doc.repair_for_print();
        if (log) {
            *log = {};
            log->welded_vertices = r.welded_vertices;
            log->removed_degenerate_faces = r.removed_degenerate_faces;
            log->removed_duplicate_faces = r.removed_duplicate_faces;
            log->split_vertices = r.split_vertices;
            log->flipped_faces = r.flipped_faces;
            log->filled_holes = r.filled_holes;
            log->inverted_shells = r.inverted_shells;
            log->removed_vertices = r.removed_vertices;
        }
        return CRUTH_OK;
    });
}

CruthStatus cruth_document_export_game_asset(CruthDocument* doc, const char* directory, const char* name,
                                             uint64_t target_triangles, int32_t texture_size,
                                             CruthAssetReport* report) {
    if (!doc || !directory || !name || texture_size < 64 || texture_size > 8192) {
        return fail(CRUTH_ERROR_INVALID_ARGUMENT, "directory and name are required; texture_size must be 64..8192");
    }
    return guarded([&] {
        cruth::GameAssetOptions o;
        o.name = name;
        o.target_triangles = static_cast<std::size_t>(target_triangles);
        o.texture_size = texture_size;
        auto r = doc->doc.export_game_asset(directory, o);
        if (!r) return from_error(r.error());
        if (report) {
            *report = {};
            report->triangles = r.value().triangles;
            report->charts = r.value().charts;
            report->texels = r.value().texels;
            report->misses = r.value().misses;
            report->file_count = r.value().files.size();
        }
        return CRUTH_OK;
    });
}

bool cruth_undo(CruthDocument* doc) { return doc && guarded_value(false, [&] { return doc->doc.undo(); }); }
bool cruth_redo(CruthDocument* doc) { return doc && guarded_value(false, [&] { return doc->doc.redo(); }); }
bool cruth_can_undo(const CruthDocument* doc) { return doc && doc->doc.can_undo(); }
bool cruth_can_redo(const CruthDocument* doc) { return doc && doc->doc.can_redo(); }

}  // extern "C"

// UV and bake stage -----------------------------------------------------------

struct CruthBake {
    cruth::BakedAsset asset;
    std::size_t charts = 0;
};

namespace {

constexpr uint32_t kBakeMapBits[] = {CRUTH_BAKE_MAP_NORMAL, CRUTH_BAKE_MAP_HEIGHT,    CRUTH_BAKE_MAP_AO,
                                     CRUTH_BAKE_MAP_VDM,    CRUTH_BAKE_MAP_CURVATURE, CRUTH_BAKE_MAP_CAVITY};
constexpr uint32_t kAllBakeMaps = CRUTH_BAKE_MAP_NORMAL | CRUTH_BAKE_MAP_HEIGHT | CRUTH_BAKE_MAP_AO | CRUTH_BAKE_MAP_VDM |
                                  CRUTH_BAKE_MAP_CURVATURE | CRUTH_BAKE_MAP_CAVITY;

cruth::BakeMap bake_map_of(uint32_t bit) {
    switch (bit) {
        case CRUTH_BAKE_MAP_HEIGHT: return cruth::BakeMap::Height;
        case CRUTH_BAKE_MAP_AO: return cruth::BakeMap::AmbientOcclusion;
        case CRUTH_BAKE_MAP_VDM: return cruth::BakeMap::VectorDisplacement;
        case CRUTH_BAKE_MAP_CURVATURE: return cruth::BakeMap::Curvature;
        case CRUTH_BAKE_MAP_CAVITY: return cruth::BakeMap::Cavity;
        default: return cruth::BakeMap::TangentNormal;
    }
}

CruthUnwrapStats to_c(const cruth::UnwrapStats& s, int tiles) {
    CruthUnwrapStats out{};
    out.charts = s.charts;
    out.tiles = tiles;
    out.texels_per_unit = s.texels_per_unit;
    out.utilisation = s.utilisation;
    out.max_stretch = s.max_stretch;
    out.padding_texels = s.padding_texels;
    out.padding_met = s.padding_met;
    return out;
}

CruthStatus seam_result(const cruth::Result<cruth::SeamEdit>& r, CruthSeamEdit* result) {
    if (!r) return from_error(r.error());
    if (result) {
        result->edges_changed = r.value().edges_changed;
        result->segments_skipped = r.value().segments_skipped;
    }
    return CRUTH_OK;
}

}  // namespace

extern "C" {

CruthStatus cruth_seam_paint(CruthDocument* doc, const CruthVec3* points, uint32_t count, bool erase,
                             CruthSeamEdit* result) {
    if (result) *result = {};
    if (!doc || !points || count == 0) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "seam stroke needs a document and points");
    return guarded([&] { return seam_result(doc->doc.paint_seam(to_points(points, count), erase), result); });
}

CruthStatus cruth_seam_tap(CruthDocument* doc, CruthVec3 point, bool erase, CruthSeamEdit* result) {
    if (result) *result = {};
    if (!doc) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    return guarded([&] { return seam_result(doc->doc.tap_seam(to_core(point), erase), result); });
}

CruthStatus cruth_seam_clear(CruthDocument* doc) {
    if (!doc) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    return guarded([&] {
        doc->doc.clear_seams();
        return CRUTH_OK;
    });
}

size_t cruth_seam_count(const CruthDocument* doc) { return doc ? doc->doc.seams().size() : 0; }

size_t cruth_seam_copy_segments(const CruthDocument* doc, float* out, size_t float_capacity) {
    if (!doc) return 0;
    return guarded_value<size_t>(0, [&] {
        const cruth::Mesh& base = doc->doc.base_view();
        const auto& seams = doc->doc.seams();
        const std::size_t room = out ? float_capacity / 6 : 0;
        for (std::size_t e = 0; e < seams.size() && e < room; ++e) {
            const cruth::Vec3 a = base.positions[seams[e].first], b = base.positions[seams[e].second];
            float* o = out + e * 6;
            o[0] = a.x; o[1] = a.y; o[2] = a.z;
            o[3] = b.x; o[4] = b.y; o[5] = b.z;
        }
        return seams.size();
    });
}

CruthStatus cruth_seam_copy_indices(const CruthDocument* doc, uint32_t* out, size_t index_capacity) {
    if (!doc || !out) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    const auto& seams = doc->doc.seams();
    if (index_capacity < seams.size() * 2) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "buffer too small");
    for (std::size_t e = 0; e < seams.size(); ++e) {
        out[2 * e] = seams[e].first;
        out[2 * e + 1] = seams[e].second;
    }
    return CRUTH_OK;
}

CruthUnwrapOptions cruth_unwrap_options_default(void) {
    CruthUnwrapOptions o{};
    o.resolution = 2048;
    o.padding_texels = 4;
    o.tiles = 1;
    o.max_chart_angle_degrees = 60.0f;
    return o;
}

CruthStatus cruth_document_unwrap(CruthDocument* doc, const CruthUnwrapOptions* options, CruthUnwrapStats* stats) {
    if (stats) *stats = {};
    if (!doc) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    const CruthUnwrapOptions o = options ? *options : cruth_unwrap_options_default();
    if (o.resolution < 64 || o.resolution > 8192 || o.padding_texels < 0 || o.padding_texels > 64 || o.tiles < 1 ||
        o.tiles > 4 || !(o.max_chart_angle_degrees >= 1.0f && o.max_chart_angle_degrees <= 180.0f)) {
        return fail(CRUTH_ERROR_INVALID_ARGUMENT,
                    "unwrap: resolution 64..8192, padding 0..64, tiles 1..4, chart angle 1..180 degrees");
    }
    return guarded([&] {
        cruth::UnwrapOptions u;
        u.resolution = o.resolution;
        u.padding_texels = o.padding_texels;
        u.tiles = o.tiles;
        u.max_chart_angle_degrees = o.max_chart_angle_degrees;
        auto r = doc->doc.unwrap(u);
        if (!r) return from_error(r.error());
        if (stats) *stats = to_c(r.value(), o.tiles);
        return CRUTH_OK;
    });
}

bool cruth_document_has_uv(const CruthDocument* doc) { return doc && doc->doc.base_uv(); }
bool cruth_document_uv_stale(const CruthDocument* doc) { return doc && doc->doc.uv_stale(); }

CruthUnwrapStats cruth_document_unwrap_stats(const CruthDocument* doc) {
    if (!doc || !doc->doc.base_uv()) return CruthUnwrapStats{};
    return to_c(doc->doc.unwrap_stats(), doc->doc.base_uv()->tiles);
}

uint64_t cruth_document_uv_revision(const CruthDocument* doc) { return doc ? doc->doc.uv_revision() : 0; }

size_t cruth_uv_corner_count(const CruthDocument* doc) {
    const cruth::UVSet* uv = doc ? doc->doc.base_uv() : nullptr;
    if (!uv) return 0;
    // Fan triangulation: a polygon of n corners gives n - 2 triangles.
    return (uv->corner_uv.size() - 2 * uv->face_chart.size()) * 3;
}

CruthStatus cruth_uv_copy_corners(const CruthDocument* doc, float* out, size_t float_capacity) {
    if (!doc || !out) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    return guarded([&] {
        const cruth::UVSet* uv = doc->doc.base_uv();
        if (!uv) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "the base level has no UVs yet; unwrap first");
        const cruth::Mesh& base = doc->doc.base_view();
        if (float_capacity < base.triangle_count() * 3 * CRUTH_UV_CORNER_FLOATS) {
            return fail(CRUTH_ERROR_INVALID_ARGUMENT, "buffer too small");
        }
        auto corners = cruth::uv_corner_buffer(base, *uv);
        if (!corners) return from_error(corners.error());
        std::copy(corners.value().begin(), corners.value().end(), out);
        return CRUTH_OK;
    });
}

size_t cruth_uv_edge_count(const CruthDocument* doc) {
    if (!doc) return 0;
    return guarded_value<size_t>(0, [&] { return doc->doc.uv_layout().size() / CRUTH_UV_EDGE_FLOATS; });
}

CruthStatus cruth_uv_copy_edges(const CruthDocument* doc, float* out, size_t float_capacity) {
    if (!doc || !out) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    return guarded([&] {
        const auto& layout = doc->doc.uv_layout();
        if (float_capacity < layout.size()) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "buffer too small");
        std::copy(layout.begin(), layout.end(), out);
        return CRUTH_OK;
    });
}

CruthBakeOptions cruth_bake_options_default(void) {
    CruthBakeOptions o{};
    o.texture_size = 2048;
    o.maps = CRUTH_BAKE_MAP_NORMAL | CRUTH_BAKE_MAP_HEIGHT | CRUTH_BAKE_MAP_AO;
    o.ao_samples = 32;
    o.max_distance = 0;
    o.use_gpu = false;
    return o;
}

CruthStatus cruth_document_bake(CruthDocument* doc, const CruthBakeOptions* options, CruthBake** out) {
    if (out) *out = nullptr;
    if (!doc || !out) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    const CruthBakeOptions o = options ? *options : cruth_bake_options_default();
    if (o.texture_size < 64 || o.texture_size > 8192 || (o.maps & kAllBakeMaps) == 0 || (o.maps & ~kAllBakeMaps) != 0 ||
        o.ao_samples < 1 || o.ao_samples > 256 || !(o.max_distance >= 0) || !std::isfinite(o.max_distance)) {
        return fail(CRUTH_ERROR_INVALID_ARGUMENT,
                    "bake: texture size 64..8192, known maps (at least one), AO samples 1..256, distance >= 0");
    }
    return guarded([&] {
        cruth::DocumentBakeOptions b;
        b.resolution = o.texture_size;
        b.ao_samples = o.ao_samples;
        b.max_distance = o.max_distance;
        b.use_gpu = o.use_gpu;
        b.maps.clear();
        for (uint32_t bit : kBakeMapBits) {
            if (o.maps & bit) b.maps.push_back(bake_map_of(bit));
        }
        auto r = doc->doc.bake(b);
        if (!r) return from_error(r.error());
        *out = new CruthBake{std::move(r).value(), doc->doc.unwrap_stats().charts};
        return CRUTH_OK;
    });
}

CruthBakeReport cruth_bake_report(const CruthBake* bake) {
    CruthBakeReport r{};
    if (!bake) return r;
    const cruth::BakedAsset& a = bake->asset;
    r.triangles = a.low.triangle_count();
    r.charts = bake->charts;
    r.texels = a.stats.texels;
    r.misses = a.stats.misses;
    r.tiles = std::max(1, a.uv.tiles);
    r.texture_size = a.resolution;
    r.max_distance = a.stats.max_distance;
    r.self_bake = a.self_bake;
    r.uv_stale = a.uv_stale;
    r.ao_on_gpu = a.stats.ao_on_gpu;
    bool first = true;
    for (const auto& m : a.maps) {
        for (uint32_t bit : kBakeMapBits) {
            if (bake_map_of(bit) == m.map) r.maps |= bit;
        }
        if (m.map == cruth::BakeMap::Curvature) r.curvature_scale = m.scale;
        if (m.map != cruth::BakeMap::Height) continue;
        for (float v : m.image.pixels) {
            r.height_min = first ? v : std::min(r.height_min, v);
            r.height_max = first ? v : std::max(r.height_max, v);
            first = false;
        }
    }
    return r;
}

CruthStatus cruth_bake_copy_rgba8(const CruthBake* bake, uint32_t map, int32_t tile, uint8_t* out,
                                  size_t byte_capacity) {
    if (!bake || !out) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "null argument");
    if ((map & kAllBakeMaps) == 0 || (map & ~kAllBakeMaps) != 0 || (map & (map - 1)) != 0) {
        return fail(CRUTH_ERROR_INVALID_ARGUMENT, "map must be one CRUTH_BAKE_MAP_* bit");
    }
    return guarded([&] {
        const cruth::BakeMap want = bake_map_of(map);
        for (const auto& m : bake->asset.maps) {
            if (m.map != want || m.tile != tile) continue;
            const std::size_t bytes = std::size_t(m.image.width) * std::size_t(m.image.height) * 4;
            if (byte_capacity < bytes) return fail(CRUTH_ERROR_INVALID_ARGUMENT, "buffer too small");
            const auto rgba = cruth::bake_preview_rgba8(m);
            std::copy(rgba.begin(), rgba.end(), out);
            return CRUTH_OK;
        }
        return fail(CRUTH_ERROR_INVALID_ARGUMENT, "that map and tile were not baked");
    });
}

CruthStatus cruth_bake_export(const CruthBake* bake, const char* directory, const char* name, uint64_t* file_count) {
    if (file_count) *file_count = 0;
    if (!bake || !directory || !name || !*name) {
        return fail(CRUTH_ERROR_INVALID_ARGUMENT, "bake, directory and name are required");
    }
    return guarded([&] {
        auto files = cruth::write_baked_asset(bake->asset, directory, name);
        if (!files) return from_error(files.error());
        if (file_count) *file_count = files.value().size();
        return CRUTH_OK;
    });
}

void cruth_bake_destroy(CruthBake* bake) { delete bake; }

}  // extern "C"

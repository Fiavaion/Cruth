/*
 * Cruth core — C API.
 *
 * The only interface the shells use. Plain C so it imports into Swift through a
 * bridging header with no C++ interop, and no C++ exception ever crosses it:
 * every function returns a status or a plain value and catches internally.
 *
 * Coordinates are object space, Y up, right-handed. Index buffers are
 * triangles (polygons are fan-triangulated).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef CRUTH_H
#define CRUTH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CruthDocument CruthDocument;

typedef enum CruthStatus {
    CRUTH_OK = 0,
    CRUTH_ERROR_INVALID_ARGUMENT = 1,
    CRUTH_ERROR_IO = 2,
    CRUTH_ERROR_PARSE = 3,
    CRUTH_ERROR_UNSUPPORTED_FORMAT = 4,
    CRUTH_ERROR_NON_MANIFOLD = 5,
    CRUTH_ERROR_OUT_OF_MEMORY = 6,
    CRUTH_ERROR_INTERNAL = 7,
} CruthStatus;

typedef struct CruthVec3 {
    float x, y, z;
} CruthVec3;

typedef enum CruthBrushType {
    CRUTH_BRUSH_STANDARD = 0,
    CRUTH_BRUSH_CLAY = 1,
    CRUTH_BRUSH_INFLATE = 2,
    CRUTH_BRUSH_SMOOTH = 3,
    CRUTH_BRUSH_FLATTEN = 4,
    CRUTH_BRUSH_PINCH = 5,
    CRUTH_BRUSH_CREASE = 6,
    CRUTH_BRUSH_GRAB = 7,
    CRUTH_BRUSH_MASK = 8,
} CruthBrushType;

typedef enum CruthFalloff {
    CRUTH_FALLOFF_SMOOTH = 0,
    CRUTH_FALLOFF_SPHERE = 1,
    CRUTH_FALLOFF_LINEAR = 2,
    CRUTH_FALLOFF_SHARP = 3,
    CRUTH_FALLOFF_CONSTANT = 4,
} CruthFalloff;

enum {
    CRUTH_SYMMETRY_X = 1 << 0,
    CRUTH_SYMMETRY_Y = 1 << 1,
    CRUTH_SYMMETRY_Z = 1 << 2,
};

typedef struct CruthBrush {
    CruthBrushType type;
    CruthFalloff falloff;
    float radius;   /* object-space units */
    float strength; /* 0..1 */
    float spacing;  /* fraction of radius between dabs, e.g. 0.15 */
    bool invert;
    bool pressure_affects_radius;
    bool pressure_affects_strength;
    bool respect_mask;
    uint32_t symmetry;      /* CRUTH_SYMMETRY_* bits */
    int32_t radial_count;   /* 1 = off */
    int32_t radial_axis;    /* 0 = X, 1 = Y, 2 = Z */
} CruthBrush;

typedef struct CruthStrokeSample {
    CruthVec3 position; /* point on (or near) the surface */
    float pressure;     /* 0..1; use 1 for mouse/finger */
} CruthStrokeSample;

typedef struct CruthRayHit {
    CruthVec3 position;
    CruthVec3 normal;
    float distance;
} CruthRayHit;

typedef struct CruthPrintReport {
    uint64_t vertices, faces, triangles, shells;
    uint64_t boundary_edges, holes, non_manifold_edges, non_manifold_vertices;
    uint64_t inconsistent_edges, degenerate_faces, unreferenced_vertices, self_intersections;
    double volume, surface_area;
    CruthVec3 bounds_min, bounds_max;
    bool watertight;
    bool printable;
} CruthPrintReport;

typedef struct CruthRepairLog {
    uint64_t welded_vertices, removed_degenerate_faces, removed_duplicate_faces, split_vertices;
    uint64_t flipped_faces, filled_holes, inverted_shells, removed_vertices;
} CruthRepairLog;

/* Library ---------------------------------------------------------------- */

const char* cruth_version(void);
const char* cruth_status_string(CruthStatus status);
/* Message of the last error on this thread, or "" — valid until the next call. */
const char* cruth_last_error(void);
CruthBrush cruth_brush_default(CruthBrushType type);

/* Documents -------------------------------------------------------------- */

CruthStatus cruth_document_create_sphere(int32_t levels, float radius, CruthDocument** out);
/* A cube of edge `size` with divisions × divisions quads per side (1..512), so it
 * keeps its box shape under sculpting and subdivision. */
CruthStatus cruth_document_create_cube(int32_t divisions, float size, CruthDocument** out);
CruthStatus cruth_document_create_plane(int32_t divisions, float size, CruthDocument** out);
/* OBJ, STL and PLY by extension; a .cruth project opens as its document (see Projects). */
CruthStatus cruth_document_load(const char* path, CruthDocument** out);
CruthStatus cruth_document_save(const CruthDocument* doc, const char* path);
void cruth_document_destroy(CruthDocument* doc);

/* Snapshots -------------------------------------------------------------- */

typedef struct CruthMesh CruthMesh;

/* Copies the mesh cruth_document_save would write (the current level, with any
 * stroke so far). The copy is independent of the document, so it can be saved
 * on another thread while the document keeps changing. */
CruthStatus cruth_document_snapshot(const CruthDocument* doc, CruthMesh** out);
/* Writes a snapshot; the format follows the extension, as for cruth_document_save. */
CruthStatus cruth_mesh_save(const CruthMesh* mesh, const char* path);
void cruth_mesh_destroy(CruthMesh* mesh);

/* Render data -------------------------------------------------------------- */

size_t cruth_document_vertex_count(const CruthDocument* doc);
size_t cruth_document_triangle_count(const CruthDocument* doc);
uint64_t cruth_document_geometry_revision(const CruthDocument* doc);
uint64_t cruth_document_topology_revision(const CruthDocument* doc);
/* Writes vertex_count * 7 floats: position xyz, normal xyz, mask. */
CruthStatus cruth_document_copy_vertices(const CruthDocument* doc, float* out, size_t float_capacity);
/* Writes triangle_count * 3 indices. */
CruthStatus cruth_document_copy_triangles(const CruthDocument* doc, uint32_t* out, size_t index_capacity);
/* Unique polygon edges (no fan diagonals) for a wireframe: edge_count pairs of
 * vertex indices (a < b). Computed once per topology revision. */
size_t cruth_document_edge_count(const CruthDocument* doc);
/* Writes edge_count * 2 indices. */
CruthStatus cruth_document_copy_edges(const CruthDocument* doc, uint32_t* out, size_t index_capacity);
void cruth_document_bounds(const CruthDocument* doc, CruthVec3* min, CruthVec3* max);

/* Picking ------------------------------------------------------------------ */

bool cruth_document_raycast(const CruthDocument* doc, CruthVec3 origin, CruthVec3 direction, CruthRayHit* hit);

/* Sculpting ---------------------------------------------------------------- */

CruthStatus cruth_stroke_begin(CruthDocument* doc, const CruthBrush* brush);
CruthStatus cruth_stroke_add_sample(CruthDocument* doc, const CruthStrokeSample* sample);
CruthStatus cruth_stroke_end(CruthDocument* doc);
void cruth_mask_clear(CruthDocument* doc);
void cruth_mask_invert(CruthDocument* doc);

/* Multires ----------------------------------------------------------------- */

/* Adds `levels` (1..4) subdivision levels on top of the stack and moves there. */
CruthStatus cruth_document_subdivide(CruthDocument* doc, int32_t levels);
int32_t cruth_document_level_count(const CruthDocument* doc);
int32_t cruth_document_level(const CruthDocument* doc);
CruthStatus cruth_document_set_level(CruthDocument* doc, int32_t level);
void cruth_document_set_base_locked(CruthDocument* doc, bool locked);
bool cruth_document_base_locked(const CruthDocument* doc);

/* Topology commands (each resets multires) --------------------------------- */

/* resolution: voxels along the longest side, 8..512. */
CruthStatus cruth_document_voxel_remesh(CruthDocument* doc, int32_t resolution);
CruthStatus cruth_document_decimate(CruthDocument* doc, uint64_t target_triangles);
/* Field-aligned quad remesh of the most detailed level (QuadriFlow). target_faces >= 8. */
CruthStatus cruth_document_quad_remesh(CruthDocument* doc, uint64_t target_faces, bool preserve_sharp);

typedef struct CruthQuadRemeshOptions {
    uint64_t target_faces;
    bool preserve_sharp;
    int32_t detail_levels;              /* > 0: subdivide and reproject the sculpt as multires detail */
    const CruthVec3* guide_points;      /* guide strokes, concatenated */
    const uint32_t* guide_stroke_sizes; /* points per stroke */
    uint32_t guide_stroke_count;
} CruthQuadRemeshOptions;

CruthStatus cruth_document_quad_remesh_ex(CruthDocument* doc, const CruthQuadRemeshOptions* options);

/* Retopology (PRD T-01..T-06) ---------------------------------------------- */

typedef struct CruthRetopo CruthRetopo;

typedef struct CruthRetopoStats {
    uint64_t vertices, quads, triangles, ngons, poles, boundary_edges;
    uint64_t mirror_crossing_faces; /* with Mirror X on: faces across (or in) the centre plane, kept unmirrored */
} CruthRetopoStats;

/* Starts a retopology over the document's most detailed level. */
CruthStatus cruth_retopo_begin(CruthDocument* doc, CruthRetopo** out);
void cruth_retopo_destroy(CruthRetopo* retopo);
CruthStatus cruth_retopo_add_strip(CruthRetopo* retopo, const CruthVec3* stroke, uint32_t count, float width,
                                   int32_t segments);
/* view_direction: the camera's forward vector when the stroke was drawn. */
CruthStatus cruth_retopo_add_contour(CruthRetopo* retopo, const CruthVec3* stroke, uint32_t count, int32_t loop_vertices,
                                     CruthVec3 view_direction);
CruthStatus cruth_retopo_add_quad(CruthRetopo* retopo, const CruthVec3 corners[4]);

/* Quad pen, tap by tap (T-02). Each tap is one point on the surface; a tap near a
 * cage vertex reuses it, so quads share edges. The 4th pending tap makes a quad
 * (taps in any order round it), then the chain continues from that quad's last
 * edge: every 2 more taps add the next quad of a strip. Lift ends the chain.
 * A rejected tap (repeats a pending corner, or would make a non-manifold or
 * duplicate quad) returns CRUTH_ERROR_INVALID_ARGUMENT and keeps the pending taps. */
typedef struct CruthQuadPenResult {
    uint32_t pending; /* taps waiting for the next quad, 0..3 */
    bool face_added;  /* this tap closed a quad */
} CruthQuadPenResult;

CruthStatus cruth_retopo_quad_pen_tap(CruthRetopo* retopo, CruthVec3 point, CruthQuadPenResult* result);
void cruth_retopo_quad_pen_lift(CruthRetopo* retopo);
/* Pending tap positions for an overlay. Returns the count; writes at most capacity. */
size_t cruth_retopo_quad_pen_pending(const CruthRetopo* retopo, CruthVec3* out, size_t capacity);
void cruth_retopo_relax(CruthRetopo* retopo, int32_t iterations);

/* Edge of the cage nearest to point, as two vertex indices. Returns false when
 * the cage has no edges. */
bool cruth_retopo_nearest_edge(const CruthRetopo* retopo, CruthVec3 point, uint32_t* a, uint32_t* b);

/* Slide loop (T-03): slides the edge loop through edge (a, b) between its
 * neighbouring rings, re-projected onto the surface. The loop runs straight on
 * through valence-4 vertices and stops at poles and borders.
 * begin: picks the loop; writes to axis (nullable) how far t = 1 moves the
 *        middle of edge (a, b) (on a border with no face on that side, the
 *        reverse of the t = -1 move), so a 3D drag d maps to
 *        t = dot(d, axis) / dot(axis, axis).
 * update: t in (-1, 1), absolute from where the loop was at begin (clamped to
 *        +-0.99; NaN or infinity is ignored). t > 0 moves toward the side the axis points to.
 * end:   finishes; begin..end is one cage undo step, taken on the first update
 *        that moves the loop (a slide that never moves records nothing).
 *        Any other edit also ends it. */
CruthStatus cruth_retopo_slide_loop_begin(CruthRetopo* retopo, uint32_t a, uint32_t b, CruthVec3* axis);
void cruth_retopo_slide_loop_update(CruthRetopo* retopo, float t);
void cruth_retopo_slide_loop_end(CruthRetopo* retopo);
/* begin + update + end in one call. */
CruthStatus cruth_retopo_slide_loop(CruthRetopo* retopo, uint32_t a, uint32_t b, float t);

/* Insert loop (T-03) across the quad ring through edge (a, b), each ring edge cut
 * at fraction t (0.01..0.99) from a's side. The ring runs on until a border, a
 * non-quad face (which absorbs the cut) or back to its start. loop_vertices
 * (nullable) receives the new loop's vertex count. */
CruthStatus cruth_retopo_insert_loop(CruthRetopo* retopo, uint32_t a, uint32_t b, float t, uint32_t* loop_vertices);
/* Closed loop around a feature (T-03): stroke = points on the surface drawn
 * round the feature over the cage (ends are joined). A new edge loop runs
 * through the middle of the ring of quads under the stroke; corners become
 * three quads round a centre vertex, so the cage stays all-quad and nothing
 * outside the ring changes. Fails (CRUTH_ERROR_INVALID_ARGUMENT, nothing
 * changed) when the ring crosses a non-quad, strays off the cage or is shorter
 * than 3 faces. loop_vertices (nullable) receives the loop's vertex count. */
CruthStatus cruth_retopo_insert_loop_around(CruthRetopo* retopo, const CruthVec3* stroke, uint32_t count,
                                            uint32_t* loop_vertices);

/* Cage vertex nearest to point within radius (object-space units): its index and
 * (nullable) position. Returns false when no vertex is that close. */
bool cruth_retopo_nearest_vertex(const CruthRetopo* retopo, CruthVec3 point, float radius, uint32_t* vertex,
                                 CruthVec3* position);

/* Tweak (T-03): drag one cage vertex over the surface.
 * begin:     picks the vertex (CRUTH_ERROR_INVALID_ARGUMENT if there is none).
 * update:    moves it to the surface point nearest point (NaN is ignored).
 * candidate: the vertex the drop would weld onto: the nearest other cage vertex
 *            within merge_radius. Returns false when there is none.
 * end:       finishes. A vertex dropped within merge_radius (<= 0: never) of
 *            another welds onto it; faces that collapse below three corners and
 *            duplicate faces go. merged (nullable) says whether it welded. A weld
 *            that would make the cage non-manifold, pinch or fold a face returns
 *            CRUTH_ERROR_INVALID_ARGUMENT and the vertex stays where it was dropped.
 * cancel:    restores the cage and its redo history as they were at begin.
 * begin..end, weld included, is one cage undo step, taken on the first update
 * that moves the vertex. Any other edit also ends the tweak. */
CruthStatus cruth_retopo_tweak_begin(CruthRetopo* retopo, uint32_t vertex);
void cruth_retopo_tweak_update(CruthRetopo* retopo, CruthVec3 point);
bool cruth_retopo_tweak_candidate(const CruthRetopo* retopo, float merge_radius, CruthVec3* position);
CruthStatus cruth_retopo_tweak_end(CruthRetopo* retopo, float merge_radius, bool* merged);
void cruth_retopo_tweak_cancel(CruthRetopo* retopo);

/* Deletes the cage face nearest to point (within radius, object-space units) and
 * any vertex it leaves unused; one cage undo step. CRUTH_ERROR_INVALID_ARGUMENT,
 * nothing changed, when no face is that close. */
CruthStatus cruth_retopo_delete_face_near(CruthRetopo* retopo, CruthVec3 point, float radius);

/* Mirror X: when enabled, stats, problem markers and apply use the cage plus its
 * mirror image across x = 0. Vertices within tolerance (<= 0: 1% of the sculpt's
 * diagonal) of the plane move onto it and are shared by both halves. Faces across
 * the plane are kept once and counted in stats.mirror_crossing_faces. The cage
 * itself, its edges and its undo history stay one-sided. */
void cruth_retopo_set_mirror_x(CruthRetopo* retopo, bool enabled, float tolerance);
bool cruth_retopo_mirror_x(const CruthRetopo* retopo);
/* Edges of the mirrored half only, as cruth_retopo_copy_edges writes them; 0 when off. */
size_t cruth_retopo_copy_mirror_edges(const CruthRetopo* retopo, float* out, size_t float_capacity);

/* Problem markers (T-05), mirrored when Mirror X is on: poles (interior vertices
 * whose valence is not 4) and the centroids of faces that are not quads. Return
 * the count; write at most capacity. */
size_t cruth_retopo_copy_poles(const CruthRetopo* retopo, CruthVec3* out, size_t capacity);
size_t cruth_retopo_copy_non_quads(const CruthRetopo* retopo, CruthVec3* out, size_t capacity);

/* Undo history of cage edits (strips, contours, quads, loops, slides, tweaks, deletes, relax),
 * separate from the document's: cruth_retopo_apply is the document's undo step. */
bool cruth_retopo_undo(CruthRetopo* retopo);
bool cruth_retopo_redo(CruthRetopo* retopo);
bool cruth_retopo_can_undo(const CruthRetopo* retopo);
bool cruth_retopo_can_redo(const CruthRetopo* retopo);
CruthRetopoStats cruth_retopo_stats(const CruthRetopo* retopo);
/* Edges as line segments for an overlay: 6 floats per edge. Returns the edge count;
 * writes at most float_capacity / 6 edges. */
size_t cruth_retopo_copy_edges(const CruthRetopo* retopo, float* out, size_t float_capacity);
/* Replaces the document's object with the retopology (mirrored when Mirror X is
 * on; undoable) and carries the sculpt over as detail_levels multires levels. */
CruthStatus cruth_retopo_apply(const CruthRetopo* retopo, CruthDocument* doc, int32_t detail_levels);

/* Game asset (decimate + unwrap + bake) ------------------------------------ */

typedef struct CruthAssetReport {
    uint64_t triangles, charts, texels, misses, file_count;
} CruthAssetReport;

/* Writes <name>.obj, <name>_normal.png, <name>_ao.png and <name>_height.exr
 * into an existing directory. texture_size: 64..8192. */
CruthStatus cruth_document_export_game_asset(CruthDocument* doc, const char* directory, const char* name,
                                             uint64_t target_triangles, int32_t texture_size,
                                             CruthAssetReport* report);

/* UV and bake stage (PRD U-01..U-04, K-01, K-02) ---------------------------
 *
 * Seams and UVs belong to the base level (level 0), the low-poly game mesh;
 * the bake source is the most detailed level. Seam edits, clear and unwrap are
 * document undo steps (cruth_undo / cruth_redo). Topology commands (voxel and
 * quad remesh, decimate, retopology apply, print repair) start with no
 * seams and no UVs, and undoing them brings both back; subdivide and level
 * changes keep them. Editing seams keeps the UVs but marks them stale until
 * the next unwrap.
 *
 * Positions are level 0's: show level 0 (cruth_document_set_level) while
 * painting seams or drawing the textured base. Points on another level still
 * snap to the nearest base vertices and edges. The copy and count functions
 * never end a stroke in progress; the seam, unwrap and bake commands do.
 *
 * Threading: every function here runs on the thread that owns the document,
 * except that cruth_document_unwrap and cruth_document_bake may run on a
 * background thread while nothing else touches the document (as
 * cruth_document_export_game_asset). A CruthBake is independent of the
 * document: read, export and destroy it from any one thread at a time. */

typedef struct CruthSeamEdit {
    uint64_t edges_changed;    /* seam edges added, or removed when erasing */
    uint64_t segments_skipped; /* stroke steps with no edge path within the search bound */
} CruthSeamEdit;

/* Paints (erase = false) or erases seam edges along a polyline of points on the
 * base mesh: each point snaps to its nearest base vertex and consecutive
 * vertices join along the shortest edge path (at most 3x the straight distance
 * plus two mean edge lengths). One undo step when anything changed. result is
 * nullable. count must be >= 1. */
CruthStatus cruth_seam_paint(CruthDocument* doc, const CruthVec3* points, uint32_t count, bool erase,
                             CruthSeamEdit* result);
/* Adds or erases the base edge nearest to point (a tap). One undo step when it changed. */
CruthStatus cruth_seam_tap(CruthDocument* doc, CruthVec3 point, bool erase, CruthSeamEdit* result);
/* Removes every seam edge (one undo step; a no-op without seams). */
CruthStatus cruth_seam_clear(CruthDocument* doc);
size_t cruth_seam_count(const CruthDocument* doc);
/* Seam edges as 3D segments at level-0 positions for an overlay: 6 floats per
 * edge (a xyz, b xyz). Returns the edge count; writes at most float_capacity / 6
 * edges (out may be NULL to ask for the count). */
size_t cruth_seam_copy_segments(const CruthDocument* doc, float* out, size_t float_capacity);
/* Seam edges as base vertex index pairs (a < b): writes cruth_seam_count * 2 indices. */
CruthStatus cruth_seam_copy_indices(const CruthDocument* doc, uint32_t* out, size_t index_capacity);

typedef struct CruthUnwrapOptions {
    int32_t resolution;            /* texture size per tile, for padding: 64..8192 */
    int32_t padding_texels;        /* 0..64 */
    int32_t tiles;                 /* UDIM tiles: 1..4; the unwrap uses fewer when there are fewer charts
                                    * (CruthUnwrapStats.tiles says how many) */
    float max_chart_angle_degrees; /* normal cone half-angle per chart: 1..180 */
} CruthUnwrapOptions;

typedef struct CruthUnwrapStats {
    uint64_t charts;
    int32_t tiles;
    float texels_per_unit; /* texel density at the unwrap resolution */
    float utilisation;     /* chart area / tile area, averaged over tiles */
    float max_stretch;     /* worst per-face area ratio, >= 1 */
    float padding_texels;  /* padding as packed */
    bool padding_met;
} CruthUnwrapStats;

/* resolution 2048, padding 4, tiles 1, angle 60. */
CruthUnwrapOptions cruth_unwrap_options_default(void);
/* Unwraps level 0 with the painted seams (charts never cross them) and stores
 * the UVs as one undo step. options NULL = defaults; stats nullable. */
CruthStatus cruth_document_unwrap(CruthDocument* doc, const CruthUnwrapOptions* options, CruthUnwrapStats* stats);
bool cruth_document_has_uv(const CruthDocument* doc);
/* True when seams changed after the stored unwrap. */
bool cruth_document_uv_stale(const CruthDocument* doc);
/* Stats of the stored UVs (all zero without UVs). */
CruthUnwrapStats cruth_document_unwrap_stats(const CruthDocument* doc);
/* Changes whenever seams, UVs or the stale flag change, including by undo and
 * topology commands. Corner buffers carry positions too: re-copy them when
 * this or cruth_document_geometry_revision changes. */
uint64_t cruth_document_uv_revision(const CruthDocument* doc);

/* Floats per corner in cruth_uv_copy_corners. */
#define CRUTH_UV_CORNER_FLOATS 13
/* De-indexed triangle corners of level 0 for a textured draw (no index buffer):
 * 3 per triangle, polygons fan-triangulated (0, i, i + 1) face by face, the
 * same triangulation the bake uses. 0 without UVs. */
size_t cruth_uv_corner_count(const CruthDocument* doc);
/* Writes corner_count * 13 floats per corner, in this order: position xyz,
 * normal xyz (area-weighted vertex normal, the bake's), uv, MikkTSpace tangent
 * xyz (unit, perpendicular to the normal), tangent sign (+1 or -1; bitangent =
 * sign * cross(normal, tangent)), chart id (as a float). UDIM tile t has
 * u in [t, t + 1). Fails without UVs. */
CruthStatus cruth_uv_copy_corners(const CruthDocument* doc, float* out, size_t float_capacity);

/* Floats per segment in cruth_uv_copy_edges. */
#define CRUTH_UV_EDGE_FLOATS 5
/* Polygon edges in UV space for a 2D layout view, cached per uv revision: an
 * edge inside a chart appears once; a chart border or mesh boundary appears
 * once per side (its UVs differ per side). 0 without UVs. */
size_t cruth_uv_edge_count(const CruthDocument* doc);
/* Writes edge_count * 5 floats: u0, v0, u1, v1, border (1 = chart border, 0 = interior). */
CruthStatus cruth_uv_copy_edges(const CruthDocument* doc, float* out, size_t float_capacity);

typedef struct CruthBake CruthBake;

/* Bake map bits; also the map argument of cruth_bake_copy_rgba8 (one bit). */
enum {
    CRUTH_BAKE_MAP_NORMAL = 1 << 0, /* tangent-space normal, OpenGL (+Y), MikkTSpace */
    CRUTH_BAKE_MAP_HEIGHT = 1 << 1, /* signed distance along the low normal (object units) */
    CRUTH_BAKE_MAP_AO = 1 << 2,     /* ambient occlusion, 1 = open */
    CRUTH_BAKE_MAP_VDM = 1 << 3,    /* tangent-space vector displacement (object units) */
    /* Signed mean curvature H of the sculpt, 1 / object units: convex > 0, concave < 0, flat 0
     * (a sphere of radius r gives 1 / r). Cotangent Laplace-Beltrami with mixed areas per sculpt
     * vertex, interpolated at the hit; 0 on open borders. */
    CRUTH_BAKE_MAP_CURVATURE = 1 << 4,
    /* Cavity, 0..1, 1 = open: 1 - clamp(-H * R, 0, 1), R = 0.5% of the sculpt's diagonal, so it is
     * black where the surface curves inward with a radius of R or less; convex and flat stay 1. */
    CRUTH_BAKE_MAP_CAVITY = 1 << 5,
};

typedef struct CruthBakeOptions {
    int32_t texture_size; /* texels per tile side: 64..8192 */
    uint32_t maps;        /* CRUTH_BAKE_MAP_* bits, at least one */
    int32_t ao_samples;   /* 1..256 */
    float max_distance;   /* cage offset and ray range; 0 = auto (3% of the sculpt's diagonal) */
    bool use_gpu;         /* trace ambient occlusion on the GPU when it can (Metal ray tracing);
                             anything it cannot finish runs on the CPU. Default false. */
} CruthBakeOptions;

typedef struct CruthBakeReport {
    uint64_t triangles; /* low (level 0) triangles */
    uint64_t charts;
    uint64_t texels;    /* covered texels across tiles */
    uint64_t misses;    /* covered texels whose ray found no sculpt surface */
    int32_t tiles;
    int32_t texture_size;
    uint32_t maps;      /* CRUTH_BAKE_MAP_* bits baked */
    float max_distance; /* cage distance used */
    float height_min, height_max; /* height map range (0 when not baked) */
    float curvature_scale; /* the |H| that maps to white (and -H to black) in the curvature
                              preview and PNG: decode H = (2 * value - 1) * curvature_scale,
                              value in 0..1. The 99th percentile of |H| over the sculpt's
                              vertices, at least 1 / its diagonal. 0 when not baked. */
    bool self_bake; /* the document has one level: the base was baked onto itself, so
                       the maps are flat. Add detail levels, or retopologise with Keep
                       Detail, first. */
    bool uv_stale;  /* seams changed after the unwrap this bake used */
    bool ao_on_gpu; /* AO was baked and every AO texel was traced on the GPU */
} CruthBakeReport;

/* 2048, normal + height + AO, 32 AO samples, auto distance, CPU only (curvature and cavity are opt-in). */
CruthBakeOptions cruth_bake_options_default(void);
/* Bakes the most detailed level onto level 0 with the stored UVs. Does not change
 * the document or its history. No UVs yet: CRUTH_ERROR_INVALID_ARGUMENT (and
 * cruth_last_error says to unwrap first). On success *out owns the result. */
CruthStatus cruth_document_bake(CruthDocument* doc, const CruthBakeOptions* options, CruthBake** out);
CruthBakeReport cruth_bake_report(const CruthBake* bake);
/* Writes texture_size * texture_size * 4 bytes of 8-bit RGBA (rows top-down,
 * v = 1 at the top) for one map (a single CRUTH_BAKE_MAP_* bit) and tile.
 * Normal: RGB as stored. AO and cavity: grey. Height (grey) and VDM (RGB): each
 * channel is round(255 * (0.5 + value / (2 * m))), m = the largest |value| in that
 * image, so 128 is no offset. Curvature: grey, the same with m = the report's
 * curvature_scale (clamped, so spikes saturate; 128 is flat). Alpha is 255. */
CruthStatus cruth_bake_copy_rgba8(const CruthBake* bake, uint32_t map, int32_t tile, uint8_t* out,
                                  size_t byte_capacity);
/* Writes <name>.obj (triangles with vt and vn, as baked) and the maps into an
 * existing directory: <name>_normal.png (16-bit), <name>_ao.png (8-bit),
 * <name>_height.exr and <name>_vdm.exr (32-bit float), <name>_curvature.png
 * (16-bit grey, 0.5 + H / (2 * curvature_scale), clamped) and <name>_cavity.png
 * (8-bit grey); with more than one tile,
 * <name>_<map>.<1001 + tile>.<ext>. file_count is nullable. */
CruthStatus cruth_bake_export(const CruthBake* bake, const char* directory, const char* name, uint64_t* file_count);
void cruth_bake_destroy(CruthBake* bake);

/* Projects (.cruth, PRD L-04) ------------------------------------------------
 *
 * A project file keeps the whole session: every multires level bit-exactly,
 * the current level, the base lock, the mask, seams and UVs (with the stale
 * flag and unwrap stats), guide strokes and a retopology cage in progress
 * (with its quad-pen taps and Mirror X setting). Not kept: undo history and
 * bake results; a document made from a project starts with an empty history.
 * cruth_document_load also opens .cruth files (the document only).
 *
 * Threading: cruth_project_capture runs on the document's thread and is cheap:
 * the multires stack is shared with the document's undo history, not copied
 * (only the current level's positions, when strokes there are not yet folded
 * in, and the mask are copied). A CruthProject is immutable and independent of
 * the document and the cage, so cruth_project_save, the guide readers and
 * cruth_project_make_document may run on any thread (e.g. an autosave queue)
 * while editing goes on. cruth_project_make_retopo reads the document, so it
 * runs on the document's thread. */

typedef struct CruthProject CruthProject;

/* Captures doc plus guide strokes (laid out as in CruthQuadRemeshOptions;
 * guide_points and guide_stroke_sizes may be NULL when guide_stroke_count is 0)
 * and an optional cage (retopo NULL: none). A stroke in progress is included
 * as far as it got. On success *out owns the capture. */
CruthStatus cruth_project_capture(const CruthDocument* doc, const CruthVec3* guide_points,
                                  const uint32_t* guide_stroke_sizes, uint32_t guide_stroke_count,
                                  const CruthRetopo* retopo, CruthProject** out);
/* Writes a .cruth file atomically (a temp file beside path, flushed, then
 * renamed over it), so a crash mid-write leaves any previous file intact. */
CruthStatus cruth_project_save(const CruthProject* project, const char* path);
/* Reads a .cruth file. A truncated, damaged or hostile file gives
 * CRUTH_ERROR_PARSE; one from a newer major format version, or that is not a
 * project, gives CRUTH_ERROR_UNSUPPORTED_FORMAT; cruth_last_error says why. */
CruthStatus cruth_project_load(const char* path, CruthProject** out);
void cruth_project_destroy(CruthProject* project);

/* A new document from the project (current level, mask, seams, UVs, base lock
 * as saved), with an empty undo history. May be called more than once. */
CruthStatus cruth_project_make_document(const CruthProject* project, CruthDocument** out);
int32_t cruth_project_level_count(const CruthProject* project);
int32_t cruth_project_level(const CruthProject* project);

uint32_t cruth_project_guide_stroke_count(const CruthProject* project);
/* Total guide points over all strokes. */
size_t cruth_project_guide_point_count(const CruthProject* project);
/* Writes every stroke's points, concatenated, and each stroke's point count.
 * CRUTH_ERROR_INVALID_ARGUMENT (nothing written) when a capacity is too small;
 * pointers may be NULL when the corresponding count is 0. */
CruthStatus cruth_project_copy_guides(const CruthProject* project, CruthVec3* points, size_t point_capacity,
                                      uint32_t* stroke_sizes, size_t size_capacity);

bool cruth_project_has_retopo(const CruthProject* project);
/* Reopens the saved cage over doc's most detailed level (doc should be the
 * document made from this project), with its quad-pen taps and Mirror X
 * setting and an empty cage history. No cage: CRUTH_ERROR_INVALID_ARGUMENT. */
CruthStatus cruth_project_make_retopo(const CruthProject* project, CruthDocument* doc, CruthRetopo** out);

/* Print -------------------------------------------------------------------- */

CruthStatus cruth_document_check_print(const CruthDocument* doc, CruthPrintReport* report);
CruthStatus cruth_document_repair_print(CruthDocument* doc, CruthRepairLog* log);

bool cruth_undo(CruthDocument* doc);
bool cruth_redo(CruthDocument* doc);
bool cruth_can_undo(const CruthDocument* doc);
bool cruth_can_redo(const CruthDocument* doc);

#ifdef __cplusplus
}
#endif

#endif /* CRUTH_H */

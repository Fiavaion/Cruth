// Cruth core — the editing session for one object: multires stack, sculptor,
// picking structure and undo history.
//
// Every user-visible operation goes through Document as a command so that the
// iPad shell, the desktop shell and the headless CLI drive identical code.
// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include "cruth/bake.hpp"
#include "cruth/bvh.hpp"
#include "cruth/decimate.hpp"
#include "cruth/mesh.hpp"
#include "cruth/multires.hpp"
#include "cruth/print_check.hpp"
#include "cruth/quad_remesh.hpp"
#include "cruth/raycast.hpp"
#include "cruth/result.hpp"
#include "cruth/sculpt.hpp"
#include "cruth/uv.hpp"
#include "cruth/uv_stage.hpp"
#include "cruth/voxel_remesh.hpp"

namespace cruth {

// "Finish" the sculpt into a game-ready asset (PRD acceptance chain, minus
// retopology): decimate the most detailed level, unwrap it, and bake the
// sculpt onto it.
struct GameAssetOptions {
    std::string name = "cruth";
    std::size_t target_triangles = 20000;
    int texture_size = 2048;
    bool ambient_occlusion = true;
    int ao_samples = 32;
};

struct GameAssetReport {
    std::size_t triangles = 0;
    std::size_t charts = 0;
    std::size_t texels = 0;
    std::size_t misses = 0;
    std::vector<std::string> files;
};

// A bake of the finest level onto the base level (PRD K-01, K-02): the low
// mesh, its UVs and the maps, independent of the document once made.
struct BakedAsset {
    Mesh low;
    UVSet uv;
    std::vector<BakedMap> maps;
    BakeStats stats;
    int resolution = 0;     // texels per tile side
    bool self_bake = false;  // the document had one level, so the base was baked onto itself
    bool uv_stale = false;   // seams changed after the unwrap the bake used
};

// Writes <name>.obj (fan-triangulated, with vt and vn, as baked) and one file
// per map: <name>_<map>.png (normal 16-bit, AO and cavity 8-bit, curvature 16-bit
// grey encoded by encode_curvature) or .exr (height and VDM, 32-bit float). With more than one UDIM tile, map files are
// <name>_<map>.<1001 + tile>.<ext>. Returns the paths written.
Result<std::vector<std::string>> write_baked_asset(const BakedAsset& asset, const std::string& directory,
                                                   const std::string& name);

// Options for Document::bake; the cage distance follows BakeOptions (0 = auto).
struct DocumentBakeOptions {
    int resolution = 2048;
    std::vector<BakeMap> maps{BakeMap::TangentNormal, BakeMap::Height, BakeMap::AmbientOcclusion};
    int ao_samples = 32;
    float max_distance = 0;
    bool use_gpu = false;  // BakeOptions::use_gpu
};

struct SeamEdit {
    std::size_t edges_changed = 0;     // seam edges added (or removed when erasing)
    std::size_t segments_skipped = 0;  // stroke steps with no edge path within the search bound
};

class Document {
public:
    // Seams and UVs of the base level, shared immutably between the document,
    // its undo history and captures.
    struct UvState {
        std::vector<MeshEdge> seams;  // sorted, a < b, base vertex ids
        std::optional<UVSet> uv;
        UnwrapStats stats;
        bool stale = false;
    };

    // Everything a project file keeps of a document (project.hpp), taken
    // without copying the multires stack: the stack is shared with the
    // document and its undo history, and the document copies it before it next
    // changes it (copy on write). Only the current level's positions (when
    // strokes there are not yet folded into the stack) and the mask are
    // copied. A capture is immutable and independent of the document, so it
    // can be read on another thread while editing goes on.
    struct Capture {
        std::shared_ptr<const MultiresStack> stack;
        int level = 0;
        bool base_locked = false;
        std::shared_ptr<const UvState> uv;  // nullptr: no seams, no UVs
        // The current level's positions when they differ from the stack's
        // (strokes not folded in yet); empty otherwise.
        std::vector<Vec3> pending;
        std::vector<float> mask;  // per current-level vertex; empty when nothing is masked
    };

    Document();
    explicit Document(Mesh mesh);

    // Meshes (OBJ, STL, PLY) and projects (.cruth: the whole document, see project.hpp).
    static Result<std::unique_ptr<Document>> load(const std::string& path);
    Status save(const std::string& path) const;  // a .cruth path saves the whole document

    // A capture of the document as it is now, strokes in progress included as
    // far as they got. Costs a comparison of the current level's positions,
    // plus copies of them and of the mask when needed.
    Capture capture() const;
    // A new document from a capture (or a loaded project), with an empty undo
    // history. Shares the capture's stack until it first edits it.
    static Result<std::unique_ptr<Document>> from_capture(const Capture& capture);
    // The capture's stack with its pending positions folded in, as the
    // document would fold them (copies the stack only when there are some).
    static std::shared_ptr<const MultiresStack> folded_stack(const Capture& capture);
    // Every shared stack is made here, so the document may edit one it owns
    // alone in place (copy on write) without casting away a const object.
    static std::shared_ptr<const MultiresStack> share_stack(MultiresStack stack);

    // The mesh being edited: the current multires level.
    const Mesh& mesh() const { return mesh_; }
    const std::vector<Vec3>& normals() const { return sculptor_.normals(); }
    const std::vector<float>& mask() const { return sculptor_.mask(); }

    // The most detailed version of the sculpt (top multires level), with any
    // pending strokes folded in: the reference for retopology and baking.
    const Mesh& sculpt_reference();

    // Replace the whole object (drops multires levels) as one undoable step.
    void set_mesh(Mesh mesh, std::string label);

    // Strokes (PRD B-01..B-04).
    void begin_stroke(const BrushSettings& brush);
    void add_stroke_sample(const StrokeSample& sample);
    void end_stroke();
    bool in_stroke() const { return sculptor_.in_stroke(); }

    // Multires (PRD S-01).
    int level() const { return level_; }
    int level_count() const { return stack_->level_count(); }
    Status subdivide(int levels = 1);  // adds levels on top and moves there
    Status set_level(int level);
    // A setting of the document, not part of the undo history.
    bool base_locked() const { return base_locked_; }
    void set_base_locked(bool locked) { base_locked_ = locked; }

    // Topology commands; each replaces the object and resets multires.
    Result<VoxelRemeshStats> voxel_remesh(const VoxelRemeshOptions& options);
    // With detail_levels > 0 the result is subdivided that many times and the
    // finest level projected onto the old sculpt, so detail carries over as
    // multires levels on the new topology (PRD R-04, T-06).
    Result<QuadRemeshStats> quad_remesh(const QuadRemeshOptions& options, int detail_levels = 0);
    // Replaces the object with a new low-poly mesh (e.g. from RetopoMesh) and,
    // as above, carries the sculpt over as `detail_levels` multires levels.
    Status adopt_retopology(Mesh low, int detail_levels, std::string label = "Retopology");
    DecimateStats decimate(std::size_t target_triangles);
    RepairLog repair_for_print(const RepairOptions& options = {});
    PrintReport check_printability() const;

    // Writes <name>.obj (with UVs), <name>_normal.png, <name>_ao.png and
    // <name>_height.exr into `directory`. Does not change the document.
    Result<GameAssetReport> export_game_asset(const std::string& directory, const GameAssetOptions& options);

    // UV and bake stage (PRD U-01..U-04, K-01, K-02). Seams and UVs belong to
    // the base level (level 0): the low-poly game mesh. Both are part of the
    // undo history; topology commands (remeshes, decimate, retopology,
    // set_mesh, repair) clear them and their undo restores them; subdivide and
    // level changes keep them. Editing seams keeps existing UVs but marks them
    // stale until the next unwrap.
    // Level 0 with pending strokes folded in (ends a stroke in progress).
    const Mesh& base_mesh();
    // Level 0 for display, without folding anything in: live while sculpting
    // at level 0; while at a higher level, strokes there reach it on the next command.
    const Mesh& base_view() const { return level_ == 0 ? mesh_ : stack_->level(0); }
    const std::vector<MeshEdge>& seams() const;  // sorted, a < b, base vertex ids
    const UVSet* base_uv() const;               // nullptr before the first unwrap
    bool uv_stale() const;
    const UnwrapStats& unwrap_stats() const;    // of the stored UVs
    // Bumps whenever seams, UVs or the stale flag change (including by undo
    // and topology commands). Positions can change without it: watch
    // geometry_revision too for buffers that carry positions.
    std::uint64_t uv_revision() const { return uv_revision_; }

    // Paints (or erases) seam edges along a polyline of points on the base
    // mesh. One undo step when anything changed.
    Result<SeamEdit> paint_seam(std::span<const Vec3> points, bool erase);
    // Adds (or erases) the base edge nearest to point. One undo step when it changed.
    Result<SeamEdit> tap_seam(Vec3 point, bool erase);
    void clear_seams();
    // Unwraps level 0 with the painted seams (options.seams and face_groups
    // are ignored) and stores the UVs as one undo step.
    Result<UnwrapStats> unwrap(UnwrapOptions options);
    // UV-space polygon edges of the stored UVs (uv_layout_segments), cached per uv_revision.
    const std::vector<float>& uv_layout() const;
    // Bakes the finest level onto level 0 with the stored UVs. Does not change
    // the document. Fails when there are no UVs yet.
    Result<BakedAsset> bake(const DocumentBakeOptions& options);

    void clear_mask();
    void invert_mask();

    std::optional<RayHit> raycast(Vec3 origin, Vec3 direction) const;

    // Linear undo; branch history (PRD L-04) builds on these entries.
    bool can_undo() const { return cursor_ > 0; }
    bool can_redo() const { return cursor_ < history_.size(); }
    bool undo();
    bool redo();
    std::string undo_label() const;
    std::string redo_label() const;

    // Renderers re-upload vertex data when geometry_revision changes and
    // index data when topology_revision changes.
    std::uint64_t geometry_revision() const { return sculptor_.revision() + topology_revision_; }
    std::uint64_t topology_revision() const { return topology_revision_; }
    // The current mesh's unique polygon edges (Mesh::unique_edges), kept until
    // the topology changes, for a wireframe overlay.
    const std::vector<Index>& edges() const;

    // How the picking BVH has been kept current, for tests and profiling.
    struct BvhUpdates {
        std::uint64_t builds = 0, full_refits = 0, partial_refits = 0;
    };
    const BvhUpdates& bvh_updates() const { return bvh_updates_; }

private:
    using UvSnapshot = std::shared_ptr<const UvState>;  // nullptr: no seams, no UVs
    struct UvSwap {
        UvSnapshot before, after;
    };
    struct State {
        std::shared_ptr<const MultiresStack> stack;  // from share_stack
        int level = 0;
        UvSnapshot uv;
    };
    using Snapshot = std::shared_ptr<const State>;
    struct StateSwap {
        Snapshot before, after;
    };
    struct Entry {
        std::string label;
        std::variant<SculptDelta, StateSwap, UvSwap> change;
    };

    void push(Entry entry);
    void commit_level();
    Snapshot snapshot();
    void restore(const Snapshot& state);
    void apply_state(State state, std::string label);
    Status replace_keeping_detail(Mesh low, int detail_levels, std::string label);
    const TriangleBVH& bvh() const;
    void set_uv_state(UvSnapshot uv);
    void apply_uv_state(UvState next, std::string label);
    Result<SeamEdit> edit_seams(std::span<const MeshEdge> edges, bool erase, std::string label);
    const TriangleBVH& base_bvh();
    // The stack, copied first when anything else (history, a capture) shares it.
    MultiresStack& edit_stack();

    std::shared_ptr<MultiresStack> stack_;  // shared with history entries and captures
    bool base_locked_ = false;
    int level_ = 0;
    Mesh mesh_;
    Sculptor sculptor_;
    std::vector<Entry> history_;
    std::size_t cursor_ = 0;
    std::uint64_t topology_revision_ = 0;
    std::string stroke_label_;
    Snapshot cached_snapshot_;  // valid while the stack is unchanged

    mutable TriangleBVH bvh_;
    mutable std::uint64_t bvh_topology_ = ~std::uint64_t(0);
    mutable std::uint64_t bvh_geometry_ = ~std::uint64_t(0);
    mutable std::uint64_t bvh_journal_ = 0;  // sculptor journal mark the BVH is synced to
    mutable BvhUpdates bvh_updates_;

    mutable std::vector<Index> edges_;
    mutable std::uint64_t edges_topology_ = ~std::uint64_t(0);

    UvSnapshot uv_;
    std::uint64_t uv_revision_ = 0;
    TriangleBVH base_bvh_;
    VertexAdjacency base_adjacency_;
    std::uint64_t base_bvh_key_ = ~std::uint64_t(0), base_bvh_geometry_ = ~std::uint64_t(0);
    mutable std::vector<float> uv_layout_;
    mutable std::uint64_t uv_layout_revision_ = ~std::uint64_t(0);
};

const char* brush_name(BrushType type);

}  // namespace cruth

# Roadmap

The PRD defines four phases gated by measurable exit criteria rather than dates. This file tracks progress against the requirement IDs in [PRD.md](PRD.md).

## Phase 0: headless core (exit gate met locally, with the deviations under Known issues)

**Exit gate:** the core runs the sculpt → remesh → retopo → UV → bake chain on the reference asset from `cruth-cli`, in CI, on macOS and Linux, with no UI.

### Done

- [x] Mono-repo layout (`core/`, `shell-ipad/`, `shell-desktop/`, `spec/`, `tests/`), MIT, DCO, CI on Linux and macOS with sanitizers, plus a GPL guard
- [x] Mesh plus half-edge kernel with clean non-manifold rejection (S-01)
- [x] Triangle BVH with refit: picking, closest point, overlap queries
- [x] Catmull-Clark subdivision and primitives
- [x] Multires stack: up to 8 levels, edits propagate up (subdivided displacement) and down (restriction), lockable level 0, undoable level changes (S-01, object-space detail)
- [x] Brush engine: 9 brushes, falloff and pressure curves, spacing, mirror and radial symmetry, mask, volume-preserving Taubin smoothing (B-01, B-02, B-04, N-02, N-03)
- [x] Exact undo and redo for strokes, level changes and topology steps (L-04, linear)
- [x] Voxel remesh, CPU reference: per-shell signed distance, CSG union, row-wise bit-parallel flood fill, surface nets, manifold repair, relax and project, multithreaded (S-02)
- [x] Decimation by quadric edge collapse (S-04)
- [x] Quad remesh: QuadriFlow vendored without Boost or external processes; large flow problems solved by one capacity-scaling min-cost max-flow with a bypass arc (5.7x faster than lemon's preflow + network simplex); relax, untangle and project post-pass; Document, C API, CLI and iPad menu (R-01, R-03 input cap)
- [x] Guide strokes steer the quad remesher's orientation field: mean edge misalignment along a tilted loop drops from 19.7° to 2.8° (R-02)
- [x] Remesh keeping detail: subdivide the new base and project the finest level onto the old sculpt, so detail survives as multires (R-04, T-06)
- [x] Manual retopology core: view-plane contour loops with auto-bridging, strips, bridge, quad pen, surface-snapped relax, delete, stats, adopt back into the Document; C API, CLI scripts and an iPad Retopo mode (T-01 to T-03, T-05 stats, T-06)
- [x] OBJ, STL and PLY I/O (P-06 and P-07, geometry only)
- [x] Print check and repair, including self-intersections and non-manifold vertex splitting (X-01, X-02)
- [x] Automatic UVs: charts, LSCM (conjugate gradient), packing with padding, UDIM, distortion and flip metrics; OBJ UV I/O (U-01, U-04, U-06 data)
- [x] Baking, CPU reference: tangent/object normal, height, VDM and AO with cage, dilation and multithreading; PNG 8/16 and EXR half/float (ZIP) writers checked by an independent decoder (K-01, K-02)
- [x] Game-asset export: decimate → unwrap → bake → OBJ + maps, from the C API and the iPad shell
- [x] Phase-0 exit gate: `cruth-acceptance` runs the PRD acceptance chain on a deterministic reference head (sculpt → guided quad remesh → retopology touch-up → painted back seam + 2-tile UDIM unwrap → tangent normal + float displacement bake → OBJ/PNG/EXR), times every stage, and verifies "correct displacement" by rebuilding the sculpt from the low mesh plus the baked height map. Smoke scale is a ctest and a CI job; full scale runs from `workflow_dispatch`. Reports go to `report.json` and CI artifacts
- [x] Retopology insert loop across quad rings (self-crossing rings split quads in four; non-quad ends absorb the cut, so meshes stay watertight); painted seams that unwrap charts never cross (T-03, U-02 core)
- [x] Exception-free C API and headless CLI with an end-to-end ctest chain (sculpt → multires → subdivide → remesh → decimate → unwrap → bake → decode)
- [x] iPad shell with Metal viewport, raw Pencil input, gestures, multires stepper, remesh and decimate menu, Files I/O (I-01, I-02, I-03, I-04, partial)
- [x] First Mac build: the shell builds and runs on Xcode 26.6 (iPad Pro 13-inch M5 simulator, iOS 26.5) and the core passes ctest on macOS/arm64; device signing tested through `Signing.local.xcconfig`

#### Shell and core slices added since the first Mac build

- [x] Finger sculpting: a finger on the model sculpts, a finger on the background still orbits; a mouse or trackpad sculpts the same way (I-01)
- [x] "Draw with Finger" toggle in the Guides and Retopo panels
- [x] Guide and cage overlays are occluded by the model, with a faint dashed pass for the hidden parts
- [x] XCUITest smoke suite (48 tests) behind `./scripts/ipad.sh test`
- [x] Project files, format v0 (L-04, `spec/project-format.md`): one `.cruth` file with every multires level bit-exactly, the current level, base lock, mask, seams and UVs (stale flag, unwrap stats), guide strokes and a retopology cage in progress (quad-pen taps, Mirror X). Chunked with per-chunk CRC-32; unknown chunks skipped, newer major versions refused; truncated, damaged and hostile files give an error (fuzzed in the unit tests, under ASan too); atomic write. `Document::capture()` shares the multires stack with the undo history (copy on write), so capture is cheap on the main thread. Level-8 quad-sphere stack (8 levels, 393k quads at the top, Release on an M-series Mac): capture 0.1-0.3 ms, write 4-6 ms, load 30 ms plus 19 ms to make the document, 6.3 MB. CLI `info`, `sculpt` in and out, `save-project`; a CLI chain step requires a load and save to reproduce the file byte for byte
- [x] Cruth menu: Save Project… (written off the main thread, then the system exporter) and Open Project… (asks first, as New Sculpt does); Import also takes `.cruth`, and the exported type `org.cruth.project` lets Files open projects in Cruth
- [x] Autosave and restore of the whole session (L-04): the project file in Application Support/Autosave, captured on the main thread (`cruth_project_capture`) and written off it (`cruth_project_save`), debounced (3 s quiet, 60 s cap, 30 s minimum), saved inside a background task on background, atomic replace. Restored at launch with a message: every level and the level you were on, mask, seams and UVs, guides, and a cage in progress, which reopens Retopo mode. A restore marker guards against crash loops and broken files are set aside, keeping the newest 3. "New Sculpt" is the reset command. An older build's PLY autosave still restores (current level only). Not kept: undo history, bake results
- [x] On-device diagnostics: os.Logger (subsystem `org.cruth.app`), a rolling 1 MB log file with absolute paths redacted, and "Share Diagnostics…" in the Cruth menu
- [x] iPad shell is single-window (`UIApplicationSupportsMultipleScenes` false)
- [x] Speed: partial BVH refit after brush samples (exact; full refit above 1/16 of the vertices moved); overlay refresh cached on its inputs and coalesced to once per frame; `ipad.sh --release`; the Release config sets `GCC_OPTIMIZATION_LEVEL` 2
- [x] First device install: iPad Pro 12.9" M1, iPadOS 27.0.1, Xcode 27.1, Release build. `ipad.sh device` builds for the connected iPad with `-allowProvisioningDeviceRegistration` and skips simulators
- [x] GCC 16 (Homebrew) run on this Mac: clean, 3/3 ctest. GitHub Actions CI is not running at the moment (account billing problem), so local GCC, ASan and licence-guard runs stand in
- [x] C++ core optimised in iPad Debug builds: the quad remesh UI test drops from 73 s to 14 s
- [x] MikkTSpace tangents for tangent-space normal bakes, with the exact inverse on encode; VDM uses an orthonormal unit-frame TBN; both decode rules are documented in `bake.hpp` (K-01, K-02)
- [x] Game-asset OBJ export is fan-triangulated with `vn`, so it matches the bake
- [x] UV packing: exact rotating-calipers chart boxes, MaxRects with 90° turns, tightest square tile, skyline packer above 500 charts per tile, texel padding reported in `UnwrapStats` (U-04)
- [x] Retopology core: quad-pen taps chained into strips, slide loop, closed loop around a feature (`insert_loop_around`), insert loop in the C API, 32-step cage undo history, quad-pen rejection of folded, crossed and repeated quads (T-02, T-03)
- [x] iPad Retopo tools: Quad Pen, Slide Loop, Insert Loop and Loop Around, finger-driven, with cage undo in Retopo mode (T-02, T-03)
- [x] Retopology finishing tools, core to shell (T-03, T-05): Tweak drags a cage vertex over the sculpt as one undo step and welds it onto a vertex it is dropped on (a green ring shows the candidate; welds that would make the cage non-manifold, pinch or fold a face are refused and the vertex stays where it was dropped); Delete taps a face away with its orphaned vertices; Mirror X mirrors a one-sided cage across x = 0, welded on the centre line, for stats and Apply (the mirrored half draws fainter; faces across the line are counted, not copied); the overlay marks poles (pink rings) and non-quad faces (orange squares). CLI `tweak`, `delete-face` and `mirror`; finger UI tests for each
- [x] Viewport display modes in a Display menu, in every mode and remembered between launches: Lit (the clay look), Flat (per-triangle normals from screen-space derivatives), X-Ray (fresnel-weighted, blended, no depth writes) and Normals (view-space normal as colour). A Wireframe overlay draws over any of them and shows polygon edges (quads after quad remesh, no fan diagonals) from `cruth_document_edge_count` / `cruth_document_copy_edges`, cached per topology revision; the surface takes a depth bias under it so the lines do not z-fight
- [x] UV and bake stage in the core and C API (U-01 to U-04, K-01, K-02; shell UI next): the Document keeps a seam set and UVs for the base level (level 0, the game mesh) inside its undo snapshots. Topology commands clear them and their undo restores them; subdivide and level changes keep them. Seams are painted along a polyline (snap to the nearest base vertex, A* shortest edge path, bounded at 3× the straight distance and a visit budget) or tapped one edge at a time, and seam edits mark the UVs stale. `Document::unwrap` stores the UVs, and `Document::bake` bakes the finest level onto level 0 (single-level documents are flagged as self-bakes); `export_game_asset` now shares its bake and file writer. The C API (`cruth_seam_*`, `cruth_document_unwrap`, `cruth_uv_copy_corners` with MikkTSpace tangents, `cruth_uv_copy_edges` for a 2D layout, `CruthBake` with RGBA8 preview read-back and OBJ + PNG/EXR export) and the `seam`, `seam-tap`, `seams-clear`, `unwrap` and `bake` session commands drive it; the CLI chain runs seam → unwrap → bake → decode. Charts can no longer reach round the end of an open seam to take the face across it
- [x] Sculpt-side UX for hands-on testing and tutorial videos: New Sculpt offers Sphere or Cube (`make_dense_cube` / `cruth_document_create_cube`, 40 × 40 quads per side, keeps its box shape; `cruth-cli new cube --divisions N`); Symmetry & Falloff in the brush panel (Mirror Y and Z, radial 2–16 copies about X, Y or Z, five falloffs; remembered between launches); a View menu with Frame All, six presets (eased 0.3 s turn) and an Orthographic projection that keeps picking, strokes, the brush cursor and occluded overlays correct (pinch scales the view); Show Touches (circles under every touch, seen by a never-recognising gesture recognizer on the app window and drawn in a pass-through overlay window) and Hide Interface (with a corner button back) in the Cruth menu; Gestures & Tips and About Cruth sheets, the latter showing the bundled LICENSE, THIRD_PARTY_NOTICES.md and the third-party licence texts
- [x] UV and bake stage in the iPad shell (U-01 to U-04, K-01, K-02): a fourth work mode, UV, shows level 0 (seams, UVs and picking live there) with its wireframe always on, and puts the user's level back on leaving. Seam Paint and Erase by finger stroke (`cruth_seam_paint`) or tap (`cruth_seam_tap`), a bold magenta seam overlay occluded like the guides and cage, seam count, Clear Seams, and skipped stroke gaps reported. Unwrap (one tile) with charts, tile use and stretch, and "Seams changed. Unwrap again." when stale. A UV layout thumbnail (chart borders bold) that opens large, drawn off the main thread once per set of UVs. Plain / Checker / Baked surfaces: a procedural checker tinted per chart and a baked preview with the tangent-space normal map and AO on the low-poly, both drawn from `cruth_uv_copy_corners`. Bake with Normal, Height and AO at 1024, 2048 or 4096, a report (ray misses, the one-level explanation, stale UVs), and Export Baked Asset… (`cruth_bake_export`). Level changes are document undo steps, so undo in UV mode only steps back while the document stays on level 0, and leaving UV mode with nothing recorded undoes the switch rather than adding a level change. Five finger-driven UI tests
- [x] Fixed: a two-finger undo tap during finger drawing no longer adds a tiny guide or contour (a path dropped by a second finger is discarded), and a finger sculpt stroke waits for 10 pt of travel before touching the mesh, so the first finger of the tap leaves no dab. Quad-pen dots behind the model were already drawn hollow and dashed (d18b933)
- [x] App icon (drawn by `scripts/make-icon.swift`) and a launch background in the viewport's colour; the clay and background colours are written in linear for the sRGB drawable, so the viewport shows the dark slate and clay that were authored
- [x] Import asks before replacing the sculpt, as New Sculpt and Open Project do; unwrap and project files allow at most 4 UDIM tiles (`kMaxUvTiles`)
- [x] Curvature and cavity bakes (K-01), core to shell: `BakeMap::Curvature` is the sculpt's signed mean curvature at the ray hit (cotangent Laplace–Beltrami over mixed Voronoi areas, convex positive, in 1/units), exported as a 16-bit PNG, 0.5-biased, with its scale (the 99th percentile of |H| by default) in `CruthBakeReport.curvature_scale`; `BakeMap::Cavity` is 1 − clamp(−H·R, 0, 1) with R 0.5% of the sculpt's diagonal by default, as an 8-bit PNG. `cruth-cli bake --maps curvature,cavity`; optional Curvature and Cavity chips in the UV panel, off by default
- [x] UDIM tiles in the shell's UV mode (U-04, K-02): a Tiles picker (1 to 4, remembered) for the next unwrap (the core never uses more tiles than there are charts, so no tile is empty, and the app says so when it used fewer); the layout picture shows every tile with its UDIM number (two side by side, three or four as a 2 × 2 grid); the baked preview samples the right tile from texture arrays capped at 2048 px a slice (about 107 MB for 4 tiles at 4096, against about 450 MB uncapped); Export writes a set of maps per tile. View Maps shows each baked map and tile as a picture with how to read it. Export Baked Asset and Export Game Asset stage their folder one level down, so a leftover copy no longer blocks the exporter
- [x] Tangent-space multires detail (S-01): an edit below the top level no longer adds its subdivided displacement to the finer levels. Each finer level keeps its offset from the smooth surface of the level below in that surface's own frame (normal, and a tangent towards a fixed neighbour), so sculpted detail turns and travels with the form under it. The frame is orthonormal, so detail does not scale with the form. A vertex that was never displaced stays exactly on the smooth surface and a vertex whose surroundings did not move keeps its bits, which is what lets project files store levels sparsely. `catmull_clark_positions` re-evaluates a level's subdivision without rebuilding its connectivity
- [x] Sparse multires levels in project files (S-01; format 0.2, `spec/project-format.md`): a level above 0 is written as an `SLVL` chunk holding only the vertices that differ from the subdivision of the level below, as runs, when that is smaller than the full level; otherwise as the `LEVL` chunk of format 0.1. Stored vertices come back bit for bit and the rest are recomputed on load. Format 0.1 files still open (`tests/data/project_minor1.cruth`), and an older build refuses a file with sparse levels by name instead of loading it wrong. `cruth-cli info` shows how many vertices each level stores
- [x] Ambient occlusion on the GPU for bakes (K-03, first part): `GpuOcclusion` (`core/src/gpu_occlusion_metal.mm`, Apple with Clang only; a stub elsewhere) traces the AO rays with Metal ray tracing in a compute kernel compiled at run time, with the same sample directions as the CPU loop, so both paths give the same map. `BakeOptions::use_gpu` (off by default: the CPU is the headless reference), `cruth-cli bake --gpu`, `CruthBakeOptions.use_gpu` and `CruthBakeReport.ao_on_gpu`. The bake traces one band of texels on the GPU while the CPU fills the next, and any failure (no ray tracing, a command buffer error, the app going to the background) hands the unfinished texels back to the CPU. The app asks for the GPU and shows "Occlusion on GPU" or "Occlusion on CPU" under the bake report. Primary rays stay on the CPU

### Measured (CPU reference, 4-core Linux VM, Release)

| Operation | Input | Time |
| --- | --- | --- |
| Voxel remesh, 256 | 98k quads | 1.2 s |
| Voxel remesh, 512 | 98k quads → 1.06M quads | 3.9 s |
| Decimate | 74k → 5k triangles | 0.3 s |
| Print check with self-intersections | 98k quads | 0.4 s |
| Quad remesh to 5k | 197k-triangle head | 4.9 s |
| Quad remesh to 20k | 197k-triangle head | 24 s (was 134 s before the flow change) |
| Unwrap | 1.5k-quad sphere, 8 charts | < 0.01 s |
| Unwrap, many charts | 1,536 charts | 22 ms |
| UV tile utilisation, acceptance head | before → after the new packer | 0.227 → 0.548 |
| UV tile utilisation, sphere level 5 | before → after the new packer | 0.385 → 0.626 |
| Bake normal + height + AO (16 spp) + VDM, 512² | 12k → 98k-quad source | 0.8 s |
| BVH refit + ray after a brush sample, level-8 quad sphere (393k vertices), radius 0.12 | full refit → partial refit | 3.2 ms → 0.05 ms |
| Unique polygon edges for the wireframe, level-8 quad sphere (786k edges), Apple M5 Pro | first extraction, then cached | 5.8 ms |
| Document unwrap with painted seams, Apple M5 Pro | 4.8k-quad base (quad remesh of a sphere), 156 seam edges | 9 ms |
| Document unwrap with painted seams, Apple M5 Pro | 17.4k-quad base, 322 seam edges | 83–114 ms |
| Document bake normal + height + AO (32 spp), 2048², Apple M5 Pro | 5.3k-quad base → 1.36M-quad finest level | 6.6 s |
| Curvature + cavity on top of a normal bake, 1024², Apple M5 Pro | 1.5k-quad base → 1.57M-quad sphere | +0.1 s (1.07 s → 1.18 s, with file writes) |
| Level-0 edit carried up a multires stack, Apple M5 Pro | 393k-vertex top level; 1.57M-vertex top level | 36 ms; 217 ms (31 ms and 182 ms when detail was carried in object space) |
| Project file with one brush-sized edit at the top level, Apple M5 Pro | 1.57M-vertex top level | 25.2 MB → 0.19 MB; encode 13 ms → 185 ms (it now subdivides every level), decode about the same |
| Project file with every top-level vertex moved, Apple M5 Pro | 1.57M-vertex top level | 25.2 MB → 19.0 MB (top level dense, lower levels sparse) |
| Bake normal + AO (32 spp), CPU → GPU occlusion, Apple M5 Pro | 1.5k-quad sphere ← 1.57M-quad sphere, 2048² | 6.4 s → 1.1 s; peak memory 0.40 GB → 1.15 GB |
| Bake normal + AO (32 spp), CPU → GPU occlusion, Apple M5 Pro | same, 4096² | 21.4 s → 1.6 s; peak memory 0.86 GB → 1.55 GB |
| Voxel remesh, 512, Apple M5 Pro (18 cores), CPU, with file read and write | 24k-quad sphere → 1.24M quads | 0.9 s |
| Acceptance chain, smoke | 197k-triangle head → 4.7k quads, 2 × 1K tiles | 7 s |
| Acceptance chain, full | 3.1M-triangle head → 19.5k quads, 2 × 4K tiles | 77 s (quad remesh 48 s, bake 16 s) |

The full acceptance run rebuilds the sculpt from the low mesh plus the baked displacement to an RMS error of 7.5e-6 (head about 2 units across), against 1.8e-4 for the bare low mesh: 24 times closer.

PRD target: 512³ in ≤ 1 s on M4 and ≤ 3 s on A14, through the Metal compute path below.

### Known issues

- Voxel remesh can leave a non-manifold edge where two sheets pinch along a single edge in a concave crease thinner than a voxel. Seen once, at resolution 40 on two overlapping cubes. Subdividing such a mesh reports `NonManifold`; remeshing at a different resolution clears it.
- Remesh projection can leave 1–3 self-intersecting triangle pairs at sharp creases at very high resolution.
- Multires detail follows the form under it by turning, not by stretching: scaling or inflating a lower level keeps the finer detail at its sculpted size. An edit below the top level holds about five position arrays of each finer level while it runs (about 100 MB at 1.57M vertices).
- Background Tasks with Live Activities (R-03) are not wired yet.
- Overlay occlusion is a CPU raycast per refresh, so its cost scales with the cage size.
- Quad remesh leaves a few dozen folded quad pairs on sharp crease strokes narrower than one quad (47 at 20k on the test head; none on smooth forms). The aggressive-SAT flip repair is compiled out because it needs an external solver.
- UV packing is box-based, not polygon-aware: charts are packed by their rotated bounding boxes, so concave charts waste space (U-04).
- VDM decode uses a unit TBN, while the normal map uses the exact MikkTSpace inverse.
- The plain CLI `unwrap` output OBJ is still quads with no `vn`.
- xcodebuild under Xcode 27.1 with iOS 26.5 simulators logs harmless `invalidDigitCount` and debugger version warnings.
- Face rings on quad-remesh output are helical: a ring started anywhere tends to wind over the whole mesh, so Insert Loop on raw remesh output roughly triples the face count. Guide strokes align the field but do not close the loops around a feature; Loop Around now closes a loop by hand, but the remesher does not. The acceptance chain therefore uses a snapped relax for its hand-retopology step, and the PRD's "retopo the eye loops by hand" waits on loop-closing in the remesher, or on a bounded loop cut between poles (Loop Around covers the closed-loop case by hand).
- The acceptance reference sculpt is about 3M triangles, not the PRD's 5M: one more multires level would be 12M.
- Entering UV mode from a level above 0 records a "Level 0" undo step, which drops the redo history, and leaving after seam or unwrap edits records the level change back.
- Seams and UVs are kept by project files and the autosave, but not by the OBJ, STL and PLY exports (the baked game-asset OBJ carries its UVs).
- An open seam inside a region splits it into two charts; the far side can come out as a thin strip chart along the seam, since charts do not yet cut along a seam inside themselves.
- Curvature and cavity bakes are not smoothed, so they are noisy on irregular sculpts (voxel remesh, decimated meshes); open borders read as flat; a saddle crease can cancel to flat (mean curvature). The cavity radius and curvature scale are automatic: the C API and the app have no controls for them yet.
- The baked preview's textures upload on the main thread during a draw, so a 4-tile 4096 bake may stutter once when Baked is first shown (not measured on the iPad). Three and four tiles and 4096 bakes have not been run in the simulator's UI tests, only two tiles at 1024.
- GPU occlusion has only run on a Mac. The iOS simulator has no Metal ray tracing, so the UI tests exercise the CPU fallback, and the path on an iPad (speed, the 0.1 s command-buffer target, falling back when the app goes to the background mid-bake) is not verified. Building the ray-tracing structure for a 3M-triangle sculpt adds about 0.75 GB at its peak, so on iOS the backend asks how much memory is free first and stays on the CPU when the structure would not fit with 256 MB to spare; splitting it into several structures would lower the peak. The stroke-script `bake` command has no `gpu` option.
- Voxel remesh has no Metal compute path (S-02 asks for one). The CPU path does 512 in 0.9 s on an M5 Pro; it has not been timed on an iPad, which decides whether the port is worth it.
- Saving a project now subdivides every level to find the unsculpted vertices (185 ms at 1.57M vertices against 13 ms), on the background queue. Vertices a sparse level does not store are recomputed on load, so a file opened on another platform can differ from the saved sculpt in the last bit there.
- The deflate encoder uses fixed Huffman codes only, so files are larger than zlib's level 6 output. They are valid and readable everywhere.

### Next, in dependency order

1. A second hands-on test run. The first, of the finger-driven sculpt, guide and retopo tools, passed on the iPad. The sculpt extras, retopo finishing tools, UV and bake stage (with UDIM tiles and the curvature and cavity bakes) and project files have only been run in the simulator. Detail following a reshaped lower level, and occlusion on the iPad's GPU, have not been tried by hand at all.
2. Dyntopo (S-03). A Metal compute path for voxel remesh (S-02) if the iPad timing calls for it; primary bake rays on the GPU (K-03) likewise.
3. Retopology leftovers: live symmetry while drawing (Mirror X mirrors the finished cage, not each stroke as it is drawn), Pencil Pro barrel roll for loop count (I-02).

## Phase 1: MVP (TestFlight)

Shell work on top of the phase-0 core: retopo workspace and stroke tools (T-01 to T-03, T-06), 2D UV editor (U-03), layers (L-01), the open project folder with OpenUSD (v0 single-file projects and full-session autosave are done), Metal compute paths, Background Tasks with Live Activities (R-03), and print profiles and export (X-03 to X-05).

## Phases 2 and 3: v1 and post-v1

See the PRD tables; P1 items land in v1 and P2 items after v1.

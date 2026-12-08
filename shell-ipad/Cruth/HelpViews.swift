// SPDX-License-Identifier: MIT
import SwiftUI

/// Cruth menu > Gestures & Tips. Every line describes what SculptMetalView and
/// the panels actually do; keep it in step with them.
struct GesturesView: View {
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        NavigationStack {
            List {
                Section("Fingers") {
                    tip("hand.point.up.left", "One finger",
                        "Orbits. With Finger Sculpting on, a finger that lands on the model draws with the current " +
                        "tool instead; one that lands on the background still orbits.")
                    tip("hand.draw", "Two fingers", "Drag to pan, pinch to zoom (in Orthographic, pinch scales the view).")
                    tip("arrow.uturn.backward", "Two-finger tap", "Undo.")
                    tip("arrow.uturn.forward", "Three-finger tap", "Redo.")
                }
                Section("Apple Pencil") {
                    tip("pencil", "Pencil", "Always draws with the current tool, whatever Finger Sculpting is set to.")
                    tip("pencil.tip", "Hover", "On iPads that support it, shows the brush size before the tip touches.")
                    tip("hand.tap", "Double-tap", "Toggles Invert, unless Pencil double-tap is set to Ignore in Settings.")
                    tip("drop", "Squeeze (Pencil Pro)",
                        "Switches to Smooth and back. Without a Pencil Pro, pick Smooth (the drop) in the brush strip.")
                }
                Section("Mouse and trackpad") {
                    tip("computermouse", "Click and drag",
                        "Orbits, or draws on the model when Finger Sculpting is on. Only the primary button draws.")
                    tip("rectangle.and.hand.point.up.left", "Two-finger scroll and pinch", "Pan and zoom.")
                    tip("command", "⌘Z and ⇧⌘Z", "Undo and redo.")
                }
                Section("Sculpt") {
                    Text("Pick a brush in the strip, then set radius, strength and Invert in the panel. Mirror X is " +
                         "on by default; Symmetry & Falloff holds the other mirror axes, radial copies and falloff.")
                    Text("The Mask brush protects areas from other brushes; the Mask menu clears or inverts it. " +
                         "Topology subdivides, remeshes and decimates.")
                }
                Section("Guides") {
                    Text("Draw on the model where edge loops should run (turn on Draw with Finger to use a finger). " +
                         "Topology > Quad Remesh follows the strokes; Clear Guides removes them.")
                }
                Section("Retopo") {
                    Text("Build a new low-poly cage over the sculpt: Contour strokes across a form add an edge loop, " +
                         "Strip strokes along a form add a row of quads, and Quad Pen taps four corners per quad.")
                    Text("Loop Around: draw round a feature over the cage to cut a closed loop there. Tweak: drag a " +
                         "cage point over the sculpt; drop it on another point (a green ring shows) to weld them. " +
                         "Delete: tap a quad to remove it.")
                    Text("Mirror X builds the other half for you across the centre line. Pink rings mark poles and " +
                         "orange squares mark faces that are not quads.")
                    Text("Slide Loop and Insert Loop edit the cage from an edge. Undo steps the cage. Apply replaces " +
                         "the sculpt with the cage (keeping its detail if Keep Sculpt Detail is on); Cancel discards it.")
                }
                Section("UV") {
                    Text("UV mode shows the base level, the low-poly game mesh, with its edges drawn, and returns to " +
                         "your level when you leave. Turn on Draw with Finger, then draw along edges to paint seams " +
                         "(magenta) or tap an edge to mark it; Erase removes them the same way. Undo steps back " +
                         "through seam edits; earlier steps on another level wait until you leave UV mode.")
                    Text("Unwrap cuts the mesh along the seams into charts on one texture tile; the thumbnail shows " +
                         "the layout and opens it large. Checker shows the UVs on the model.")
                    Text("Tiles spreads the charts over 2 to 4 UDIM tiles (1001, 1002, …) for more texture detail: " +
                         "pick it before Unwrap. The bake makes one set of maps per tile and Export names them by tile.")
                    Text("Bake captures the most detailed level as normal, height and AO maps. A model with one " +
                         "level has nothing to capture: use Quad Remesh or Retopo with Keep Sculpt Detail first. " +
                         "Baked shows the maps on the low-poly, Plain shows it without them, and Export saves the " +
                         "mesh and maps.")
                    Text("Curvature and Cavity are optional extra maps for texturing: curvature for edge wear, cavity " +
                         "for dirt in creases. After a bake, View Maps shows each map as a picture.")
                }
                Section("View") {
                    Text("The View menu frames the model, turns to Front, Back, Left, Right, Top or Bottom, and " +
                         "switches between Perspective and Orthographic.")
                }
            }
            .navigationTitle("Gestures & Tips")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .confirmationAction) {
                    Button("Done") { dismiss() }.accessibilityIdentifier("gesturesDone")
                }
            }
        }
        .accessibilityIdentifier("gesturesSheet")
    }

    private func tip(_ symbol: String, _ title: String, _ detail: String) -> some View {
        Label {
            VStack(alignment: .leading, spacing: 2) {
                Text(title).font(.headline)
                Text(detail).foregroundStyle(.secondary)
            }
        } icon: {
            Image(systemName: symbol)
        }
        .accessibilityElement(children: .combine)
    }
}

/// Cruth menu > About Cruth: version, the MIT licence and the third-party notices
/// and licence texts the app is obliged to carry (bundled by project.yml).
struct AboutView: View {
    @Environment(\.dismiss) private var dismiss

    /// Third-party licence texts, as project.yml copies them under Licenses/.
    private static let licences: [(name: String, file: String)] = [
        ("QuadriFlow (BSD-3-Clause)", "Licenses/QuadriFlow/LICENSE.txt"),
        ("LEMON (Boost Software License 1.0)", "Licenses/LEMON/LICENSE"),
        ("Eigen (MPL-2.0)", "Licenses/Eigen/COPYING.MPL2"),
        ("PCG32 (Apache-2.0)", "Licenses/PCG32/COPYING.APACHE"),
        ("MikkTSpace (zlib)", "Licenses/MikkTSpace/LICENSE.txt"),
    ]

    var body: some View {
        NavigationStack {
            List {
                Section {
                    VStack(alignment: .leading, spacing: 4) {
                        Text("Cruth").font(.title.bold())
                        Text("Version \(Self.version)")
                            .accessibilityIdentifier("aboutVersion")
                        Text("Core \(String(cString: cruth_version()))").foregroundStyle(.secondary)
                        Text("Free and open source: sculpt, remesh, retopologise, unwrap and bake on one device.")
                            .font(.footnote)
                            .foregroundStyle(.secondary)
                    }
                    .padding(.vertical, 4)
                }
                Section("Licence (MIT)") {
                    licenceText(Self.resource("LICENSE"))
                }
                Section("Third-party notices") {
                    licenceText(Self.resource("THIRD_PARTY_NOTICES.md"))
                    ForEach(Self.licences, id: \.file) { licence in
                        NavigationLink(licence.name) {
                            ScrollView { licenceText(Self.resource(licence.file)).padding() }
                                .navigationTitle(licence.name)
                        }
                    }
                }
            }
            .navigationTitle("About Cruth")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .confirmationAction) {
                    Button("Done") { dismiss() }.accessibilityIdentifier("aboutDone")
                }
            }
        }
        .accessibilityIdentifier("aboutSheet")
    }

    private func licenceText(_ text: String) -> some View {
        Text(text)
            .font(.caption.monospaced())
            .textSelection(.enabled)
            .frame(maxWidth: .infinity, alignment: .leading)
    }

    /// "0.1.0 (1)": marketing version and build number from the bundle.
    static var version: String { Diagnostics.appVersion }

    private static func resource(_ path: String) -> String {
        guard let url = Bundle.main.resourceURL?.appendingPathComponent(path),
              let text = try? String(contentsOf: url, encoding: .utf8) else {
            return "Missing from this build: \(path)"
        }
        return text
    }
}

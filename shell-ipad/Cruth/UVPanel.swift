// SPDX-License-Identifier: MIT
import SwiftUI

/// UV mode's side panel (PRD U-01..U-04, K-01, K-02): paint seams, unwrap,
/// check the layout, bake, preview and export.
struct UVPanel: View {
    @ObservedObject var session: SculptSession
    /// Hands a written asset folder to the exporter ContentView owns.
    let export: (URL) -> Void
    @State private var showLayout = false

    var body: some View {
        // Scrolls only when the panel is taller than the room it has.
        ViewThatFits(in: .vertical) {
            content
            ScrollView { content }.scrollIndicators(.visible)
        }
        .disabled(session.isBusy)
        .toggleStyle(.switch)
        .font(.subheadline)
        .frame(width: 250, alignment: .leading)
        .padding(12)
        .background(.ultraThinMaterial, in: RoundedRectangle(cornerRadius: 14))
        // Room for the top and status bars: the panel hugs its content and
        // scrolls only when the space between them is too short for it.
        .padding(.vertical, 56)
        .sheet(isPresented: $showLayout) { UVLayoutSheet(session: session) }
    }

    private var content: some View {
        VStack(alignment: .leading, spacing: 10) {
            Text("UV & Bake").font(.headline)
            seams
            Divider()
            unwrap
            Divider()
            bake
        }
        .frame(maxWidth: .infinity, alignment: .leading)
    }

    // MARK: Seams

    private var seams: some View {
        VStack(alignment: .leading, spacing: 8) {
            Picker("Seam tool", selection: $session.seamErase) {
                Text("Paint").tag(false).accessibilityIdentifier("seamTool.paint")
                Text("Erase").tag(true).accessibilityIdentifier("seamTool.erase")
            }
            .pickerStyle(.segmented)
            .accessibilityLabel("Seam tool")
            .accessibilityIdentifier("seamToolPicker")
            Text(session.seamErase ? "Draw over seams to erase them; tap one to remove it."
                                   : "Draw along edges to mark seams; tap an edge to mark it.")
                .font(.footnote)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
            Toggle("Draw with Finger", isOn: $session.fingerSculpting)
                .accessibilityIdentifier("fingerDrawingToggle")
            HStack {
                Text(session.seamCount == 1 ? "1 seam" : "\(session.seamCount) seams")
                    .monospacedDigit()
                    .accessibilityIdentifier("seamCount")
                Spacer()
                Button("Clear Seams", role: .destructive) { session.clearSeams() }
                    .disabled(session.seamCount == 0)
                    .accessibilityIdentifier("clearSeamsButton")
            }
        }
    }

    // MARK: Unwrap, layout and checker

    private var unwrap: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .top, spacing: 10) {
                layoutThumbnail
                VStack(alignment: .leading, spacing: 6) {
                    Button { session.unwrap() } label: {
                        Label("Unwrap", systemImage: "square.split.diagonal.2x2")
                    }
                    .buttonStyle(.borderedProminent)
                    .accessibilityIdentifier("unwrapButton")
                    if let stats = session.unwrapStats {
                        // Utilisation is the per-tile average, so it reads the same for any tile count.
                        let used = Int((stats.utilisation * 100).rounded())
                        Text((stats.tiles > 1 ? "\(stats.charts) charts · \(stats.tiles) tiles\n\(used)% per tile\n"
                                              : "\(stats.charts) charts\n\(used)% of tile\n") +
                             String(format: "stretch %.2f", stats.max_stretch))
                            .font(.footnote)
                            .monospacedDigit()
                            .fixedSize(horizontal: false, vertical: true)
                            .accessibilityIdentifier("unwrapStats")
                    } else {
                        Text("No UVs yet").font(.footnote).foregroundStyle(.secondary)
                            .accessibilityIdentifier("unwrapStats")
                    }
                }
            }
            tilesPicker
            if session.uvStale {
                Label("Seams changed. Unwrap again.", systemImage: "exclamationmark.triangle.fill")
                    .font(.footnote)
                    .foregroundStyle(.orange)
                    .accessibilityIdentifier("uvStaleWarning")
            }
            surfacePicker
        }
    }

    /// UDIM tiles for the next unwrap (PRD U-04).
    private var tilesPicker: some View {
        HStack(spacing: 8) {
            Text("Tiles")
            Picker("Tiles", selection: $session.uvTiles) {
                ForEach(1...4, id: \.self) { tiles in
                    Text(verbatim: String(tiles))
                        .tag(tiles)
                        .accessibilityIdentifier("uvTiles.\(tiles)")
                }
            }
            .pickerStyle(.segmented)
            .accessibilityLabel("UDIM tiles")
            .accessibilityHint("Takes effect at the next unwrap")
            .accessibilityIdentifier("uvTilesPicker")
        }
    }

    /// The layout, small; a tap opens it large.
    private var layoutThumbnail: some View {
        Button { showLayout = true } label: {
            ZStack(alignment: .bottomTrailing) {
                if let layout = session.uvLayout {
                    // Two tiles make a wide picture: it sits at the top of the square, by the stats.
                    Image(decorative: layout.thumbnail, scale: 1)
                        .resizable()
                        .interpolation(.high)
                        .aspectRatio(layout.aspect, contentMode: .fit)
                        .frame(maxHeight: .infinity, alignment: .top)
                } else {
                    Color.black.opacity(0.35)
                        .overlay {
                            Text(session.unwrapStats == nil ? "Unwrap to see the layout" : "Drawing…")
                                .font(.caption2)
                                .multilineTextAlignment(.center)
                                .foregroundStyle(.secondary)
                                .padding(4)
                        }
                }
                Image(systemName: "arrow.up.left.and.arrow.down.right")
                    .font(.caption2.weight(.bold))
                    .padding(4)
                    .background(.ultraThinMaterial, in: RoundedRectangle(cornerRadius: 4))
                    .padding(3)
            }
            .frame(width: 112, height: 112)
            .clipShape(RoundedRectangle(cornerRadius: 6))
        }
        .buttonStyle(.plain)
        .disabled(session.uvLayout == nil)
        .accessibilityLabel("UV layout")
        .accessibilityValue(session.uvLayout.map { $0.identity.tiles == 1 ? "1 tile" : "\($0.identity.tiles) tiles" }
                            ?? "")
        .accessibilityHint("Opens the layout large")
        .accessibilityIdentifier("uvLayoutButton")
    }

    /// What the model shows: one choice at a time, so Plain and Baked flip cleanly on video.
    private var surfacePicker: some View {
        HStack(spacing: 6) {
            ForEach(UVSurface.allCases) { surface in
                let selected = session.uvSurface == surface
                let available = surface == .plain || (surface == .checker ? session.uvIdentity != nil
                                                                          : session.bake != nil)
                Button { session.uvSurface = surface } label: {
                    Text(surface.title)
                        .font(.footnote.weight(selected ? .semibold : .regular))
                        .lineLimit(1)
                        .minimumScaleFactor(0.6)
                        .frame(maxWidth: .infinity, minHeight: 32)
                        .background(selected ? Color.accentColor.opacity(0.35) : Color.secondary.opacity(0.12),
                                    in: RoundedRectangle(cornerRadius: 8))
                }
                .buttonStyle(.plain)
                .disabled(!available)
                .opacity(available ? 1 : 0.45)
                .accessibilityAddTraits(selected ? .isSelected : [])
                .accessibilityIdentifier("uvSurface.\(surface.rawValue)")
            }
        }
        .accessibilityElement(children: .contain)
        .accessibilityLabel("Show")
        .accessibilityIdentifier("uvSurfacePicker")
    }

    // MARK: Bake

    private var bake: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Bake").font(.subheadline.weight(.semibold))
            HStack(spacing: 6) {
                mapChip("Normal", $session.bakeNormal, "bakeMap.normal")
                mapChip("Height", $session.bakeHeight, "bakeMap.height")
                mapChip("AO", $session.bakeAO, "bakeMap.ao")
            }
            .accessibilityElement(children: .contain)
            .accessibilityLabel("Maps")
            Picker("Size", selection: $session.bakeSize) {
                ForEach([1024, 2048, 4096], id: \.self) { size in
                    Text(verbatim: String(size))  // "4096", not "4,096"
                        .tag(size)
                        .accessibilityIdentifier("bakeSize.\(size)")
                }
            }
            .pickerStyle(.segmented)
            .accessibilityLabel("Texture size")
            .accessibilityIdentifier("bakeSizePicker")
            HStack {
                Button { session.bakeMaps() } label: { Label("Bake", systemImage: "flame") }
                    .buttonStyle(.borderedProminent)
                    .disabled(session.uvIdentity == nil || session.bakeMapBits == 0)
                    .accessibilityIdentifier("bakeButton")
                Spacer()
                Button { session.exportBakedAsset(completion: export) } label: {
                    Label("Export…", systemImage: "square.and.arrow.up")
                }
                .disabled(session.bake == nil)
                .accessibilityLabel("Export Baked Asset")
                .accessibilityIdentifier("exportBakedAssetButton")
            }
            if session.uvIdentity == nil {
                Text("Unwrap first: the bake needs UVs.").font(.footnote).foregroundStyle(.secondary)
            }
            if let report = session.bakeReport { bakeReport(report) }
        }
    }

    private func mapChip(_ title: String, _ isOn: Binding<Bool>, _ identifier: String) -> some View {
        Button { isOn.wrappedValue.toggle() } label: {
            Label(title, systemImage: isOn.wrappedValue ? "checkmark.circle.fill" : "circle")
                .font(.footnote.weight(isOn.wrappedValue ? .semibold : .regular))
                .labelStyle(.titleAndIcon)
                .lineLimit(1)
                .minimumScaleFactor(0.6)
                .frame(maxWidth: .infinity, minHeight: 32)
                .background(isOn.wrappedValue ? Color.accentColor.opacity(0.35) : Color.secondary.opacity(0.12),
                            in: RoundedRectangle(cornerRadius: 8))
        }
        .buttonStyle(.plain)
        .accessibilityLabel(title)
        .accessibilityValue(isOn.wrappedValue ? "On" : "Off")
        .accessibilityAddTraits(isOn.wrappedValue ? .isSelected : [])
        .accessibilityIdentifier(identifier)
    }

    private func bakeReport(_ report: CruthBakeReport) -> some View {
        VStack(alignment: .leading, spacing: 4) {
            let missed = report.texels > 0 ? Double(report.misses) / Double(report.texels) : 0
            let tiles = report.tiles > 1 ? " · \(report.tiles) tiles" : ""
            Text("Baked \(String(report.texture_size)) px\(tiles) · \(missed, format: .percent.precision(.fractionLength(1))) of rays missed")
                .font(.footnote)
                .monospacedDigit()
                .accessibilityIdentifier("bakeReport")
            if report.self_bake {
                Text("This model has one detail level, so there is no sculpt detail to capture: the maps are flat. " +
                     "Use Quad Remesh or Retopo with Keep Sculpt Detail first.")
                    .font(.footnote)
                    .foregroundStyle(.orange)
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("bakeSelfNote")
            }
            if report.uv_stale {
                Text("Baked with UVs from before the last seam changes. Unwrap and bake again.")
                    .font(.footnote)
                    .foregroundStyle(.orange)
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("bakeStaleNote")
            }
        }
    }
}

/// The UV layout, large, with what it shows explained.
struct UVLayoutSheet: View {
    @ObservedObject var session: SculptSession
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        NavigationStack {
            VStack(spacing: 12) {
                if let layout = session.uvLayout {
                    let tiles = layout.identity.tiles
                    Image(decorative: layout.image, scale: 1)
                        .resizable()
                        .interpolation(.high)
                        .aspectRatio(layout.aspect, contentMode: .fit)
                        .clipShape(RoundedRectangle(cornerRadius: 8))
                        .accessibilityLabel("UV layout of \(layout.identity.charts) charts" +
                                            (tiles > 1 ? " on \(tiles) tiles" : ""))
                        .accessibilityIdentifier("uvLayoutLarge")
                    Text("\(layout.identity.charts) charts · \(layout.segments.formatted()) edges. " +
                         (tiles > 1 ? "Bold yellow lines are chart borders; each square is a texture tile, " +
                                      "numbered as UDIM names it."
                                    : "Bold yellow lines are chart borders; the square is the texture tile."))
                        .font(.footnote)
                        .foregroundStyle(.secondary)
                } else {
                    Text("No UVs yet").foregroundStyle(.secondary)
                }
            }
            .padding()
            .navigationTitle("UV Layout")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .confirmationAction) {
                    Button("Done") { dismiss() }.accessibilityIdentifier("uvLayoutDone")
                }
            }
        }
        .presentationSizing(.page)
        .accessibilityIdentifier("uvLayoutSheet")
    }
}

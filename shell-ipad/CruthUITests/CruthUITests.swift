// SPDX-License-Identifier: MIT
import Metal
import XCTest

/// Smoke tests for the main flows, driven with synthesised finger touches in the
/// simulator. Every test launches the app fresh on the default 6,146-vertex sphere.
///
/// Geometry the coordinates rely on (landscape, see setUp): the sphere is framed
/// to about 86% of the viewport height around the centre, the brush palette sits
/// at the left edge around the vertical middle, the side panel at the right edge,
/// the toolbar at the top and the status bar at the bottom. So the centre band
/// is on the model and (0.1, 0.88) is empty background.
final class CruthUITests: XCTestCase {
    private var app: XCUIApplication!

    private let initialVertices = 6_146
    private let backgroundCorner = CGVector(dx: 0.1, dy: 0.88)

    /// Each test autosaves into its own empty folder, so no test restores another's sculpt.
    private var autosaveDirectory: URL!
    private var autosaveFile: URL { autosaveDirectory.appendingPathComponent("autosave.cruth") }
    /// The autosave of builds before project files, which must still restore.
    private var legacyAutosaveFile: URL { autosaveDirectory.appendingPathComponent("autosave.ply") }

    override func setUpWithError() throws {
        continueAfterFailure = false
        XCUIDevice.shared.orientation = .landscapeLeft
        autosaveDirectory = FileManager.default.temporaryDirectory
            .appendingPathComponent("cruth-autosave-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: autosaveDirectory, withIntermediateDirectories: true)
        launchApp()
        waitForVertexCount(initialVertices, timeout: 30)
    }

    override func tearDownWithError() throws {
        if let autosaveDirectory { try? FileManager.default.removeItem(at: autosaveDirectory) }
    }

    /// `autosaveDelay` sets the app's debug-only interval between edit-driven autosaves.
    private func launchApp(autosaveDelay: TimeInterval? = nil, restoreConfirmDelay: TimeInterval? = nil) {
        app = XCUIApplication()
        // Pin the number format ("6,146"), the default (right-handed) layout, display,
        // brush symmetry and falloff, recording aids and UV tiles, so saved settings cannot leak in.
        app.launchArguments += ["-AppleLanguages", "(en)", "-AppleLocale", "en_US", "-leftHanded", "NO",
                                "-displayShading", "lit", "-displayWireframe", "NO",
                                "-brushSymmetryX", "YES", "-brushSymmetryY", "NO", "-brushSymmetryZ", "NO",
                                "-brushRadialCount", "1", "-brushRadialAxis", "1", "-brushFalloff", "smooth",
                                "-showTouches", "NO", "-hideInterface", "NO", "-uvTiles", "1",
                                "-cruthAutosavePath", autosaveDirectory.path]
        if let autosaveDelay { app.launchArguments += ["-cruthAutosaveDelay", "\(autosaveDelay)"] }
        if let restoreConfirmDelay { app.launchArguments += ["-cruthRestoreConfirmDelay", "\(restoreConfirmDelay)"] }
        app.launch()
        XCTAssertTrue(statusCounts.waitForExistence(timeout: 30), "status bar never appeared")
    }

    // MARK: Tests

    func testLaunchShowsViewportAndDefaultSphere() {
        XCTAssertTrue(viewport.exists, "viewport is not in the accessibility tree")
        XCTAssertGreaterThan(viewport.frame.width, 500)
        XCTAssertEqual(vertexCount(), initialVertices)
        XCTAssertEqual(triangleCount(), 12_288)
        XCTAssertFalse(undoButton.isEnabled)
        XCTAssertFalse(redoButton.isEnabled)
    }

    func testFingerDragWithoutFingerSculptingDoesNotSculpt() {
        // Default: fingers navigate. A drag across the model orbits.
        drag(from: CGVector(dx: 0.42, dy: 0.5), to: CGVector(dx: 0.58, dy: 0.5))
        XCTAssertFalse(undoButton.isEnabled, "a finger drag sculpted with Finger Sculpting off")
    }

    func testFingerSculptStrokeIsUndoable() {
        setFingerSculpting(true)
        drag(from: CGVector(dx: 0.42, dy: 0.5), to: CGVector(dx: 0.58, dy: 0.5))
        waitFor(undoButton, "isEnabled == true", timeout: 10, "finger stroke on the model did not record an undo step")
        XCTAssertEqual(vertexCount(), initialVertices, "a sculpt stroke must not change topology")

        undoButton.tap()
        waitFor(undoButton, "isEnabled == false", timeout: 10, "undo did not return to the initial state")
        XCTAssertTrue(redoButton.isEnabled, "undoing the stroke should make it redoable")
        XCTAssertEqual(vertexCount(), initialVertices)
    }

    func testFingerOnBackgroundOrbitsInsteadOfSculpting() {
        setFingerSculpting(true)
        // Starts on the background and sweeps over the model: still an orbit.
        drag(from: backgroundCorner, to: CGVector(dx: 0.5, dy: 0.5))
        XCTAssertFalse(undoButton.isEnabled, "a finger that landed on the background started a stroke")

        // Control: the same finger landing on the model does sculpt, so the
        // assertion above is not vacuous.
        drag(from: CGVector(dx: 0.45, dy: 0.45), to: CGVector(dx: 0.55, dy: 0.55))
        waitFor(undoButton, "isEnabled == true", timeout: 10, "finger stroke on the model did not record an undo step")
    }

    func testSubdivideAndUndo() {
        runTopologyCommand(["Subdivide (Add Level)"], timeout: 60)
    }

    func testVoxelRemeshAndUndo() {
        runTopologyCommand(["Voxel Remesh", "64 voxels"], timeout: 120)
    }

    func testDecimateAndUndo() {
        runTopologyCommand(["Decimate", "Keep 50%"], timeout: 120)
    }

    func testQuadRemeshAndUndo() {
        // With the wireframe on, so the remeshed quads' edge buffer is drawn too.
        setWireframe(true)
        runTopologyCommand(["Quad Remesh", "2,000 quads"], timeout: 600) {
            XCTAssertEqual(app.state, .runningForeground)
            let wired = viewportPixels()
            setWireframe(false)
            XCTAssertGreaterThan(waitForViewportChange(from: wired), 0.002, "the wireframe did not draw after quad remesh")
            setWireframe(true)
        }
    }

    func testGuideStrokesAreRecordedAndCleared() {
        // A finger draws guides only with Finger Sculpting on (otherwise only the
        // Pencil does), and that toggle lives in the Sculpt panel.
        setFingerSculpting(true)
        selectMode("Guides")
        let count = app.staticTexts["guideCount"]
        let clear = app.buttons["clearGuidesButton"]
        XCTAssertTrue(count.waitForExistence(timeout: 10))
        XCTAssertEqual(count.label, "0 strokes")
        XCTAssertFalse(clear.isEnabled)

        drag(from: CGVector(dx: 0.42, dy: 0.45), to: CGVector(dx: 0.58, dy: 0.55))
        waitFor(count, "label == '1 strokes'", timeout: 10, "guide stroke was not recorded")
        XCTAssertTrue(clear.isEnabled)
        XCTAssertFalse(undoButton.isEnabled, "guides are not document edits")

        drag(from: CGVector(dx: 0.5, dy: 0.38), to: CGVector(dx: 0.5, dy: 0.62))
        waitFor(count, "label == '2 strokes'", timeout: 10, "second guide stroke was not recorded")

        clear.tap()
        waitFor(count, "label == '0 strokes'", timeout: 10, "Clear Guides did not clear")
        XCTAssertFalse(clear.isEnabled)
    }

    func testRetopoContoursBridgeIntoQuads() {
        setFingerSculpting(true)
        selectMode("Retopo")
        let stats = app.staticTexts["retopoStats"]
        XCTAssertTrue(stats.waitForExistence(timeout: 10))
        XCTAssertEqual(retopoQuads(stats), 0)

        // One contour is a lone edge loop (no faces, so the stats line cannot
        // show it); the second bridges to it with one quad per loop vertex (12).
        drag(from: CGVector(dx: 0.4, dy: 0.42), to: CGVector(dx: 0.6, dy: 0.42))
        drag(from: CGVector(dx: 0.4, dy: 0.58), to: CGVector(dx: 0.6, dy: 0.58))
        waitFor(stats, "label BEGINSWITH '12 quads'", timeout: 10,
                "two contour strokes did not bridge into 12 quads")

        app.buttons["cancelRetopoButton"].tap()
        XCTAssertTrue(app.switches["fingerSculptingToggle"].waitForExistence(timeout: 10),
                      "Cancel did not return to Sculpt mode")
        XCTAssertEqual(vertexCount(), initialVertices)
        XCTAssertFalse(undoButton.isEnabled)
    }

    func testRetopoStripApplyAndUndo() {
        setFingerSculpting(true)
        selectMode("Retopo")
        let stats = app.staticTexts["retopoStats"]
        XCTAssertTrue(stats.waitForExistence(timeout: 10))
        selectRetopoTool("strip")

        // Default strip: 6 segments, so one stroke adds 6 quads.
        drag(from: CGVector(dx: 0.4, dy: 0.5), to: CGVector(dx: 0.6, dy: 0.5))
        waitFor(stats, "label BEGINSWITH '6 quads'", timeout: 10, "strip stroke did not add 6 quads")

        let before = statusCounts.label
        app.buttons["applyRetopoButton"].tap()
        waitFor(statusCounts, "label != %@", before, timeout: 120, "Apply did not replace the mesh")
        XCTAssertTrue(app.switches["fingerSculptingToggle"].waitForExistence(timeout: 10),
                      "Apply did not return to Sculpt mode")
        XCTAssertNotEqual(vertexCount(), initialVertices)

        undo(backTo: initialVertices)
    }

    func testRetopoQuadPenTapsMakeAQuadAndUndo() {
        let stats = openRetopo(tool: "quadPen")
        let pending = app.staticTexts["quadPenPending"]
        let lift = app.buttons["retopoLiftButton"]
        XCTAssertTrue(pending.waitForExistence(timeout: 10))
        XCTAssertFalse(lift.isEnabled, "Lift is enabled with no taps pending")

        // Four taps round a square on the front of the sphere; any order closes it.
        let corners = [CGVector(dx: 0.45, dy: 0.42), CGVector(dx: 0.55, dy: 0.42),
                       CGVector(dx: 0.55, dy: 0.58), CGVector(dx: 0.45, dy: 0.58)]
        for (i, corner) in corners.enumerated() {
            tap(corner)
            if i < 3 {
                waitFor(pending, "label BEGINSWITH %@", i == 0 ? "1 tap " : "\(i + 1) taps", timeout: 10,
                        "tap \(i + 1) was not recorded (message: \(statusMessage()))")
            }
        }
        waitFor(stats, "label BEGINSWITH '1 quads'", timeout: 10,
                "four quad-pen taps did not make a quad (message: \(statusMessage()))")
        // The chain carries on from the quad's last edge until Lift.
        XCTAssertTrue(lift.isEnabled, "the chain should leave the shared edge pending")
        lift.tap()
        waitFor(pending, "label BEGINSWITH '0 taps'", timeout: 10, "Lift did not end the chain")
        XCTAssertFalse(lift.isEnabled)

        // Toolbar undo steps the cage, not the document.
        XCTAssertTrue(undoButton.isEnabled, "the quad did not record a cage undo step")
        undoButton.tap()
        waitFor(stats, "label BEGINSWITH '0 quads'", timeout: 10, "undo did not remove the quad")
        XCTAssertFalse(undoButton.isEnabled)
        XCTAssertTrue(redoButton.isEnabled, "undoing the quad should make it redoable")
        XCTAssertEqual(vertexCount(), initialVertices, "cage undo touched the document")
    }

    func testRetopoSlideLoopIsOneCageUndoStep() {
        let stats = openRetopo(tool: "contour")
        drag(from: CGVector(dx: 0.4, dy: 0.42), to: CGVector(dx: 0.6, dy: 0.42))
        drag(from: CGVector(dx: 0.4, dy: 0.58), to: CGVector(dx: 0.6, dy: 0.58))
        waitFor(stats, "label BEGINSWITH '12 quads'", timeout: 10, "two contours did not bridge into 12 quads")

        // Drag from the first loop toward the second: the loop moves, the counts do not.
        selectRetopoTool("slideLoop")
        drag(from: CGVector(dx: 0.5, dy: 0.42), to: CGVector(dx: 0.5, dy: 0.48))
        XCTAssertTrue(stats.label.hasPrefix("12 quads"), "sliding changed the topology: \(stats.label)")
        XCTAssertFalse(redoButton.isEnabled)

        // The slide is its own undo step: undoing it keeps both contours.
        undoButton.tap()
        waitFor(redoButton, "isEnabled == true", timeout: 10, "undo after the slide did nothing")
        XCTAssertTrue(stats.label.hasPrefix("12 quads"),
                      "undo removed a contour, so the slide recorded no undo step (message: \(statusMessage()))")
        XCTAssertTrue(undoButton.isEnabled)
        undoButton.tap()
        waitFor(stats, "label BEGINSWITH '0 quads'", timeout: 10, "second undo did not remove the bridging contour")
    }

    func testRetopoInsertLoopAddsQuadsToAStrip() {
        let stats = openRetopo(tool: "strip")
        drag(from: CGVector(dx: 0.4, dy: 0.5), to: CGVector(dx: 0.6, dy: 0.5))
        waitFor(stats, "label BEGINSWITH '6 quads'", timeout: 10, "strip stroke did not add 6 quads")

        selectRetopoTool("insertLoop")
        tap(CGVector(dx: 0.5, dy: 0.5))
        waitFor(stats, "NOT (label BEGINSWITH '6 quads')", timeout: 10,
                "Insert Loop did not change the cage (message: \(statusMessage()))")
        XCTAssertGreaterThan(retopoQuads(stats), 6)

        undoButton.tap()
        waitFor(stats, "label BEGINSWITH '6 quads'", timeout: 10, "undo did not remove the inserted loop")
    }

    func testRetopoLoopAroundRefusesAShortStrokeAndTheMessageClears() {
        let stats = openRetopo(tool: "contour")
        drag(from: CGVector(dx: 0.4, dy: 0.42), to: CGVector(dx: 0.6, dy: 0.42))
        drag(from: CGVector(dx: 0.4, dy: 0.58), to: CGVector(dx: 0.6, dy: 0.58))
        waitFor(stats, "label BEGINSWITH '12 quads'", timeout: 10, "two contours did not bridge into 12 quads")

        // A straight drag is all XCUITest can draw. The core joins its ends, and a
        // short one across the band encloses too few faces, so it is refused.
        selectRetopoTool("loopAround")
        drag(from: CGVector(dx: 0.45, dy: 0.5), to: CGVector(dx: 0.55, dy: 0.5))
        let message = app.staticTexts["statusMessage"]
        XCTAssertTrue(message.waitForExistence(timeout: 10), "Loop Around reported nothing")
        XCTAssertEqual(message.label, "loop around: the stroke must go round at least three faces")
        XCTAssertEqual(retopoQuads(stats), 12, "a refused Loop Around changed the cage")
        // The refusal is a flash, gone after about 4 s.
        waitFor(message, "exists == false", timeout: 6, "the refusal message did not clear")
    }

    func testTwoFingerTapUndoesInQuadPen() {
        let stats = openRetopo(tool: "strip")
        drag(from: CGVector(dx: 0.4, dy: 0.5), to: CGVector(dx: 0.6, dy: 0.5))
        waitFor(stats, "label BEGINSWITH '6 quads'", timeout: 10, "strip stroke did not add 6 quads")

        // Both fingers land on the model: the tap undoes the strip and places no corner.
        selectRetopoTool("quadPen")
        viewport.twoFingerTap()
        waitFor(stats, "label BEGINSWITH '0 quads'", timeout: 10, "two-finger tap did not undo the strip")
        XCTAssertTrue(app.staticTexts["quadPenPending"].label.hasPrefix("0 taps"),
                      "two-finger tap placed a quad-pen corner: \(app.staticTexts["quadPenPending"].label)")
    }

    func testTwoFingerTapInGuidesAddsNoGuide() {
        setFingerSculpting(true)
        selectMode("Guides")
        let count = app.staticTexts["guideCount"]
        XCTAssertTrue(count.waitForExistence(timeout: 10))
        // Both fingers land on the model: an undo gesture, never a guide stroke.
        viewport.twoFingerTap()
        Thread.sleep(forTimeInterval: 1)
        XCTAssertEqual(count.label, "0 strokes", "a two-finger tap added a guide")
    }

    func testTwoFingerTapUndoesInInsertLoop() {
        let stats = openRetopo(tool: "strip")
        drag(from: CGVector(dx: 0.4, dy: 0.5), to: CGVector(dx: 0.6, dy: 0.5))
        waitFor(stats, "label BEGINSWITH '6 quads'", timeout: 10, "strip stroke did not add 6 quads")

        selectRetopoTool("insertLoop")
        viewport.twoFingerTap()
        waitFor(stats, "label BEGINSWITH '0 quads'", timeout: 10,
                "two-finger tap did not undo the strip (message: \(statusMessage()))")
    }

    func testRetopoTweakMovesAVertexAndWeldsOnDrop() {
        let stats = openRetopo(tool: "strip")
        // A horizontal strip of 6 quads, 0.1 wide: its top-left corner sits just
        // above the stroke's start, the next top vertex one segment (1/6 of the
        // stroke) to the right.
        drag(from: CGVector(dx: 0.4, dy: 0.5), to: CGVector(dx: 0.6, dy: 0.5))
        waitFor(stats, "label BEGINSWITH '6 quads · 0 other'", timeout: 10, "strip stroke did not add 6 quads")
        selectRetopoTool("tweak")
        let corner = CGVector(dx: 0.4, dy: 0.478)

        // A plain drag moves the corner (the cage overlay changes), not the topology.
        let before = viewportPixels()
        drag(from: corner, to: CGVector(dx: 0.47, dy: 0.36))
        XCTAssertGreaterThan(waitForViewportChange(from: before, threshold: 0.0005), 0.0005,
                             "the tweak did not move the cage (message: \(statusMessage()))")
        XCTAssertTrue(stats.label.hasPrefix("6 quads · 0 other"), "a tweak changed the topology: \(stats.label)")
        XCTAssertTrue(undoButton.isEnabled, "the tweak recorded no cage undo step")
        undoButton.tap()
        XCTAssertLessThan(waitForViewportMatch(before), 0.002, "undo did not put the vertex back")
        XCTAssertTrue(redoButton.isEnabled)

        // Dropped on its neighbour along the top edge, the corner welds there:
        // the end quad becomes a triangle, and one undo step takes it all back.
        drag(from: corner, to: CGVector(dx: 0.4 + 0.2 / 6, dy: 0.478))
        waitFor(stats, "label BEGINSWITH '5 quads · 1 other'", timeout: 10,
                "dropping the corner on its neighbour did not weld them (message: \(statusMessage()))")
        undoButton.tap()
        waitFor(stats, "label BEGINSWITH '6 quads · 0 other'", timeout: 10, "undo did not undo the weld")
        XCTAssertEqual(vertexCount(), initialVertices, "cage edits touched the document")
    }

    func testRetopoDeleteRemovesAFaceAndUndoRestoresIt() {
        let stats = openRetopo(tool: "strip")
        drag(from: CGVector(dx: 0.4, dy: 0.5), to: CGVector(dx: 0.6, dy: 0.5))
        waitFor(stats, "label BEGINSWITH '6 quads'", timeout: 10, "strip stroke did not add 6 quads")

        selectRetopoTool("delete")
        // A tap on the model away from the cage deletes nothing.
        tap(CGVector(dx: 0.5, dy: 0.3))
        let message = app.staticTexts["statusMessage"]
        XCTAssertTrue(message.waitForExistence(timeout: 10), "a tap off the cage reported nothing")
        XCTAssertEqual(message.label, "Tap on a cage face")
        XCTAssertTrue(stats.label.hasPrefix("6 quads"), "a tap off the cage deleted a face: \(stats.label)")

        tap(CGVector(dx: 0.5, dy: 0.5))
        waitFor(stats, "label BEGINSWITH '5 quads'", timeout: 10,
                "a tap on the strip did not delete a face (message: \(statusMessage()))")
        undoButton.tap()
        waitFor(stats, "label BEGINSWITH '6 quads'", timeout: 10, "undo did not restore the deleted face")
        redoButton.tap()
        waitFor(stats, "label BEGINSWITH '5 quads'", timeout: 10, "redo did not delete the face again")
    }

    func testRetopoMirrorXDoublesTheQuads() {
        let stats = openRetopo(tool: "strip")
        let mirror = app.switches["mirrorXToggle"]
        XCTAssertTrue(mirror.waitForExistence(timeout: 10))
        XCTAssertEqual(mirror.value as? String, "0")
        // A vertical strip right of the centre line, clear of it.
        drag(from: CGVector(dx: 0.6, dy: 0.4), to: CGVector(dx: 0.6, dy: 0.6))
        waitFor(stats, "label BEGINSWITH '6 quads'", timeout: 10, "strip stroke did not add 6 quads")

        mirror.coordinate(withNormalizedOffset: CGVector(dx: 0.92, dy: 0.5)).tap()
        waitFor(stats, "label BEGINSWITH '12 quads'", timeout: 10, "Mirror X did not double the quads")
        XCTAssertFalse(app.staticTexts["retopoMirrorProblems"].exists, "a strip clear of the centre line crosses it")
        mirror.coordinate(withNormalizedOffset: CGVector(dx: 0.92, dy: 0.5)).tap()
        waitFor(stats, "label BEGINSWITH '6 quads'", timeout: 10, "turning Mirror X off did not restore the count")
    }

    func testPrintCheckReportsTheSphereAsPrintable() {
        app.buttons["printCheckButton"].tap()
        let status = app.staticTexts["printStatus"]
        XCTAssertTrue(status.waitForExistence(timeout: 30), "Print Check sheet did not open")
        XCTAssertEqual(status.label, "Ready to print")
        // LabeledContent reads as "title, value".
        XCTAssertEqual(app.staticTexts["printCheck.Vertices"].label, "Vertices, 6,146")
        XCTAssertEqual(app.staticTexts["printCheck.Holes"].label, "Holes, 0")
        app.buttons["printCheckDone"].tap()
        waitFor(status, "exists == false", timeout: 10, "Done did not close Print Check")
    }

    // MARK: Autosave

    func testSculptSurvivesBackgroundAndRelaunch() {
        // No edit-driven save during the test: the only save is the one leaving the
        // foreground makes, so the file appearing means that save has finished.
        app.terminate()
        launchApp(autosaveDelay: 3600)
        waitForVertexCount(initialVertices, timeout: 30)
        XCTAssertFalse(FileManager.default.fileExists(atPath: autosaveFile.path), "an unedited sphere was autosaved")

        let freshVolume = printCheckVolume()
        setFingerSculpting(true)
        for dy in [0.45, 0.5, 0.55] {
            drag(from: CGVector(dx: 0.42, dy: dy), to: CGVector(dx: 0.58, dy: dy))
        }
        waitFor(undoButton, "isEnabled == true", timeout: 10, "finger strokes did not record an undo step")
        let sculptedVolume = printCheckVolume()
        XCTAssertNotEqual(sculptedVolume, freshVolume, "the strokes did not change the volume, so it proves nothing")

        // Leaving the foreground saves; the file appears once the save has been swapped in whole.
        XCUIDevice.shared.press(.home)
        XCTAssertTrue(waitForFile(autosaveFile, timeout: 20), "backgrounding did not write \(autosaveFile.path)")
        app.terminate()

        launchApp()
        let message = app.staticTexts["statusMessage"]
        XCTAssertTrue(message.waitForExistence(timeout: 30), "no restore message after relaunch")
        XCTAssertTrue(message.label.hasPrefix("Restored your last session"), "unexpected message: \(message.label)")
        XCTAssertEqual(vertexCount(), initialVertices)
        XCTAssertFalse(undoButton.isEnabled, "a restored session starts with no undo history")
        XCTAssertEqual(printCheckVolume(), sculptedVolume, "the restored sculpt is not the one that was saved")
    }

    func testEditsAutosaveWhileTheAppStaysOpen() {
        app.terminate()
        launchApp(autosaveDelay: 1)
        waitForVertexCount(initialVertices, timeout: 30)
        setFingerSculpting(true)
        drag(from: CGVector(dx: 0.42, dy: 0.5), to: CGVector(dx: 0.58, dy: 0.5))
        waitFor(undoButton, "isEnabled == true", timeout: 10, "finger stroke did not record an undo step")
        XCTAssertTrue(waitForFile(autosaveFile, timeout: 15), "a stroke was not autosaved within the delay")
    }

    func testInterruptedRestoreSetsAsideOnlyThatAutosave() throws {
        let marker = autosaveDirectory.appendingPathComponent("restoring")
        sculptAndBackground()
        app.terminate()
        // As if the last launch died while loading or drawing this autosave.
        try Data().write(to: marker)

        launchApp()
        waitForVertexCount(initialVertices, timeout: 30)
        let message = app.staticTexts["statusMessage"]
        XCTAssertTrue(message.waitForExistence(timeout: 10), "the interrupted restore was not reported")
        XCTAssertEqual(message.label, "The last session could not be restored and was set aside")
        XCTAssertFalse(FileManager.default.fileExists(atPath: marker.path), "the stale restore marker was kept")

        // A fresh autosave made after that must restore on the next launch.
        sculptAndBackground()
        app.terminate()
        launchApp()
        let restored = app.staticTexts["statusMessage"]
        XCTAssertTrue(restored.waitForExistence(timeout: 30), "no message after the second relaunch")
        XCTAssertTrue(restored.label.hasPrefix("Restored your last session"), "unexpected message: \(restored.label)")
        XCTAssertTrue(waitForFile(marker, toExist: false, timeout: 15),
                      "the restore was never confirmed, so the next launch would set it aside")
    }

    func testLeavingRightAfterARestoreKeepsTheAutosave() {
        let marker = autosaveDirectory.appendingPathComponent("restoring")
        sculptAndBackground()
        app.terminate()

        // Restore, then leave while the restore still waits after its first frame
        // (stretched to 10 minutes here, so only leaving can remove the marker).
        launchApp(restoreConfirmDelay: 600)
        XCUIDevice.shared.press(.home)
        XCTAssertTrue(waitForFile(marker, toExist: false, timeout: 10),
                      "leaving the foreground kept the restore marker, so a background kill would set the autosave aside")
        app.terminate()

        launchApp()
        let restored = app.staticTexts["statusMessage"]
        XCTAssertTrue(restored.waitForExistence(timeout: 30), "no message after relaunch")
        XCTAssertTrue(restored.label.hasPrefix("Restored your last session"), "unexpected message: \(restored.label)")
    }

    func testCorruptAutosaveStartsOnTheDefaultSphere() throws {
        app.terminate()
        // A truncated project: the header, then the start of a chunk and nothing more.
        try (Data("CRUTHPRJ".utf8) + Data([0, 0, 1, 0, 0, 0, 0, 0]) + Data("META".utf8) + Data([0, 0])).write(to: autosaveFile)

        launchApp()
        waitForVertexCount(initialVertices, timeout: 30)
        XCTAssertEqual(triangleCount(), 12_288)
        XCTAssertFalse(undoButton.isEnabled)
        let message = app.staticTexts["statusMessage"]
        XCTAssertTrue(message.waitForExistence(timeout: 10), "the failed restore was not reported")
        XCTAssertEqual(message.label, "The last session could not be restored and was set aside")
        XCTAssertFalse(FileManager.default.fileExists(atPath: autosaveFile.path), "the broken autosave was left in place")
        let names = try FileManager.default.contentsOfDirectory(atPath: autosaveDirectory.path)
        XCTAssertTrue(names.contains { $0.hasPrefix("broken-") && $0.hasSuffix(".cruth") },
                      "the broken autosave was not kept aside: \(names)")
    }

    func testOlderPlyAutosaveStillRestores() throws {
        app.terminate()
        // What builds before project files left behind: the current level as PLY (a cube here).
        let ply = "ply\nformat ascii 1.0\nelement vertex 8\nproperty float x\nproperty float y\nproperty float z\n" +
            "element face 6\nproperty list uchar int vertex_indices\nend_header\n" +
            "-1 -1 -1\n1 -1 -1\n1 1 -1\n-1 1 -1\n-1 -1 1\n1 -1 1\n1 1 1\n-1 1 1\n" +
            "4 0 3 2 1\n4 4 5 6 7\n4 0 1 5 4\n4 2 3 7 6\n4 1 2 6 5\n4 0 4 7 3\n"
        try Data(ply.utf8).write(to: legacyAutosaveFile)

        launchApp()
        waitForVertexCount(8, timeout: 30)
        let message = app.staticTexts["statusMessage"]
        XCTAssertTrue(message.waitForExistence(timeout: 10), "no restore message")
        XCTAssertTrue(message.label.hasPrefix("Restored your last session (saved by an older Cruth)"),
                      "unexpected message: \(message.label)")
        XCTAssertFalse(undoButton.isEnabled)
    }

    func testLevelsAndGuidesSurviveARelaunch() {
        app.terminate()
        launchApp(autosaveDelay: 3600)  // only leaving the foreground saves
        waitForVertexCount(initialVertices, timeout: 30)
        for vertices in [24_578, 98_306] {
            app.buttons["topologyMenu"].tap()
            let subdivide = app.buttons["Subdivide (Add Level)"].firstMatch
            XCTAssertTrue(subdivide.waitForExistence(timeout: 10))
            subdivide.tap()
            waitForVertexCount(vertices, timeout: 60)
        }
        setFingerSculpting(true)
        drag(from: CGVector(dx: 0.42, dy: 0.5), to: CGVector(dx: 0.58, dy: 0.5))
        app.buttons["levelDownButton"].tap()
        waitForVertexCount(24_578, timeout: 30)
        let indicator = app.staticTexts["levelLabel"]
        XCTAssertEqual(indicator.label, "L1/2")
        selectMode("Guides")
        let guides = app.staticTexts["guideCount"]
        XCTAssertTrue(guides.waitForExistence(timeout: 10))
        drag(from: CGVector(dx: 0.42, dy: 0.45), to: CGVector(dx: 0.58, dy: 0.55))
        waitFor(guides, "label == '1 strokes'", timeout: 10, "guide stroke was not recorded")

        XCUIDevice.shared.press(.home)
        XCTAssertTrue(waitForFile(autosaveFile, timeout: 20), "backgrounding did not write the project autosave")
        app.terminate()

        launchApp()
        waitForVertexCount(24_578, timeout: 60)
        let message = app.staticTexts["statusMessage"]
        XCTAssertTrue(message.waitForExistence(timeout: 10), "no restore message after relaunch")
        XCTAssertTrue(message.label.hasPrefix("Restored your last session"), "unexpected message: \(message.label)")
        XCTAssertEqual(app.staticTexts["levelLabel"].label, "L1/2", "the level or level count was not restored")
        XCTAssertFalse(undoButton.isEnabled, "a restored session starts with no undo history")
        selectMode("Guides")
        XCTAssertTrue(guides.waitForExistence(timeout: 10))
        XCTAssertEqual(guides.label, "1 strokes", "the guide stroke was not restored")
        // The finer level came back too: stepping up shows its vertices.
        selectMode("Sculpt")
        app.buttons["levelUpButton"].tap()
        waitForVertexCount(98_306, timeout: 30)
    }

    func testRetopoCageSurvivesARelaunch() {
        app.terminate()
        launchApp(autosaveDelay: 3600)
        waitForVertexCount(initialVertices, timeout: 30)
        let stats = openRetopo(tool: "quadPen")
        for corner in [CGVector(dx: 0.45, dy: 0.42), CGVector(dx: 0.55, dy: 0.42),
                       CGVector(dx: 0.55, dy: 0.58), CGVector(dx: 0.45, dy: 0.58)] {
            tap(corner)
        }
        waitFor(stats, "label BEGINSWITH '1 quads'", timeout: 10,
                "four quad-pen taps did not make a quad (message: \(statusMessage()))")

        XCUIDevice.shared.press(.home)
        XCTAssertTrue(waitForFile(autosaveFile, timeout: 20), "backgrounding did not write the project autosave")
        app.terminate()

        launchApp()
        let restored = app.staticTexts["retopoStats"]
        XCTAssertTrue(restored.waitForExistence(timeout: 30), "Retopo mode did not reopen with the saved cage")
        XCTAssertTrue(restored.label.hasPrefix("1 quads"), "the cage was not restored: \(restored.label)")
        // The quad-pen chain carried on from the quad's last edge.
        XCTAssertTrue(app.staticTexts["quadPenPending"].label.hasPrefix("2 taps"),
                      "pending taps: \(app.staticTexts["quadPenPending"].label)")
        XCTAssertFalse(undoButton.isEnabled, "the reopened cage starts with no cage history")
        XCTAssertEqual(vertexCount(), initialVertices)
    }

    func testNewSculptAsksThenResetsAndClearsTheAutosave() {
        setFingerSculpting(true)
        drag(from: CGVector(dx: 0.42, dy: 0.5), to: CGVector(dx: 0.58, dy: 0.5))
        waitFor(undoButton, "isEnabled == true", timeout: 10, "finger stroke did not record an undo step")
        XCUIDevice.shared.press(.home)
        XCTAssertTrue(waitForFile(autosaveFile, timeout: 20), "backgrounding did not write the autosave")
        app.activate()
        XCTAssertTrue(statusCounts.waitForExistence(timeout: 30))

        openNewSculpt().buttons["Cancel"].firstMatch.tap()
        XCTAssertTrue(undoButton.isEnabled, "cancelling New Sculpt reset the document")
        XCTAssertTrue(FileManager.default.fileExists(atPath: autosaveFile.path), "cancelling New Sculpt removed the autosave")

        openNewSculpt().buttons["newSculptConfirmButton"].firstMatch.tap()
        waitFor(undoButton, "isEnabled == false", timeout: 10, "New Sculpt did not reset the document")
        XCTAssertEqual(vertexCount(), initialVertices)
        XCTAssertFalse(FileManager.default.fileExists(atPath: autosaveFile.path), "New Sculpt left the autosave behind")
    }

    func testNewCubeSculptReplacesTheSphere() {
        openNewSculpt(shape: "cube").buttons["newSculptConfirmButton"].firstMatch.tap()
        // 40 x 40 quads per side: 6 * 40^2 + 2 vertices.
        waitForVertexCount(9_602, timeout: 30)
        XCTAssertEqual(triangleCount(), 19_200)
        XCTAssertFalse(undoButton.isEnabled, "a new sculpt starts with no undo history")
    }

    // MARK: Brush settings

    func testMirrorYStrokeSculptsTheOtherHalfAndUndoes() {
        setFingerSculpting(true)
        app.buttons["brushAdvancedButton"].tap()
        setSwitch("symmetryYToggle", true)
        // A stroke above the middle; with Mirror Y its twin lands below the middle.
        let lowerHalf = CGRect(x: 0.42, y: 0.54, width: 0.16, height: 0.14)
        let before = viewportPixels(lowerHalf)
        drag(from: CGVector(dx: 0.42, dy: 0.4), to: CGVector(dx: 0.58, dy: 0.4))
        waitFor(undoButton, "isEnabled == true", timeout: 10, "the stroke did not record an undo step")
        XCTAssertEqual(vertexCount(), initialVertices, "a sculpt stroke must not change topology")
        XCTAssertGreaterThan(waitForViewportChange(from: before, threshold: 0.003, region: lowerHalf), 0.003,
                             "Mirror Y left the lower half unchanged")

        undoButton.tap()
        waitFor(undoButton, "isEnabled == false", timeout: 10, "undo did not return to the initial state")
        XCTAssertLessThan(waitForViewportMatch(before, region: lowerHalf), 0.002, "undo did not remove the mirrored dab")
    }

    // MARK: View

    func testOrthographicViewPresetsAndStroke() {
        // The wireframe makes turns visible: the lit sphere looks the same from every side.
        setWireframe(true)
        let perspective = viewportPixels()
        selectViewMenuItem("projection.orthographic")
        XCTAssertGreaterThan(waitForViewportChange(from: perspective, threshold: 0.0025), 0.0025,
                             "Orthographic looks like Perspective")
        let framed = viewportPixels()
        selectViewMenuItem("view.top")
        XCTAssertGreaterThan(waitForViewportChange(from: framed, threshold: 0.0025), 0.0025, "Top did not turn the view")
        selectViewMenuItem("view.frameAll")
        XCTAssertLessThan(waitForViewportMatch(framed), 0.002, "Frame All did not return to the framed view")

        // Orthographic rays still find the surface under the finger.
        setFingerSculpting(true)
        drag(from: CGVector(dx: 0.42, dy: 0.5), to: CGVector(dx: 0.58, dy: 0.5))
        waitFor(undoButton, "isEnabled == true", timeout: 10, "a finger stroke in Orthographic did not sculpt")
    }

    // MARK: Recording aids

    func testHideInterfaceKeepsAWayBack() {
        setFingerSculpting(true)
        let modePicker = app.segmentedControls["modePicker"]
        setMenuToggle(menu: "cruthMenu", "hideInterfaceToggle", true)
        waitFor(modePicker, "exists == false", timeout: 5, "Hide Interface left the mode picker on screen")
        let back = app.buttons["showInterfaceButton"]
        XCTAssertTrue(back.waitForExistence(timeout: 5), "no way back from Hide Interface")

        // Sculpting keeps working while the interface is hidden.
        drag(from: CGVector(dx: 0.42, dy: 0.5), to: CGVector(dx: 0.58, dy: 0.5))
        back.tap()
        XCTAssertTrue(modePicker.waitForExistence(timeout: 5), "Show Interface did not bring the mode picker back")
        XCTAssertFalse(back.exists)
        waitFor(undoButton, "isEnabled == true", timeout: 10, "a stroke with the interface hidden did not sculpt")
    }

    func testShowTouchesLeavesStrokesWorking() {
        setMenuToggle(menu: "cruthMenu", "showTouchesToggle", true)
        setFingerSculpting(true)
        drag(from: CGVector(dx: 0.42, dy: 0.5), to: CGVector(dx: 0.58, dy: 0.5))
        waitFor(undoButton, "isEnabled == true", timeout: 10, "a finger stroke with Show Touches on did not sculpt")
        undoButton.tap()
        waitFor(undoButton, "isEnabled == false", timeout: 10, "a toolbar tap with Show Touches on did not undo")
    }

    // MARK: Help

    func testGesturesAndAboutSheetsOpenAndClose() {
        openCruthMenuItem("gesturesButton")
        let gesturesDone = app.buttons["gesturesDone"]
        XCTAssertTrue(gesturesDone.waitForExistence(timeout: 10), "Gestures & Tips did not open")
        XCTAssertTrue(app.staticTexts["Two-finger tap"].exists, "Gestures & Tips lists no two-finger tap")
        gesturesDone.tap()
        waitFor(gesturesDone, "exists == false", timeout: 10, "Done did not close Gestures & Tips")

        openCruthMenuItem("aboutButton")
        let aboutDone = app.buttons["aboutDone"]
        XCTAssertTrue(aboutDone.waitForExistence(timeout: 10), "About Cruth did not open")
        XCTAssertTrue(app.staticTexts["aboutVersion"].label.hasPrefix("Version "))
        let licence = app.staticTexts.matching(NSPredicate(format: "label BEGINSWITH 'MIT License'")).firstMatch
        XCTAssertTrue(licence.waitForExistence(timeout: 5), "the bundled LICENSE is not shown")
        aboutDone.tap()
        waitFor(aboutDone, "exists == false", timeout: 10, "Done did not close About Cruth")
    }

    // MARK: Display

    func testDisplayModesAndWireframeChangeTheViewport() {
        // A coarse mesh, so Flat's faceting shows clearly against Lit.
        let before = statusCounts.label
        app.buttons["topologyMenu"].tap()
        for item in ["Decimate", "Keep 10%"] {
            let button = app.buttons[item].firstMatch
            XCTAssertTrue(button.waitForExistence(timeout: 10), "menu item '\(item)' not found")
            button.tap()
        }
        waitFor(statusCounts, "label != %@", before, timeout: 120, "Decimate did not change the mesh")
        let lit = viewportPixels()

        selectShading("normals")
        XCTAssertGreaterThan(waitForViewportChange(from: lit, threshold: 0.05), 0.05, "Normals looks like Lit")
        selectShading("flat")
        XCTAssertGreaterThan(waitForViewportChange(from: lit, threshold: 0.0025), 0.0025, "Flat looks like Lit")
        selectShading("lit")
        XCTAssertLessThan(waitForViewportMatch(lit), 0.002, "Lit did not come back unchanged")
        setWireframe(true)
        XCTAssertGreaterThan(waitForViewportChange(from: lit, threshold: 0.0025), 0.0025, "the wireframe did not draw over Lit")
        setWireframe(false)
        XCTAssertLessThan(waitForViewportMatch(lit), 0.002, "wireframe off did not clear it")

        selectShading("xray")
        XCTAssertGreaterThan(waitForViewportChange(from: lit, threshold: 0.05), 0.05, "X-Ray looks like Lit")
        let xray = viewportPixels()
        setWireframe(true)
        XCTAssertGreaterThan(waitForViewportChange(from: xray, threshold: 0.0025), 0.0025, "the wireframe did not draw over X-Ray")
        setWireframe(false)
        XCTAssertLessThan(waitForViewportMatch(xray), 0.002, "wireframe off did not clear X-Ray")

        // Display stays available outside Sculpt mode.
        selectMode("Retopo")
        selectShading("normals")
        XCTAssertGreaterThan(waitForViewportChange(from: lit, threshold: 0.05), 0.05, "Normals did not apply in Retopo")
    }

    // MARK: UV and bake

    func testUVSeamStrokeAddsSeamsAndTwoFingerTapUndoes() {
        let seams = openUV()
        drag(from: CGVector(dx: 0.4, dy: 0.5), to: CGVector(dx: 0.6, dy: 0.5))
        waitFor(seams, "label != '0 seams'", timeout: 10,
                "a finger stroke over the model added no seams (message: \(statusMessage()))")
        XCTAssertGreaterThan(leadingNumber(seams), 3, "the stroke should follow several edges")
        XCTAssertTrue(app.buttons["clearSeamsButton"].isEnabled)

        // Both fingers land on the model: an undo, never a seam tap.
        viewport.twoFingerTap()
        waitFor(seams, "label == '0 seams'", timeout: 10, "two-finger tap did not undo the seam stroke")
        XCTAssertEqual(vertexCount(), initialVertices, "seam edits must not touch the mesh")
    }

    func testSeamsAndUnwrapSurviveARelaunch() {
        app.terminate()
        launchApp(autosaveDelay: 3600)  // only leaving the foreground saves
        waitForVertexCount(initialVertices, timeout: 30)
        setFingerSculpting(true)
        selectMode("UV")
        let seams = app.staticTexts["seamCount"]
        XCTAssertTrue(seams.waitForExistence(timeout: 10), "the UV panel did not open")
        drag(from: CGVector(dx: 0.4, dy: 0.5), to: CGVector(dx: 0.6, dy: 0.5))
        waitFor(seams, "label != '0 seams'", timeout: 10, "a finger stroke over the model added no seams")
        let painted = seams.label
        let charts = unwrapInUV()
        XCTAssertGreaterThan(charts, 0)

        XCUIDevice.shared.press(.home)
        XCTAssertTrue(waitForFile(autosaveFile, timeout: 20), "backgrounding did not write the project autosave")
        app.terminate()

        launchApp()
        waitForVertexCount(initialVertices, timeout: 60)
        selectMode("UV")
        XCTAssertTrue(seams.waitForExistence(timeout: 10), "the UV panel did not open after the relaunch")
        XCTAssertEqual(seams.label, painted, "the painted seams were not restored")
        let stats = app.staticTexts["unwrapStats"]
        XCTAssertTrue(stats.waitForExistence(timeout: 10), "the unwrap was not restored")
        XCTAssertEqual(leadingNumber(stats), charts, "the restored unwrap has a different chart count")
    }

    func testUVEraseRemovesPaintedSeamsAndUndoBringsThemBack() {
        let seams = openUV()
        drag(from: CGVector(dx: 0.4, dy: 0.5), to: CGVector(dx: 0.6, dy: 0.5))
        waitFor(seams, "label != '0 seams'", timeout: 10, "the seam stroke added no seams")
        let painted = seams.label

        app.segmentedControls["seamToolPicker"].buttons["Erase"].tap()
        drag(from: CGVector(dx: 0.4, dy: 0.5), to: CGVector(dx: 0.6, dy: 0.5))
        waitFor(seams, "label != %@", painted, timeout: 10, "erasing along the seams removed none")
        XCTAssertLessThan(leadingNumber(seams), Int(painted.prefix { $0.isNumber }) ?? 0)

        undoButton.tap()
        waitFor(seams, "label == %@", painted, timeout: 10, "undo did not bring the erased seams back")
        app.buttons["clearSeamsButton"].tap()
        waitFor(seams, "label == '0 seams'", timeout: 10, "Clear Seams left seams behind")
        undoButton.tap()
        waitFor(seams, "label == %@", painted, timeout: 10, "undo did not bring the cleared seams back")
    }

    func testUVUnwrapShowsChartsLayoutAndChecker() {
        _ = openUV()
        let stats = app.staticTexts["unwrapStats"]
        XCTAssertEqual(stats.label, "No UVs yet")
        let checker = app.buttons["uvSurface.checker"]
        XCTAssertFalse(checker.isEnabled, "the checker is offered before there are UVs")
        let plain = viewportPixels()

        XCTAssertGreaterThan(unwrapInUV(), 0)
        checker.tap()
        XCTAssertGreaterThan(waitForViewportChange(from: plain, threshold: 0.03), 0.03, "the checker did not draw")

        let layout = app.buttons["uvLayoutButton"]
        waitFor(layout, "isEnabled == true", timeout: 10, "the layout thumbnail was never drawn")
        layout.tap()
        XCTAssertTrue(app.images["uvLayoutLarge"].waitForExistence(timeout: 10), "the large layout did not open")
        app.buttons["uvLayoutDone"].tap()
        waitFor(app.images["uvLayoutLarge"], "exists == false", timeout: 10, "Done did not close the layout")

        // A seam painted after the unwrap leaves the UVs as they were, but stale.
        drag(from: CGVector(dx: 0.5, dy: 0.38), to: CGVector(dx: 0.5, dy: 0.62))
        let stale = app.descendants(matching: .any)["uvStaleWarning"]
        XCTAssertTrue(stale.waitForExistence(timeout: 10), "a seam after the unwrap did not mark the UVs stale")
        XCTAssertTrue(checker.isSelected, "a seam edit dropped the checker")
    }

    func testUVUnwrapIntoTwoTilesReportsAndDrawsBothTiles() {
        _ = openUV()
        let stats = app.staticTexts["unwrapStats"]
        let layout = app.buttons["uvLayoutButton"]
        XCTAssertTrue(app.segmentedControls["uvTilesPicker"].buttons["1"].isSelected, "the tiles pin did not apply")
        XCTAssertGreaterThan(unwrapInUV(), 0)
        XCTAssertFalse(stats.label.contains("tiles"), "one tile reported as several: \(stats.label)")
        XCTAssertTrue(stats.label.contains("% of tile"), "unexpected stats: \(stats.label)")
        waitFor(layout, "value == '1 tile'", timeout: 10, "the one-tile layout was never drawn")
        let oneTile = pixels(of: layout)

        selectTiles(2)
        app.buttons["unwrapButton"].tap()
        waitFor(stats, "label CONTAINS ' charts · 2 tiles'", timeout: 120,
                "the stats do not report 2 tiles: \(stats.label) (message: \(statusMessage()))")
        XCTAssertTrue(stats.label.contains("% per tile"), "unexpected stats: \(stats.label)")
        waitFor(layout, "value == '2 tiles'", timeout: 10, "the two-tile layout was never drawn")
        XCTAssertGreaterThan(difference(oneTile, pixels(of: layout)), 0.02,
                             "the two-tile layout looks like the one-tile layout")

        layout.tap()
        let large = app.images["uvLayoutLarge"]
        XCTAssertTrue(large.waitForExistence(timeout: 10), "the large layout did not open")
        XCTAssertTrue(large.label.hasSuffix("on 2 tiles"), "unexpected layout label: \(large.label)")
        // Two square tiles side by side.
        XCTAssertEqual(large.frame.width / large.frame.height, 2, accuracy: 0.05, "the large layout is not two tiles wide")
        app.buttons["uvLayoutDone"].tap()
        waitFor(large, "exists == false", timeout: 10, "Done did not close the layout")
    }

    func testUVBakeIntoTwoTilesPreviewsAndExportsEveryTileThenOneTileAgain() {
        addDetailLevelsAndRidges()
        selectMode("UV")
        waitFor(app.staticTexts["levelLabel"], "label == 'L0/2'", timeout: 30, "UV mode did not show level 0")
        let stats = app.staticTexts["unwrapStats"]
        let plain = viewportPixels()

        selectTiles(2)
        app.buttons["unwrapButton"].tap()
        waitFor(stats, "label CONTAINS ' charts · 2 tiles'", timeout: 120,
                "the unwrap did not use 2 tiles: \(stats.label) (message: \(statusMessage()))")
        let report = bakeInUV(size: 1024)
        XCTAssertTrue(report.label.hasPrefix("Baked 1024 px · 2 tiles"), "unexpected report: \(report.label)")
        app.buttons["uvSurface.baked"].tap()
        XCTAssertGreaterThan(waitForViewportChange(from: plain, threshold: 0.004), 0.004,
                             "the two-tile baked preview looks like the plain low-poly")
        let twoTiles = viewportPixels()

        // Normal, height and AO for each tile, and the mesh.
        app.buttons["exportBakedAssetButton"].tap()
        waitFor(app.staticTexts["statusMessage"], "label == 'Wrote 7 files'", timeout: 60,
                "the two-tile export did not write a set of maps per tile (message: \(statusMessage()))")
        let cancel = app.buttons["Cancel"].firstMatch
        XCTAssertTrue(cancel.waitForExistence(timeout: 15), "the exporter did not open")
        cancel.tap()
        waitFor(cancel, "exists == false", timeout: 10, "the exporter did not close")

        // Back to one tile: the new unwrap drops the two-tile bake, and its own bake previews alike.
        selectTiles(1)
        app.buttons["unwrapButton"].tap()
        waitFor(stats, "label CONTAINS ' charts' AND NOT (label CONTAINS 'tiles')", timeout: 120,
                "the unwrap did not go back to one tile: \(stats.label)")
        waitFor(app.buttons["uvSurface.baked"], "isEnabled == false", timeout: 10, "the old bake outlived its UVs")
        let oneReport = bakeInUV(size: 1024)
        XCTAssertTrue(oneReport.label.hasPrefix("Baked 1024 px · "), "unexpected report: \(oneReport.label)")
        XCTAssertFalse(oneReport.label.contains("tiles"), "one tile baked as several: \(oneReport.label)")
        app.buttons["uvSurface.baked"].tap()
        XCTAssertGreaterThan(waitForViewportChange(from: plain, threshold: 0.004), 0.004,
                             "the one-tile baked preview looks like the plain low-poly")
        // The same sculpt previews the same on one tile or two; a tile sampled from the wrong
        // slice would show other charts' detail.
        let oneTile = viewportPixels()
        let apart = difference(oneTile, twoTiles)
        print("two-tile against one-tile preview: \(apart)")  // the margin under the bound, for the test log
        XCTAssertLessThan(apart, 0.004, "the two-tile preview differs from the one-tile preview by \(apart)")
    }

    func testUVBakeOfDetailLevelsPreviewsTheSculptAndLeavingRestoresTheLevel() {
        addDetailLevelsAndRidges()
        let level = app.staticTexts["levelLabel"]

        selectMode("UV")
        waitFor(level, "label == 'L0/2'", timeout: 30, "UV mode did not show level 0")
        XCTAssertGreaterThan(unwrapInUV(), 0)
        let report = bakeInUV(size: 1024)
        XCTAssertFalse(app.staticTexts["bakeSelfNote"].exists, "a model with detail levels baked as one level")
        XCTAssertTrue(report.label.hasPrefix("Baked 1024 px"), "unexpected report: \(report.label)")

        let plain = viewportPixels()
        app.buttons["uvSurface.baked"].tap()
        XCTAssertGreaterThan(waitForViewportChange(from: plain, threshold: 0.004), 0.004,
                             "the baked preview looks like the plain low-poly")
        app.buttons["uvSurface.plain"].tap()
        XCTAssertLessThan(waitForViewportMatch(plain), 0.002, "Plain did not come back unchanged")

        selectMode("Sculpt")
        waitFor(level, "label == 'L2/2'", timeout: 30, "leaving UV mode did not return to level 2")
    }

    func testUVBakeOfCurvatureAndCavityShowsEveryMapAsAPicture() {
        addDetailLevelsAndRidges()
        selectMode("UV")
        waitFor(app.staticTexts["levelLabel"], "label == 'L0/2'", timeout: 30, "UV mode did not show level 0")
        XCTAssertGreaterThan(unwrapInUV(), 0)
        for map in ["curvature", "cavity"] {
            let chip = app.buttons["bakeMap.\(map)"]
            XCTAssertEqual(chip.value as? String, "Off", "\(map) should be off until asked for")
            chip.tap()
            waitFor(chip, "value == 'On'", timeout: 5, "\(map) did not turn on")
        }
        _ = bakeInUV(size: 1024)

        app.buttons["viewBakedMapsButton"].tap()
        let picker = app.segmentedControls["bakedMapPicker"]
        XCTAssertTrue(picker.waitForExistence(timeout: 10), "the maps viewer did not open")
        XCTAssertEqual(picker.buttons.count, 5, "the viewer should offer every baked map")
        let picture = app.images["bakedMapImage"]
        XCTAssertTrue(picture.waitForExistence(timeout: 10), "the viewer shows no picture")
        // Mean red, green and blue of the picture's middle, 0...1.
        var greenRange = 0.0  // lightest minus darkest green of the last picture read
        func mean(_ map: String) -> (r: Double, g: Double, b: Double) {
            picker.buttons[map].tap()
            waitFor(picture, "label BEGINSWITH %@", map, timeout: 5, "the viewer did not switch to \(map)")
            let p = pixels(of: picture, CGRect(x: 0.02, y: 0.02, width: 0.96, height: 0.96))
            var sum = [0.0, 0.0, 0.0]
            var low = 255, high = 0
            for i in stride(from: 0, to: p.count, by: 4) {
                for c in 0..<3 { sum[c] += Double(p[i + c]) }
                low = min(low, Int(p[i + 1]))
                high = max(high, Int(p[i + 1]))
            }
            greenRange = Double(high - low) / 255
            let n = Double(p.count / 4) * 255
            return (sum[0] / n, sum[1] / n, sum[2] / n)
        }
        let normal = mean("Normal"), curvature = mean("Curvature")
        let curvatureRange = greenRange
        let cavity = mean("Cavity")
        print("curvature \(curvature) range \(curvatureRange); cavity \(cavity) range \(greenRange)")
        // A tangent normal map is mostly (0.5, 0.5, 1).
        XCTAssertGreaterThan(normal.b - normal.r, 0.25, "the normal map is not blue: \(normal)")
        // Curvature is grey around the middle (flat is 0.5, a unit sphere a little above).
        XCTAssertLessThan(abs(curvature.r - curvature.b), 0.02, "the curvature map is not grey: \(curvature)")
        XCTAssertGreaterThan(curvature.g, 0.4, "the curvature map is too dark: \(curvature)")
        XCTAssertLessThan(curvature.g, 0.75, "the curvature map is too light: \(curvature)")
        // The ridges are convex along their tops and concave beside them: a flat grey map has no range.
        XCTAssertGreaterThan(curvatureRange, 0.2, "the curvature map shows no ridges")
        // Cavity is white away from creases.
        XCTAssertGreaterThan(cavity.g, curvature.g + 0.15, "cavity \(cavity) is not lighter than curvature \(curvature)")
        XCTAssertGreaterThan(greenRange, 0.05, "the cavity map shows no creases beside the ridges")
        XCTAssertTrue(app.staticTexts["bakedMapCaption"].label.hasPrefix("Cavity"), "the caption did not follow the map")
        app.buttons["bakedMapsDone"].tap()
        waitFor(picker, "exists == false", timeout: 10, "the maps viewer did not close")

        // The mesh and five maps.
        app.buttons["exportBakedAssetButton"].tap()
        waitFor(app.staticTexts["statusMessage"], "label == 'Wrote 6 files'", timeout: 60,
                "the export did not write all five maps (message: \(statusMessage()))")
        let cancel = app.buttons["Cancel"].firstMatch
        XCTAssertTrue(cancel.waitForExistence(timeout: 15), "the exporter did not open")
        cancel.tap()
    }

    func testUVBakeOfOneLevelExplainsThereIsNoDetailToCapture() {
        _ = openUV()
        XCTAssertGreaterThan(unwrapInUV(), 0)
        _ = bakeInUV(size: 1024)
        let note = app.staticTexts["bakeSelfNote"]
        XCTAssertTrue(note.waitForExistence(timeout: 10), "a one-level bake gave no explanation")
        XCTAssertTrue(note.label.contains("one detail level"), "unexpected note: \(note.label)")
        XCTAssertTrue(app.buttons["exportBakedAssetButton"].isEnabled, "the bake cannot be exported")
        // AO is baked by default; it runs on the GPU wherever the GPU can trace rays.
        let occlusion = app.staticTexts["bakeOcclusion"]
        let rayTracing = MTLCreateSystemDefaultDevice()?.supportsRaytracing ?? false
        XCTAssertEqual(occlusion.label, rayTracing ? "Occlusion on GPU" : "Occlusion on CPU")
    }

    // MARK: Diagnostics

    func testShareDiagnosticsOpensTheShareSheet() {
        app.buttons["cruthMenu"].firstMatch.tap()
        let item = app.buttons["shareDiagnosticsButton"].firstMatch
        XCTAssertTrue(item.waitForExistence(timeout: 10), "Share Diagnostics not in the Cruth menu")
        item.tap()
        let sheet = app.otherElements["ActivityListView"].firstMatch
        XCTAssertTrue(sheet.waitForExistence(timeout: 15), "no share sheet: \(app.debugDescription)")
    }

    // MARK: Elements

    private var viewport: XCUIElement { app.descendants(matching: .any)["viewport"].firstMatch }
    private var statusCounts: XCUIElement { app.staticTexts["statusCounts"] }
    private var undoButton: XCUIElement { app.buttons["undoButton"] }
    private var redoButton: XCUIElement { app.buttons["redoButton"] }

    // MARK: Helpers

    /// Opens the Topology menu, follows `path` through its submenus, waits for
    /// the vertex count to change, then undoes back to the sphere.
    private func runTopologyCommand(_ path: [String], timeout: TimeInterval,
                                    file: StaticString = #filePath, line: UInt = #line,
                                    whileChanged: () -> Void = {}) {
        let before = statusCounts.label
        app.buttons["topologyMenu"].tap()
        for item in path {
            let button = app.buttons[item].firstMatch
            XCTAssertTrue(button.waitForExistence(timeout: 10), "menu item '\(item)' not found", file: file, line: line)
            button.tap()
        }
        waitFor(statusCounts, "label != %@", before, timeout: timeout,
                "\(path.joined(separator: " > ")) did not change the mesh (message: \(statusMessage()))",
                file: file, line: line)
        XCTAssertNotEqual(vertexCount(), initialVertices, file: file, line: line)
        XCTAssertTrue(undoButton.isEnabled, file: file, line: line)
        whileChanged()
        undo(backTo: initialVertices, file: file, line: line)
    }

    /// Display menu > a shading mode, by its raw value ("lit", "xray", ...).
    private func selectShading(_ mode: String, file: StaticString = #filePath, line: UInt = #line) {
        app.buttons["displayMenu"].firstMatch.tap()
        let item = app.buttons["shading.\(mode)"].firstMatch
        XCTAssertTrue(item.waitForExistence(timeout: 10), "shading '\(mode)' not in the Display menu",
                      file: file, line: line)
        item.tap()
        waitFor(item, "exists == false", timeout: 5, "the Display menu did not close", file: file, line: line)
    }

    private func setWireframe(_ on: Bool, file: StaticString = #filePath, line: UInt = #line) {
        app.buttons["displayMenu"].firstMatch.tap()
        let toggle = app.descendants(matching: .any)["wireframeToggle"].firstMatch
        XCTAssertTrue(toggle.waitForExistence(timeout: 10), "Wireframe not in the Display menu", file: file, line: line)
        let isOn = (toggle.value as? String) == "1" || toggle.isSelected
        if isOn != on {
            toggle.tap()
        } else {
            app.buttons["displayMenu"].firstMatch.tap()  // close the menu unchanged
        }
        waitFor(toggle, "exists == false", timeout: 5, "the Display menu did not close", file: file, line: line)
    }

    /// The centre of the viewport (on the model, clear of the panels).
    private static let viewportCentre = CGRect(x: 0.35, y: 0.3, width: 0.3, height: 0.4)

    /// A region of the viewport (normalised, the centre by default) as a small
    /// RGBA thumbnail, so screenshots can be compared cheaply.
    private func viewportPixels(_ region: CGRect = CruthUITests.viewportCentre) -> [UInt8] {
        pixels(of: viewport, region)
    }

    /// A region of an element's screenshot (normalised, all of it by default) as a small RGBA thumbnail.
    private func pixels(of element: XCUIElement, _ region: CGRect = CGRect(x: 0, y: 0, width: 1, height: 1)) -> [UInt8] {
        let side = 128
        var pixels = [UInt8](repeating: 0, count: side * side * 4)
        guard let image = element.screenshot().image.cgImage else { return pixels }
        let crop = CGRect(x: CGFloat(image.width) * region.minX, y: CGFloat(image.height) * region.minY,
                          width: CGFloat(image.width) * region.width, height: CGFloat(image.height) * region.height)
        guard let centre = image.cropping(to: crop.integral) else { return pixels }
        pixels.withUnsafeMutableBytes { buffer in
            let context = CGContext(data: buffer.baseAddress, width: side, height: side, bitsPerComponent: 8,
                                    bytesPerRow: side * 4, space: CGColorSpaceCreateDeviceRGB(),
                                    bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)
            context?.interpolationQuality = .medium
            context?.draw(centre, in: CGRect(x: 0, y: 0, width: side, height: side))
        }
        return pixels
    }

    /// Mean absolute channel difference, 0...1.
    private func difference(_ a: [UInt8], _ b: [UInt8]) -> Double {
        guard a.count == b.count, !a.isEmpty else { return 1 }
        let total = zip(a, b).reduce(0) { $0 + abs(Int($1.0) - Int($1.1)) }
        return Double(total) / Double(a.count) / 255
    }

    /// Waits for a frame that differs from `reference` by more than `threshold` (pass the same
    /// bound the caller asserts, so an in-between frame doesn't end the wait early); returns the
    /// last difference seen.
    private func waitForViewportChange(from reference: [UInt8], threshold: Double = 0.002,
                                       region: CGRect = CruthUITests.viewportCentre, timeout: TimeInterval = 3) -> Double {
        waitForViewport(reference, region: region, timeout: timeout) { $0 > threshold }
    }

    /// Waits for a frame that matches `reference`; returns the last difference seen.
    private func waitForViewportMatch(_ reference: [UInt8], region: CGRect = CruthUITests.viewportCentre,
                                      timeout: TimeInterval = 3) -> Double {
        waitForViewport(reference, region: region, timeout: timeout) { $0 <= 0.002 }
    }

    private func waitForViewport(_ reference: [UInt8], region: CGRect, timeout: TimeInterval,
                                 until done: (Double) -> Bool) -> Double {
        let deadline = Date().addingTimeInterval(timeout)
        var last = 0.0
        repeat {
            last = difference(reference, viewportPixels(region))
            if done(last) { return last }
            Thread.sleep(forTimeInterval: 0.1)
        } while Date() < deadline
        return last
    }

    private func undo(backTo vertices: Int, file: StaticString = #filePath, line: UInt = #line) {
        undoButton.tap()
        waitForVertexCount(vertices, timeout: 30, file: file, line: line)
        XCTAssertFalse(undoButton.isEnabled, "undo stack not back to the initial state", file: file, line: line)
    }

    private func setFingerSculpting(_ on: Bool, file: StaticString = #filePath, line: UInt = #line) {
        setSwitch("fingerSculptingToggle", on, file: file, line: line)
    }

    /// Sets a switch in a panel by its identifier.
    private func setSwitch(_ identifier: String, _ on: Bool, file: StaticString = #filePath, line: UInt = #line) {
        let toggle = app.switches[identifier]
        XCTAssertTrue(toggle.waitForExistence(timeout: 10), "switch '\(identifier)' not found", file: file, line: line)
        let want = on ? "1" : "0"
        if toggle.value as? String != want {
            // Tap the switch itself (trailing edge); the label half does not toggle.
            toggle.coordinate(withNormalizedOffset: CGVector(dx: 0.92, dy: 0.5)).tap()
        }
        waitFor(toggle, "value == %@", want, timeout: 5, "switch '\(identifier)' did not switch", file: file, line: line)
    }

    /// Sets a toggle inside a top-bar menu; the menu closes either way.
    private func setMenuToggle(menu: String, _ identifier: String, _ on: Bool,
                               file: StaticString = #filePath, line: UInt = #line) {
        app.buttons[menu].firstMatch.tap()
        let toggle = app.descendants(matching: .any)[identifier].firstMatch
        XCTAssertTrue(toggle.waitForExistence(timeout: 10), "'\(identifier)' not in the menu", file: file, line: line)
        let isOn = (toggle.value as? String) == "1" || toggle.isSelected
        if isOn != on {
            toggle.tap()
        } else {
            app.buttons[menu].firstMatch.tap()  // close the menu unchanged
        }
        waitFor(toggle, "exists == false", timeout: 5, "the menu did not close", file: file, line: line)
    }

    private func openCruthMenuItem(_ identifier: String, file: StaticString = #filePath, line: UInt = #line) {
        app.buttons["cruthMenu"].firstMatch.tap()
        let item = app.buttons[identifier].firstMatch
        XCTAssertTrue(item.waitForExistence(timeout: 10), "'\(identifier)' not in the Cruth menu", file: file, line: line)
        item.tap()
    }

    /// View menu > an item by identifier ("view.top", "projection.orthographic", ...).
    private func selectViewMenuItem(_ identifier: String, file: StaticString = #filePath, line: UInt = #line) {
        app.buttons["viewMenu"].firstMatch.tap()
        let item = app.buttons[identifier].firstMatch
        XCTAssertTrue(item.waitForExistence(timeout: 10), "'\(identifier)' not in the View menu", file: file, line: line)
        item.tap()
        waitFor(item, "exists == false", timeout: 5, "the View menu did not close", file: file, line: line)
    }

    private func selectMode(_ title: String, file: StaticString = #filePath, line: UInt = #line) {
        let segment = app.segmentedControls["modePicker"].buttons[title]
        XCTAssertTrue(segment.waitForExistence(timeout: 10), "mode '\(title)' not found", file: file, line: line)
        segment.tap()
        waitFor(segment, "isSelected == true", timeout: 5, "mode '\(title)' not selected", file: file, line: line)
    }

    /// Finger input on, Retopo mode, the given tool; returns the cage stats line.
    private func openRetopo(tool: String, file: StaticString = #filePath, line: UInt = #line) -> XCUIElement {
        setFingerSculpting(true, file: file, line: line)
        selectMode("Retopo", file: file, line: line)
        let stats = app.staticTexts["retopoStats"]
        XCTAssertTrue(stats.waitForExistence(timeout: 10), file: file, line: line)
        XCTAssertEqual(retopoQuads(stats), 0, file: file, line: line)
        selectRetopoTool(tool, file: file, line: line)
        return stats
    }

    private func selectRetopoTool(_ tool: String, file: StaticString = #filePath, line: UInt = #line) {
        let button = app.buttons["retopoTool.\(tool)"]
        XCTAssertTrue(button.waitForExistence(timeout: 10), "retopo tool '\(tool)' not found", file: file, line: line)
        button.tap()
        waitFor(button, "isSelected == true", timeout: 5, "retopo tool '\(tool)' not selected", file: file, line: line)
    }

    /// Finger input on, UV mode; returns the seam count label.
    private func openUV(file: StaticString = #filePath, line: UInt = #line) -> XCUIElement {
        setFingerSculpting(true, file: file, line: line)
        selectMode("UV", file: file, line: line)
        let seams = app.staticTexts["seamCount"]
        XCTAssertTrue(seams.waitForExistence(timeout: 10), "the UV panel did not open", file: file, line: line)
        XCTAssertEqual(seams.label, "0 seams", file: file, line: line)
        return seams
    }

    /// Taps Unwrap in the UV panel; returns the chart count it reports.
    private func unwrapInUV(file: StaticString = #filePath, line: UInt = #line) -> Int {
        let stats = app.staticTexts["unwrapStats"]
        app.buttons["unwrapButton"].tap()
        waitFor(stats, "label CONTAINS ' charts'", timeout: 120,
                "Unwrap reported no charts (message: \(statusMessage()))", file: file, line: line)
        return leadingNumber(stats)
    }

    /// Picks the UDIM tile count for the next unwrap.
    private func selectTiles(_ tiles: Int, file: StaticString = #filePath, line: UInt = #line) {
        let segment = app.segmentedControls["uvTilesPicker"].buttons["\(tiles)"]
        XCTAssertTrue(segment.waitForExistence(timeout: 10), "no \(tiles) in the tiles picker", file: file, line: line)
        segment.tap()
        waitFor(segment, "isSelected == true", timeout: 5, "\(tiles) tiles not selected", file: file, line: line)
    }

    /// Two subdivision levels and three finger ridges at the top one, so a bake has detail
    /// covering enough of the view to tell on every simulator size.
    private func addDetailLevelsAndRidges(file: StaticString = #filePath, line: UInt = #line) {
        for _ in 0..<2 {
            let before = statusCounts.label
            app.buttons["topologyMenu"].tap()
            let item = app.buttons["Subdivide (Add Level)"].firstMatch
            XCTAssertTrue(item.waitForExistence(timeout: 10), file: file, line: line)
            item.tap()
            waitFor(statusCounts, "label != %@", before, timeout: 120, "Subdivide did not add a level",
                    file: file, line: line)
        }
        XCTAssertEqual(app.staticTexts["levelLabel"].label, "L2/2", file: file, line: line)
        setFingerSculpting(true, file: file, line: line)
        for dy in [0.42, 0.5, 0.58] {
            drag(from: CGVector(dx: 0.42, dy: dy), to: CGVector(dx: 0.58, dy: dy))
        }
        waitFor(undoButton, "isEnabled == true", timeout: 10, "the strokes at the top level did not sculpt",
                file: file, line: line)
    }

    /// Picks a texture size and bakes; returns the report line.
    private func bakeInUV(size: Int, file: StaticString = #filePath, line: UInt = #line) -> XCUIElement {
        app.segmentedControls["bakeSizePicker"].buttons["\(size)"].tap()
        app.buttons["bakeButton"].tap()
        let report = app.staticTexts["bakeReport"]
        XCTAssertTrue(report.waitForExistence(timeout: 300), "the bake did not finish (message: \(statusMessage()))",
                      file: file, line: line)
        return report
    }

    /// "12 seams" -> 12
    private func leadingNumber(_ element: XCUIElement) -> Int {
        Int(element.label.prefix { $0.isNumber }) ?? -1
    }

    /// A single finger tap on the viewport at a normalised point.
    private func tap(_ at: CGVector) {
        viewport.coordinate(withNormalizedOffset: at).tap()
    }

    /// A finger press-and-drag on the viewport between normalised points.
    private func drag(from: CGVector, to: CGVector) {
        let start = viewport.coordinate(withNormalizedOffset: from)
        let end = viewport.coordinate(withNormalizedOffset: to)
        start.press(forDuration: 0.1, thenDragTo: end, withVelocity: XCUIGestureVelocity(600), thenHoldForDuration: 0.1)
    }

    private func waitFor(_ element: XCUIElement, _ format: String, _ args: Any..., timeout: TimeInterval,
                         _ message: @autoclosure () -> String,
                         file: StaticString = #filePath, line: UInt = #line) {
        let expectation = XCTNSPredicateExpectation(predicate: NSPredicate(format: format, argumentArray: args),
                                                    object: element)
        let result = XCTWaiter().wait(for: [expectation], timeout: timeout)
        XCTAssertEqual(result, .completed, message(), file: file, line: line)
    }

    private func waitForVertexCount(_ count: Int, timeout: TimeInterval,
                                    file: StaticString = #filePath, line: UInt = #line) {
        let formatted = count.formatted(.number.locale(Locale(identifier: "en_US")))
        waitFor(statusCounts, "label BEGINSWITH %@", "\(formatted) vertices ", timeout: timeout,
                "expected \(formatted) vertices, status shows '\(statusCounts.label)'", file: file, line: line)
    }

    /// "6,146 vertices · 12,288 triangles" -> (6146, 12288)
    private func counts() -> [Int] {
        statusCounts.label.split(separator: "·").map { part in
            Int(part.filter(\.isNumber)) ?? -1
        }
    }

    private func vertexCount() -> Int { counts().first ?? -1 }
    private func triangleCount() -> Int { counts().dropFirst().first ?? -1 }

    /// "12 quads · 0 other · 0 poles" -> 12
    private func retopoQuads(_ stats: XCUIElement) -> Int {
        Int(stats.label.prefix { $0.isNumber }) ?? -1
    }

    /// One finger stroke, then Home; returns once the autosave file exists.
    private func sculptAndBackground(file: StaticString = #filePath, line: UInt = #line) {
        setFingerSculpting(true, file: file, line: line)
        drag(from: CGVector(dx: 0.42, dy: 0.5), to: CGVector(dx: 0.58, dy: 0.5))
        waitFor(undoButton, "isEnabled == true", timeout: 10, "finger stroke did not record an undo step",
                file: file, line: line)
        XCUIDevice.shared.press(.home)
        XCTAssertTrue(waitForFile(autosaveFile, timeout: 20), "backgrounding did not write the autosave",
                      file: file, line: line)
    }

    /// Opens Print Check, reads the volume ("Volume, 4.18") and closes it again.
    private func printCheckVolume(file: StaticString = #filePath, line: UInt = #line) -> String {
        app.buttons["printCheckButton"].tap()
        let volume = app.staticTexts["printCheck.Volume"]
        XCTAssertTrue(volume.waitForExistence(timeout: 30), "Print Check sheet did not open", file: file, line: line)
        let label = volume.label
        app.buttons["printCheckDone"].tap()
        waitFor(volume, "exists == false", timeout: 10, "Done did not close Print Check", file: file, line: line)
        return label
    }

    /// Cruth menu > New Sculpt > a shape ("sphere", "cube"); returns the confirmation alert.
    private func openNewSculpt(shape: String = "sphere", file: StaticString = #filePath, line: UInt = #line) -> XCUIElement {
        app.buttons["cruthMenu"].firstMatch.tap()
        let submenu = app.buttons["newSculptButton"].firstMatch
        XCTAssertTrue(submenu.waitForExistence(timeout: 10), "New Sculpt not in the Cruth menu", file: file, line: line)
        submenu.tap()
        let item = app.buttons["newSculpt.\(shape)"].firstMatch
        XCTAssertTrue(item.waitForExistence(timeout: 10), "\(shape) not in New Sculpt", file: file, line: line)
        item.tap()
        let alert = app.alerts.firstMatch
        XCTAssertTrue(alert.waitForExistence(timeout: 10), "New Sculpt did not ask first", file: file, line: line)
        return alert
    }

    /// The test runner and the simulated app share the Mac's file system, so the
    /// test can watch the app's autosave folder directly.
    private func waitForFile(_ url: URL, toExist: Bool = true, timeout: TimeInterval) -> Bool {
        let deadline = Date().addingTimeInterval(timeout)
        while Date() < deadline {
            if FileManager.default.fileExists(atPath: url.path) == toExist { return true }
            Thread.sleep(forTimeInterval: 0.25)
        }
        return false
    }

    private func statusMessage() -> String {
        let message = app.staticTexts["statusMessage"]
        return message.exists ? message.label : "none"
    }
}

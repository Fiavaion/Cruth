// SPDX-License-Identifier: MIT
import Foundation
import UIKit

/// Asks iPadOS for time to finish a save after the app leaves the foreground.
final class BackgroundTask {
    private var id = UIBackgroundTaskIdentifier.invalid

    init(name: String) {
        id = UIApplication.shared.beginBackgroundTask(withName: name) { [weak self] in self?.end() }
    }

    func end() {
        guard id != .invalid else { return }
        UIApplication.shared.endBackgroundTask(id)
        id = .invalid
    }
}

struct AutosaveError: Error, CustomStringConvertible {
    let description: String
}

/// What a restore brings back: the document, and the project it came from
/// (guides and a retopology cage), or nil for an autosave from an older build.
struct RestoredSession {
    let document: OpaquePointer
    /// A CruthProject the caller destroys; nil for a legacy PLY autosave.
    let project: OpaquePointer?
}

/// The autosave file: a Cruth project (.cruth; every multires level, the
/// current level, mask, seams and UVs, guides and a retopology cage), written
/// through cruth_project_save. It lives in Application Support/Autosave, which
/// is excluded from iCloud backup. Builds before project files saved the current
/// level only as binary PLY; such a file still restores, and the first project
/// autosave replaces it.
///
/// Debug builds honour `-cruthAutosavePath <dir>` so UI tests can isolate
/// themselves and seed broken files, and `-cruthAutosaveDelay` (below).
struct AutosaveStore {
    let directory: URL

    var file: URL { directory.appendingPathComponent("autosave.cruth") }
    /// The autosave of builds before project files.
    var legacyFile: URL { directory.appendingPathComponent("autosave.ply") }
    /// Written before a restore loads and removed by `confirmRestore` once the
    /// restored mesh has been drawn for a while, the app leaves the foreground
    /// after drawing it (or before drawing anything), or a newer autosave is
    /// written. Found at launch, it means the
    /// last restore never got that far (the app was killed or crashed loading or
    /// drawing it), so that autosave is set aside rather than retried forever.
    var restoreMarker: URL { directory.appendingPathComponent("restoring") }
    /// Temp files of an older build's saves, and of the core's atomic save
    /// ("autosave.cruth.tmp-…"), left behind when a save was cut short.
    private static let tempPrefixes = ["autosave-", "autosave.cruth.tmp-"]
    private static let brokenPrefix = "broken-"
    private static let brokenKept = 3

    /// Debug builds: `-cruthAutosaveDelay <seconds>` replaces the quiet delay and the
    /// minimum interval of edit-driven saves (the maximum delay becomes twice it),
    /// so UI tests can control them.
    static var delayOverride: TimeInterval? {
        #if DEBUG
        let value = UserDefaults.standard.double(forKey: "cruthAutosaveDelay")
        if value > 0 { return value }
        #endif
        return nil
    }

    /// Seconds a restore waits after its first drawn frame before it counts as
    /// safe. Debug builds take `-cruthRestoreConfirmDelay` so a UI test can leave
    /// the app inside that window.
    static var restoreConfirmDelay: TimeInterval {
        #if DEBUG
        let value = UserDefaults.standard.double(forKey: "cruthRestoreConfirmDelay")
        if value > 0 { return value }
        #endif
        return 2
    }

    static func standard() -> AutosaveStore {
        #if DEBUG
        if let path = UserDefaults.standard.string(forKey: "cruthAutosavePath"), !path.isEmpty {
            return AutosaveStore(directory: URL(fileURLWithPath: path, isDirectory: true))
        }
        #endif
        let support = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
        return AutosaveStore(directory: support.appendingPathComponent("Autosave", isDirectory: true))
    }

    /// Creates the folder, keeps it out of backups and removes temp files left by
    /// a save that was cut short.
    func prepare() {
        let fm = FileManager.default
        do {
            try fm.createDirectory(at: directory, withIntermediateDirectories: true)
            var values = URLResourceValues()
            values.isExcludedFromBackup = true
            var url = directory
            try url.setResourceValues(values)
        } catch {
            Log.autosave.error("Cannot prepare \(directory.path): \(error.localizedDescription)")
        }
        let names = (try? fm.contentsOfDirectory(atPath: directory.path)) ?? []
        for name in names where Self.tempPrefixes.contains(where: { name.hasPrefix($0) }) {
            try? fm.removeItem(at: directory.appendingPathComponent(name))
            Log.autosave.info("Removed unfinished save \(name)")
        }
    }

    var exists: Bool {
        FileManager.default.fileExists(atPath: file.path) || FileManager.default.fileExists(atPath: legacyFile.path)
    }

    /// Writes a capture (cruth_project_capture). The core writes a temp file
    /// beside the autosave and renames it over it, so a crash mid-write leaves
    /// the previous autosave intact. Returns the size in bytes. The capture is
    /// independent of the document, so this runs off the main thread while
    /// editing goes on.
    func write(_ project: OpaquePointer) throws -> Int {
        let fm = FileManager.default
        let status = cruth_project_save(project, file.path(percentEncoded: false))
        guard status == CRUTH_OK else {
            throw AutosaveError(description: "\(String(cString: cruth_status_string(status))): " +
                                String(cString: cruth_last_error()))
        }
        // The project now holds everything the older PLY did, and more.
        if fm.fileExists(atPath: legacyFile.path) { try? fm.removeItem(at: legacyFile) }
        return (try? fm.attributesOfItem(atPath: file.path))?[.size] as? Int ?? 0
    }

    /// Loads the autosave (the project, else an older build's PLY). A missing
    /// file gives nil; an unreadable one, or one whose last restore never
    /// finished, is moved aside and also gives nil. On success the restore marker
    /// stays until `confirmRestore`.
    func load() -> RestoredSession? {
        let fm = FileManager.default
        let interrupted = fm.fileExists(atPath: restoreMarker.path)
        // The marker belongs to one restore attempt: drop it whatever happens next.
        try? fm.removeItem(at: restoreMarker)
        let source = fm.fileExists(atPath: file.path) ? file : legacyFile
        guard fm.fileExists(atPath: source.path) else { return nil }
        if interrupted {
            Log.autosave.error("The last restore did not finish")
            moveAside(source)
            return nil
        }
        fm.createFile(atPath: restoreMarker.path, contents: nil)
        var doc: OpaquePointer?
        var project: OpaquePointer?
        var status: CruthStatus
        if source == file {
            status = cruth_project_load(source.path(percentEncoded: false), &project)
            if status == CRUTH_OK, let project { status = cruth_project_make_document(project, &doc) }
        } else {
            status = cruth_document_load(source.path(percentEncoded: false), &doc)
        }
        guard status == CRUTH_OK, let doc else {
            Log.autosave.error("Restore failed: \(String(cString: cruth_status_string(status))): " +
                               String(cString: cruth_last_error()))
            if let project { cruth_project_destroy(project) }
            try? fm.removeItem(at: restoreMarker)
            moveAside(source)
            return nil
        }
        guard cruth_document_triangle_count(doc) > 0 else {
            Log.autosave.error("Restore failed: the autosave has no faces")
            cruth_document_destroy(doc)
            if let project { cruth_project_destroy(project) }
            try? fm.removeItem(at: restoreMarker)
            moveAside(source)
            return nil
        }
        return RestoredSession(document: doc, project: project)
    }

    /// The restore is no longer at risk: the mesh drew, the app left the
    /// foreground, or a newer autosave replaced the restored file.
    func confirmRestore(because reason: String) {
        try? FileManager.default.removeItem(at: restoreMarker)
        Log.autosave.info("Restore confirmed: \(reason)")
    }

    /// Keeps a broken autosave as broken-<date>.<extension> for later inspection.
    private func moveAside(_ source: URL) {
        let formatter = DateFormatter()
        formatter.locale = Locale(identifier: "en_US_POSIX")
        formatter.dateFormat = "yyyy-MM-dd-HHmmss"
        let target = directory.appendingPathComponent(
            "\(Self.brokenPrefix)\(formatter.string(from: Date())).\(source.pathExtension)")
        do {
            try? FileManager.default.removeItem(at: target)
            try FileManager.default.moveItem(at: source, to: target)
            Log.autosave.error("Moved the autosave aside to \(target.lastPathComponent)")
        } catch {
            Log.autosave.error("Cannot move the autosave aside: \(error.localizedDescription); deleting it")
            try? FileManager.default.removeItem(at: source)
        }
        pruneBroken()
    }

    /// Keeps the newest few broken autosaves; their dated names sort oldest first.
    private func pruneBroken() {
        let names = ((try? FileManager.default.contentsOfDirectory(atPath: directory.path)) ?? [])
            .filter { $0.hasPrefix(Self.brokenPrefix) && ($0.hasSuffix(".cruth") || $0.hasSuffix(".ply")) }
            .sorted()
        for name in names.dropLast(Self.brokenKept) {
            try? FileManager.default.removeItem(at: directory.appendingPathComponent(name))
            Log.autosave.info("Deleted old \(name)")
        }
    }

    func clear() {
        for url in [file, legacyFile] where FileManager.default.fileExists(atPath: url.path) {
            do {
                try FileManager.default.removeItem(at: url)
            } catch {
                Log.autosave.error("Cannot delete the autosave: \(error.localizedDescription)")
            }
        }
    }
}

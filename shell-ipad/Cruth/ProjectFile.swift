// SPDX-License-Identifier: MIT
import SwiftUI
import UniformTypeIdentifiers

extension UTType {
    /// Cruth project files (.cruth), declared in Info.plist (UTExportedTypeDeclarations).
    static let cruthProject = UTType(exportedAs: "org.cruth.project")
}

/// Export payload for "Save Project…": a .cruth file the session has already
/// written to the temp folder off the main thread (SculptSession.saveProject).
struct ProjectFile: FileDocument {
    static var readableContentTypes: [UTType] { [.cruthProject] }

    let url: URL

    init(url: URL) { self.url = url }

    init(configuration: ReadConfiguration) throws {
        throw CocoaError(.featureUnsupported)  // projects open through SculptSession.openProject
    }

    func fileWrapper(configuration: WriteConfiguration) throws -> FileWrapper {
        try FileWrapper(url: url, options: .immediate)
    }

    /// Deletes the temp copy once the exporter is done with it.
    func discard() {
        try? FileManager.default.removeItem(at: url.deletingLastPathComponent())
    }
}

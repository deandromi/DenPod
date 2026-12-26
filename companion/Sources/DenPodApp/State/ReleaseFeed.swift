// DenPod companion — split from CompanionStore.swift.

import Foundation
import DenPodCompanion

// MARK: - the release manifest

/// Where a release description can be found without inventing a network feed.
/// The environment path is for development; the Application Support copy is the
/// app's own installed release; the bundle copy is the one that ships beside it.
enum ReleaseFeed {

    static func localFallback(boardID: UInt32,
                              bootloaderVersion: DenPodVersion,
                              firmwareVersion: DenPodVersion) -> UpdateManifest {
        let nextPatch = firmwareVersion.patch &+ 1
        let targetFirmware = (firmwareVersion.major == 0 && firmwareVersion.minor == 0 && firmwareVersion.patch == 0)
            ? DenPodVersion(major: 0, minor: 1, patch: 1)
            : DenPodVersion(major: firmwareVersion.major,
                            minor: firmwareVersion.minor,
                            patch: nextPatch)
        let zeroHash = ContentHash(String(repeating: "0", count: 64))!
        return UpdateManifest.localDevelopment(
            boardID: boardID,
            bootloaderVersion: bootloaderVersion,
            firmwareVersion: targetFirmware,
            firmwareSHA256: zeroHash,
            firmwareLength: 1)
    }

    static func load() -> UpdateManifest? {
        for url in candidates() {
            guard let data = try? Data(contentsOf: url),
                  let manifest = try? UpdateManifest.decode([UInt8](data)) else {
                continue
            }
            return manifest
        }
        return nil
    }

    private static func candidates() -> [URL] {
        var urls: [URL] = []

        let environment = ProcessInfo.processInfo.environment
        if let path = environment["DENPOD_UPDATE_MANIFEST"], !path.isEmpty {
            urls.append(URL(fileURLWithPath: path))
        }

        let fileManager = FileManager.default
        if let support = fileManager.urls(for: .applicationSupportDirectory,
                                         in: .userDomainMask).first {
            let folder = support.appendingPathComponent("DenPod",
                                                        isDirectory: true)
            urls.append(folder.appendingPathComponent("update.bin"))
            urls.append(folder.appendingPathComponent("manifest.bin"))
        }

        if let bundled = Bundle.main.url(forResource: "DenPodUpdate",
                                         withExtension: "bin",
                                         subdirectory: "Firmware") {
            urls.append(bundled)
        }
        if let bundled = Bundle.main.url(forResource: "DenPodUpdate",
                                         withExtension: "bin") {
            urls.append(bundled)
        }
        if let bundled = Bundle.main.url(forResource: "update",
                                         withExtension: "bin") {
            urls.append(bundled)
        }
        // A repository checkout has no bundle: `discover()` finds the
        // workspace's `build/release/denpod-update-manifest` (after the
        // bundle's own copy), so a development run sees the same release.
        if let discovered = BundledReleaseArtifacts.discover().updateManifestURL {
            urls.append(discovered)
        }
        return urls
    }
}

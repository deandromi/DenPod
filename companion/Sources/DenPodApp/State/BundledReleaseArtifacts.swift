// DenPod companion app — the device images bundled into this build.
//
// Every local `DenPod.app` build embeds the freshest firmware and bootloader
// (`mk/companion.mk` stages them under `Contents/Resources/Firmware/` with a
// `bundle-info.json` naming the commit they were built from). This type is
// the one place that finds them again: the bundle first, then the workspace's
// `build/release/`, then the per-lane build folders — so a developer run from
// the repository and an installed app answer the same question the same way.

import Foundation
import DenPodCompanion

/// The bundled device images, and the provenance `bundle-info.json` carries.
public struct BundledReleaseArtifacts: Equatable, Sendable {

    /// One file's entry in `bundle-info.json`'s artifacts dictionary.
    public struct ArtifactInfo: Codable, Equatable, Sendable {
        public let sha256: String
        public let bytes: UInt64

        public init(sha256: String, bytes: UInt64) {
            self.sha256 = sha256
            self.bytes = bytes
        }
    }

    /// `bundle-info.json` as `mk/companion.mk` writes it.
    public struct BundleInfo: Codable, Equatable, Sendable {
        public let gitCommit: String?
        public let builtAtUTC: String?
        public let artifacts: [String: ArtifactInfo]?

        public init(gitCommit: String? = nil, builtAtUTC: String? = nil,
                    artifacts: [String: ArtifactInfo]? = nil) {
            self.gitCommit = gitCommit
            self.builtAtUTC = builtAtUTC
            self.artifacts = artifacts
        }
    }

    public static let denpodFileName = "denpod-firmware-update.denpod"
    public static let partFileName = "firmware-ipod6g-dev.part"
    public static let firmwareBinFileName = "firmware.bin"
    public static let bootloaderFileName = "bootloader-ipod6g.ipod"
    public static let bundledManifestFileName = "DenPodUpdate.bin"
    public static let releaseManifestFileName = "denpod-update-manifest"
    public static let bundleInfoFileName = "bundle-info.json"
    public static let mks5lbootFileName = "mks5lboot"

    public let gitCommit: String?
    public let builtAtUTC: String?
    /// Per-file SHA-256 and size, measured from the files actually found
    /// (merged over `bundle-info.json`'s own entries).
    public let artifacts: [String: ArtifactInfo]
    public let denpodURL: URL?
    public let partURL: URL?
    public let firmwareBinURL: URL?
    public let bootloaderURL: URL?
    public let updateManifestURL: URL?
    public let bundleInfoURL: URL?
    /// The `mks5lboot` executable DFU flashing runs, when one is found beside
    /// the app (see `locateMks5lboot`). Nil when no executable copy exists —
    /// a non-executable file at one of those paths is not a tool.
    public let mks5lbootURL: URL?

    public init(gitCommit: String? = nil,
                builtAtUTC: String? = nil,
                artifacts: [String: ArtifactInfo] = [:],
                denpodURL: URL? = nil,
                partURL: URL? = nil,
                firmwareBinURL: URL? = nil,
                bootloaderURL: URL? = nil,
                updateManifestURL: URL? = nil,
                bundleInfoURL: URL? = nil,
                mks5lbootURL: URL? = nil) {
        self.gitCommit = gitCommit
        self.builtAtUTC = builtAtUTC
        self.artifacts = artifacts
        self.denpodURL = denpodURL
        self.partURL = partURL
        self.firmwareBinURL = firmwareBinURL
        self.bootloaderURL = bootloaderURL
        self.updateManifestURL = updateManifestURL
        self.bundleInfoURL = bundleInfoURL
        self.mks5lbootURL = mks5lbootURL
    }

    /// Find the bundled images: `Bundle.main`'s `Firmware/` resources first,
    /// then `<workspaceRoot>/build/release/`, then the workspace's
    /// `build/firmware/` and `build/bootloader/` folders.
    public static func discover(
        resourceURL: URL? = Bundle.main.resourceURL,
        workspaceRoot: URL? = nil,
        bundleURL: URL? = Bundle.main.bundleURL,
        executableURL: URL? = Bundle.main.executableURL
    ) -> BundledReleaseArtifacts {
        let root = workspaceRoot ?? FirmwarePacker.workspaceRoot()
        var directories: [URL] = []
        if let resourceURL {
            directories.append(resourceURL.appendingPathComponent("Firmware", isDirectory: true))
        }
        if let root {
            directories.append(root.appendingPathComponent("build/release", isDirectory: true))
            directories.append(root.appendingPathComponent("build/firmware", isDirectory: true))
            directories.append(root.appendingPathComponent("build/bootloader", isDirectory: true))
        }
        let mks5lboot = locateMks5lboot(bundleURL: bundleURL,
                                        executableURL: executableURL,
                                        workspaceRoot: root)
        return resolve(inDirectories: directories, mks5lbootURL: mks5lboot)
    }

    /// Find an executable `mks5lboot`, in the order a bundled app, a SwiftPM
    /// development run, and a repository checkout would each offer one:
    /// `Contents/Helpers/mks5lboot` inside the app bundle, beside the running
    /// executable, then `<workspaceRoot>/build/tools/mks5lboot`. Only a file
    /// that is actually executable counts.
    public static func locateMks5lboot(
        bundleURL: URL? = Bundle.main.bundleURL,
        executableURL: URL? = Bundle.main.executableURL,
        workspaceRoot: URL? = nil
    ) -> URL? {
        var candidates: [URL] = []
        if let bundleURL {
            candidates.append(bundleURL
                .appendingPathComponent("Contents/Helpers/\(mks5lbootFileName)"))
        }
        if let executableURL {
            candidates.append(executableURL.deletingLastPathComponent()
                .appendingPathComponent(mks5lbootFileName))
        }
        let root = workspaceRoot ?? FirmwarePacker.workspaceRoot()
        if let root {
            candidates.append(root
                .appendingPathComponent("build/tools/\(mks5lbootFileName)"))
        }
        return candidates.first {
            FileManager.default.isExecutableFile(atPath: $0.path)
        }
    }

    /// Scan one directory for the bundled images and its `bundle-info.json`.
    /// The testable core of `discover`: a directory is a directory.
    public static func scan(directory: URL) -> BundledReleaseArtifacts {
        resolve(inDirectories: [directory])
    }

    /// Resolve every artifact across `directories`, first match winning,
    /// then measure each file found and decode the first `bundle-info.json`.
    static func resolve(inDirectories directories: [URL],
                        mks5lbootURL: URL? = nil) -> BundledReleaseArtifacts {
        func firstExisting(_ names: [String]) -> URL? {
            for directory in directories {
                for name in names {
                    let candidate = directory.appendingPathComponent(name)
                    if FileManager.default.fileExists(atPath: candidate.path) {
                        return candidate
                    }
                }
            }
            return nil
        }

        let denpodURL = firstExisting([denpodFileName])
        let partURL = firstExisting([partFileName])
        let firmwareBinURL = firstExisting([firmwareBinFileName])
        let bootloaderURL = firstExisting([bootloaderFileName])
        let updateManifestURL = firstExisting([bundledManifestFileName,
                                                releaseManifestFileName])
        let bundleInfoURL = firstExisting([bundleInfoFileName])

        var info: BundleInfo?
        if let bundleInfoURL, let data = try? Data(contentsOf: bundleInfoURL) {
            info = try? JSONDecoder().decode(BundleInfo.self, from: data)
        }

        var artifacts = info?.artifacts ?? [:]
        let measured: [(String, URL?)] = [
            (denpodFileName, denpodURL),
            (partFileName, partURL),
            (firmwareBinFileName, firmwareBinURL),
            (bootloaderFileName, bootloaderURL),
            (bundledManifestFileName, updateManifestURL),
        ]
        for (name, url) in measured {
            guard let url, let hash = try? ContentHash.of(fileAt: url),
                  let size = (try? url.resourceValues(forKeys: [.fileSizeKey]))?.fileSize
            else { continue }
            artifacts[name] = ArtifactInfo(sha256: hash.hex, bytes: UInt64(max(0, size)))
        }

        return BundledReleaseArtifacts(
            gitCommit: info?.gitCommit,
            builtAtUTC: info?.builtAtUTC,
            artifacts: artifacts,
            denpodURL: denpodURL,
            partURL: partURL,
            firmwareBinURL: firmwareBinURL,
            bootloaderURL: bootloaderURL,
            updateManifestURL: updateManifestURL,
            bundleInfoURL: bundleInfoURL,
            mks5lbootURL: mks5lbootURL)
    }
}

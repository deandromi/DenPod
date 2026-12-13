// DenPod companion app tests — the images bundled into this build.
//
// `mk/companion.mk` stages the device images under
// `Contents/Resources/Firmware/` with a `bundle-info.json`; a workspace run
// falls back to `build/release/` and the per-lane build folders. These
// cases hold the scan and the precedence to account with real files.

import XCTest
@testable import DenPodCompanion
@testable import DenPodApp

final class BundledReleaseArtifactsTests: XCTestCase {

    private func tempDir(_ label: String) throws -> URL {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodBundled-\(label)-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir
    }

    private func write(_ bytes: [UInt8], _ name: String, in dir: URL) throws -> URL {
        let url = dir.appendingPathComponent(name)
        try Data(bytes).write(to: url)
        return url
    }

    private func bundleInfoData(gitCommit: String? = "0123456789abcdef0123456789abcdef01234567",
                                builtAtUTC: String? = "2026-12-13T00:00:00Z",
                                artifacts: [String: BundledReleaseArtifacts.ArtifactInfo]? = nil) throws -> Data {
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.sortedKeys]
        return try encoder.encode(BundledReleaseArtifacts.BundleInfo(
            gitCommit: gitCommit, builtAtUTC: builtAtUTC, artifacts: artifacts))
    }

    // MARK: - scan one directory

    func testScanFindsEveryArtifactAndMeasuresIt() throws {
        let dir = try tempDir("Scan")
        defer { try? FileManager.default.removeItem(at: dir) }

        let denpod = try write([1, 2, 3, 4], BundledReleaseArtifacts.denpodFileName, in: dir)
        _ = try write([5, 6], BundledReleaseArtifacts.partFileName, in: dir)
        _ = try write([7], BundledReleaseArtifacts.firmwareBinFileName, in: dir)
        _ = try write([8, 9, 10], BundledReleaseArtifacts.bootloaderFileName, in: dir)
        _ = try write([11], BundledReleaseArtifacts.bundledManifestFileName, in: dir)
        try bundleInfoData().write(to: dir.appendingPathComponent("bundle-info.json"))

        let scanned = BundledReleaseArtifacts.scan(directory: dir)
        XCTAssertEqual(scanned.denpodURL, denpod)
        XCTAssertEqual(scanned.partURL?.lastPathComponent, BundledReleaseArtifacts.partFileName)
        XCTAssertEqual(scanned.firmwareBinURL?.lastPathComponent,
                       BundledReleaseArtifacts.firmwareBinFileName)
        XCTAssertEqual(scanned.bootloaderURL?.lastPathComponent,
                       BundledReleaseArtifacts.bootloaderFileName)
        XCTAssertEqual(scanned.updateManifestURL?.lastPathComponent,
                       BundledReleaseArtifacts.bundledManifestFileName)
        XCTAssertEqual(scanned.gitCommit?.prefix(12), "0123456789ab")
        XCTAssertEqual(scanned.builtAtUTC, "2026-12-13T00:00:00Z")
        XCTAssertEqual(
            scanned.artifacts[BundledReleaseArtifacts.denpodFileName]?.sha256,
            try ContentHash.of(fileAt: denpod).hex)
        XCTAssertEqual(scanned.artifacts[BundledReleaseArtifacts.denpodFileName]?.bytes, 4)
        XCTAssertEqual(scanned.artifacts[BundledReleaseArtifacts.bootloaderFileName]?.bytes, 3)
    }

    func testScanDecodesBundleInfoArtifacts() throws {
        let dir = try tempDir("Info")
        defer { try? FileManager.default.removeItem(at: dir) }
        let info = BundledReleaseArtifacts.BundleInfo(
            gitCommit: "fedcba9876543210",
            builtAtUTC: "2026-12-01T12:00:00Z",
            artifacts: [
                BundledReleaseArtifacts.denpodFileName:
                    BundledReleaseArtifacts.ArtifactInfo(
                        sha256: String(repeating: "ab", count: 32), bytes: 42),
            ])
        try JSONEncoder().encode(info)
            .write(to: dir.appendingPathComponent("bundle-info.json"))

        let scanned = BundledReleaseArtifacts.scan(directory: dir)
        XCTAssertEqual(scanned.gitCommit, "fedcba9876543210")
        XCTAssertEqual(scanned.builtAtUTC, "2026-12-01T12:00:00Z")
        XCTAssertEqual(
            scanned.artifacts[BundledReleaseArtifacts.denpodFileName]?.sha256,
            String(repeating: "ab", count: 32))
        XCTAssertNil(scanned.denpodURL, "no file on disk, no URL — the info alone invents none")
    }

    func testScanOfAnEmptyDirectoryFindsNothing() throws {
        let dir = try tempDir("Empty")
        defer { try? FileManager.default.removeItem(at: dir) }

        let scanned = BundledReleaseArtifacts.scan(directory: dir)
        XCTAssertNil(scanned.denpodURL)
        XCTAssertNil(scanned.partURL)
        XCTAssertNil(scanned.firmwareBinURL)
        XCTAssertNil(scanned.bootloaderURL)
        XCTAssertNil(scanned.updateManifestURL)
        XCTAssertNil(scanned.gitCommit)
        XCTAssertTrue(scanned.artifacts.isEmpty)
    }

    // MARK: - discover precedence

    func testDiscoverPrefersBundleThenReleaseThenLaneBuilds() throws {
        let root = try tempDir("Root")
        defer { try? FileManager.default.removeItem(at: root) }

        // Bundle: only the .denpod (the freshest, built with the app).
        let resources = root.appendingPathComponent("App/Contents/Resources", isDirectory: true)
        let firmwareDir = resources.appendingPathComponent("Firmware", isDirectory: true)
        try FileManager.default.createDirectory(at: firmwareDir, withIntermediateDirectories: true)
        let bundledDenpod = try write([0xB1], BundledReleaseArtifacts.denpodFileName, in: firmwareDir)
        try bundleInfoData(gitCommit: "bundledcommit0001")
            .write(to: firmwareDir.appendingPathComponent("bundle-info.json"))

        // Workspace release: its own .denpod (older) plus the .part.
        let release = root.appendingPathComponent("build/release", isDirectory: true)
        try FileManager.default.createDirectory(at: release, withIntermediateDirectories: true)
        _ = try write([0xB2], BundledReleaseArtifacts.denpodFileName, in: release)
        let releasePart = try write([0xB3], BundledReleaseArtifacts.partFileName, in: release)

        // Lane builds: the raw binary and the bootloader.
        let fwBuild = root.appendingPathComponent("build/firmware", isDirectory: true)
        let bootBuild = root.appendingPathComponent("build/bootloader", isDirectory: true)
        try FileManager.default.createDirectory(at: fwBuild, withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: bootBuild, withIntermediateDirectories: true)
        let laneBin = try write([0xB4], BundledReleaseArtifacts.firmwareBinFileName, in: fwBuild)
        let laneBoot = try write([0xB5], BundledReleaseArtifacts.bootloaderFileName, in: bootBuild)

        let discovered = BundledReleaseArtifacts.discover(
            resourceURL: resources, workspaceRoot: root)
        XCTAssertEqual(discovered.denpodURL, bundledDenpod,
                       "the bundle's copy wins over the workspace's")
        XCTAssertEqual(discovered.partURL, releasePart)
        XCTAssertEqual(discovered.firmwareBinURL, laneBin)
        XCTAssertEqual(discovered.bootloaderURL, laneBoot)
        XCTAssertEqual(discovered.gitCommit, "bundledcommit0001",
                       "bundle-info.json comes from the bundle first")
        XCTAssertEqual(
            discovered.artifacts[BundledReleaseArtifacts.denpodFileName]?.sha256,
            try ContentHash.of(fileAt: bundledDenpod).hex)
    }

    func testDiscoverAcceptsTheReleaseManifestSpelling() throws {
        let root = try tempDir("Manifest")
        defer { try? FileManager.default.removeItem(at: root) }
        let release = root.appendingPathComponent("build/release", isDirectory: true)
        try FileManager.default.createDirectory(at: release, withIntermediateDirectories: true)
        let manifest = try write([0x42], BundledReleaseArtifacts.releaseManifestFileName, in: release)

        let discovered = BundledReleaseArtifacts.discover(
            resourceURL: nil, workspaceRoot: root)
        XCTAssertEqual(discovered.updateManifestURL, manifest)
        XCTAssertEqual(
            discovered.artifacts[BundledReleaseArtifacts.bundledManifestFileName]?.bytes, 1)
    }
}

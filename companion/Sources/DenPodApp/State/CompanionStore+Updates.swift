// DenPod companion — CompanionStore extension.

import Foundation
import SwiftUI
import DenPodCompanion

extension CompanionStore {
    /// The manifest bundled with this build (`DenPodUpdate.bin` in the app's
    /// Firmware resources, or a repository checkout's
    /// `build/release/denpod-update-manifest`), or nil when none is bundled.
    internal nonisolated static func loadBundledManifest() -> UpdateManifest? {
        func decode(at url: URL) -> UpdateManifest? {
            guard let data = try? Data(contentsOf: url) else { return nil }
            return try? UpdateManifest.decode([UInt8](data))
        }
        if let url = BundledReleaseArtifacts.discover().updateManifestURL,
           let manifest = decode(at: url) {
            return manifest
        }
        if let url = Bundle.main.url(forResource: "DenPodUpdate",
                                     withExtension: "bin"),
           let manifest = decode(at: url) {
            return manifest
        }
        return nil
    }
    // MARK: - updates

    /// §7.8's startup check, against a release manifest supplied locally.
    ///
    /// The decision is the companion's own (`UpdateManifest.decision(for:)`); this
    /// method only supplies the device's current board and versions and keeps the
    /// result for the corner. No network call lives here — the feed is §3.10's
    /// business and is not invented in the window.
    public func checkForUpdates() async {
        // The bundled manifest is refreshed alongside whichever manifest
        // becomes active, so bundled-artifact verification always has the
        // manifest matching this build even when an online feed differs.
        let loadedBundled = await Task.detached(priority: .utility) {
            Self.loadBundledManifest()
        }.value
        bundledManifest = loadedBundled

        // A DFU device has no volume and reports no board or versions: there
        // is nothing to decide against a release, and running the decision
        // with a fabricated board 0 would only manufacture a fake
        // `.refused(.wrongBoard)`. The Bootloader DFU card handles DFU
        // directly from the manifest populated below.
        let isDFUWithoutVolume = monitor.connectedDevice == nil
            && monitor.attachedDevice?.isDFU == true

        let boardID: UInt32
        let bootloaderVersion: DenPodVersion
        let firmwareVersion: DenPodVersion

        if let device = monitor.connectedDevice {
            boardID = device.boardID
            bootloaderVersion = device.bootloaderVersion
            firmwareVersion = device.version
        } else if monitor.attachedDevice != nil {
            boardID = 0
            bootloaderVersion = DenPodVersion(major: 0, minor: 0, patch: 0)
            firmwareVersion = DenPodVersion(major: 0, minor: 0, patch: 0)
        } else {
            activeManifest = nil
            availableUpdate = nil
            statusMessage = "Connect a DenPod to check for updates."
            return
        }

        var fetchedManifest: UpdateManifest? = nil
        let trimmedFeedURL = updateFeedURL.trimmingCharacters(in: .whitespacesAndNewlines)
        // HTTPS only: the feed names code that runs on the device, so a
        // plaintext URL is refused here and in `UpdateFeedClient` rather
        // than fetched. A refused feed falls back to the bundled manifest
        // below, exactly like an unreachable one.
        if !trimmedFeedURL.isEmpty,
           let feedURL = URL(string: trimmedFeedURL),
           feedURL.scheme?.lowercased() == "https" {
            fetchedManifest = try? await UpdateFeedClient().fetchManifest(from: feedURL)
        }

        let manifest: UpdateManifest?
        if let fetchedManifest {
            manifest = fetchedManifest
        } else if let provider = releaseManifestProvider,
                  let provided = await provider() {
            manifest = provided
        } else {
            let loaded = await Task.detached(priority: .utility) {
                ReleaseFeed.load()
            }.value
            if let loaded {
                manifest = loaded
            } else if isDFUWithoutVolume {
                // No fabricated local fallback for a DFU device: the bundled
                // manifest, when one is loadable, is the release it flashes.
                manifest = bundledManifest
            } else {
                manifest = ReleaseFeed.localFallback(
                    boardID: boardID,
                    bootloaderVersion: bootloaderVersion,
                    firmwareVersion: firmwareVersion)
            }
        }

        if isDFUWithoutVolume {
            activeManifest = manifest
            availableUpdate = nil
            statusMessage = "The DenPod is in DFU/Recovery mode; "
                + "flash the bootloader from Updates & Repair."
            return
        }

        guard let manifest else {
            activeManifest = nil
            availableUpdate = nil
            return
        }
        activeManifest = manifest

        // A fresh volume with no `.denpod/device.json` yet reports board 0.
        // That is "unknown", not "wrong board": evaluate it against the
        // release's own board (1) so a fresh device is never falsely
        // refused as `.wrongBoard`.
        let effectiveBoardID = (boardID == 0 && monitor.connectedDevice != nil)
            ? manifest.boardID : boardID

        let state = DeviceUpdateState(boardID: effectiveBoardID,
                                      bootloader: bootloaderVersion,
                                      firmware: firmwareVersion)
        let decision = manifest.decision(for: state)

        switch decision {
        case .none:
            availableUpdate = nil
            statusMessage = "The DenPod is up to date."

        case let .refused(refusal):
            availableUpdate = decision
            switch refusal {
            case let .wrongBoard(manifest: expected, device: actual):
                statusMessage = "This release is for board \(expected); "
                    + "the device reports board \(actual)."
            }

        case .firmwareOnly:
            availableUpdate = decision
            statusMessage = "Firmware \(manifest.firmware.version.numberText) "
                + "is available."

        case .bootloaderOnly:
            availableUpdate = decision
            statusMessage = "Bootloader \(manifest.bootloader.version.numberText) "
                + "is available."

        case .both:
            availableUpdate = decision
            statusMessage = "Bootloader \(manifest.bootloader.version.numberText) "
                + "and firmware \(manifest.firmware.version.numberText) are available."
        }
    }
}

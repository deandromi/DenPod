// DenPod companion — FirstInstallWizardController production wiring.

import AppKit
import Foundation
import DenPodCompanion

extension FirstInstallWizardController {
    // MARK: - production wiring

    /// The live target resolver for a monitor: the mounted device's whole
    /// disk, else the first non-system whole disk the attached device
    /// claims, assessed for the shrouded sync LUN from its USB identity
    /// and layout. The registry and filesystem reads behind the monitor
    /// are already captured; the layout probe (`diskutil`) runs off the
    /// main actor. A DFU device has no disk by design and still resolves
    /// to a target that names it, so the setup step can refuse the
    /// prepare and offer the DFU step instead of showing no device.
    public static func liveTargetResolver(monitor: DeviceMonitor) -> TargetResolver {
        return { [weak monitor] in
            let connected = await MainActor.run { monitor?.connectedDevice }
            let attached = await MainActor.run { monitor?.attachedDevice }
            return await Task.detached(priority: .utility) {
                FirstInstallWizardController.resolveLiveTarget(
                    connected: connected, attached: attached)
            }.value
        }
    }

    private nonisolated static func resolveLiveTarget(
        connected: ConnectedDevice?, attached: AttachedDevice?
    ) -> FirstInstallTarget? {
        if let attached, attached.isDFU {
            let disk = attached.bsdDisks
                .map(DeviceSignature.rootDisk)
                .first(where: { !InstallWizardModel.isSystemDisk($0) })
                ?? connected?.bsdDisk ?? ""
            let wholeDisk = disk.isEmpty ? false : isWholeDiskLayout(for: disk)
            let assessment = RawDiskSafety.assess(RawDiskFacts(
                usbProductName: attached.name,
                usbVendorID: attached.vendorID,
                usbProductID: attached.productID,
                wholeDiskLayoutKnown: wholeDisk))
            return FirstInstallTarget(
                bsdDisk: disk,
                deviceName: attached.name,
                totalBytes: connected?.totalBytes ?? 0,
                usbVendorID: attached.vendorID,
                usbProductID: attached.productID,
                usbProductName: attached.name,
                usbSerial: attached.serial,
                isServiceMode: attached.isServiceMode,
                isDFU: true,
                isShroudedSyncLUN: assessment == .shroudedSyncLUN,
                wholeDiskLayoutKnown: wholeDisk,
                isManualSelection: false)
        }

        let disk: String?
        if let connectedDisk = connected?.bsdDisk, !connectedDisk.isEmpty {
            disk = connectedDisk
        } else {
            disk = attached?.bsdDisks
                .map(DeviceSignature.rootDisk)
                .first(where: { !InstallWizardModel.isSystemDisk($0) })
        }
        guard let disk, !disk.isEmpty else { return nil }

        let match = attachedDevice(forDisk: disk, in: attached)
        let wholeDisk = isWholeDiskLayout(for: disk)
        let assessment = RawDiskSafety.assess(RawDiskFacts(
            usbProductName: match?.name,
            usbVendorID: match?.vendorID,
            usbProductID: match?.productID,
            wholeDiskLayoutKnown: wholeDisk))
        return FirstInstallTarget(
            bsdDisk: disk,
            deviceName: connected?.name ?? match?.name ?? disk,
            totalBytes: connected?.totalBytes ?? 0,
            usbVendorID: match?.vendorID,
            usbProductID: match?.productID,
            usbProductName: match?.name,
            usbSerial: match?.serial,
            isServiceMode: connected?.isServiceMode == true
                || match?.isServiceMode == true,
            isDFU: false,
            isShroudedSyncLUN: assessment == .shroudedSyncLUN,
            wholeDiskLayoutKnown: wholeDisk,
            isManualSelection: false)
    }

    /// An existing folder or another disk of the same name is not our mount.
    public nonisolated static func isMountedVolume(_ url: URL, on disk: String) -> Bool {
        var info = statfs()
        guard statfs(url.path, &info) == 0 else { return false }
        let source = withUnsafeBytes(of: &info.f_mntfromname) {
            String(decoding: $0.prefix { $0 != 0 }, as: UTF8.self)
        }
        let mount = withUnsafeBytes(of: &info.f_mntonname) {
            String(decoding: $0.prefix { $0 != 0 }, as: UTF8.self)
        }
        return mount == url.path && source.hasPrefix("/dev/")
            && DeviceSignature.rootDisk(String(source.dropFirst(5))) == disk
    }

    public static func liveBootstrapWriter() -> BootstrapWriter {
        return { disk, volumeName, boardID, version, bootloader in
            let mountURL = URL(fileURLWithPath: "/Volumes/\(volumeName)",
                               isDirectory: true)
            for _ in 0..<60 {
                if Task.isCancelled { return .failure(CancellationError()) }
                if isMountedVolume(mountURL, on: disk) {
                    do {
                        try DeviceBootstrap.writeBootstrapFiles(
                            at: mountURL, deviceName: volumeName,
                            version: version, bootloader: bootloader,
                            boardID: boardID)
                        return .success(())
                    } catch {
                        return .failure(error)
                    }
                }
                try? await Task.sleep(nanoseconds: 250_000_000)
            }
            return .failure(NSError(
                domain: "DenPod.FirstInstallWizard", code: 1,
                userInfo: [NSLocalizedDescriptionKey:
                    "The volume /Volumes/\(volumeName) did not remount "
                    + "on the selected disk within 15 seconds, so its bootstrap files were "
                    + "not written."]))
        }
    }

    /// The whole-disk layout probe the prepare gate assesses from.
    public static func liveWholeDiskChecker() -> WholeDiskChecker {
        return { isWholeDiskLayout(for: $0) }
    }

    /// The live firmware-part verification, against a release manifest.
    /// A factory (rather than the check named inline) because the check
    /// itself is internal to this module and a public default argument
    /// may not reference it.
    public static func liveFirmwareVerifier() -> FirmwareVerifier {
        return { partURL, manifest in
            guard manifest.imageLength(for: .firmware) > 0,
                  manifest.imageSHA256(for: .firmware).hex != String(repeating: "0", count: 64) else {
                return "This release has no firmware checksum. Download a complete release before setup."
            }
            return FirmwareVerification.verifyFirmwarePart(at: partURL, against: manifest)
        }
    }
}

// DenPod companion app — the version evidence required before a standalone
// bootloader DFU flash. First Install has a separate, verified prepare path;
// this policy is for an already-running device whose firmware must remain
// compatible with the new bootloader.

import DenPodCompanion

enum DFUCompatibilityRefusal: Equatable, Sendable {
    case missingDevice
    case serviceMode
    case bootloaderWithheld
    case missingFirmwareVersion
    case missingBootloaderVersion
    case missingBoard
    case wrongBoard(expected: UInt32, reported: UInt32)
    case firmwareMismatch(expected: DenPodVersion, reported: DenPodVersion)
    case bootloaderNotNewer(release: DenPodVersion, reported: DenPodVersion)

    var message: String {
        switch self {
        case .missingDevice:
            return "Connect the iPod in normal mode first so its firmware and bootloader versions can be reported. No DFU flash is allowed without that evidence."
        case .serviceMode:
            return "Bootloader DFU is unavailable in Service Mode. Reconnect in normal mode and confirm the reported versions first."
        case .bootloaderWithheld:
            return "This release does not offer a hardware-tested bootloader. Do not flash it."
        case .missingFirmwareVersion:
            return "The device has not reported a firmware version. Reconnect and refresh its device report before using DFU."
        case .missingBootloaderVersion:
            return "The device has not reported a bootloader version. DFU is withheld until that evidence is available; use First Install for a new device."
        case .missingBoard:
            return "The device has not reported its board. DFU is withheld until the board and versions can be checked."
        case let .wrongBoard(expected, reported):
            return "This release is for board \(expected), but the device reports board \(reported)."
        case let .firmwareMismatch(expected, reported):
            return "The device reports firmware \(reported.numberText), but this release requires \(expected.numberText). Update and confirm the firmware before changing the bootloader."
        case let .bootloaderNotNewer(release, reported):
            return "The device reports bootloader \(reported.numberText); this release does not offer a newer bootloader (\(release.numberText))."
        }
    }
}

enum DFUCompatibility {
    private static let unknownVersion = DenPodVersion(major: 0, minor: 0, patch: 0)

    /// Nil only when the reported device and the selected release are
    /// compatible. Missing evidence is a refusal, never an unknown that a
    /// caller may treat as permission.
    static func refusal(for device: ConnectedDevice?, release: UpdateManifest) -> DFUCompatibilityRefusal? {
        guard let device else { return .missingDevice }
        guard !device.isServiceMode else { return .serviceMode }
        guard release.offersBootloader else { return .bootloaderWithheld }
        guard device.version != unknownVersion else { return .missingFirmwareVersion }
        guard device.bootloaderVersion != unknownVersion else { return .missingBootloaderVersion }
        guard device.boardID != 0 else { return .missingBoard }
        guard device.boardID == release.boardID else {
            return .wrongBoard(expected: release.boardID, reported: device.boardID)
        }
        guard device.version == release.firmware.version else {
            return .firmwareMismatch(expected: release.firmware.version, reported: device.version)
        }
        guard release.bootloader.version > device.bootloaderVersion else {
            return .bootloaderNotNewer(release: release.bootloader.version,
                                       reported: device.bootloaderVersion)
        }
        return nil
    }
}

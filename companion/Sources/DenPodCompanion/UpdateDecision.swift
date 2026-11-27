// DenPod companion — §7.8's three flows, decided as data.
//
// The person plugs the device in; the app compares what the device reports with
// the release it has and picks one of §7.8's three flows — or none. The decision
// is a value with its own order and its own conditions, so the app does not
// re-derive the difference between "firmware only" and "both" at each call site.
//
// Two rules are load-bearing:
//
//  1. **Only a strictly newer version is an update.** Equal is no work; older is
//     not a downgrade the app performs. A device running a newer build than the
//     feed is not talked back down by a startup check. This is what makes the
//     decision a function of "what changed" rather than "what is available".
//  2. **The joint flow's dangerous moment is named, not assumed.** §7.8:
//
//       "It is why §10 has to require that a bootloader always accepts the
//        previous firmware version."
//
//     The decision therefore carries `UpdateCondition.bootloaderAcceptsPreviousFirmware`
//     with the firmware version the device is running *now* — the one the new
//     bootloader will start between the flash and the install. The condition is
//     data the app must see and honour; it is not a claim this module can verify
//     from a release description. The bootloader-only flow carries it too, because
//     after that flash the device stays in exactly that state with no firmware
//     install to follow — the sentence says "always", not "during the joint flow".
//
// The order is §7.8's own, and the steps are the commands, not the moments:
//
//   firmware only  → installFirmware, restart
//   bootloader only → dfuBootloader                      (no restart, no firmware)
//   both            → dfuBootloader, installFirmware, restart
//
// "The device then starts by itself" between the DFU and the install is a
// behaviour of the device, not a command the app sends; it is why the install step
// is reached only after the bootloader has been flashed successfully. This module
// neither flashes nor waits.

import Foundation

/// What a connected device reports about itself, for §7.8's comparison.
///
/// The board is here because §10.3 refuses a firmware for another board before it
/// is attempted, and a startup check that compared only versions would offer an
/// image the device must then reject. The two versions are §15.6's values; the
/// connected path that reads them is the app shell's business, not this type's.
public struct DeviceUpdateState: Equatable, Sendable {
    public let boardID: UInt32
    public let bootloader: DenPodVersion
    public let firmware: DenPodVersion

    public init(boardID: UInt32, bootloader: DenPodVersion, firmware: DenPodVersion) {
        self.boardID = boardID
        self.bootloader = bootloader
        self.firmware = firmware
    }
}

/// One command in an update flow, named after §7.8's words.
public enum UpdateStep: Equatable, Sendable {
    /// §7.8: "The person puts the device into DFU… flashes the bootloader."
    case dfuBootloader

    /// §7.8: "installs the new image through the normal connected path".
    case installFirmware

    /// §7.8: "sends the restart command" — only where a firmware was installed.
    case restart
}

/// A condition the flow depends on, kept as data rather than asserted.
public enum UpdateCondition: Equatable, Sendable {
    /// §7.8's rule: the new bootloader must accept the firmware that is on the
    /// device now, because between the flash and the firmware install (or for the
    /// life of a bootloader-only update) the device runs that firmware under the
    /// new bootloader.
    ///
    /// The bootloader version is the release's new one; the firmware version is
    /// the **device's current firmware**, not the manifest's — the manifest's
    /// firmware is the one that replaces it. Naming both makes the condition
    /// self-contained: a screen or a log can say "bootloader 2.0.0 must accept
    /// firmware 1.4.0" without reaching back into the release.
    case bootloaderAcceptsPreviousFirmware(bootloader: DenPodVersion,
                                           previousFirmware: DenPodVersion)
}

/// §7.8's vocabulary for the decision, in one place for a screen or a log.
public enum UpdateFlow: String, Equatable, Sendable, CaseIterable {
    case none
    case firmwareOnly
    case bootloaderOnly
    case both
}

/// The steps and conditions of one flow, in order.
public struct UpdateOrder: Equatable, Sendable {
    public let steps: [UpdateStep]
    public let conditions: [UpdateCondition]

    public init(steps: [UpdateStep], conditions: [UpdateCondition]) {
        self.steps = steps
        self.conditions = conditions
    }
}

/// Why a compatible-looking release still cannot be applied to this device.
public enum UpdateRefusal: Error, Equatable, Sendable {
    /// §10.3 step 3: "a firmware for another board is refused, not attempted."
    /// The update check refuses before it offers a flow, so the app never asks a
    /// person to start one.
    case wrongBoard(manifest: UInt32, device: UInt32)
}

/// Which of §7.8's flows applies, with that flow's order and conditions.
public enum UpdateDecision: Equatable, Sendable {
    /// Nothing is newer than what the device reports. A second startup check in a
    /// row must produce this.
    case none

    case firmwareOnly(UpdateOrder)
    case bootloaderOnly(UpdateOrder)
    case both(UpdateOrder)

    /// The release cannot be applied at all, so no flow is offered.
    case refused(UpdateRefusal)

    /// The four-way vocabulary, for a caller that wants one value. A refusal is
    /// not "nothing to do", so it has no flow rather than being flattened to
    /// `.none`.
    public var flow: UpdateFlow? {
        switch self {
        case .none: return UpdateFlow.none
        case .firmwareOnly: return .firmwareOnly
        case .bootloaderOnly: return .bootloaderOnly
        case .both: return .both
        case .refused: return nil
        }
    }

    /// The commands, in §7.8's order.
    public var steps: [UpdateStep] {
        switch self {
        case .none, .refused: return []
        case let .firmwareOnly(order), let .bootloaderOnly(order), let .both(order):
            return order.steps
        }
    }

    /// What the flow depends on. The joint and bootloader-only flows carry §7.8's
    /// previous-firmware rule; firmware-only changes no bootloader, so it carries
    /// none.
    public var conditions: [UpdateCondition] {
        switch self {
        case .none, .refused: return []
        case let .firmwareOnly(order), let .bootloaderOnly(order), let .both(order):
            return order.conditions
        }
    }
}

extension UpdateManifest {
    /// Decide §7.8's flow from the device's current versions and this release.
    ///
    /// The board is checked first: a release for another board is refused, not
    /// compared. Then each artifact is an update only when the release's version
    /// is strictly newer than the device's — see the file header for why equal and
    /// older are no work.
    ///
    /// The joint flow's order is §7.8's: DFU the bootloader, then the firmware
    /// through the connected path, then the restart. Its condition names the
    /// device's current firmware as the version the new bootloader must accept.
    public func decision(for device: DeviceUpdateState) -> UpdateDecision {
        guard device.boardID == boardID else {
            return .refused(.wrongBoard(manifest: boardID, device: device.boardID))
        }

        let firmwareIsNewer = firmware.version > device.firmware
        let bootloaderIsNewer = bootloader.version > device.bootloader

        switch (firmwareIsNewer, bootloaderIsNewer) {
        case (true, true):
            return .both(UpdateOrder(
                steps: [.dfuBootloader, .installFirmware, .restart],
                conditions: [.bootloaderAcceptsPreviousFirmware(
                    bootloader: bootloader.version,
                    previousFirmware: device.firmware)]))

        case (true, false):
            return .firmwareOnly(UpdateOrder(
                steps: [.installFirmware, .restart],
                conditions: []))

        case (false, true):
            return .bootloaderOnly(UpdateOrder(
                steps: [.dfuBootloader],
                conditions: [.bootloaderAcceptsPreviousFirmware(
                    bootloader: bootloader.version,
                    previousFirmware: device.firmware)]))

        case (false, false):
            return .none
        }
    }
}

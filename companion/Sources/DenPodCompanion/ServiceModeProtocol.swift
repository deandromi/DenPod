// DenPod companion — SCSI 0xE0 Service Mode protocol mirroring
// `shared/services/storage/den_msc.{h,c}`.

import Foundation

public struct ServiceModeStatus: Equatable, Sendable {
    public let version: UInt8
    public let isReadOnly: Bool
    public let canUnlock: Bool
    public let unlockedOnce: Bool
    public let refusalCode: UInt16

    public init(
        version: UInt8 = 1,
        isReadOnly: Bool,
        canUnlock: Bool,
        unlockedOnce: Bool,
        refusalCode: UInt16 = 0
    ) {
        self.version = version
        self.isReadOnly = isReadOnly
        self.canUnlock = canUnlock
        self.unlockedOnce = unlockedOnce
        self.refusalCode = refusalCode
    }
}

public enum ServiceModeProtocol {
    public static let productIdentity = "DenPod Service"
    public static let opcode: UInt8 = 0xE0
    public static let signatureBytes: [UInt8] = [0x44, 0x45, 0x4E, 0x50] // "DENP"
    public static let statusResponseLength = 16

    public static let subcommandUnlock: UInt8 = 0x01
    public static let subcommandRelock: UInt8 = 0x02
    public static let subcommandStatus: UInt8 = 0x03

    public static let flagReadOnly: UInt8 = 1 << 0
    public static let flagCanUnlock: UInt8 = 1 << 1
    public static let flagUnlockedOnce: UInt8 = 1 << 2

    public static let unlockCDB: [UInt8] = [
        opcode, 0x44, 0x45, 0x4E, 0x50, subcommandUnlock,
        0x52, 0x57, 0x4F, 0x4B // "RWOK"
    ]

    public static let relockCDB: [UInt8] = [
        opcode, 0x44, 0x45, 0x4E, 0x50, subcommandRelock,
        0x52, 0x4F, 0x4C, 0x4B // "ROLK"
    ]

    public static let statusCDB: [UInt8] = [
        opcode, 0x44, 0x45, 0x4E, 0x50, subcommandStatus,
        0x00, 0x00, 0x00, 0x00
    ]

    public static func decodeStatus(_ data: Data) -> ServiceModeStatus? {
        guard data.count == statusResponseLength else { return nil }
        let bytes = [UInt8](data)
        guard Array(bytes[0..<4]) == signatureBytes else { return nil }
        let version = bytes[4]
        let flags = bytes[5]
        let refusal = UInt16(bytes[6]) | (UInt16(bytes[7]) << 8)
        return ServiceModeStatus(
            version: version,
            isReadOnly: (flags & flagReadOnly) != 0,
            canUnlock: (flags & flagCanUnlock) != 0,
            unlockedOnce: (flags & flagUnlockedOnce) != 0,
            refusalCode: refusal
        )
    }

    public static func encodeStatus(_ status: ServiceModeStatus) -> Data {
        var bytes = [UInt8](repeating: 0, count: statusResponseLength)
        bytes.replaceSubrange(0..<4, with: signatureBytes)
        bytes[4] = status.version
        var flags: UInt8 = 0
        if status.isReadOnly { flags |= flagReadOnly }
        if status.canUnlock { flags |= flagCanUnlock }
        if status.unlockedOnce { flags |= flagUnlockedOnce }
        bytes[5] = flags
        bytes[6] = UInt8(status.refusalCode & 0xFF)
        bytes[7] = UInt8((status.refusalCode >> 8) & 0xFF)
        return Data(bytes)
    }
}

public protocol ServiceModeTransport: Sendable {
    func queryStatus() async throws -> ServiceModeStatus
    func requestWriteUnlock() async throws -> ServiceModeStatus
    func relock() async throws -> ServiceModeStatus
}

public enum ServiceModeError: Error, Equatable, LocalizedError {
    case hardwareConfirmationPending
    case unsupportedInSandbox

    public var errorDescription: String? {
        switch self {
        case .hardwareConfirmationPending:
            return "Press and hold the Centre button on the DenPod to confirm write unlock."
        case .unsupportedInSandbox:
            return "Direct SCSI passthrough requires an attached DenPod over USB."
        }
    }
}

/// Default Service Mode transport reporting read-only hardware-confirm state when
/// no physical SCSI passthrough device handle is bound.
public struct DefaultServiceModeTransport: ServiceModeTransport {
    public init() {}

    public func queryStatus() async throws -> ServiceModeStatus {
        ServiceModeStatus(version: 1,
                          isReadOnly: true,
                          canUnlock: true,
                          unlockedOnce: false,
                          refusalCode: 0)
    }

    public func requestWriteUnlock() async throws -> ServiceModeStatus {
        throw ServiceModeError.hardwareConfirmationPending
    }

    public func relock() async throws -> ServiceModeStatus {
        ServiceModeStatus(version: 1,
                          isReadOnly: true,
                          canUnlock: true,
                          unlockedOnce: false,
                          refusalCode: 0)
    }
}

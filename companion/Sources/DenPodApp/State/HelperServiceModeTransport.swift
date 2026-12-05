// DenPod companion app — real Service Mode SCSI 0xE0 transport calling DenPodHelper.

import Foundation
import DenPodCompanion

public struct HelperServiceModeTransport: ServiceModeTransport {
    private let diskProvider: @MainActor @Sendable () -> String?
    private let helperRunner: (@Sendable ([String]) -> (ok: Bool, stdout: String, error: String?))?

    public init(
        diskProvider: @escaping @MainActor @Sendable () -> String? = { nil },
        helperRunner: (@Sendable ([String]) -> (ok: Bool, stdout: String, error: String?))? = nil
    ) {
        self.diskProvider = diskProvider
        self.helperRunner = helperRunner
    }

    public func queryStatus() async throws -> ServiceModeStatus {
        try await invoke(subcommand: "service-status")
    }

    public func requestWriteUnlock() async throws -> ServiceModeStatus {
        try await invoke(subcommand: "service-unlock")
    }

    public func relock() async throws -> ServiceModeStatus {
        try await invoke(subcommand: "service-relock")
    }

    private func invoke(subcommand: String) async throws -> ServiceModeStatus {
        let disk = await diskProvider()
        guard let disk, !disk.isEmpty else {
            if subcommand == "service-unlock" {
                throw ServiceModeError.hardwareConfirmationPending
            }
            return ServiceModeStatus(version: 1,
                                     isReadOnly: true,
                                     canUnlock: true,
                                     unlockedOnce: false,
                                     refusalCode: 0)
        }

        let outcome: (ok: Bool, stdout: String, error: String?)
        if let helperRunner {
            outcome = await Task.detached(priority: .userInitiated) {
                helperRunner([subcommand, disk])
            }.value
        } else {
            let runnerOutcome = await DenPodHelperRunner.run([subcommand, disk])
            outcome = (
                ok: runnerOutcome.ok,
                stdout: runnerOutcome.stdout,
                error: runnerOutcome.error ?? (runnerOutcome.ok ? nil : runnerOutcome.displayText)
            )
        }

        guard outcome.ok else {
            let message = outcome.error ?? "Service Mode helper command failed"
            if message.localizedCaseInsensitiveContains("hold Centre")
                || message.localizedCaseInsensitiveContains("DATA_PROTECT") {
                throw ServiceModeError.hardwareConfirmationPending
            }
            throw NSError(domain: "DenPodServiceMode", code: 1,
                          userInfo: [NSLocalizedDescriptionKey: message])
        }

        if let decoded = Self.decodeHelperJSON(outcome.stdout) {
            if subcommand == "service-unlock" && decoded.awaitingHardwareConfirm {
                throw ServiceModeError.hardwareConfirmationPending
            }
            return ServiceModeStatus(
                version: decoded.version,
                isReadOnly: decoded.isReadOnly,
                canUnlock: decoded.canUnlock,
                unlockedOnce: decoded.unlockedOnce,
                refusalCode: decoded.refusalCode
            )
        }

        return ServiceModeStatus(version: 1,
                                 isReadOnly: subcommand != "service-unlock",
                                 canUnlock: true,
                                 unlockedOnce: subcommand == "service-unlock",
                                 refusalCode: 0)
    }

    struct HelperStatusJSON: Decodable {
        let version: UInt8
        let isReadOnly: Bool
        let canUnlock: Bool
        let unlockedOnce: Bool
        let refusalCode: UInt16
        let awaitingHardwareConfirm: Bool
    }

    private struct HelperEnvelope: Decodable {
        let ok: Bool
        let stdout: String?
        let error: String?
    }

    static func decodeHelperJSON(_ text: String) -> HelperStatusJSON? {
        guard let data = text.data(using: .utf8) else { return nil }
        if let direct = try? JSONDecoder().decode(HelperStatusJSON.self, from: data) {
            return direct
        }
        if let envelope = try? JSONDecoder().decode(HelperEnvelope.self, from: data),
           let inner = envelope.stdout?.data(using: .utf8),
           let nested = try? JSONDecoder().decode(HelperStatusJSON.self, from: inner) {
            return nested
        }
        return nil
    }
}

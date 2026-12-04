// DenPod companion app — real Service Mode SCSI 0xE0 transport calling DenPodHelper.

import Foundation
import DenPodCompanion

public struct HelperServiceModeTransport: ServiceModeTransport {
    private let diskProvider: @MainActor @Sendable () -> String?
    private let helperRunner: @Sendable ([String]) -> (ok: Bool, stdout: String, error: String?)

    public init(
        diskProvider: @escaping @MainActor @Sendable () -> String? = { nil },
        helperRunner: (@Sendable ([String]) -> (ok: Bool, stdout: String, error: String?))? = nil
    ) {
        self.diskProvider = diskProvider
        self.helperRunner = helperRunner ?? Self.defaultHelperRun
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

        let outcome = await Task.detached(priority: .userInitiated) { [helperRunner] in
            helperRunner([subcommand, disk])
        }.value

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

    private static func defaultHelperRun(_ arguments: [String]) -> (ok: Bool, stdout: String, error: String?) {
        var candidates: [URL] = []
        if let exec = Bundle.main.executableURL {
            candidates.append(exec.deletingLastPathComponent().appendingPathComponent("DenPodHelper"))
        }
        candidates.append(Bundle.main.bundleURL.appendingPathComponent("Contents/Helpers/DenPodHelper"))
        candidates.append(Bundle.main.bundleURL.appendingPathComponent("Contents/MacOS/DenPodHelper"))
        candidates.append(URL(fileURLWithPath: "/usr/local/libexec/DenPodHelper"))

        guard let helper = candidates.first(where: { FileManager.default.isExecutableFile(atPath: $0.path) }) else {
            return (false, "", "DenPodHelper executable not found")
        }

        let proc = Process()
        proc.executableURL = helper
        proc.arguments = arguments
        let outPipe = Pipe()
        let errPipe = Pipe()
        proc.standardOutput = outPipe
        proc.standardError = errPipe

        do {
            try proc.run()
        } catch {
            return (false, "", error.localizedDescription)
        }

        let outText = String(decoding: outPipe.fileHandleForReading.readDataToEndOfFile(), as: UTF8.self)
        let errText = String(decoding: errPipe.fileHandleForReading.readDataToEndOfFile(), as: UTF8.self)
        proc.waitUntilExit()

        if let data = outText.data(using: .utf8),
           let env = try? JSONDecoder().decode(HelperEnvelope.self, from: data) {
            return (env.ok, env.stdout ?? outText, env.error)
        }
        return (proc.terminationStatus == 0, outText, errText.isEmpty ? nil : errText)
    }
}

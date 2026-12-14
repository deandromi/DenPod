// DenPod companion — a narrow, validated wrapper around
// `/usr/sbin/diskutil eject <bsdDisk>`.
//
// Eject is the one unprivileged disk verb the app needs after a sync or
// install (§7.8, §8.7). The command is fixed, the executable is an absolute
// path, and the disk identifier is accepted only when it is exactly
// `disk[0-9]+` — no slices, no options, no shell. The runner is injectable so
// tests exercise every path without touching a real disk, and the system
// runner bounds the child with a timeout so a wedged diskutil cannot hang the
// window.

import Darwin
import Foundation

/// Raw result of one process invocation.
public struct ProcessRunResult: Equatable, Sendable {
    public let exitCode: Int32
    public let stdout: String
    public let stderr: String
    public let timedOut: Bool

    public init(exitCode: Int32, stdout: String = "", stderr: String = "",
                timedOut: Bool = false) {
        self.exitCode = exitCode
        self.stdout = stdout
        self.stderr = stderr
        self.timedOut = timedOut
    }
}

/// The process seam `DeviceEjector` uses. Tests supply a fake that records the
/// command and returns canned output.
public protocol DiskUtilProcessRunning: Sendable {
    func run(executablePath: String,
             arguments: [String],
             timeoutSeconds: TimeInterval) async throws -> ProcessRunResult
}

public enum DeviceEjectorError: Error, Equatable, LocalizedError {
    case invalidDiskIdentifier(String)
    case launchFailed(String)

    public var errorDescription: String? {
        switch self {
        case .invalidDiskIdentifier(let identifier):
            return "invalid disk identifier: \"\(identifier)\""
        case .launchFailed(let detail):
            return "diskutil could not be started: \(detail)"
        }
    }
}

/// The outcome of one eject attempt. A non-zero exit is returned as a result,
/// not thrown, so the caller can show diskutil's own message; only an invalid
/// disk id or a launch failure throws.
public struct DiskEjectResult: Equatable, Sendable {
    public let disk: String
    public let exitCode: Int32
    public let stdout: String
    public let stderr: String
    public let timedOut: Bool

    public init(disk: String, exitCode: Int32, stdout: String = "",
                stderr: String = "", timedOut: Bool = false) {
        self.disk = disk
        self.exitCode = exitCode
        self.stdout = stdout
        self.stderr = stderr
        self.timedOut = timedOut
    }

    public var succeeded: Bool {
        !timedOut && exitCode == 0
    }

    public var displayText: String {
        if succeeded {
            let out = stdout.trimmingCharacters(in: .whitespacesAndNewlines)
            return out.isEmpty ? "Ejected \(disk)." : out
        }
        if timedOut {
            let err = stderr.trimmingCharacters(in: .whitespacesAndNewlines)
            return err.isEmpty
                ? "diskutil timed out while ejecting \(disk)." : err
        }
        let err = stderr.trimmingCharacters(in: .whitespacesAndNewlines)
        if !err.isEmpty { return err }
        let out = stdout.trimmingCharacters(in: .whitespacesAndNewlines)
        if !out.isEmpty { return out }
        return "diskutil exited with status \(exitCode)."
    }
}

/// Runs `/usr/sbin/diskutil eject <bsdDisk>` with a timeout.
public struct DeviceEjector: Sendable {
    public static let diskutilPath = "/usr/sbin/diskutil"
    public static let defaultTimeoutSeconds: TimeInterval = 15

    public let timeoutSeconds: TimeInterval
    private let runner: any DiskUtilProcessRunning

    public init(runner: any DiskUtilProcessRunning = SystemDiskUtilProcessRunner(),
                timeoutSeconds: TimeInterval = DeviceEjector.defaultTimeoutSeconds) {
        self.runner = runner
        self.timeoutSeconds = timeoutSeconds
    }

    /// `disk` followed by one or more ASCII digits, and nothing else.
    public static func isValidDiskIdentifier(_ identifier: String) -> Bool {
        let bytes = Array(identifier.utf8)
        guard bytes.count > 4 else { return false }
        guard bytes[0] == 0x64, bytes[1] == 0x69, bytes[2] == 0x73,
              bytes[3] == 0x6B else { return false }
        for byte in bytes.dropFirst(4) where byte < 0x30 || byte > 0x39 {
            return false
        }
        return true
    }

    /// Run `diskutil eject <bsdDisk>`.
    public func eject(bsdDisk: String) async throws -> DiskEjectResult {
        guard Self.isValidDiskIdentifier(bsdDisk) else {
            throw DeviceEjectorError.invalidDiskIdentifier(bsdDisk)
        }
        let raw: ProcessRunResult
        do {
            raw = try await runner.run(
                executablePath: Self.diskutilPath,
                arguments: ["eject", bsdDisk],
                timeoutSeconds: timeoutSeconds)
        } catch let error as DeviceEjectorError {
            throw error
        } catch {
            throw DeviceEjectorError.launchFailed(error.localizedDescription)
        }
        return DiskEjectResult(disk: bsdDisk,
                               exitCode: raw.exitCode,
                               stdout: raw.stdout,
                               stderr: raw.stderr,
                               timedOut: raw.timedOut)
    }

    public func eject(_ bsdDisk: String) async throws -> DiskEjectResult {
        try await eject(bsdDisk: bsdDisk)
    }
}

/// The real runner. The waiting and pipe reads happen off the caller's
/// executor; a timeout resumes the caller immediately and asks the process to
/// terminate, with a hard SIGKILL fallback if it ignores the signal.
public struct SystemDiskUtilProcessRunner: DiskUtilProcessRunning {
    public init() {}

    private final class ProcessBox: @unchecked Sendable {
        private let lock = NSLock()
        private var process: Process?
        private var terminateWhenSet = false

        func set(_ process: Process) {
            lock.lock()
            self.process = process
            let shouldTerminate = terminateWhenSet
            lock.unlock()
            if shouldTerminate, process.isRunning {
                process.terminate()
            }
        }

        func requestTermination() {
            lock.lock()
            terminateWhenSet = true
            let process = self.process
            lock.unlock()
            if let process, process.isRunning {
                process.terminate()
                let pid = process.processIdentifier
                DispatchQueue.global().asyncAfter(deadline: .now() + 1) {
                    if kill(pid, 0) == 0 {
                        kill(pid, SIGKILL)
                    }
                }
            }
        }
    }

    private final class DataBox: @unchecked Sendable {
        private let lock = NSLock()
        private var data = Data()

        func set(_ data: Data) {
            lock.lock()
            self.data = data
            lock.unlock()
        }

        func get() -> Data {
            lock.lock()
            defer { lock.unlock() }
            return data
        }
    }

    private final class ContinuationBox: @unchecked Sendable {
        private let lock = NSLock()
        private var continuation: CheckedContinuation<Result<ProcessRunResult, Error>, Never>?

        init(_ continuation: CheckedContinuation<Result<ProcessRunResult, Error>, Never>) {
            self.continuation = continuation
        }

        func resumeOnce(_ result: Result<ProcessRunResult, Error>) {
            lock.lock()
            let continuation = self.continuation
            self.continuation = nil
            lock.unlock()
            continuation?.resume(returning: result)
        }
    }

    public func run(executablePath: String,
                    arguments: [String],
                    timeoutSeconds: TimeInterval) async throws -> ProcessRunResult {
        let processBox = ProcessBox()
        let result = await withCheckedContinuation { (
            continuation: CheckedContinuation<Result<ProcessRunResult, Error>, Never>
        ) in
            let box = ContinuationBox(continuation)
            _ = Task.detached(priority: .userInitiated) {
                let outcome = Self.execute(executablePath: executablePath,
                                           arguments: arguments,
                                           processBox: processBox)
                box.resumeOnce(outcome)
            }
            if timeoutSeconds > 0 {
                _ = Task.detached(priority: .utility) {
                    let nanos = UInt64(max(0, timeoutSeconds) * 1_000_000_000)
                    try? await Task.sleep(nanoseconds: nanos)
                    processBox.requestTermination()
                    let description = "diskutil timed out after "
                        + "\(timeoutSeconds)s"
                    box.resumeOnce(.success(ProcessRunResult(
                        exitCode: 124,
                        stdout: "",
                        stderr: description,
                        timedOut: true)))
                }
            }
        }
        switch result {
        case .success(let outcome):
            return outcome
        case .failure(let error):
            throw error
        }
    }

    private static func execute(
        executablePath: String,
        arguments: [String],
        processBox: ProcessBox
    ) -> Result<ProcessRunResult, Error> {
        let process = Process()
        process.executableURL = URL(fileURLWithPath: executablePath)
        process.arguments = arguments
        process.standardInput = FileHandle.nullDevice
        let outPipe = Pipe()
        let errPipe = Pipe()
        process.standardOutput = outPipe
        process.standardError = errPipe

        do {
            try process.run()
        } catch {
            return .failure(DeviceEjectorError.launchFailed(error.localizedDescription))
        }
        processBox.set(process)

        // Drain stdout and stderr concurrently before waiting. Reading one
        // pipe to EOF first deadlocks if the child fills the other pipe's
        // buffer (>64 KiB) and blocks before closing the first pipe.
        let outBox = DataBox()
        let errBox = DataBox()
        let drainGroup = DispatchGroup()
        let drainQueue = DispatchQueue.global(qos: .utility)
        drainGroup.enter()
        drainQueue.async {
            outBox.set(outPipe.fileHandleForReading.readDataToEndOfFile())
            drainGroup.leave()
        }
        drainGroup.enter()
        drainQueue.async {
            errBox.set(errPipe.fileHandleForReading.readDataToEndOfFile())
            drainGroup.leave()
        }
        drainGroup.wait()
        process.waitUntilExit()
        return .success(ProcessRunResult(
            exitCode: process.terminationStatus,
            stdout: String(decoding: outBox.get(), as: UTF8.self),
            stderr: String(decoding: errBox.get(), as: UTF8.self),
            timedOut: false))
    }
}

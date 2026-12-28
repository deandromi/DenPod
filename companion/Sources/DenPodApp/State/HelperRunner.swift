// DenPod companion app — one way to run §7.9's helper, for every page.
//
// The helper is a separate executable that does a fixed, short list of
// privileged commands. Two callers already exist — the update page and the
// Service Mode transport — and before this file each had its own locator, its
// own pipe plumbing and its own decode. That is two answers to "did the helper
// run?", which is exactly the kind of duplicate §3.1.2 keeps out of a lane.
//
// The rules this file holds to:
//
//   * The helper is found at one of four fixed absolute locations. There is no
//     `PATH` lookup: the app must not let the environment choose what runs.
//   * Arguments are always one argv array. The only place a shell is involved is
//     `osascript`, and it receives a command line this file quoted itself
//     (`shellQuote`), with every argument wrapped in single quotes.
//   * Only the subcommands that need root are elevated. `unmount`, `verify`
//     and `eject` do not, so they run directly and do not ask for a password;
//     the helper refuses any subcommand it does not document before it chooses
//     an executable, so an unknown name has nothing to be privileged for.
//   * Elevation, when needed, is one `do shell script … with administrator
//     privileges`. There is no installed privileged daemon and no launchd job;
//     the helper is the thing that is signed, and the app asks macOS to run that
//     one signed binary.

import Darwin
import Foundation

/// §7.9's helper, as the app sees it.
///
/// A namespace, not an instance: every member is a pure function of its inputs,
/// so a caller can decode a helper reply in a test without starting a process.
public enum DenPodHelperRunner {

    /// One helper run, whether it succeeded or not.
    ///
    /// `ok` is the helper's own verdict when it produced a JSON envelope, and
    /// the process status when it did not. `displayText` is the one string a
    /// page shows, with the same precedence the update page has always used:
    /// the named error, then stderr, then stdout, then a neutral fallback.
    public struct Outcome: Sendable, Equatable {
        public let ok: Bool
        public let stdout: String
        public let stderr: String
        public let error: String?
        public let exitCode: Int32?
        public let subcommand: String?
        public let executable: String?
        public let arguments: [String]?

        public init(ok: Bool,
                    stdout: String,
                    stderr: String,
                    error: String?,
                    exitCode: Int32?,
                    subcommand: String? = nil,
                    executable: String? = nil,
                    arguments: [String]? = nil) {
            self.ok = ok
            self.stdout = stdout
            self.stderr = stderr
            self.error = error
            self.exitCode = exitCode
            self.subcommand = subcommand
            self.executable = executable
            self.arguments = arguments
        }

        /// Whether `error` is only the generic exit-status wrapper the helper
        /// stamps on a failed run (`"command exited with status 1"`, and this
        /// runner's own `"DenPodHelper exited with status 1."` fallback) —
        /// carrying no information beyond the streams it arrived with.
        private var isGenericExitStatusError: Bool {
            guard let error, !error.isEmpty else { return false }
            let text = error.trimmingCharacters(in: .whitespacesAndNewlines)
                .lowercased()
            return text.hasPrefix("command exited with status")
                || text.hasPrefix("denpodhelper exited with status")
        }

        public var displayText: String {
            // An explicit, named error wins — unless it is the generic
            // exit-status wrapper and the run's own streams say more, in
            // which case the streams are the diagnostics and the wrapper
            // must not hide them behind "command exited with status 1".
            if let error, !error.isEmpty, !isGenericExitStatusError {
                return error
            }
            let errorText = stderr.trimmingCharacters(in: .whitespacesAndNewlines)
            let output = stdout.trimmingCharacters(in: .whitespacesAndNewlines)
            if !errorText.isEmpty && !output.isEmpty {
                return errorText + "\n" + output
            }
            if !errorText.isEmpty { return errorText }
            if !output.isEmpty { return output }
            if exitCode == 124 {
                return "The command timed out."
            }
            if let error, !error.isEmpty { return error }
            return ok ? "Done." : "The helper failed."
        }
    }

    /// The helper's JSON envelope. Mirrors `HelperResponse` in the helper's own
    /// `main.swift`, declared here because the helper's type is internal to its
    /// module and the app must not import the helper's code into its own binary.
    private struct Reply: Decodable {
        let ok: Bool
        let subcommand: String?
        let executable: String?
        let arguments: [String]?
        let exitCode: Int32?
        let stdout: String?
        let stderr: String?
        let error: String?
    }

    /// `/usr/bin/osascript` — the system's own escalation path, at a fixed path.
    private static let osascriptPath = "/usr/bin/osascript"

    /// The subcommands that write a disk or talk SCSI to it. They are the ones
    /// `DenPodHelper` must run as root; the two read-only `diskutil` verbs are
    /// not, and elevating them would ask for a password for nothing.
    private static let elevatedSubcommands: Set<String> = [
        "raw-image",
        "install-firmware",
        "dfu-flash",
        "prepare-new-device",
        "repair",
        "service-status",
        "service-unlock",
        "service-relock",
        "journal-check",
    ]

    // MARK: - locating the helper

    /// The helper's four accepted homes, in one order.
    ///
    /// The first is "beside the running executable", which is where SwiftPM
    /// puts both products in a debug build and where an app bundle keeps its
    /// main binary's sibling. The middle two are an app bundle's helpers
    /// directory and its MacOS directory, and the last is the system install
    /// path. Nothing else is searched, and a missing helper is a named failure.
    public static func locateHelper() -> URL? {
        var candidates: [URL] = []
        if let executable = Bundle.main.executableURL {
            candidates.append(executable.deletingLastPathComponent()
                .appendingPathComponent("DenPodHelper"))
        }
        candidates.append(Bundle.main.bundleURL
            .appendingPathComponent("Contents/Helpers/DenPodHelper"))
        candidates.append(Bundle.main.bundleURL
            .appendingPathComponent("Contents/MacOS/DenPodHelper"))
        candidates.append(URL(fileURLWithPath: "/usr/local/libexec/DenPodHelper"))

        return candidates.first {
            FileManager.default.isExecutableFile(atPath: $0.path)
        }
    }

    // MARK: - deciding whether to elevate

    /// Whether a subcommand needs administrator rights.
    ///
    /// Only the nine subcommands that write a disk or talk SCSI to it are
    /// elevated. `unmount`, `verify` and `eject` change nothing on disk and
    /// run directly, and a subcommand the helper does not document is not
    /// elevated either: the helper refuses it before choosing an executable,
    /// so there is nothing to privilege and a password prompt would only be
    /// noise.
    public static func requiresElevation(subcommand: String?) -> Bool {
        guard let subcommand else { return false }
        return elevatedSubcommands.contains(subcommand)
    }

    // MARK: - quoting and the AppleScript line

    /// One POSIX shell word: `'` becomes `'\''`, and the rest is wrapped in
    /// single quotes, inside which the shell expands nothing.
    ///
    /// `$`, backticks, `;` and quotes therefore survive as data rather than
    /// syntax — the same property `arguments()` gives the helper's own argv.
    public static func shellQuote(_ argument: String) -> String {
        "'" + argument.replacingOccurrences(of: "'", with: "'\\''") + "'"
    }

    /// The `do shell script` line `osascript` runs, quoted twice for two
    /// parsers: once as shell words, then once as an AppleScript string literal.
    public static func appleScriptCommand(helperPath: String, arguments: [String]) -> String {
        let commandLine = ([helperPath] + arguments)
            .map(shellQuote)
            .joined(separator: " ")
        let escaped = commandLine
            .replacingOccurrences(of: "\\", with: "\\\\")
            .replacingOccurrences(of: "\"", with: "\\\"")
        return "do shell script \"\(escaped)\" with administrator privileges"
    }

    // MARK: - decoding a run

    /// Turns the bytes a helper run produced into one `Outcome`.
    ///
    /// Three shapes arrive here. A helper that ran prints the JSON envelope, and
    /// that envelope wins, `ok` included. When `osascript` elevates a run that
    /// exits non-zero, it wraps that same envelope in an `execution error: {...}`
    /// line on stderr instead; that embedded JSON is unwrapped the same way.
    /// `osascript` reports a dismissed
    /// authorisation dialog on stderr as "User canceled" or error `-128`, and
    /// that is named as a cancellation rather than shown as a raw AppleScript
    /// error. Anything else falls back to the raw streams and the exit status,
    /// so a truncated or unexpected reply is still reported honestly.
    public static func decodeOutcome(outData: Data,
                                     errData: Data,
                                     terminationStatus: Int32) -> Outcome {
        let stdout = String(decoding: outData, as: UTF8.self)
        let stderr = String(decoding: errData, as: UTF8.self)

        if let reply = try? JSONDecoder().decode(Reply.self, from: outData) {
            return Outcome(ok: reply.ok,
                           stdout: reply.stdout ?? stdout,
                           stderr: reply.stderr ?? stderr,
                           error: reply.error,
                           exitCode: reply.exitCode ?? terminationStatus,
                           subcommand: reply.subcommand,
                           executable: reply.executable,
                           arguments: reply.arguments)
        }

        if let start = stderr.firstIndex(of: "{"),
           let end = stderr.lastIndex(of: "}"),
           start < end,
           let reply = try? JSONDecoder().decode(
               Reply.self,
               from: Data(String(stderr[start...end]).utf8)) {
            let replyErrorEmpty = (reply.error ?? "").isEmpty
            let replyStderrEmpty = (reply.stderr ?? "").isEmpty
            let replyStdoutEmpty = (reply.stdout ?? "").isEmpty
            let effectiveStderr: String
            if replyErrorEmpty && replyStderrEmpty && replyStdoutEmpty {
                effectiveStderr = stderr
            } else {
                effectiveStderr = reply.stderr ?? ""
            }
            return Outcome(ok: reply.ok,
                           stdout: reply.stdout ?? "",
                           stderr: effectiveStderr,
                           error: reply.error,
                           exitCode: reply.exitCode ?? terminationStatus,
                           subcommand: reply.subcommand,
                           executable: reply.executable,
                           arguments: reply.arguments)
        }

        let errorText = stderr.trimmingCharacters(in: .whitespacesAndNewlines)
        if errorText.contains("User canceled") || errorText.contains("-128") {
            return Outcome(ok: false,
                           stdout: stdout,
                           stderr: stderr,
                           error: "Administrator authorization was cancelled.",
                           exitCode: terminationStatus)
        }

        let fallbackError: String?
        if terminationStatus == 0 {
            fallbackError = nil
        } else if !errorText.isEmpty {
            fallbackError = errorText
        } else {
            fallbackError = "DenPodHelper exited with status \(terminationStatus)."
        }

        return Outcome(ok: terminationStatus == 0,
                       stdout: stdout,
                       stderr: stderr,
                       error: fallbackError,
                       exitCode: terminationStatus)
    }

    // MARK: - running

    /// The process a run is currently driving, so structured cancellation can
    /// reach it. `requestTermination` before the process exists (or before it
    /// is handed over) is remembered and honoured as soon as it starts.
    private final class ActiveProcessBox: @unchecked Sendable {
        private let lock = NSLock()
        private var process: Process?
        private var terminationRequested = false

        func set(_ process: Process?) {
            lock.lock()
            self.process = process
            lock.unlock()
        }

        func requestTermination() {
            lock.lock()
            terminationRequested = true
            let process = self.process
            lock.unlock()
            if let process, process.isRunning {
                process.terminate()
            }
        }

        /// Consume a termination requested before the process was handed over.
        func takeTerminationRequest() -> Bool {
            lock.lock()
            defer { lock.unlock() }
            let requested = terminationRequested
            terminationRequested = false
            return requested
        }
    }

    /// Runs `DenPodHelper <arguments>` and waits for it.
    ///
    /// The waiting happens on a detached task, because reading a `Pipe` to EOF
    /// blocks and this is called from the app's main actor. Elevation is decided
    /// once, here: a subcommand that needs root goes through `osascript`, and
    /// everything else — including every command when the app already runs as
    /// root — executes the helper directly.
    ///
    /// Cancelling the awaiting task terminates a directly-run (non-elevated)
    /// process at once, via `withTaskCancellationHandler` and the active
    /// process box: a long-running command such as `raw-image` must not keep
    /// reading the disk after the person (or the task) has walked away. An
    /// elevated run goes through `osascript`, whose child this app cannot
    /// signal, so cancellation there is not forced into that process.
    public static func run(_ arguments: [String],
                           elevateIfNeeded: Bool = true,
                           timeoutSeconds: TimeInterval? = nil) async -> Outcome {
        guard let helper = locateHelper() else {
            return Outcome(ok: false,
                           stdout: "",
                           stderr: "",
                           error: "DenPodHelper was not found beside the app.",
                           exitCode: nil)
        }

        let needsAdministrator = elevateIfNeeded
            && requiresElevation(subcommand: arguments.first)
            && geteuid() != 0

        let helperPath = helper.path
        let processBox = ActiveProcessBox()

        if needsAdministrator, let timeoutSeconds {
            return await elevatedRunWithTimeout(timeoutSeconds: timeoutSeconds,
                                                helperPath: helperPath,
                                                arguments: arguments)
        }

        return await withTaskCancellationHandler {
            await Task.detached(priority: .userInitiated) {
                if needsAdministrator {
                    return execute(executablePath: osascriptPath,
                                   arguments: ["-e",
                                               appleScriptCommand(helperPath: helperPath,
                                                                  arguments: arguments)])
                }
                return execute(executablePath: helperPath, arguments: arguments,
                               processBox: processBox,
                               timeoutSeconds: timeoutSeconds)
            }.value
        } onCancel: {
            guard !needsAdministrator else { return }
            processBox.requestTermination()
        }
    }

    /// An elevated run with a hard deadline.
    ///
    /// `osascript`'s privileged child cannot be signalled reliably from the
    /// app, so there is nothing that can guarantee the privileged operation
    /// stops at the deadline. What the app CAN do is terminate the
    /// `osascript` process it spawns (CC9) and say plainly, in the outcome
    /// every caller reads, that the operation may still be running — a bare
    /// exit 124 used to look like an ordinary failure and invite an immediate
    /// retry that overlaps the abandoned operation. The detached work and a
    /// sleeping timer race through a lock-guarded continuation resumed exactly
    /// once by whichever finishes first, so this returns at the deadline
    /// itself. The abandoned work keeps running detached until `osascript`
    /// answers; its late resume is a no-op.
    private static func elevatedRunWithTimeout(timeoutSeconds: TimeInterval,
                                               helperPath: String,
                                               arguments: [String]) async -> Outcome {
        await withCheckedContinuation { (continuation: CheckedContinuation<Outcome, Never>) in
            final class ContinuationBox: @unchecked Sendable {
                private let lock = NSLock()
                private var continuation: CheckedContinuation<Outcome, Never>?

                init(_ continuation: CheckedContinuation<Outcome, Never>) {
                    self.continuation = continuation
                }

                func resumeOnce(_ outcome: Outcome) {
                    lock.lock()
                    let continuation = self.continuation
                    self.continuation = nil
                    lock.unlock()
                    continuation?.resume(returning: outcome)
                }
            }

            let box = ContinuationBox(continuation)
            let processBox = ActiveProcessBox()
            _ = Task.detached(priority: .userInitiated) {
                let outcome = execute(executablePath: osascriptPath,
                                      arguments: ["-e",
                                                  appleScriptCommand(
                                                    helperPath: helperPath,
                                                    arguments: arguments)],
                                      processBox: processBox)
                box.resumeOnce(outcome)
            }
            _ = Task.detached(priority: .userInitiated) {
                let nanoseconds = UInt64(max(0, timeoutSeconds) * 1_000_000_000)
                try? await Task.sleep(nanoseconds: nanoseconds)
                // Best-effort: stop the osascript child this app spawned. The
                // privileged grandchild may survive it, which is exactly what
                // the outcome's message warns about.
                processBox.requestTermination()
                box.resumeOnce(Outcome(
                    ok: false,
                    stdout: "",
                    stderr: "",
                    error: "The elevated command did not respond within \(Int(timeoutSeconds))s and may still be running with administrator privileges; do not retry it or disconnect the device until it finishes.",
                    exitCode: 124))
            }
        }
    }

    /// Reads a pipe to EOF keeping at most 256 KiB of it: the first 128 KiB,
    /// a truncation marker, and the last 128 KiB.
    ///
    /// The rest is still drained, so the child never hangs on a full pipe
    /// buffer, but RAM cannot grow unbounded when a helper (or `osascript`)
    /// talks forever. A stream at or under the cap is returned byte-exact.
    private static func readBoundedData(from handle: FileHandle) -> Data {
        let cap = 256 * 1024
        let headLimit = 128 * 1024
        let tailLimit = 128 * 1024
        var head = Data()
        head.reserveCapacity(headLimit)
        var tail = Data()
        tail.reserveCapacity(tailLimit)
        var total = 0

        do {
            while let chunk = try handle.read(upToCount: 16_384), !chunk.isEmpty {
                total += chunk.count
                if head.count < headLimit {
                    head.append(contentsOf: chunk.prefix(headLimit - head.count))
                }
                if chunk.count >= tailLimit {
                    tail = Data(chunk.suffix(tailLimit))
                } else {
                    tail.append(chunk)
                    if tail.count > tailLimit {
                        tail.removeFirst(tail.count - tailLimit)
                    }
                }
            }
        } catch {
            // A read error ends the stream like EOF: keep what was drained.
        }

        if total <= cap {
            let overlap = max(0, head.count + tail.count - total)
            var result = head
            result.append(contentsOf: tail.dropFirst(overlap))
            return result
        }

        var result = head
        result.append(contentsOf: Data("\n… [truncated] …\n".utf8))
        result.append(contentsOf: tail)
        return result
    }

    /// Starts one process, reads both pipes, and decodes the result.
    ///
    /// Never called on the main actor: a `Pipe` read to EOF blocks the thread.
    ///
    /// When `timeoutSeconds` is set and the pipes do not reach EOF in time,
    /// the process is terminated (SIGTERM), given two seconds, then killed
    /// (SIGKILL), and the run reports the timeout with exit code 124.
    private static func execute(executablePath: String, arguments: [String],
                                processBox: ActiveProcessBox? = nil,
                                timeoutSeconds: TimeInterval? = nil) -> Outcome {
        let process = Process()
        process.executableURL = URL(fileURLWithPath: executablePath)
        process.arguments = arguments

        let outPipe = Pipe()
        let errPipe = Pipe()
        process.standardOutput = outPipe
        process.standardError = errPipe

        do {
            try process.run()
        } catch {
            return Outcome(ok: false,
                           stdout: "",
                           stderr: "",
                           error: "Could not start \(executablePath): \(error.localizedDescription)",
                           exitCode: nil)
        }

        processBox?.set(process)
        if processBox?.takeTerminationRequest() == true, process.isRunning {
            process.terminate()
        }
        defer { processBox?.set(nil) }

        final class DataBox: @unchecked Sendable { var data = Data() }
        let outBox = DataBox()
        let errBox = DataBox()
        let group = DispatchGroup()
        group.enter()
        DispatchQueue.global(qos: .utility).async {
            outBox.data = readBoundedData(from: outPipe.fileHandleForReading)
            group.leave()
        }
        group.enter()
        DispatchQueue.global(qos: .utility).async {
            errBox.data = readBoundedData(from: errPipe.fileHandleForReading)
            group.leave()
        }

        if let timeoutSeconds {
            if group.wait(timeout: .now() + timeoutSeconds) == .timedOut {
                if process.isRunning { process.terminate() }
                if group.wait(timeout: .now() + 2) == .timedOut,
                   process.isRunning {
                    kill(process.processIdentifier, SIGKILL)
                    process.waitUntilExit()
                    _ = group.wait(timeout: .now() + 2)
                }
                return Outcome(
                    ok: false,
                    stdout: String(decoding: outBox.data, as: UTF8.self),
                    stderr: String(decoding: errBox.data, as: UTF8.self),
                    error: "The command timed out after \(Int(timeoutSeconds))s.",
                    exitCode: 124)
            }
        } else {
            group.wait()
        }
        process.waitUntilExit()

        return decodeOutcome(outData: outBox.data,
                             errData: errBox.data,
                             terminationStatus: process.terminationStatus)
    }
}

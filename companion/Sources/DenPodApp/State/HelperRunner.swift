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

        public init(ok: Bool,
                    stdout: String,
                    stderr: String,
                    error: String?,
                    exitCode: Int32?) {
            self.ok = ok
            self.stdout = stdout
            self.stderr = stderr
            self.error = error
            self.exitCode = exitCode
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
            if let error, !error.isEmpty { return error }
            return ok ? "Done." : "The helper failed."
        }
    }

    /// The helper's JSON envelope. Mirrors `HelperResponse` in the helper's own
    /// `main.swift`, declared here because the helper's type is internal to its
    /// module and the app must not import the helper's code into its own binary.
    private struct Reply: Decodable {
        let ok: Bool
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
    /// Only the eight subcommands that write a disk or talk SCSI to it are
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
    /// that envelope wins, `ok` included. `osascript` reports a dismissed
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
                           exitCode: reply.exitCode ?? terminationStatus)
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
    public static func run(_ arguments: [String], elevateIfNeeded: Bool = true) async -> Outcome {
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
        return await withTaskCancellationHandler {
            await Task.detached(priority: .userInitiated) {
                if needsAdministrator {
                    return execute(executablePath: osascriptPath,
                                   arguments: ["-e",
                                               appleScriptCommand(helperPath: helperPath,
                                                                  arguments: arguments)])
                }
                return execute(executablePath: helperPath, arguments: arguments,
                               processBox: processBox)
            }.value
        } onCancel: {
            guard !needsAdministrator else { return }
            processBox.requestTermination()
        }
    }

    /// Starts one process, reads both pipes, and decodes the result.
    ///
    /// Never called on the main actor: a `Pipe` read to EOF blocks the thread.
    private static func execute(executablePath: String, arguments: [String],
                                processBox: ActiveProcessBox? = nil) -> Outcome {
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
            outBox.data = outPipe.fileHandleForReading.readDataToEndOfFile()
            group.leave()
        }
        group.enter()
        DispatchQueue.global(qos: .utility).async {
            errBox.data = errPipe.fileHandleForReading.readDataToEndOfFile()
            group.leave()
        }
        group.wait()
        process.waitUntilExit()

        return decodeOutcome(outData: outBox.data,
                             errData: errBox.data,
                             terminationStatus: process.terminationStatus)
    }
}

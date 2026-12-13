// DenPod companion app — pausing macOS's Apple Device Manager while DFU runs.
//
// `AMPDevicesAgent` and its siblings claim a DFU iPod the moment it appears
// on USB, and a held device cannot be opened by `mks5lboot`. The DFU wizard
// therefore SIGSTOPs the current user's helpers for the length of a flash
// and SIGCONTs every one it stopped when the session ends. The pause is
// lease-counted, swept for helpers spawned mid-session, and torn down on
// termination, so closing the wizard never leaves a daemon frozen.

import AppKit
import Darwin
import Foundation
import os

/// The process operations the guard needs, so tests can drive it with a
/// recording double instead of signalling real daemons.
public protocol AppleDeviceManagerProcessControlling: Sendable {
    func lookupUserPIDs(named processName: String) -> [pid_t]
    func isStopped(pid: pid_t) -> Bool
    func sendSignal(_ signal: Int32, to pid: pid_t) -> Bool
}

/// The live controller: `pgrep`/`ps` at their fixed absolute paths, and
/// `kill(2)` for the signals themselves. Both pipes are drained on
/// background queues, so a verbose child can never deadlock on a full pipe.
public struct LiveAppleDeviceManagerProcessController: AppleDeviceManagerProcessControlling {

    public init() {}

    public func lookupUserPIDs(named processName: String) -> [pid_t] {
        let (stdout, _, status) = runCapturingOutput(
            executablePath: "/usr/bin/pgrep",
            arguments: ["-u", "\(geteuid())", "-x", processName])
        guard status == 0 else { return [] }
        var seen = Set<pid_t>()
        return stdout
            .components(separatedBy: .newlines)
            .compactMap { Int32($0.trimmingCharacters(in: .whitespaces)) }
            .filter { pid in
                guard pid > 0 else { return false }
                return seen.insert(pid).inserted
            }
    }

    public func isStopped(pid: pid_t) -> Bool {
        let (stdout, _, status) = runCapturingOutput(
            executablePath: "/bin/ps",
            arguments: ["-o", "state=", "-p", "\(pid)"])
        return status == 0
            && stdout.trimmingCharacters(in: .whitespacesAndNewlines).hasPrefix("T")
    }

    public func sendSignal(_ signal: Int32, to pid: pid_t) -> Bool {
        Darwin.kill(pid, signal) == 0
    }

    private final class DataBox: @unchecked Sendable {
        var data = Data()
    }

    /// Runs one fixed-path tool and captures both streams. Never called on
    /// the main actor by the guard's callers: reading a pipe to EOF blocks.
    private func runCapturingOutput(executablePath: String,
                                    arguments: [String]) -> (stdout: String, stderr: String, terminationStatus: Int32) {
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
            return ("", "", 1)
        }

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

        return (String(decoding: outBox.data, as: UTF8.self),
                String(decoding: errBox.data, as: UTF8.self),
                process.terminationStatus)
    }
}

/// Lease-counted SIGSTOP/SIGCONT over the user's Apple Device Manager
/// helpers. Every PID it stops is recorded under the lock, and every path
/// out — last release, `forceResumeAll()`, termination, `atexit`, `deinit`
/// — sends SIGCONT to exactly those PIDs, outside the lock.
public final class AppleDeviceManagerGuard: @unchecked Sendable {

    public static let targetProcessNames: [String] = [
        "AMPDeviceDiscoveryAgent",
        "AMPDevicesAgent",
        "com.apple.amp.devicesui",
        "MobileDeviceUpdater",
        "AppleMobileDeviceHelper",
        "iTunesHelper",
    ]

    public static let shared = AppleDeviceManagerGuard()

    /// What one pause currently holds: whether any lease is active, how
    /// many processes are stopped, and their sorted unique names.
    public struct PauseSnapshot: Equatable, Sendable {
        public let isActive: Bool
        public let pausedCount: Int
        public let pausedProcessNames: [String]

        public init(isActive: Bool, pausedCount: Int, pausedProcessNames: [String]) {
            self.isActive = isActive
            self.pausedCount = pausedCount
            self.pausedProcessNames = pausedProcessNames
        }

        public static let inactive = PauseSnapshot(isActive: false, pausedCount: 0, pausedProcessNames: [])
    }

    private struct State: Sendable {
        var activeLeases = 0
        var pausedPIDs: [pid_t: String] = [:]
    }

    private static let atexitHookRegistered = OSAllocatedUnfairLock(initialState: false)

    private let stateLock = OSAllocatedUnfairLock(initialState: State())
    private let controller: any AppleDeviceManagerProcessControlling
    private var lifecycleObserver: NSObjectProtocol?

    public init(controller: any AppleDeviceManagerProcessControlling = LiveAppleDeviceManagerProcessController(),
                registerLifecycleHooks: Bool = true) {
        self.controller = controller

        guard registerLifecycleHooks else { return }

        lifecycleObserver = NotificationCenter.default.addObserver(
            forName: NSApplication.willTerminateNotification,
            object: nil,
            queue: nil
        ) { [weak self] _ in
            self?.forceResumeAll()
        }

        let isFirstHook = Self.atexitHookRegistered.withLock { registered -> Bool in
            if registered { return false }
            registered = true
            return true
        }
        if isFirstHook {
            _ = atexit {
                AppleDeviceManagerGuard.shared.forceResumeAll()
            }
        }
    }

    deinit {
        if let lifecycleObserver {
            NotificationCenter.default.removeObserver(lifecycleObserver)
        }
        forceResumeAll()
    }

    public var snapshot: PauseSnapshot {
        stateLock.withLock { Self.makeSnapshot($0) }
    }

    /// Takes one lease and stops every running helper that is not already
    /// stopped. The lock is never held across a subprocess call: tracked
    /// PIDs are read under the lock, the lookup/stop work happens outside
    /// it, and the merge back in resumes anything newly stopped if the
    /// last lease was released while the sweep was running.
    @discardableResult
    public func acquirePause() -> PauseSnapshot {
        stateLock.withLock { $0.activeLeases += 1 }
        return pauseNewlyFoundProcesses()
    }

    /// Stops helpers spawned since the pause began (an XPC-spawned
    /// `AMPDevicesAgent` mid-DFU, for instance). A no-op unless a lease is
    /// active.
    @discardableResult
    public func sweepAndPauseAdditional() -> PauseSnapshot {
        let leases = stateLock.withLock { $0.activeLeases }
        guard leases > 0 else { return snapshot }
        return pauseNewlyFoundProcesses()
    }

    /// Drops one lease. The last release resumes every stopped PID.
    @discardableResult
    public func releasePause() -> PauseSnapshot {
        let removedPIDs = stateLock.withLock { state -> [pid_t] in
            state.activeLeases = max(0, state.activeLeases - 1)
            guard state.activeLeases == 0 else { return [] }
            let pids = Array(state.pausedPIDs.keys)
            state.pausedPIDs.removeAll()
            return pids
        }
        for pid in removedPIDs {
            _ = controller.sendSignal(SIGCONT, to: pid)
        }
        return snapshot
    }

    /// Resumes everything, lease count included, whatever the callers
    /// still hold. Termination and `atexit` land here.
    public func forceResumeAll() {
        let removedPIDs = stateLock.withLock { state -> [pid_t] in
            state.activeLeases = 0
            let pids = Array(state.pausedPIDs.keys)
            state.pausedPIDs.removeAll()
            return pids
        }
        for pid in removedPIDs {
            _ = controller.sendSignal(SIGCONT, to: pid)
        }
    }

    // MARK: - pausing

    private func pauseNewlyFoundProcesses() -> PauseSnapshot {
        let alreadyPaused = stateLock.withLock { Set($0.pausedPIDs.keys) }

        var newlyPaused: [pid_t: String] = [:]
        for name in Self.targetProcessNames {
            for pid in controller.lookupUserPIDs(named: name) {
                if alreadyPaused.contains(pid) || newlyPaused[pid] != nil { continue }
                if controller.isStopped(pid: pid) { continue }
                if controller.sendSignal(SIGSTOP, to: pid) {
                    newlyPaused[pid] = name
                }
            }
        }
        guard !newlyPaused.isEmpty else { return snapshot }

        let newlyPausedPIDs = newlyPaused
        let merged = stateLock.withLock { state -> (snapshot: PauseSnapshot, resumeImmediately: [pid_t]) in
            if state.activeLeases == 0 {
                // Every lease was released while the sweep ran: these PIDs
                // were stopped but must not be stored, or nothing would
                // ever resume them.
                return (Self.makeSnapshot(state), Array(newlyPausedPIDs.keys))
            }
            for (pid, name) in newlyPausedPIDs where state.pausedPIDs[pid] == nil {
                state.pausedPIDs[pid] = name
            }
            return (Self.makeSnapshot(state), [])
        }

        for pid in merged.resumeImmediately {
            _ = controller.sendSignal(SIGCONT, to: pid)
        }
        return merged.snapshot
    }

    private static func makeSnapshot(_ state: State) -> PauseSnapshot {
        PauseSnapshot(
            isActive: state.activeLeases > 0,
            pausedCount: state.pausedPIDs.count,
            pausedProcessNames: Array(Set(state.pausedPIDs.values)).sorted())
    }
}

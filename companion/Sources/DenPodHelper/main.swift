// DenPod helper — §7.9's command line.
//
// This file is the only place the allowlist is turned into a running process. It
// parses a fixed subcommand, builds a `PrivilegedCommand`, and executes the
// argument vector that `arguments()` returns. It never builds a shell string, so
// the values it prints and the values it runs are the same array.
//
// Output is one JSON object on stdout, whether the command ran or was refused:
//
//   {"ok":true,"subcommand":"unmount","executable":"/usr/sbin/diskutil",
//    "arguments":["unmountDisk","/dev/disk7"],"exitCode":0,
//    "stdout":"...","stderr":""}
//
// A refusal has `ok:false` and an `error` string, and never an `executable` that
// was run. Exit codes follow sysexits: 64 for usage and validation, 69 when the
// fixed executable is not installed, 70 when it cannot be started, and 1 when the
// command itself fails.
//
// Usage:
//   DenPodHelper unmount   <disk>
//   DenPodHelper verify    <slice>
//   DenPodHelper repair    <slice>
//   DenPodHelper journal-check <slice>
//   DenPodHelper raw-image <disk> <destination.img>
//   DenPodHelper dfu-flash <bootloader.dfu|.bin|.img>
//   DenPodHelper install-firmware <disk> <part.img|part.part> <seekSectors>
//   DenPodHelper prepare-new-device <disk> <volumeName> (<backupSha256> <backupPath> | --no-backup)

import Darwin
import Foundation

/// One result, encoded as one line of JSON.
///
/// `arguments` is the argv without the executable, because `executable` is
/// already a field; together they are exactly what ran.
struct HelperResponse: Codable {
    let ok: Bool
    let subcommand: String
    let executable: String?
    let arguments: [String]?
    let exitCode: Int32?
    let stdout: String?
    let stderr: String?
    let error: String?
}

/// The child currently running under a captured run, so a SIGTERM meant
/// for the helper reaches it too. The app cancels by terminating the
/// helper; without this, the helper dies instantly and leaves its
/// `diskutil`/`fsck_hfs` grandchild running against the disk, orphaned.
/// One child runs at a time (every run here is synchronous), so one PID
/// in an `NSLock`-guarded box is the whole registry.
final class ActiveChildBox: @unchecked Sendable {
    private let lock = NSLock()
    private var pid: pid_t = 0

    func set(_ newPid: pid_t) {
        lock.lock()
        pid = newPid
        lock.unlock()
    }

    func clear(_ finishedPid: pid_t) {
        lock.lock()
        if pid == finishedPid { pid = 0 }
        lock.unlock()
    }

    var currentPid: pid_t {
        lock.lock()
        defer { lock.unlock() }
        return pid
    }
}

let activeChildBox = ActiveChildBox()

final class SIGTERMForwarderBox: @unchecked Sendable {
    let lock = NSLock()
    var installed = false
    var source: DispatchSourceSignal?
    private var terminationRequested = false

    func requestTermination() {
        lock.lock()
        terminationRequested = true
        lock.unlock()
    }

    var isTerminationRequested: Bool {
        lock.lock()
        defer { lock.unlock() }
        return terminationRequested
    }
}

let sigtermForwarderBox = SIGTERMForwarderBox()

/// Install the SIGTERM forwarder once: a cancelled helper kills its
/// running child (SIGTERM, then SIGKILL after a brief grace) and exits
/// 143, instead of orphaning it. `SIG_IGN` first, so the dispatch source
/// — not the default disposition — owns the signal.
func installSIGTERMForwarder() {
    sigtermForwarderBox.lock.lock()
    defer { sigtermForwarderBox.lock.unlock() }
    guard !sigtermForwarderBox.installed else { return }
    sigtermForwarderBox.installed = true
    signal(SIGTERM, SIG_IGN)
    let source = DispatchSource.makeSignalSource(signal: SIGTERM,
                                                 queue: .global(qos: .utility))
    source.setEventHandler {
        // Do not exit from the signal handler: top-level and function defers
        // must run for relock, helper resume and atomic-file cleanup.
        sigtermForwarderBox.requestTermination()
        let pid = activeChildBox.currentPid
        if pid > 0 {
            _ = kill(pid, SIGTERM)
            _ = usleep(500_000)
            _ = kill(pid, SIGKILL)
        }
    }
    source.resume()
    sigtermForwarderBox.source = source
}

/// Run one fixed executable with one fixed argv, capturing both streams
/// through bounded drainers, under a wall-clock timeout.
///
/// The child is registered as the active child (for the SIGTERM
/// forwarder), its exit is awaited on a semaphore for at most
/// `timeoutSeconds` (180 s by default); on overrun it is sent SIGTERM,
/// given 2 s, then SIGKILLed, and the run reports status 124 with the
/// timeout appended to stderr — a hung `diskutil` is a reported failure,
/// never a helper that waits forever. A process that cannot start is
/// status 70 with the refusal in stderr, as the generic path always had.
///
/// Declared here, above the top-level command flow: below the flow's
/// unconditional `exit(...)` the compiler rightly calls a declaration
/// unreachable, and this helper is deliberately warning-free.
func runProcessCaptured(executable: String, arguments: [String],
                        timeoutSeconds: TimeInterval = 180) -> CapturedRun {
    installSIGTERMForwarder()
    if sigtermForwarderBox.isTerminationRequested {
        return CapturedRun(status: 143, stdout: "",
                           stderr: "Terminated before the next privileged step could start.\n")
    }

    let process = Process()
    process.executableURL = URL(fileURLWithPath: executable)
    process.arguments = arguments

    let stdoutPipe = Pipe()
    let stderrPipe = Pipe()
    process.standardOutput = stdoutPipe
    process.standardError = stderrPipe

    let exited = DispatchSemaphore(value: 0)
    process.terminationHandler = { _ in exited.signal() }

    do {
        try process.run()
    } catch {
        return CapturedRun(status: 70, stdout: "",
                           stderr: "could not start \(executable): \(error)")
    }

    let pid = process.processIdentifier
    activeChildBox.set(pid)
    defer { activeChildBox.clear(pid) }

    let outBox = CapturedPipeBox()
    let errBox = CapturedPipeBox()
    let pipeGroup = DispatchGroup()
    pipeGroup.enter()
    DispatchQueue.global(qos: .utility).async {
        outBox.data = BoundedPipeCapture(
            handle: stdoutPipe.fileHandleForReading).drain()
        pipeGroup.leave()
    }
    pipeGroup.enter()
    DispatchQueue.global(qos: .utility).async {
        errBox.data = BoundedPipeCapture(
            handle: stderrPipe.fileHandleForReading).drain()
        pipeGroup.leave()
    }

    var timedOut = false
    if exited.wait(timeout: .now() + timeoutSeconds) != .success {
        timedOut = true
        _ = kill(pid, SIGTERM)
        if exited.wait(timeout: .now() + 2) != .success {
            _ = kill(pid, SIGKILL)
            _ = exited.wait(timeout: .now() + 2)
        }
    }
    pipeGroup.wait()

    var stderrText = String(decoding: errBox.data, as: UTF8.self)
    if timedOut {
        if !stderrText.isEmpty, !stderrText.hasSuffix("\n") {
            stderrText += "\n"
        }
        stderrText += "Timed out after \(Int(timeoutSeconds))s.\n"
    }
    if sigtermForwarderBox.isTerminationRequested {
        if !stderrText.isEmpty, !stderrText.hasSuffix("\n") {
            stderrText += "\n"
        }
        stderrText += "Terminated cooperatively; cleanup handlers may now run.\n"
    }
    let status = sigtermForwarderBox.isTerminationRequested
        ? 143
        : (timedOut ? 124 : process.terminationStatus)
    return CapturedRun(
        status: status,
        stdout: String(decoding: outBox.data, as: UTF8.self),
        stderr: stderrText)
}

let usage = """
usage: DenPodHelper <command> [arguments]
  unmount   <disk>                     diskutil unmountDisk /dev/<disk>
  verify    <slice|disk>               diskutil verifyVolume /dev/<slice|disk>
  repair    <slice|disk>               diskutil repairVolume /dev/<slice|disk>
  journal-check <slice|disk>           /sbin/fsck_hfs -q /dev/r<slice|disk>
  raw-image <disk> <destination.img>   dd if=/dev/r<disk> of=<destination.img>
  eject     <disk>                     diskutil eject /dev/<disk>
  dfu-flash <image>                    mks5lboot --bl-inst <image.ipod>, or
                                       dfu-util -a 0 -D <image.dfu|.bin|.img>
  install-firmware <disk> <part.img|part.part> <seekSectors>
                                       dd if=<image> of=/dev/r<disk> bs=512
                                       seek=<seekSectors> conv=sync
  service-status <disk>                SCSI 0xE0 status query on DenPod disk
  service-unlock <disk>                SCSI 0xE0 write-unlock on DenPod disk
  service-relock <disk>                SCSI 0xE0 relock read-only on DenPod disk
  prepare-new-device <disk> <volumeName> (<backupSha256> <backupPath> | --no-backup)
                                       diskutil partitionDisk /dev/<disk> MBR
                                       DENBOOT 135M DENSTATE 68M JHFS+ <volumeName>
"""

func emit(_ response: HelperResponse) {
    let encoder = JSONEncoder()
    encoder.outputFormatting = [.sortedKeys, .withoutEscapingSlashes]
    guard let data = try? encoder.encode(response),
          let line = String(data: data, encoding: .utf8) else {
        print(#"{"error":"unable to encode response","ok":false}"#)
        return
    }
    print(line)
}

func fail(_ message: String, subcommand: String, code: Int32) -> Never {
    emit(HelperResponse(ok: false,
                        subcommand: subcommand,
                        executable: nil,
                        arguments: nil,
                        exitCode: nil,
                        stdout: nil,
                        stderr: nil,
                        error: message))
    exit(code)
}

// MARK: - parse

let rawArguments = Array(CommandLine.arguments.dropFirst())

guard let subcommand = rawArguments.first else {
    fail("missing command\n\(usage)", subcommand: "", code: 64)
}

let operands = Array(rawArguments.dropFirst())

let command: PrivilegedCommand
switch subcommand {
case "unmount":
    guard operands.count == 1 else {
        fail("usage: DenPodHelper unmount <disk>", subcommand: subcommand, code: 64)
    }
    command = .unmountDisk(bsdDisk: operands[0])

case "eject":
    guard operands.count == 1 else {
        fail("usage: DenPodHelper eject <disk>", subcommand: subcommand, code: 64)
    }
    command = .ejectDisk(bsdDisk: operands[0])

case "verify":
    guard operands.count == 1 else {
        fail("usage: DenPodHelper verify <slice>", subcommand: subcommand, code: 64)
    }
    command = .verifyVolume(bsdSlice: operands[0])

case "repair":
    guard operands.count == 1 else {
        fail("usage: DenPodHelper repair <slice>", subcommand: subcommand, code: 64)
    }
    command = .repairVolume(bsdSlice: operands[0])

case "journal-check":
    guard operands.count == 1 else {
        fail("usage: DenPodHelper journal-check <slice>", subcommand: subcommand, code: 64)
    }
    command = .journalCheck(bsdSlice: operands[0])

case "raw-image":
    guard operands.count == 2 else {
        fail("usage: DenPodHelper raw-image <disk> <destination.img>", subcommand: subcommand, code: 64)
    }
    command = .rawImageDisk(bsdDisk: operands[0], destinationPath: operands[1])

case "dfu-flash":
    guard operands.count == 1 else {
        fail("usage: DenPodHelper dfu-flash <bootloader.ipod|.dfu|.bin|.img>", subcommand: subcommand, code: 64)
    }
    command = .dfuFlashBootloader(imagePath: operands[0])

case "install-firmware":
    guard operands.count == 3 else {
        fail("usage: DenPodHelper install-firmware <disk> <part.img|part.part> <seekSectors>",
             subcommand: subcommand, code: 64)
    }
    // Decimal only. A sector number is not a shell expression and `0x4000` is
    // not accepted here, because the helper parses exactly one spelling.
    guard let seekSectors = UInt64(operands[2]) else {
        fail("seekSectors must be a decimal sector number: \(operands[2])",
             subcommand: subcommand, code: 64)
    }
    command = .installFirmwarePartition(bsdDisk: operands[0],
                                        partImagePath: operands[1],
                                        seekSectors: seekSectors)

case "service-status":
    guard operands.count == 1 else {
        fail("usage: DenPodHelper service-status <disk>", subcommand: subcommand, code: 64)
    }
    command = .serviceStatus(bsdDisk: operands[0])

case "service-unlock":
    guard operands.count == 1 else {
        fail("usage: DenPodHelper service-unlock <disk>", subcommand: subcommand, code: 64)
    }
    command = .serviceUnlock(bsdDisk: operands[0])

case "service-relock":
    guard operands.count == 1 else {
        fail("usage: DenPodHelper service-relock <disk>", subcommand: subcommand, code: 64)
    }
    command = .serviceRelock(bsdDisk: operands[0])

case "prepare-new-device":
    if operands.count == 4 {
        command = .prepareNewDevice(bsdDisk: operands[0],
                                    volumeName: operands[1],
                                    verifiedBackupSHA256: operands[2],
                                    verifiedBackupPath: operands[3])
    } else if operands.count == 3 && operands[2] == "--no-backup" {
        command = .prepareNewDeviceWithoutBackup(bsdDisk: operands[0],
                                                 volumeName: operands[1])
    } else {
        fail("usage: DenPodHelper prepare-new-device <disk> <volumeName> (<backupSha256> <backupPath> | --no-backup)",
             subcommand: subcommand, code: 64)
    }

default:
    fail("unknown command: \(subcommand)\n\(usage)", subcommand: subcommand, code: 64)
}

// MARK: - validate

switch command {
case .serviceStatus, .serviceUnlock, .serviceRelock:
    do {
        let target = try command.validatedServiceTarget()
        // Prove from IORegistry, before touching the disk, that this BSD
        // disk is a DenPod in Service Mode — never a Sync Mode LUN or an
        // arbitrary external drive.
        try SCSIPassthrough.verifyServiceModeTarget(bsdDisk: target.bsdDisk)
        if target.action != .status {
            let unmount = runDiskutil(["unmountDisk", "/dev/\(target.bsdDisk)"])
            guard unmount.exitCode == 0 else {
                fail("Close files on the iPod before repair. " + unmount.stderr,
                     subcommand: subcommand, code: 1)
            }
        }
        let payload = try SCSIPassthrough.execute(bsdDisk: target.bsdDisk,
                                                  action: target.action)
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.sortedKeys]
        let payloadData = try encoder.encode(payload)
        let payloadJSON = String(decoding: payloadData, as: UTF8.self)
        emit(HelperResponse(ok: true,
                            subcommand: subcommand,
                            executable: "IOKit.service",
                            arguments: [target.action.rawValue, target.bsdDisk],
                            exitCode: 0,
                            stdout: payloadJSON,
                            stderr: "",
                            error: nil))
        exit(0)
    } catch let error as PrivilegedCommandError {
        fail(error.localizedDescription, subcommand: subcommand, code: 64)
    } catch {
        fail(error.localizedDescription, subcommand: subcommand, code: 1)
    }
default:
    break
}

let argv: [String]
do {
    argv = try command.arguments()
} catch {
    // `LocalizedError.errorDescription` is the sentence the app shows; the enum's
    // `String(describing:)` spelling is for the log, not for a person.
    fail(error.localizedDescription, subcommand: subcommand, code: 64)
}

let executable = argv[0]
let arguments = Array(argv.dropFirst())

if case .dfuFlashBootloader = command,
   !PrivilegedCommand.isTrustedRootExecutable(atPath: executable) {
    fail("refusing untrusted DFU executable: \(executable). Root DFU tools must be regular root-owned files, not group/other writable, beneath equally trusted directories",
         subcommand: subcommand, code: 69)
}

guard FileManager.default.isExecutableFile(atPath: executable) else {
    fail("required executable is not installed: \(executable)",
         subcommand: subcommand, code: 69)
}

// A shrouded sync-mode LUN must never receive a partition table or raw
// sectors at physical offsets (§9.2): refuse by name before anything runs.
switch command {
case .prepareNewDevice(let disk, _, _, _),
     .prepareNewDeviceWithoutBackup(let disk, _),
     .installFirmwarePartition(let disk, _, _):
    if let refusal = ShroudedLUNGuard.refusal(forBSDDisk: disk) {
        fail(refusal, subcommand: subcommand, code: 64)
    }
default:
    break
}

// MARK: - run

switch command {
case .installFirmwarePartition(let disk, let partPath, let seek):
    // `arguments()` and the shrouded-LUN guard above have already vetted this
    // write. Unmount, then write in-process — aligned, MBR-checked and
    // read-back verified — instead of a blind `dd` that cannot tell a
    // records-origin image from a partition-origin one. The honest
    // `executable` is therefore this helper's own write, not the `dd`
    // vector `arguments()` documents for the allowlist.
    let unmount = runDiskutil(["unmountDisk", "/dev/\(disk)"])
    guard unmount.exitCode == 0 else {
        fail("Could not unmount the iPod. No firmware was written. " + unmount.stderr,
             subcommand: subcommand, code: 1)
    }
    do {
        let proof = try FirmwareImageWriter.writeAlignedAndVerify(
            partPath: partPath,
            targetPath: "/dev/r\(disk)",
            seekSectors: seek)
        emit(HelperResponse(ok: true,
                            subcommand: subcommand,
                            executable: "DenPodHelper.installFirmware",
                            arguments: arguments,
                            exitCode: 0,
                            stdout: proof,
                            stderr: "",
                            error: nil))
        exit(0)
    } catch {
        fail(error.localizedDescription, subcommand: subcommand, code: 1)
    }

case .rawImageDisk(let disk, let destinationPath):
    // `arguments()` above has already vetted the disk and the `.img`
    // destination (the `dd` vector it documents is the allowlist spelling
    // tests and callers rely on); the run streams the raw device
    // in-process instead — free-space-checked, hashed while writing and
    // read back before success is reported. No shrouded-LUN guard here:
    // a raw read cannot corrupt an offset, and the Sync/Service split is
    // the UI's and the card's to decide.
    let unmount = runDiskutil(["unmountDisk", "force", "/dev/\(disk)"],
                              timeoutSeconds: 30)
    var unmountWarning = ""
    if unmount.exitCode != 0 {
        unmountWarning = "warning: diskutil unmountDisk force /dev/\(disk) "
            + "exited \(unmount.exitCode): "
            + unmount.stderr.trimmingCharacters(in: .whitespacesAndNewlines)
            + "\n"
    }
    do {
        let result = try RawImageCapturer.capture(
            sourcePath: "/dev/r\(disk)",
            destinationPath: destinationPath)
        emit(HelperResponse(ok: true,
                            subcommand: subcommand,
                            executable: "DenPodHelper.rawImage",
                            arguments: arguments,
                            exitCode: 0,
                            stdout: "bytes=\(result.bytes)\n"
                                + "sha256=\(result.sha256)\nverified=true\n",
                            stderr: unmountWarning,
                            error: nil))
        exit(0)
    } catch {
        fail(unmountWarning + error.localizedDescription, subcommand: subcommand, code: 1)
    }

case .repairVolume(let slice):
    let result = runRepairFlow(slice: slice)
    emit(HelperResponse(ok: result.exitCode == 0,
                        subcommand: subcommand,
                        executable: result.executable,
                        arguments: result.arguments,
                        exitCode: result.exitCode,
                        stdout: result.stdout,
                        stderr: result.stderr,
                        error: result.exitCode == 0
                            ? nil
                            : "command exited with status \(result.exitCode)"))
    exit(result.exitCode)

case .ejectDisk(let disk):
    var result = runProcessCaptured(executable: executable, arguments: arguments,
                                    timeoutSeconds: 30)
    if result.status != 0 {
        // A busy volume refuses a plain eject; force-unmount it and retry
        // the eject once in the same run, rather than reporting failure.
        let force = runDiskutil(["unmountDisk", "force", "/dev/\(disk)"],
                                timeoutSeconds: 30)
        result.stdout += force.stdout
        result.stderr += force.stderr
        let retry = runProcessCaptured(
            executable: PrivilegedCommand.diskutilPath,
            arguments: ["eject", "/dev/\(disk)"],
            timeoutSeconds: 30)
        result.stdout += retry.stdout
        result.stderr += retry.stderr
        result.status = retry.status
    }
    emit(HelperResponse(ok: result.status == 0,
                        subcommand: subcommand,
                        executable: executable,
                        arguments: arguments,
                        exitCode: result.status,
                        stdout: result.stdout,
                        stderr: result.stderr,
                        error: result.status == 0
                            ? nil
                            : "command exited with status \(result.status)"))
    exit(result.status)

case .unmountDisk(let disk):
    // Claim the disk; a busy volume that refuses a plain unmount is retried
    // forced, in the same run, rather than reported as a failure.
    var result = runProcessCaptured(executable: executable, arguments: arguments,
                                    timeoutSeconds: 30)
    var responseArguments = arguments
    if result.status != 0 {
        let forceArguments = ["unmountDisk", "force", "/dev/\(disk)"]
        let retry = runProcessCaptured(
            executable: PrivilegedCommand.diskutilPath,
            arguments: forceArguments,
            timeoutSeconds: 30)
        result.stdout += retry.stdout
        result.stderr += retry.stderr
        result.status = retry.status
        responseArguments = forceArguments
    }
    emit(HelperResponse(ok: result.status == 0,
                        subcommand: subcommand,
                        executable: executable,
                        arguments: responseArguments,
                        exitCode: result.status,
                        stdout: result.stdout,
                        stderr: result.stderr,
                        error: result.status == 0
                            ? nil
                            : "command exited with status \(result.status)"))
    exit(result.status)

case .dfuFlashBootloader:
    let result = runDFUFlash(executable: executable, arguments: arguments)
    emit(HelperResponse(ok: result.status == 0,
                        subcommand: subcommand,
                        executable: executable,
                        arguments: arguments,
                        exitCode: result.status,
                        stdout: result.stdout,
                        stderr: result.stderr,
                        error: result.status == 0
                            ? nil
                            : "command exited with status \(result.status)"))
    exit(result.status)

default:
    break
}

let genericTimeout: TimeInterval
switch command {
case .journalCheck:
    genericTimeout = 45
case .verifyVolume:
    genericTimeout = 90
case .prepareNewDevice, .prepareNewDeviceWithoutBackup:
    genericTimeout = 180
default:
    genericTimeout = 180
}
let genericRun = runProcessCaptured(executable: executable, arguments: arguments,
                                    timeoutSeconds: genericTimeout)
let status = genericRun.status
var stdoutText = genericRun.stdout
let stderrText = genericRun.stderr

// `partitionDisk` leaves DENSTATE as untyped free space (on a real Mac it
// writes only entry 0 and zeroes entries 1...3, so `patchedMBR`
// synthesises entry 1 whole). The DenPod finds its state log by the 0xDF
// entry type and the DNB1 bank headers (§9.5), so a successful prepare
// finishes the layout before it reports success.
var stateInitError: String?
let prepareDisk: String?
switch command {
case .prepareNewDevice(let disk, _, _, _),
     .prepareNewDeviceWithoutBackup(let disk, _):
    prepareDisk = disk
default:
    prepareDisk = nil
}
if status == 0, let disk = prepareDisk {
    stateInitError = initializeStatePartition(bsdDisk: disk)
    if stateInitError == nil {
        stdoutText += "DENSTATE entry typed 0xDF; empty DNB1 bank headers written.\n"
    }
}

emit(HelperResponse(ok: status == 0 && stateInitError == nil,
                    subcommand: subcommand,
                    executable: executable,
                    arguments: arguments,
                    exitCode: status,
                    stdout: stdoutText,
                    stderr: stderrText,
                    error: stateInitError
                        ?? (status == 0 ? nil : "command exited with status \(status)")))

exit(stateInitError != nil ? 1 : status)

// MARK: - DENSTATE initialisation

/// Patch the MBR's DENSTATE entry to type `0xDF` and write both empty
/// `DNB1` bank headers, through the raw device. The disk is unmounted
/// first — the MBR is not a mounted volume's to cache — and remounted
/// after, best effort. Returns an error sentence, or nil on success.
func initializeStatePartition(bsdDisk: String) -> String? {
    let unmount = runDiskutil(["unmountDisk", "/dev/\(bsdDisk)"])
    guard unmount.exitCode == 0 else {
        return "partitioned, but the disk could not be claimed for DENSTATE "
            + "initialisation (unmount exited \(unmount.exitCode)): \(unmount.stderr)"
    }

    let rawPath = "/dev/r\(bsdDisk)"
    guard let handle = try? FileHandle(forUpdating: URL(fileURLWithPath: rawPath)) else {
        return "partitioned, but the DENSTATE entry could not be typed 0xDF: "
            + "the raw device \(rawPath) could not be opened for writing"
    }
    defer { try? handle.close() }

    do {
        try handle.seek(toOffset: 0)
        guard let mbr = try handle.read(upToCount: 512),
              let patched = StatePartitionPatch.patchedMBR(mbr),
              let startSector = StatePartitionPatch.stateStartSector(in: patched),
              startSector > 0 else {
            return "partitioned, but the DENSTATE entry could not be typed 0xDF: "
                + "sector 0 is not an MBR with a DENSTATE entry"
        }
        let stateOffset = UInt64(startSector) * 512
        let bank0 = StatePartitionPatch.bankHeaderSector(sequence: 1)
        let bank1 = StatePartitionPatch.bankHeaderSector(sequence: 0)

        try handle.seek(toOffset: 0)
        try handle.write(contentsOf: patched)
        try handle.seek(toOffset: stateOffset)
        try handle.write(contentsOf: bank0)
        try handle.seek(toOffset: stateOffset + 32 * 1024 * 1024)
        try handle.write(contentsOf: bank1)
    } catch {
        return "partitioned, but the DENSTATE entry could not be typed 0xDF: "
            + error.localizedDescription
    }

    runDiskutil(["mountDisk", "/dev/\(bsdDisk)"])
    return nil
}

/// Run one fixed `diskutil` invocation through the bounded, timed
/// captured runner (30 s by default): both pipes are drained to EOF on
/// background queues so output larger than a pipe buffer (64 KB) cannot
/// deadlock the child, stored output is capped, and a child that overruns
/// its timeout is terminated instead of hanging the helper. Returns the
/// exit code and both streams; a process that cannot start is status 70
/// with the refusal in stderr. Callers that must not ignore a failure
/// check `exitCode` explicitly.
@discardableResult
func runDiskutil(_ diskutilArguments: [String],
                 timeoutSeconds: TimeInterval = 30) -> (exitCode: Int32, stdout: String, stderr: String) {
    let result = runProcessCaptured(executable: PrivilegedCommand.diskutilPath,
                                    arguments: diskutilArguments,
                                    timeoutSeconds: timeoutSeconds)
    return (exitCode: result.status, stdout: result.stdout, stderr: result.stderr)
}

// MARK: - captured process runs

struct CapturedRun {
    var status: Int32
    var stdout: String
    var stderr: String
}

/// Where one drained pipe's bytes land: written by its drain queue,
/// read after the drain group joins — the join is the synchronisation.
final class CapturedPipeBox: @unchecked Sendable { var data = Data() }

/// A pipe drainer that never stalls its child and never grows without
/// bound. It loops on 16 KiB reads to EOF — a child whose pipe fills
/// blocks in `write` (or dies of `SIGPIPE`) unless somebody keeps
/// reading, however much of the output is being kept — and retains at
/// most 256 KiB: the first 128 KiB, a truncation note, and the most
/// recent 128 KiB, which is where a failing tool's last word lives.
final class BoundedPipeCapture: @unchecked Sendable {
    static let readChunkBytes = 16_384
    static let storedCapBytes = 256 * 1024
    static let headBytes = 128 * 1024
    static let tailBytes = 128 * 1024

    private let handle: FileHandle

    init(handle: FileHandle) {
        self.handle = handle
    }

    func drain() -> Data {
        var head = Data()
        var tail = Data()
        var totalBytes: UInt64 = 0
        var truncated = false
        while true {
            let chunk: Data
            do {
                guard let read = try handle.read(upToCount: Self.readChunkBytes),
                      !read.isEmpty else { break }
                chunk = read
            } catch {
                break
            }
            totalBytes += UInt64(chunk.count)
            if !truncated {
                let room = Self.headBytes - head.count
                if chunk.count <= room {
                    head.append(chunk)
                } else {
                    head.append(Data(chunk.prefix(room)))
                    truncated = true
                    tail.append(Data(chunk.suffix(from: room)))
                }
            } else {
                tail.append(chunk)
            }
            if tail.count > Self.tailBytes {
                tail = Data(tail.suffix(Self.tailBytes))
            }
        }
        guard truncated else { return head }
        let note = "\n... [output truncated: only the first 128 KiB and "
            + "the last 128 KiB of \(totalBytes) bytes were retained] ...\n"
        let noteData = Data(note.utf8)
        let tailRoom = max(0, Self.storedCapBytes - head.count - noteData.count)
        var retainedTail = tail
        if retainedTail.count > tailRoom {
            retainedTail = Data(retainedTail.suffix(tailRoom))
        }
        var result = head
        result.append(noteData)
        result.append(retainedTail)
        return result
    }
}

/// `disk7s2` → `disk7`; a whole disk names itself.
func rootDiskName(_ sliceOrDisk: String) -> String {
    var root = sliceOrDisk
    while let slice = root.range(of: #"s\d+$"#, options: .regularExpression) {
        root.removeSubrange(slice)
    }
    return root
}

/// §8.7's repair, with the E-08 journal-replay fallbacks the Sync Mode
/// superfloppy needs. Stdout labels every step so a transcript says which
/// tool actually repaired, unmounted and verified the volume:
///
///   * preamble: force-unmount the whole disk (30 s), so nothing remounts
///     mid-repair (its exit code is reported, not fatal — the disk may
///     legitimately already be unmounted);
///   * Step A: `diskutil repairVolume` FIRST (1200 s) — StorageKit's
///     entitled `storagekitd` opens the raw device where an
///     `osascript`-elevated `fsck_hfs` is blocked by macOS TCC without
///     Full Disk Access; on a non-timeout failure, fall back to
///     `/sbin/fsck_hfs -fy` on the raw device (1200 s) — a genuine HFS+
///     journal replay (never `-d`, never an erase);
///   * Step B: on success, force-unmount again at once (30 s), so macOS
///     cannot leave the volume auto-remounted with
///     `kHFSVolumeUnmountedBit` clear. A non-zero Step B is an explicit
///     failure: verification is not run against a volume that may have
///     remounted;
///   * Step C: fast read-only journal check with `/sbin/fsck_hfs -q`
///     (45 s) — deterministic on large disks without re-walking 160 GB of
///     B-trees — failing the whole run if it fails, except when TCC
///     blocks the raw device (`Operation not permitted`): then the
///     check is reported as skipped in stdout and the run succeeds on
///     Step A's repair plus Step B's clean unmount.
///
/// The returned `executable`/`arguments` name the tool whose result
/// decided the run: `diskutil repairVolume` for a plain Step A success,
/// `/sbin/fsck_hfs -fy` when the fallback ran, and
/// `/sbin/fsck_hfs -q` when verification failed.
func runRepairFlow(slice: String) -> (exitCode: Int32, stdout: String, stderr: String,
                                      executable: String, arguments: [String]) {
    let rootDisk = rootDiskName(slice)
    var stdoutText = ""
    var stderrText = ""

    let initialUnmount = runDiskutil(["unmountDisk", "force", "/dev/\(rootDisk)"],
                                     timeoutSeconds: 30)
    stdoutText += "Pre-repair unmount: diskutil unmountDisk force "
        + "/dev/\(rootDisk) exited \(initialUnmount.exitCode).\n"
    stdoutText += initialUnmount.stdout
    stderrText += initialUnmount.stderr
    guard initialUnmount.exitCode == 0 else {
        stderrText += "Pre-repair unmount failed; refusing to repair a disk "
            + "that is not claimed.\n"
        return (exitCode: initialUnmount.exitCode,
                stdout: stdoutText, stderr: stderrText,
                executable: PrivilegedCommand.diskutilPath,
                arguments: ["unmountDisk", "force", "/dev/\(rootDisk)"])
    }

    stdoutText += "Step A: diskutil repairVolume /dev/\(slice)\n"
    let stepA = runProcessCaptured(
        executable: PrivilegedCommand.diskutilPath,
        arguments: ["repairVolume", "/dev/\(slice)"],
        timeoutSeconds: 1200)
    stdoutText += stepA.stdout
    stderrText += stepA.stderr

    var status = stepA.status
    var executable = PrivilegedCommand.diskutilPath
    var responseArguments = ["repairVolume", "/dev/\(slice)"]

    if status != 0 && status != 124 {
        stdoutText += "Step A fallback: /sbin/fsck_hfs -fy /dev/r\(slice)\n"
        let fallback = runProcessCaptured(
            executable: "/sbin/fsck_hfs",
            arguments: ["-fy", "/dev/r\(slice)"],
            timeoutSeconds: 1200)
        stdoutText += fallback.stdout
        stderrText += fallback.stderr
        status = fallback.status
        executable = "/sbin/fsck_hfs"
        responseArguments = ["-fy", "/dev/r\(slice)"]
    }

    guard status == 0 else {
        return (exitCode: status, stdout: stdoutText, stderr: stderrText,
                executable: executable, arguments: responseArguments)
    }

    stdoutText += "Step B: diskutil unmountDisk force /dev/\(rootDisk)\n"
    let stepB = runDiskutil(["unmountDisk", "force", "/dev/\(rootDisk)"],
                            timeoutSeconds: 30)
    stdoutText += stepB.stdout
    stderrText += stepB.stderr
    guard stepB.exitCode == 0 else {
        stderrText += "Step B failed: diskutil unmountDisk force "
            + "/dev/\(rootDisk) exited \(stepB.exitCode); refusing to verify "
            + "a volume that may have remounted.\n"
        return (exitCode: stepB.exitCode, stdout: stdoutText, stderr: stderrText,
                executable: PrivilegedCommand.diskutilPath,
                arguments: ["unmountDisk", "force", "/dev/\(rootDisk)"])
    }

    stdoutText += "Step C: /sbin/fsck_hfs -q /dev/r\(slice) "
        + "(read-only journal check)\n"
    let verification = runProcessCaptured(
        executable: "/sbin/fsck_hfs",
        arguments: ["-q", "/dev/r\(slice)"],
        timeoutSeconds: 45)
    stdoutText += verification.stdout
    stderrText += verification.stderr
    guard verification.status == 0 else {
        let combinedVerification = verification.stdout + verification.stderr
        if combinedVerification.localizedCaseInsensitiveContains("operation not permitted") {
            stdoutText += "Step C: direct raw-device check skipped (macOS TCC Operation not permitted); Step A repair and Step B clean unmount succeeded.\n"
            return (exitCode: 0, stdout: stdoutText, stderr: stderrText,
                    executable: executable, arguments: responseArguments)
        }
        return (exitCode: verification.status, stdout: stdoutText,
                stderr: stderrText, executable: "/sbin/fsck_hfs",
                arguments: ["-q", "/dev/r\(slice)"])
    }

    return (exitCode: status, stdout: stdoutText, stderr: stderrText,
            executable: executable, arguments: responseArguments)
}

/// Flash a bootloader with Apple's device helpers held still. The stopped
/// processes are always continued — the `defer` runs when this function
/// returns, before the caller prints and exits (a top-level `exit` would
/// never run a top-level `defer`).
func runDFUFlash(executable: String, arguments: [String]) -> CapturedRun {
    let stopped = stopAppleDeviceHelpers()
    defer { resumeAppleDeviceHelpers(stopped) }
    return runProcessCaptured(executable: executable, arguments: arguments,
                              timeoutSeconds: 120)
}

func isProcessAlreadyStopped(_ pid: pid_t) -> Bool {
    let probe = runProcessCaptured(executable: "/bin/ps",
                                   arguments: ["-o", "state=", "-p", "\(pid)"])
    return probe.status == 0
        && probe.stdout.trimmingCharacters(in: .whitespacesAndNewlines).hasPrefix("T")
}

/// `SIGSTOP` every running Apple device helper that would claim the DFU
/// device mid-flash, found by exact name through `/usr/bin/pgrep -x`.
/// A PID that is already stopped (state `T`) is skipped entirely: it is
/// not re-stopped and not appended to the returned list, so the caller's
/// `defer { resumeAppleDeviceHelpers(stopped) }` never `SIGCONT`s a
/// process the open DFU Wizard already paused.
func stopAppleDeviceHelpers() -> [pid_t] {
    var stopped: [pid_t] = []
    let names = [
        "AMPDeviceDiscoveryAgent",
        "AMPDevicesAgent",
        "com.apple.amp.devicesui",
        "MobileDeviceUpdater",
        "AppleMobileDeviceHelper",
        "iTunesHelper",
    ]
    for name in names {
        let lookup = runProcessCaptured(executable: "/usr/bin/pgrep",
                                        arguments: ["-x", name])
        guard lookup.status == 0 else { continue }
        for line in lookup.stdout.split(separator: "\n") {
            let text = line.trimmingCharacters(in: .whitespacesAndNewlines)
            guard let pid = pid_t(text), pid > 0 else { continue }
            if isProcessAlreadyStopped(pid) { continue }
            if kill(pid, SIGSTOP) == 0 {
                stopped.append(pid)
            }
        }
    }
    return stopped
}

func resumeAppleDeviceHelpers(_ pids: [pid_t]) {
    for pid in pids {
        _ = kill(pid, SIGCONT)
    }
}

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
//   DenPodHelper raw-image <disk> <destination.img>
//   DenPodHelper dfu-flash <bootloader.dfu|.bin|.img>
//   DenPodHelper install-firmware <disk> <part.img|part.part> <seekSectors>
//   DenPodHelper prepare-new-device <disk> <volumeName> <backupSha256> <backupPath>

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

let usage = """
usage: DenPodHelper <command> [arguments]
  unmount   <disk>                     diskutil unmountDisk /dev/<disk>
  verify    <slice|disk>               diskutil verifyVolume /dev/<slice|disk>
  repair    <slice|disk>               diskutil repairVolume /dev/<slice|disk>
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
  prepare-new-device <disk> <volumeName> <backupSha256> <backupPath>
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
    guard operands.count == 4 else {
        fail("usage: DenPodHelper prepare-new-device <disk> <volumeName> <backupSha256> <backupPath>",
             subcommand: subcommand, code: 64)
    }
    command = .prepareNewDevice(bsdDisk: operands[0],
                                volumeName: operands[1],
                                verifiedBackupSHA256: operands[2],
                                verifiedBackupPath: operands[3])

default:
    fail("unknown command: \(subcommand)\n\(usage)", subcommand: subcommand, code: 64)
}

// MARK: - validate

switch command {
case .serviceStatus, .serviceUnlock, .serviceRelock:
    do {
        let target = try command.validatedServiceTarget()
        // A mounted volume holds the exclusive SCSI access the 0xE0 task
        // needs; claim the disk first, whatever the query.
        runDiskutil(["unmountDisk", "force", "/dev/\(target.bsdDisk)"])
        let payload = try SCSIPassthrough.execute(bsdDisk: target.bsdDisk,
                                                  action: target.action)
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.sortedKeys]
        let payloadData = try encoder.encode(payload)
        let payloadJSON = String(decoding: payloadData, as: UTF8.self)
        emit(HelperResponse(ok: true,
                            subcommand: subcommand,
                            executable: "IOKit.scsi",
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

guard FileManager.default.isExecutableFile(atPath: executable) else {
    fail("required executable is not installed: \(executable)",
         subcommand: subcommand, code: 69)
}

// A shrouded sync-mode LUN must never receive a partition table or raw
// sectors at physical offsets (§9.2): refuse by name before anything runs.
switch command {
case .prepareNewDevice(let disk, _, _, _),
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
    // write. Force-unmount, then write in-process — aligned, MBR-checked and
    // read-back verified — instead of a blind `dd` that cannot tell a
    // records-origin image from a partition-origin one.
    runDiskutil(["unmountDisk", "force", "/dev/\(disk)"])
    do {
        let proof = try FirmwareImageWriter.writeAlignedAndVerify(
            partPath: partPath,
            targetPath: "/dev/r\(disk)",
            seekSectors: seek)
        emit(HelperResponse(ok: true,
                            subcommand: subcommand,
                            executable: "IOKit.rawdisk",
                            arguments: arguments,
                            exitCode: 0,
                            stdout: proof,
                            stderr: "",
                            error: nil))
        exit(0)
    } catch {
        fail(error.localizedDescription, subcommand: subcommand, code: 1)
    }

case .repairVolume(let slice):
    let result = runRepairFlow(slice: slice)
    emit(HelperResponse(ok: result.status == 0,
                        subcommand: subcommand,
                        executable: PrivilegedCommand.diskutilPath,
                        arguments: ["repairVolume", "/dev/\(slice)"],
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
    var result = runProcessCaptured(executable: executable, arguments: arguments)
    var responseArguments = arguments
    if result.status != 0 {
        let forceArguments = ["unmountDisk", "force", "/dev/\(disk)"]
        let retry = runProcessCaptured(
            executable: PrivilegedCommand.diskutilPath,
            arguments: forceArguments)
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

let genericRun = runProcessCaptured(executable: executable, arguments: arguments)
let status = genericRun.status
var stdoutText = genericRun.stdout
let stderrText = genericRun.stderr

// `partitionDisk` leaves DENSTATE as untyped free space (on a real Mac it
// writes only entry 0 and zeroes entries 1...3, so `patchedMBR`
// synthesises entry 1 whole). The DenPod finds its state log by the 0xDF
// entry type and the DNB1 bank headers (§9.5), so a successful prepare
// finishes the layout before it reports success.
var stateInitError: String?
if status == 0, case .prepareNewDevice(let disk, _, _, _) = command {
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
    runDiskutil(["unmountDisk", "/dev/\(bsdDisk)"])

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

func runDiskutil(_ diskutilArguments: [String]) {
    let process = Process()
    process.executableURL = URL(fileURLWithPath: PrivilegedCommand.diskutilPath)
    process.arguments = diskutilArguments
    process.standardOutput = Pipe()
    process.standardError = Pipe()
    do {
        try process.run()
        process.waitUntilExit()
    } catch {
        // Best effort: the caller's own verdict already stands.
    }
}

// MARK: - captured process runs

struct CapturedRun {
    var status: Int32
    var stdout: String
    var stderr: String
}

/// Run one fixed executable with one fixed argv, capturing both streams.
/// A process that cannot start is status 70 with the refusal in stderr —
/// the caller's envelope says so, as the generic path always has.
func runProcessCaptured(executable: String, arguments: [String]) -> CapturedRun {
    let process = Process()
    process.executableURL = URL(fileURLWithPath: executable)
    process.arguments = arguments

    let stdoutPipe = Pipe()
    let stderrPipe = Pipe()
    process.standardOutput = stdoutPipe
    process.standardError = stderrPipe

    do {
        try process.run()
    } catch {
        return CapturedRun(status: 70, stdout: "",
                           stderr: "could not start \(executable): \(error)")
    }

    final class HelperPipeBox: @unchecked Sendable { var data = Data() }
    let outBox = HelperPipeBox()
    let errBox = HelperPipeBox()
    let pipeGroup = DispatchGroup()
    pipeGroup.enter()
    DispatchQueue.global(qos: .utility).async {
        outBox.data = stdoutPipe.fileHandleForReading.readDataToEndOfFile()
        pipeGroup.leave()
    }
    pipeGroup.enter()
    DispatchQueue.global(qos: .utility).async {
        errBox.data = stderrPipe.fileHandleForReading.readDataToEndOfFile()
        pipeGroup.leave()
    }
    pipeGroup.wait()

    process.waitUntilExit()
    return CapturedRun(
        status: process.terminationStatus,
        stdout: String(decoding: outBox.data, as: UTF8.self),
        stderr: String(decoding: errBox.data, as: UTF8.self))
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
/// superfloppy needs:
///
///   1. force-unmount the whole disk, so nothing remounts mid-repair;
///   2. `diskutil repairVolume` (which reaches `fsck_hfs`);
///   3. on failure — the common case for an unmounted superfloppy — fall
///      back to `/sbin/fsck_hfs -fy` on the raw device, a genuine HFS+
///      journal replay (never `-d`, never an erase);
///   4. on success, force-unmount again at once, so macOS cannot leave the
///      volume auto-remounted with `kHFSVolumeUnmountedBit` clear, then
///      verify read-only with `/sbin/fsck_hfs -n -f` and fail if it fails.
func runRepairFlow(slice: String) -> CapturedRun {
    let rootDisk = rootDiskName(slice)
    runDiskutil(["unmountDisk", "force", "/dev/\(rootDisk)"])

    var result = runProcessCaptured(
        executable: PrivilegedCommand.diskutilPath,
        arguments: ["repairVolume", "/dev/\(slice)"])

    if result.status != 0 {
        let fallback = runProcessCaptured(
            executable: "/sbin/fsck_hfs",
            arguments: ["-fy", "/dev/r\(slice)"])
        result.stdout += fallback.stdout
        result.stderr += fallback.stderr
        result.status = fallback.status
    }

    if result.status == 0 {
        runDiskutil(["unmountDisk", "force", "/dev/\(rootDisk)"])
        let verification = runProcessCaptured(
            executable: "/sbin/fsck_hfs",
            arguments: ["-n", "-f", "/dev/r\(slice)"])
        result.stdout += verification.stdout
        result.stderr += verification.stderr
        if verification.status != 0 {
            result.status = verification.status
        }
    }

    return result
}

/// Flash a bootloader with Apple's device helpers held still. The stopped
/// processes are always continued — the `defer` runs when this function
/// returns, before the caller prints and exits (a top-level `exit` would
/// never run a top-level `defer`).
func runDFUFlash(executable: String, arguments: [String]) -> CapturedRun {
    let stopped = stopAppleDeviceHelpers()
    defer { resumeAppleDeviceHelpers(stopped) }
    return runProcessCaptured(executable: executable, arguments: arguments)
}

/// `SIGSTOP` every running Apple device helper that would claim the DFU
/// device mid-flash, found by exact name through `/usr/bin/pgrep -x`.
func stopAppleDeviceHelpers() -> [pid_t] {
    var stopped: [pid_t] = []
    let names = [
        "AMPDevicesAgent",
        "AMPDeviceDiscoveryAgent",
        "com.apple.amp.devicesui",
        "iTunesHelper",
    ]
    for name in names {
        let lookup = runProcessCaptured(executable: "/usr/bin/pgrep",
                                        arguments: ["-x", name])
        guard lookup.status == 0 else { continue }
        for line in lookup.stdout.split(separator: "\n") {
            let text = line.trimmingCharacters(in: .whitespacesAndNewlines)
            guard let pid = pid_t(text), pid > 0 else { continue }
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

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
  verify    <slice>                    diskutil verifyVolume /dev/<slice>
  repair    <slice>                    diskutil repairVolume /dev/<slice>
  raw-image <disk> <destination.img>   dd if=/dev/r<disk> of=<destination.img>
  dfu-flash <image>                    dfu-util -a 0 -D <image>
  install-firmware <disk> <part.img|part.part> <seekSectors>
                                       dd if=<image> of=/dev/r<disk> bs=512
                                       seek=<seekSectors> conv=sync
  service-status <disk>                SCSI 0xE0 status query on DenPod disk
  service-unlock <disk>                SCSI 0xE0 write-unlock on DenPod disk
  service-relock <disk>                SCSI 0xE0 relock read-only on DenPod disk
  prepare-new-device <disk> <volumeName> <backupSha256> <backupPath>
                                       diskutil partitionDisk /dev/<disk> MBR
                                       DENBOOT 128M DENSTATE 64M JHFS+ <volumeName>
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
        fail("usage: DenPodHelper dfu-flash <bootloader.dfu|.bin|.img>", subcommand: subcommand, code: 64)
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

// MARK: - run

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
    fail("could not start \(executable): \(error)", subcommand: subcommand, code: 70)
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
let status = process.terminationStatus
let stdoutText = String(decoding: outBox.data, as: UTF8.self)
let stderrText = String(decoding: errBox.data, as: UTF8.self)

emit(HelperResponse(ok: status == 0,
                    subcommand: subcommand,
                    executable: executable,
                    arguments: arguments,
                    exitCode: status,
                    stdout: stdoutText,
                    stderr: stderrText,
                    error: status == 0 ? nil : "command exited with status \(status)"))

exit(status)

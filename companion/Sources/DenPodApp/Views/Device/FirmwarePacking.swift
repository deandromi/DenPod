// DenPod companion — §7.8's firmware image, packed or proved.
//
// Internal (not private) because InstallWizardView flashes through the same
// packer: there is one packing implementation, never a second one (§3.1.2).

import Darwin
import Foundation
import DenPodCompanion

/// A boot-partition image ready to write, and the facts the window reports.
///
/// `url` is what `DenPodHelper install-firmware` reads. For an ELF it is a
/// temporary the companion packed; for a `.part`/`.img` the person chose it is
/// that file. `source` names what the person actually picked, so the sentence
/// after the write is about their file and not a random temporary.
struct FirmwarePackage: Sendable {
    let url: URL
    let source: URL
    let bytes: UInt64
    let sha256: String
}

enum FirmwarePackerError: Error, LocalizedError, Sendable {
    case unsupported(String)
    case workspaceNotFound
    case scriptNotFound(String)
    case pythonNotFound
    case packFailed(String)
    case emptyImage
    case notARecordsImage(String)

    var errorDescription: String? {
        switch self {
        case .unsupported(let ext):
            return "“\(ext.isEmpty ? "no extension" : ext)” is not a firmware image (.denpod, .elf, .part or .img)"
        case .workspaceNotFound:
            return "the DenPod workspace was not found; choose a packed .part instead"
        case .scriptNotFound(let path):
            return "the firmware packing tool was not found at \(path)"
        case .pythonNotFound:
            return "/usr/bin/python3 is not installed"
        case .packFailed(let detail):
            return "packing refused the ELF: \(detail)"
        case .emptyImage:
            return "the packed image is empty"
        case .notARecordsImage(let detail):
            return "the image does not begin with the DENPBOOT record header: \(detail)"
        }
    }
}

/// §7.8's firmware step, as the arithmetic: pack the ELF into §9.6's records,
/// or verify that a chosen image already is one.
///
/// The pack runs the workspace packing tool with `--part-origin records`,
/// so sector 0 of the file is the record area and the writer seeks to
/// `0x4000` itself; `--dev` is the development signing key §10.4 documents
/// as public on purpose. A release flow differs only in the key, which is
/// the owner's decision and not this window's.
enum FirmwarePacker {

    /// §9.6's `DEN_RECORDS_SECTOR`, and the seek the helper writes at.
    static let seekSectors: UInt64 = 0x4000

    /// The workspace's own build, or an explicit path in the environment.
    /// Searched relative to the process's directory and to the app bundle, so a
    /// developer run from the repository and a bundled run both find it.
    static func defaultImage() -> URL? {
        let fileManager = FileManager.default
        let environment = ProcessInfo.processInfo.environment
        if let path = environment["DENPOD_FIRMWARE_ELF"], !path.isEmpty {
            let url = URL(fileURLWithPath: path)
            if fileManager.fileExists(atPath: url.path) { return url }
        }
        guard let root = workspaceRoot() else { return nil }
        let elf = root.appendingPathComponent("build/firmware/firmware.elf")
        return fileManager.fileExists(atPath: elf.path) ? elf : nil
    }

    static func workspaceRoot() -> URL? {
        let fileManager = FileManager.default
        var starts: [URL] = [
            URL(fileURLWithPath: fileManager.currentDirectoryPath,
                isDirectory: true),
        ]
        let environment = ProcessInfo.processInfo.environment
        if let path = environment["DENPOD_WORKSPACE"], !path.isEmpty {
            starts.insert(URL(fileURLWithPath: path, isDirectory: true), at: 0)
        }
        if let resources = Bundle.main.resourceURL { starts.append(resources) }
        starts.append(Bundle.main.bundleURL.deletingLastPathComponent())

        for start in starts {
            var url = start
            for _ in 0..<10 {
                if fileManager.fileExists(
                    atPath: url.appendingPathComponent(
                        "tools/image/den_fw_pack.py").path) {
                    return url
                }
                let parent = url.deletingLastPathComponent()
                if parent.path == url.path { break }
                url = parent
            }
        }
        return nil
    }

    /// Prepare the image off the actor: packing runs `objcopy` and signs, and a
    /// window that freezes while a subprocess runs is the one thing a connected
    /// state must not do.
    static func prepare(_ image: URL) async throws -> FirmwarePackage {
        try await Task.detached(priority: .userInitiated) {
            try prepareSynchronously(image)
        }.value
    }

    private static func prepareSynchronously(_ image: URL) throws -> FirmwarePackage {
        switch image.pathExtension.lowercased() {
        case "elf":
            return try pack(elf: image)
        case "part", "img":
            return try verify(image)
        case "denpod":
            return try verifyDenpod(image)
        default:
            throw FirmwarePackerError.unsupported(image.pathExtension)
        }
    }

    private static func pack(elf: URL) throws -> FirmwarePackage {
        guard let root = workspaceRoot() else {
            throw FirmwarePackerError.workspaceNotFound
        }
        let script = root.appendingPathComponent("tools/image/den_fw_pack.py")
        guard FileManager.default.fileExists(atPath: script.path) else {
            throw FirmwarePackerError.scriptNotFound(script.path)
        }
        let python = URL(fileURLWithPath: "/usr/bin/python3")
        guard FileManager.default.isExecutableFile(atPath: python.path) else {
            throw FirmwarePackerError.pythonNotFound
        }

        let output = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPod-Firmware-\(UUID().uuidString).part")

        let process = Process()
        process.executableURL = python
        process.arguments = [
            script.path,
            "--elf", elf.path,
            "--out-part", output.path,
            "--part-origin", "records",
            "--dev",
        ]
        let stdoutPipe = Pipe()
        let stderrPipe = Pipe()
        process.standardOutput = stdoutPipe
        process.standardError = stderrPipe

        do {
            try process.run()
        } catch {
            throw FirmwarePackerError.packFailed(error.localizedDescription)
        }

        // Drain both pipes concurrently: reading stdout to EOF before
        // stderr deadlocks once the child fills the stderr pipe buffer.
        final class StringBox: @unchecked Sendable { var value = "" }
        let stdoutBox = StringBox()
        let stderrBox = StringBox()
        let group = DispatchGroup()
        let semaphore = DispatchSemaphore(value: 0)
        group.enter()
        DispatchQueue.global(qos: .utility).async {
            stdoutBox.value = String(
                decoding: stdoutPipe.fileHandleForReading.readDataToEndOfFile(),
                as: UTF8.self)
            group.leave()
        }
        group.enter()
        DispatchQueue.global(qos: .utility).async {
            stderrBox.value = String(
                decoding: stderrPipe.fileHandleForReading.readDataToEndOfFile(),
                as: UTF8.self)
            group.leave()
        }
        group.notify(queue: .global(qos: .utility)) {
            semaphore.signal()
        }

        var timedOut = false
        if semaphore.wait(timeout: .now() + 60) == .timedOut {
            timedOut = true
            if process.isRunning { process.terminate() }
            _ = group.wait(timeout: .now() + 1)
            if process.isRunning {
                kill(process.processIdentifier, SIGKILL)
                process.waitUntilExit()
                _ = group.wait(timeout: .now() + 1)
            }
        } else {
            process.waitUntilExit()
        }
        let stdout = stdoutBox.value
        let stderr = stderrBox.value

        if timedOut {
            let detail = [stderr, stdout]
                .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
                .first { !$0.isEmpty }
                ?? "packing timed out after 60 seconds"
            throw FirmwarePackerError.packFailed(detail)
        }

        guard process.terminationStatus == 0 else {
            let detail = [stderr, stdout]
                .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
                .first { !$0.isEmpty }
                ?? "exit \(process.terminationStatus)"
            throw FirmwarePackerError.packFailed(detail)
        }

        let size = try fileSize(output)
        guard size > 0 else { throw FirmwarePackerError.emptyImage }
        let magic = try firstBytes(output, count: 8)
        guard magic == Array("DENPBOOT".utf8) else {
            throw FirmwarePackerError.notARecordsImage(
                "the packed file does not start at the record area")
        }
        let hash = try ContentHash.of(fileAt: output)
        return FirmwarePackage(url: output, source: elf, bytes: size,
                               sha256: hash.hex)
    }

    /// A `.part`/`.img` in either origin: records (`DENPBOOT` at offset 0)
    /// or partition (`DENPBOOT` at sector 0x4000 — the helper skips the
    /// prefix, so the MBR/Apple area is never written).
    private static func verify(_ image: URL) throws -> FirmwarePackage {
        let size = try fileSize(image)
        guard size > 0 else { throw FirmwarePackerError.emptyImage }
        let magic = try firstBytes(image, count: 8)
        let partitionBase = 0x4000 * BootManifestRecord.sectorBytes
        let atRecordArea: [UInt8] = size >= UInt64(partitionBase + 8)
            ? (try? bytesAt(image, offset: partitionBase, count: 8)) ?? []
            : []
        guard magic == Array("DENPBOOT".utf8)
                || atRecordArea == Array("DENPBOOT".utf8) else {
            throw FirmwarePackerError.notARecordsImage(
                "the file does not begin with the DENPBOOT record header "
                + "at offset 0 or at sector 0x4000; pack the ELF or choose "
                + "a .part/.img this tool wrote")
        }
        let hash = try ContentHash.of(fileAt: image)
        return FirmwarePackage(url: image, source: image, bytes: size,
                               sha256: hash.hex)
    }

    /// A dual-slot `.denpod` package, proved by `FirmwareUpdatePackage`
    /// before it is staged (Sync Mode) or compared with a release manifest.
    private static func verifyDenpod(_ image: URL) throws -> FirmwarePackage {
        let package = try FirmwareUpdatePackage.inspect(at: image)
        let hash = try ContentHash.of(fileAt: image)
        return FirmwarePackage(url: image, source: image,
                               bytes: package.totalBytes, sha256: hash.hex)
    }

    private static func bytesAt(_ url: URL, offset: Int, count: Int) throws -> [UInt8] {
        let handle = try FileHandle(forReadingFrom: url)
        defer { try? handle.close() }
        try handle.seek(toOffset: UInt64(offset))
        let data = try handle.read(upToCount: count) ?? Data()
        return Array(data)
    }

    private static func fileSize(_ url: URL) throws -> UInt64 {
        let values = try url.resourceValues(forKeys: [.fileSizeKey])
        return UInt64(values.fileSize ?? 0)
    }

    private static func firstBytes(_ url: URL, count: Int) throws -> [UInt8] {
        let handle = try FileHandle(forReadingFrom: url)
        defer { try? handle.close() }
        let data = try handle.read(upToCount: count) ?? Data()
        return Array(data)
    }
}

// DenPod companion — the whole disks a raw firmware write may target.
//
// Only `/dev/disk<digits>` whole disks are considered, `disk0` is never in
// the list, and `diskutil info -plist` must answer that the disk is not
// internal (or is removable/ejectable). A disk whose facts cannot be read
// is left out: the safe answer to "may I write this?" when nothing is
// known is no.

import Darwin
import Foundation

enum FirmwareDisks {

    struct Candidate: Identifiable, Equatable, Sendable {
        let bsdDisk: String
        let name: String
        let bytes: UInt64

        var id: String { bsdDisk }

        var sizeText: String {
            ByteCountFormatter.string(fromByteCount: Int64(clamping: bytes),
                                      countStyle: .file)
        }
    }

    static func isSystemDisk(_ disk: String) -> Bool {
        guard disk.hasPrefix("disk") else { return false }
        let digits = disk.dropFirst(4)
        guard !digits.isEmpty,
              digits.allSatisfy({ $0 >= "0" && $0 <= "9" }) else { return false }
        return digits.drop(while: { $0 == "0" }).isEmpty
    }

    static func externalWholeDisks() -> [Candidate] {
        guard let names = try? FileManager.default
            .contentsOfDirectory(atPath: "/dev") else { return [] }

        let disks = Set(names.filter { name in
            guard name.hasPrefix("disk") else { return false }
            let digits = name.dropFirst(4)
            return !digits.isEmpty
                && digits.allSatisfy { $0 >= "0" && $0 <= "9" }
        })

        var candidates: [Candidate] = []
        for disk in disks.sorted(by: { number(of: $0) < number(of: $1) }) {
            guard !isSystemDisk(disk) else { continue }
            guard let info = diskInfo(disk) else { continue }

            let internalDisk = (info["Internal"] as? NSNumber)?.boolValue ?? true
            let removable = (info["RemovableMedia"] as? NSNumber)?.boolValue ?? false
            let ejectable = (info["Ejectable"] as? NSNumber)?.boolValue ?? false
            guard !internalDisk || removable || ejectable else { continue }

            let name = info["MediaName"] as? String
                ?? info["VolumeName"] as? String
                ?? disk
            let size = (info["Size"] as? NSNumber)?.uint64Value ?? 0
            candidates.append(Candidate(bsdDisk: disk, name: name, bytes: size))
        }
        return candidates
    }

    private static func number(of disk: String) -> Int {
        Int(disk.dropFirst(4)) ?? Int.max
    }

    private static func diskInfo(_ disk: String) -> [String: Any]? {
        let process = Process()
        process.executableURL = URL(fileURLWithPath: "/usr/sbin/diskutil")
        process.arguments = ["info", "-plist", disk]
        let stdout = Pipe()
        process.standardOutput = stdout
        // stderr goes to the null device: an undrained Pipe() here filled
        // its kernel buffer and deadlocked `diskutil` (and this reader).
        process.standardError = FileHandle.nullDevice

        do {
            try process.run()
        } catch {
            return nil
        }

        final class DataBox: @unchecked Sendable { var data = Data() }
        let box = DataBox()
        let group = DispatchGroup()
        let semaphore = DispatchSemaphore(value: 0)
        group.enter()
        DispatchQueue.global(qos: .utility).async {
            box.data = stdout.fileHandleForReading.readDataToEndOfFile()
            group.leave()
            semaphore.signal()
        }

        if semaphore.wait(timeout: .now() + 15) == .timedOut {
            if process.isRunning { process.terminate() }
            _ = group.wait(timeout: .now() + 1)
            if process.isRunning {
                kill(process.processIdentifier, SIGKILL)
                process.waitUntilExit()
            }
            return nil
        }

        process.waitUntilExit()
        guard process.terminationStatus == 0 else { return nil }

        return (try? PropertyListSerialization.propertyList(
            from: box.data, options: [], format: nil)) as? [String: Any]
    }
}

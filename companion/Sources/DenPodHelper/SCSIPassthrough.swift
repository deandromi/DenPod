// DenPod helper — direct IOKit SCSITaskDeviceInterface passthrough for
// Service Mode vendor SCSI command `0xE0` (`shared/services/storage/den_msc.c`).

import Darwin
import DenPodUSB
import Foundation
import IOKit
import IOKit.scsi

public struct ServiceModeStatusPayload: Codable, Equatable, Sendable {
    public let version: UInt8
    public let isReadOnly: Bool
    public let canUnlock: Bool
    public let unlockedOnce: Bool
    public let refusalCode: UInt16
    public let awaitingHardwareConfirm: Bool

    public init(
        version: UInt8,
        isReadOnly: Bool,
        canUnlock: Bool,
        unlockedOnce: Bool,
        refusalCode: UInt16,
        awaitingHardwareConfirm: Bool = false
    ) {
        self.version = version
        self.isReadOnly = isReadOnly
        self.canUnlock = canUnlock
        self.unlockedOnce = unlockedOnce
        self.refusalCode = refusalCode
        self.awaitingHardwareConfirm = awaitingHardwareConfirm
    }
}

public enum SCSIPassthroughError: Error, Equatable, LocalizedError {
    case diskNotFound(String)
    case notADenPodDevice(String)
    case notServiceModeDevice(String)
    case scsiInterfaceUnavailable(String)
    case exclusiveAccessDenied(Int32)
    case taskFailed(String)
    case writeProtectedAwaitingConfirm
    case malformedStatusResponse

    public var errorDescription: String? {
        switch self {
        case .diskNotFound(let disk):
            return "BSD disk /dev/\(disk) not found in IORegistry"
        case .notADenPodDevice(let disk):
            return "refusing SCSI passthrough on /dev/\(disk): not a DenPod USB device"
        case .notServiceModeDevice(let disk):
            return "refusing SCSI passthrough on /dev/\(disk): not a DenPod in "
                + "Service Mode (expected a \"DenPod Service\" USB device)"
        case .scsiInterfaceUnavailable(let detail):
            return "SCSI task interface unavailable: \(detail)"
        case .exclusiveAccessDenied(let code):
            return "could not obtain exclusive SCSI access (IOReturn \(code)); unmount the volume first"
        case .taskFailed(let detail):
            return "SCSI 0xE0 command failed: \(detail)"
        case .writeProtectedAwaitingConfirm:
            return "Device refused unlock (DATA_PROTECT): hold Centre on the DenPod to confirm"
        case .malformedStatusResponse:
            return "device returned malformed 0xE0 status payload"
        }
    }
}

public enum SCSIPassthrough {
    public static let opcode: UInt8 = 0xE0
    public static let signature: [UInt8] = [0x44, 0x45, 0x4E, 0x50] // "DENP"
    public static let statusBytes = 16

    /// Per-task SCSI timeout in milliseconds. Current bootloaders answer the
    /// write-unlock immediately — success once Centre has been held
    /// continuously for the confirm interval, otherwise an immediate
    /// DATA_PROTECT refusal — so the confirmation window lives in the app's
    /// bounded retry, not in this task. Older bootloaders still blocked
    /// inside the unlock task for their >10 s confirm window, and 25 s keeps
    /// those answering during the transition; 5 s timed that wait out
    /// before the confirm could arrive.
    public static let taskTimeoutMilliseconds: UInt32 = 25000

    private static let denPodVendorID: UInt16 = 0x1209
    private static let denPodProductID: UInt16 = 0x0001

    public static func cdb(for action: SCSIServiceAction) -> [UInt8] {
        switch action {
        case .unlock:
            return [opcode, 0x44, 0x45, 0x4E, 0x50, 0x01, 0x52, 0x57, 0x4F, 0x4B]
        case .relock:
            return [opcode, 0x44, 0x45, 0x4E, 0x50, 0x02, 0x52, 0x4F, 0x4C, 0x4B]
        case .status:
            return [opcode, 0x44, 0x45, 0x4E, 0x50, 0x03, 0x00, 0x00, 0x00, 0x00]
        }
    }

    public static func decodeStatusPayload(
        _ data: Data,
        awaitingHardwareConfirm: Bool = false
    ) throws -> ServiceModeStatusPayload {
        guard data.count == statusBytes else {
            throw SCSIPassthroughError.malformedStatusResponse
        }
        let bytes = [UInt8](data)
        guard Array(bytes[0..<4]) == signature else {
            throw SCSIPassthroughError.malformedStatusResponse
        }
        let version = bytes[4]
        let flags = bytes[5]
        let refusal = UInt16(bytes[6]) | (UInt16(bytes[7]) << 8)
        return ServiceModeStatusPayload(
            version: version,
            isReadOnly: (flags & 0x01) != 0,
            canUnlock: (flags & 0x02) != 0,
            unlockedOnce: (flags & 0x04) != 0,
            refusalCode: refusal,
            awaitingHardwareConfirm: awaitingHardwareConfirm
        )
    }

    /// A definitive unlock refusal: the device answered the unlock request
    /// and its own status answer confirms it is still read-only. This is a
    /// plain DATA_PROTECT refusal — the bootloader's confirm samples the
    /// physical Centre hold and refuses immediately until Centre has been
    /// held continuously for its confirm interval — so the app may retry it
    /// inside its confirmation window. It is deliberately distinct from an
    /// ambiguous transport failure, where the command may have reached the
    /// device and relock cleanup is required instead of a retry.
    public static func isDefinitiveUnlockRefusal(_ error: Error) -> Bool {
        error as? SCSIPassthroughError == .writeProtectedAwaitingConfirm
    }

    /// Whether an unlock error needs the ambiguous-unlock relock cleanup.
    /// Only an ambiguous outcome does: a definitive refusal provably left
    /// the device read-only, so there is no possibly-unlocked state to
    /// clean, and wrapping the refusal in cleanup text would mislabel it.
    static func unlockErrorNeedsRelockCleanup(_ error: Error) -> Bool {
        !isDefinitiveUnlockRefusal(error)
    }

    public static func execute(bsdDisk: String, action: SCSIServiceAction) throws -> ServiceModeStatusPayload {
        do {
            return try executeTransport(bsdDisk: bsdDisk, action: action)
        } catch let originalError {
            guard action == .unlock else { throw originalError }
            guard unlockErrorNeedsRelockCleanup(originalError) else {
                // A definitive DATA_PROTECT refusal: the device answered and
                // confirmed it is still read-only. Throw it as the refusal
                // it is, unwrapped, so the app retries the refusal and never
                // mistakes it for an ambiguous transport failure.
                throw originalError
            }
            // The command may have reached the device even when its reply or
            // follow-up status was lost. Always try both independent relock
            // transports, and never hide a cleanup failure behind the original
            // unlock error.
            throw relockAfterAmbiguousUnlock(original: originalError, scsiRelock: {
                _ = try executeTransport(bsdDisk: bsdDisk, action: .relock)
            }, controlRelock: {
                _ = try executeControl(bsdDisk: bsdDisk, action: .relock)
            })
        }
    }

    private static func executeTransport(bsdDisk: String, action: SCSIServiceAction) throws -> ServiceModeStatusPayload {
        let media = try findMedia(bsdDisk: bsdDisk)
        defer { IOObjectRelease(media) }

        let usb = try serviceDevice(media, disk: bsdDisk)
        defer { IOObjectRelease(usb) }
        let service: io_service_t
        do {
            service = try findSCSITaskService(belowOrAbove: media)
        } catch SCSIPassthroughError.scsiInterfaceUnavailable {
            // Only failure before a command was created may change transport.
            // Once sendCommands starts, its outcome is ambiguous and the outer
            // unlock path performs relock cleanup instead of replaying it.
            return try controlRequest(on: usb, action: action)
        }
        defer { IOObjectRelease(service) }
        return try sendCommands(to: service, action: action)
    }

    private static func executeControl(bsdDisk: String, action: SCSIServiceAction) throws -> ServiceModeStatusPayload {
        let media = try findMedia(bsdDisk: bsdDisk)
        defer { IOObjectRelease(media) }
        let usb = try serviceDevice(media, disk: bsdDisk)
        defer { IOObjectRelease(usb) }
        return try controlRequest(on: usb, action: action)
    }

    private static func controlRequest(on usb: io_service_t, action: SCSIServiceAction) throws -> ServiceModeStatusPayload {
        try controlRequest(action) { code in
            var bytes = [UInt8](repeating: 0, count: statusBytes)
            let result = den_service_request(usb, code, &bytes)
            guard result == kIOReturnSuccess else {
                throw SCSIPassthroughError.scsiInterfaceUnavailable(
                    "macOS did not provide SCSI access and the Service Mode USB request failed (\(result)). Older bootloaders lack this channel. Stop repair and keep your backup.")
            }
            return Data(bytes)
        }
    }

    /// Try both relock transports even when the first one fails. The returned
    /// error is the one the caller must throw; cleanup failure is explicit.
    static func relockAfterAmbiguousUnlock(
        original: Error,
        scsiRelock: () throws -> Void,
        controlRelock: () throws -> Void
    ) -> Error {
        var failures: [String] = []
        do {
            try scsiRelock()
        } catch {
            failures.append("SCSI relock failed: \(error.localizedDescription)")
        }
        do {
            try controlRelock()
        } catch {
            failures.append("USB relock failed: \(error.localizedDescription)")
        }
        if failures.isEmpty { return original }
        return SCSIPassthroughError.taskFailed(
            "\(original.localizedDescription); ambiguous unlock cleanup also failed ("
                + failures.joined(separator: "; ")
                + "). Keep the device disconnected and verify read-only mode before repair.")
    }

    static func controlRequest(_ action: SCSIServiceAction,
                               transfer: (UInt8) throws -> Data) throws -> ServiceModeStatusPayload {
        func request(_ command: SCSIServiceAction) throws -> ServiceModeStatusPayload {
            let status = try decodeStatusPayload(transfer(cdb(for: command)[5]))
            guard status.version == 1 else { throw SCSIPassthroughError.malformedStatusResponse }
            return status
        }
        let before = try request(.status)
        if action == .status { return before }
        if action == .unlock && !before.canUnlock {
            throw SCSIPassthroughError.taskFailed("Service Mode is read-only")
        }
        let after = try request(action)
        try verifyPostCommandStatus(action: action, status: after,
                                    awaitingHardwareConfirm: false)
        return after
    }

    /// The post-command status gate both transports apply (CC4). A relock
    /// reports success only when the device's own status confirms it is
    /// read-only again — a GOOD relock task that left the disk writable is
    /// a failure, never a success. An unlock that leaves the device
    /// read-only is a definitive DATA_PROTECT refusal, unless the unlock
    /// task itself already reported the refusal and the payload carries
    /// `awaitingHardwareConfirm` for the app's retry window. Internal so
    /// the security tests can exercise the gate without hardware.
    static func verifyPostCommandStatus(action: SCSIServiceAction,
                                        status: ServiceModeStatusPayload,
                                        awaitingHardwareConfirm: Bool) throws {
        if action == .relock && !status.isReadOnly {
            throw SCSIPassthroughError.taskFailed("Could not verify read-only mode")
        }
        if action == .unlock && status.isReadOnly && !awaitingHardwareConfirm {
            throw SCSIPassthroughError.writeProtectedAwaitingConfirm
        }
    }

    private static func serviceDevice(_ media: io_registry_entry_t, disk: String) throws -> io_service_t {
        var node = media
        IOObjectRetain(node)
        for _ in 0..<16 {
            if IOObjectConformsTo(node, "IOUSBHostDevice") != 0 {
                guard uint16Property(node, "idVendor") == denPodVendorID,
                      uint16Property(node, "idProduct") == denPodProductID,
                      coherentUSBProductName(from: node)?.lowercased()
                        .filter({ $0.isLetter || $0.isNumber }) == "denpodservice" else {
                    IOObjectRelease(node)
                    throw SCSIPassthroughError.notServiceModeDevice(disk)
                }
                return node
            }
            var parent: io_registry_entry_t = 0
            let result = IORegistryEntryGetParentEntry(node, kIOServicePlane, &parent)
            IOObjectRelease(node)
            guard result == KERN_SUCCESS, parent != 0 else {
                throw SCSIPassthroughError.notADenPodDevice(disk)
            }
            node = parent
        }
        IOObjectRelease(node)
        throw SCSIPassthroughError.notADenPodDevice(disk)
    }

    /// Confirm, from IORegistry alone and before anything is unmounted,
    /// that `bsdDisk` belongs to a DenPod in Service Mode.
    ///
    /// The USB product name is read coherently from the USB device node
    /// above the BSD media (see `coherentUSBProductName`), and must name
    /// DenPod Service. A DenPod in Sync Mode — whose shrouded LUN must
    /// never receive SCSI vendor commands — and any arbitrary external
    /// drive fail here, before `diskutil unmountDisk force` touches them.
    public static func verifyServiceModeTarget(bsdDisk: String) throws {
        let media = try findMedia(bsdDisk: bsdDisk)
        defer { IOObjectRelease(media) }

        let usb = try serviceDevice(media, disk: bsdDisk)
        IOObjectRelease(usb)
    }

    /// The USB product name of the first ancestor carrying USB identity
    /// properties (`idVendor`/`idProduct`), read from that one node.
    /// Ownership follows the same one-reference rule as
    /// `ShroudedLUNGuard.facts`: release exactly once, clear `current`,
    /// never release again after the loop.
    private static func coherentUSBProductName(from entry: io_registry_entry_t) -> String? {
        var current: io_registry_entry_t? = entry
        IOObjectRetain(entry)
        var depth = 0
        var product: String?
        while let node = current, depth < 16 {
            if uint16Property(node, "idVendor") != nil
                || uint16Property(node, "idProduct") != nil {
                product = stringProperty(node, "USB Product Name")
                    ?? stringProperty(node, "kUSBProductString")
                break
            }
            var parent: io_registry_entry_t = 0
            let kr = IORegistryEntryGetParentEntry(node, kIOServicePlane, &parent)
            IOObjectRelease(node)
            current = nil
            guard kr == KERN_SUCCESS, parent != 0 else { break }
            current = parent
            depth += 1
        }
        if let node = current {
            IOObjectRelease(node)
        }
        return product
    }

    // MARK: - IORegistry traversal

    private static func findMedia(bsdDisk: String) throws -> io_service_t {
        guard let matching = IOBSDNameMatching(kIOMainPortDefault, 0, bsdDisk) else {
            throw SCSIPassthroughError.diskNotFound(bsdDisk)
        }
        let service = IOServiceGetMatchingService(kIOMainPortDefault, matching)
        guard service != 0 else {
            throw SCSIPassthroughError.diskNotFound(bsdDisk)
        }
        return service
    }

    private static func findSCSITaskService(belowOrAbove entry: io_registry_entry_t) throws -> io_service_t {
        var current: io_registry_entry_t? = entry
        IOObjectRetain(entry)
        var depth = 0
        while let node = current, depth < 16 {
            if IOObjectConformsTo(node, "IOSCSIPeripheralDeviceNub") != 0
                || IOObjectConformsTo(node, "IOSCSIPeripheralDeviceType00") != 0 {
                // Ownership of this one reference transfers to the caller,
                // which releases it; returning here must not release again.
                return node
            }
            var parent: io_registry_entry_t = 0
            let kr = IORegistryEntryGetParentEntry(node, kIOServicePlane, &parent)
            IOObjectRelease(node)
            current = nil
            guard kr == KERN_SUCCESS, parent != 0 else { break }
            current = parent
            depth += 1
        }
        if let node = current {
            IOObjectRelease(node)
        }
        throw SCSIPassthroughError.scsiInterfaceUnavailable("no IOSCSIPeripheralDeviceNub ancestor")
    }

    // MARK: - CFPlugIn / SCSITaskDeviceInterface

    private static func cfUUID(
        _ b0: UInt8, _ b1: UInt8, _ b2: UInt8, _ b3: UInt8,
        _ b4: UInt8, _ b5: UInt8, _ b6: UInt8, _ b7: UInt8,
        _ b8: UInt8, _ b9: UInt8, _ b10: UInt8, _ b11: UInt8,
        _ b12: UInt8, _ b13: UInt8, _ b14: UInt8, _ b15: UInt8
    ) -> CFUUID {
        CFUUIDGetConstantUUIDWithBytes(
            nil, b0, b1, b2, b3, b4, b5, b6, b7,
            b8, b9, b10, b11, b12, b13, b14, b15
        )
    }

    private static func plugInTypeID() -> CFUUID {
        cfUUID(
            0x7D, 0x66, 0x67, 0x8E, 0x08, 0xA2, 0x11, 0xD5,
            0xA1, 0xB8, 0x00, 0x30, 0x65, 0x7D, 0x05, 0x2A
        )
    }

    private static func cfPlugInInterfaceID() -> CFUUID {
        cfUUID(
            0xC2, 0x44, 0xE8, 0x58, 0x10, 0x9C, 0x11, 0xD4,
            0x91, 0xD4, 0x00, 0x50, 0xE4, 0xC6, 0x42, 0x6F
        )
    }

    private static func scsiDeviceInterfaceID() -> CFUUID {
        cfUUID(
            0x1B, 0xBC, 0x41, 0x32, 0x08, 0xA5, 0x11, 0xD5,
            0x90, 0xED, 0x00, 0x30, 0x65, 0x7D, 0x05, 0x2A
        )
    }

    private static func sendCommands(
        to service: io_service_t,
        action: SCSIServiceAction
    ) throws -> ServiceModeStatusPayload {
        var plugInInterface: UnsafeMutablePointer<UnsafeMutablePointer<IOCFPlugInInterface>?>?
        var score: Int32 = 0
        let kr = IOCreatePlugInInterfaceForService(
            service,
            plugInTypeID(),
            cfPlugInInterfaceID(),
            &plugInInterface,
            &score
        )
        guard kr == kIOReturnSuccess, let plugIn = plugInInterface,
              let plugInVtbl = plugIn.pointee else {
            throw SCSIPassthroughError.scsiInterfaceUnavailable("IOCreatePlugInInterfaceForService returned \(kr)")
        }
        defer { _ = plugInVtbl.pointee.Release(plugIn) }

        var rawDevicePtr: LPVOID?
        let qi = withUnsafeMutablePointer(to: &rawDevicePtr) { outPtr in
            plugInVtbl.pointee.QueryInterface(
                plugIn,
                CFUUIDGetUUIDBytes(scsiDeviceInterfaceID()),
                outPtr
            )
        }
        guard qi == S_OK, let devicePtr = rawDevicePtr else {
            throw SCSIPassthroughError.scsiInterfaceUnavailable("QueryInterface for SCSITaskDeviceInterface returned \(qi)")
        }

        let scsiDevice = devicePtr.assumingMemoryBound(
            to: UnsafeMutablePointer<SCSITaskDeviceInterface>?.self
        )
        guard let scsiDeviceVtbl = scsiDevice.pointee else {
            throw SCSIPassthroughError.scsiInterfaceUnavailable("empty SCSITaskDeviceInterface")
        }
        defer { _ = scsiDeviceVtbl.pointee.Release(scsiDevice) }

        // macOS storage-stack teardown after `unmountDisk force` is
        // asynchronous: the exclusive-access claim can legitimately refuse
        // for a moment while the volume finishes unmounting. Retry up to
        // six attempts, 200 ms apart, before refusing.
        var exclusiveKR: IOReturn = kIOReturnError
        var obtainedExclusiveAccess = false
        for attempt in 0..<6 {
            exclusiveKR = scsiDeviceVtbl.pointee.ObtainExclusiveAccess(scsiDevice)
            if exclusiveKR == kIOReturnSuccess {
                obtainedExclusiveAccess = true
                break
            }
            if attempt < 5 {
                usleep(200_000)
            }
        }
        guard obtainedExclusiveAccess else {
            throw SCSIPassthroughError.exclusiveAccessDenied(exclusiveKR)
        }
        defer { _ = scsiDeviceVtbl.pointee.ReleaseExclusiveAccess(scsiDevice) }

        var awaitingConfirm = false
        var unlockReturnedGood = false
        if action != .status {
            let result = try runOneTask(device: scsiDevice, vtbl: scsiDeviceVtbl, cdb: cdb(for: action), readBytes: 0)
            if action == .unlock && result.taskStatus == kSCSITaskStatus_GOOD {
                unlockReturnedGood = true
            } else if action == .unlock && result.taskStatus == kSCSITaskStatus_CHECK_CONDITION {
                let senseKey = result.sense.SENSE_KEY & 0x0F
                if senseKey == 0x07 { // DATA_PROTECT
                    awaitingConfirm = true
                } else {
                    throw SCSIPassthroughError.taskFailed("CHECK_CONDITION sense=0x\(String(senseKey, radix: 16))")
                }
            } else if result.taskStatus != kSCSITaskStatus_GOOD {
                throw SCSIPassthroughError.taskFailed("SCSI status \(result.taskStatus.rawValue)")
            }
        }

        // A status query right after a successful unlock can fail
        // transiently while the device settles; retry it once before
        // throwing. Only an unlock that returned GOOD earns the retry —
        // a DATA_PROTECT refusal has no unlocked state to re-read.
        var statusResult: (taskStatus: SCSITaskStatus, sense: SCSI_Sense_Data, data: Data)
        do {
            statusResult = try runOneTask(
                device: scsiDevice,
                vtbl: scsiDeviceVtbl,
                cdb: cdb(for: .status),
                readBytes: statusBytes
            )
        } catch {
            guard unlockReturnedGood else { throw error }
            usleep(100_000)
            statusResult = try runOneTask(
                device: scsiDevice,
                vtbl: scsiDeviceVtbl,
                cdb: cdb(for: .status),
                readBytes: statusBytes
            )
        }
        if statusResult.taskStatus != kSCSITaskStatus_GOOD && unlockReturnedGood {
            usleep(100_000)
            statusResult = try runOneTask(
                device: scsiDevice,
                vtbl: scsiDeviceVtbl,
                cdb: cdb(for: .status),
                readBytes: statusBytes
            )
        }
        guard statusResult.taskStatus == kSCSITaskStatus_GOOD else {
            throw SCSIPassthroughError.taskFailed("status query failed with \(statusResult.taskStatus.rawValue)")
        }
        let payload = try decodeStatusPayload(statusResult.data,
                                              awaitingHardwareConfirm: awaitingConfirm)
        // CC4: the SCSI transport applies the same post-command gate as the
        // control transport, so a relock that left the disk writable (or an
        // unlock that left it read-only) is never reported as success.
        try verifyPostCommandStatus(action: action, status: payload,
                                    awaitingHardwareConfirm: awaitingConfirm)
        return payload
    }

    private static func runOneTask(
        device: UnsafeMutablePointer<UnsafeMutablePointer<SCSITaskDeviceInterface>?>,
        vtbl: UnsafeMutablePointer<SCSITaskDeviceInterface>,
        cdb: [UInt8],
        readBytes: Int
    ) throws -> (taskStatus: SCSITaskStatus, sense: SCSI_Sense_Data, data: Data) {
        guard let task = vtbl.pointee.CreateSCSITask(device),
              let taskVtbl = task.pointee else {
            throw SCSIPassthroughError.scsiInterfaceUnavailable("CreateSCSITask returned nil")
        }
        defer { _ = taskVtbl.pointee.Release(task) }

        var cdbBuffer = [UInt8](repeating: 0, count: 16)
        for index in 0..<min(cdb.count, 16) {
            cdbBuffer[index] = cdb[index]
        }
        let setCDB = cdbBuffer.withUnsafeMutableBufferPointer { buf in
            taskVtbl.pointee.SetCommandDescriptorBlock(task, buf.baseAddress, UInt8(cdb.count))
        }
        guard setCDB == kIOReturnSuccess else {
            throw SCSIPassthroughError.taskFailed("SetCommandDescriptorBlock returned \(setCDB)")
        }

        _ = taskVtbl.pointee.SetTimeoutDuration(task, taskTimeoutMilliseconds)

        var inBuffer = [UInt8](repeating: 0, count: readBytes)
        var sense = SCSI_Sense_Data()
        var status = kSCSITaskStatus_No_Status
        var transferred: UInt64 = 0
        let execKR: IOReturn
        if readBytes > 0 {
            execKR = try inBuffer.withUnsafeMutableBytes { rawBuf in
                var sg = SCSITaskSGElement(
                    address: IOVirtualAddress(UInt(bitPattern: rawBuf.baseAddress)),
                    length: IOByteCount(readBytes)
                )
                let sgSet = taskVtbl.pointee.SetScatterGatherEntries(
                    task,
                    &sg,
                    1,
                    UInt64(readBytes),
                    UInt8(kSCSIDataTransfer_FromTargetToInitiator)
                )
                guard sgSet == kIOReturnSuccess else {
                    throw SCSIPassthroughError.taskFailed("SetScatterGatherEntries returned \(sgSet)")
                }
                return taskVtbl.pointee.ExecuteTaskSync(task, &sense, &status, &transferred)
            }
        } else {
            let sgSet = taskVtbl.pointee.SetScatterGatherEntries(
                task,
                nil,
                0,
                0,
                UInt8(kSCSIDataTransfer_NoDataTransfer)
            )
            guard sgSet == kIOReturnSuccess else {
                throw SCSIPassthroughError.taskFailed("SetScatterGatherEntries(no-data) returned \(sgSet)")
            }
            execKR = taskVtbl.pointee.ExecuteTaskSync(task, &sense, &status, &transferred)
        }
        guard execKR == kIOReturnSuccess else {
            throw SCSIPassthroughError.taskFailed("ExecuteTaskSync returned \(execKR)")
        }

        let payload = readBytes > 0
            ? Data(inBuffer.prefix(Int(min(transferred, UInt64(readBytes)))))
            : Data()
        return (status, sense, payload)
    }

    private static func uint16Property(_ entry: io_registry_entry_t, _ key: String) -> UInt16? {
        guard let cf = IORegistryEntryCreateCFProperty(entry, key as CFString, kCFAllocatorDefault, 0)?
            .takeRetainedValue() else {
            return nil
        }
        if let num = cf as? NSNumber {
            return num.uint16Value
        }
        if let data = cf as? Data, data.count >= 2 {
            return UInt16(data[0]) | (UInt16(data[1]) << 8)
        }
        return nil
    }

    private static func stringProperty(_ entry: io_registry_entry_t, _ key: String) -> String? {
        IORegistryEntryCreateCFProperty(entry, key as CFString, kCFAllocatorDefault, 0)?
            .takeRetainedValue() as? String
    }
}

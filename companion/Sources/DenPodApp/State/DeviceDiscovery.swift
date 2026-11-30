// DenPod companion app — the USB side of §7.6's connected state.
//
// `/Volumes` only knows about a device macOS has mounted. A DenPod in sync
// mode is a USB mass-storage bridge (§16.8); if its music volume is not
// mounted — a partition macOS refuses, a volume mounted somewhere else, or a
// device that has just enumerated — the volume scan sees nothing and the
// window says "No DenPod" while the cable is in. This file asks the I/O
// Registry instead, which answers whether the device is on the bus at all.
//
// Only registry *reads* are used: `idVendor`, `idProduct`, the two string
// descriptors and the `BSD Name` of the media children. That is the same
// information System Information shows, and it needs no entitlement, no helper
// and no subprocess.
//
// `DeviceSignature` decides what counts as a device; this file only reports
// what is there.

import Foundation
import IOKit

enum DeviceDiscovery {

    /// Every USB device on the bus, reduced to the facts the companion uses.
    ///
    /// Modern macOS exposes `IOUSBHostDevice`; older drivers expose
    /// `IOUSBDevice`. Both classes are queried and the results are de-duplicated
    /// because one is a subclass of the other on some systems.
    static func attachedDevices() -> [USBIdentity] {
        var devices: [USBIdentity] = []
        var seen = Set<String>()

        for className in ["IOUSBHostDevice", "IOUSBDevice"] {
            for device in usbDevices(matching: className) {
                let identity = device.serialNumber
                    ?? device.productName
                    ?? ""
                let media = device.bsdNames.sorted().joined(separator: ",")
                let key = "\(device.vendorID):\(device.productID):\(identity):\(media)"
                if seen.insert(key).inserted {
                    devices.append(device)
                }
            }
        }
        return devices
    }

    // MARK: - one class of service

    private static func usbDevices(matching className: String) -> [USBIdentity] {
        guard let matching = IOServiceMatching(className) else { return [] }

        var iterator: io_iterator_t = 0
        guard IOServiceGetMatchingServices(kIOMainPortDefault, matching,
                                           &iterator) == KERN_SUCCESS else {
            return []
        }
        defer { IOObjectRelease(iterator) }

        var result: [USBIdentity] = []
        while case let service = IOIteratorNext(iterator), service != 0 {
            defer { IOObjectRelease(service) }

            guard let vendorID = uint16(property(service, "idVendor")),
                  let productID = uint16(property(service, "idProduct")) else {
                continue
            }

            result.append(USBIdentity(
                vendorID: vendorID,
                productID: productID,
                vendorName: string(property(service, "USB Vendor Name")),
                productName: string(property(service, "USB Product Name")),
                serialNumber: string(property(service, "USB Serial Number")),
                bsdNames: bsdNames(below: service)))
        }
        return result
    }

    // MARK: - registry reads

    private static func property(_ entry: io_registry_entry_t,
                                 _ key: String) -> Any? {
        IORegistryEntryCreateCFProperty(entry, key as CFString,
                                        kCFAllocatorDefault, 0)?
            .takeRetainedValue()
    }

    /// `idVendor` is an `NSNumber` on most systems and a two-byte `Data` on a
    /// few; both spellings are read so a device cannot disappear over an
    /// encoding difference.
    private static func uint16(_ value: Any?) -> UInt16? {
        switch value {
        case let number as NSNumber:
            return number.uint16Value
        case let data as Data where data.count >= 2:
            return UInt16(data[0]) | (UInt16(data[1]) << 8)
        default:
            return nil
        }
    }

    private static func string(_ value: Any?) -> String? {
        guard let text = value as? String, !text.isEmpty else { return nil }
        return text
    }

    /// The `BSD Name` of every disk node under a USB device, whole disks and
    /// slices. `disk4` and `disk4s1` both matter: the mounted volume's
    /// `statfs` name is the slice, while the device's media children usually
    /// carry the whole disk first.
    private static func bsdNames(below entry: io_registry_entry_t) -> Set<String> {
        var names = Set<String>()
        collectBSDNames(below: entry, into: &names, depth: 0)
        return names
    }

    private static func collectBSDNames(below entry: io_registry_entry_t,
                                        into names: inout Set<String>,
                                        depth: Int) {
        // A USB device's tree is shallow; the guard only stops a malformed
        // registry from walking forever.
        guard depth < 12 else { return }

        var iterator: io_iterator_t = 0
        guard IORegistryEntryGetChildIterator(entry, kIOServicePlane,
                                              &iterator) == KERN_SUCCESS else {
            return
        }
        defer { IOObjectRelease(iterator) }

        while case let child = IOIteratorNext(iterator), child != 0 {
            defer { IOObjectRelease(child) }

            if let name = property(child, "BSD Name") as? String,
               name.hasPrefix("disk") {
                names.insert(name)
            }
            collectBSDNames(below: child, into: &names, depth: depth + 1)
        }
    }
}

// DenPod companion app tests — which disk a repair names (E-08 over USB).
//
// The resolver is pure: these cases inject the mounted-slice and plist
// answers a cable would produce, and hold the mounted, unmounted-Sync,
// unmounted-Service, DFU and startup-disk decisions to account.

import XCTest
@testable import DenPodCompanion
@testable import DenPodApp

final class RepairTargetResolverTests: XCTestCase {

    // MARK: - fixtures

    private func plistData(_ partitions: [(content: String, identifier: String)]) throws -> Data {
        let entries = partitions.map {
            ["Content": $0.content, "DeviceIdentifier": $0.identifier] as [String: Any]
        }
        let plist: [String: Any] = ["AllDisksAndPartitions": entries]
        return try PropertyListSerialization.data(
            fromPropertyList: plist, format: .xml, options: 0)
    }

    private func connected(bSDDisk: String? = "disk7", id: String = "disk7") -> ConnectedDevice {
        ConnectedDevice(
            id: id, name: "DenPod Classic",
            mountURL: URL(fileURLWithPath: "/tmp/DenPodRepairMount", isDirectory: true),
            bsdDisk: bSDDisk, totalBytes: 1_000_000, freeBytes: 500_000,
            version: DenPodVersion(major: 0, minor: 1, patch: 0),
            bootloaderVersion: DenPodVersion(major: 0, minor: 1, patch: 0),
            boardID: 6, failureCode: "E-08")
    }

    private func attached(name: String = "DenPod Classic",
                          bsdDisks: [String],
                          isMounted: Bool = false,
                          isServiceMode: Bool = false,
                          isDFU: Bool = false) -> AttachedDevice {
        AttachedDevice(name: name, vendorID: 0x1209, productID: 0x0001,
                       bsdDisks: bsdDisks, isMounted: isMounted,
                       isServiceMode: isServiceMode, isDFU: isDFU)
    }

    private func resolve(connected: ConnectedDevice? = nil,
                         attached: AttachedDevice? = nil,
                         slice: String? = nil,
                         plist: Data = Data()) -> ResolvedRepairTarget? {
        RepairTargetResolver.resolve(
            connected: connected,
            attached: attached,
            mountedSliceProvider: { _ in slice },
            plistProvider: { _ in plist })
    }

    // MARK: - findHFSSlice

    func testFindHFSSliceReturnsTheHFSPlusSlice() throws {
        let data = try plistData([
            ("FDisk_partition_scheme", "disk7"),
            ("Apple_HFS", "disk7s2"),
            ("Apple_CoreStorage", "disk7s3"),
        ])
        XCTAssertEqual(RepairTargetResolver.findHFSSlice(inPlist: data, wholeDisk: "disk7"),
                       "disk7s2")
        XCTAssertEqual(RepairTargetResolver.findHFSSlice(inPlist: data, wholeDisk: "disk8"),
                       nil, "a slice of another disk is not this disk's slice")
    }

    func testFindHFSSliceAcceptsHFSXAndTheSuperfloppyItself() throws {
        let hfsx = try plistData([("Apple_HFSX", "disk9s1")])
        XCTAssertEqual(RepairTargetResolver.findHFSSlice(inPlist: hfsx, wholeDisk: "disk9"),
                       "disk9s1")

        let superfloppy = try plistData([("Apple_HFS", "disk7")])
        XCTAssertEqual(
            RepairTargetResolver.findHFSSlice(inPlist: superfloppy, wholeDisk: "disk7"),
            "disk7", "a whole-disk JHFS+ volume is its own slice")
    }

    func testFindHFSSliceReturnsNilWithoutHFSOrAGoodPlist() throws {
        let foreign = try plistData([
            ("Microsoft Basic Data", "disk7s1"),
            ("Apple_APFS", "disk7s2"),
        ])
        XCTAssertNil(RepairTargetResolver.findHFSSlice(inPlist: foreign, wholeDisk: "disk7"))
        XCTAssertNil(RepairTargetResolver.findHFSSlice(inPlist: Data(), wholeDisk: "disk7"))
        XCTAssertNil(RepairTargetResolver.findHFSSlice(
            inPlist: Data("not a plist".utf8), wholeDisk: "disk7"))
    }

    // MARK: - mounted

    func testMountedSyncModeDeviceResolvesToItsSlice() {
        let resolved = resolve(connected: connected(), slice: "disk7s1")
        XCTAssertEqual(resolved?.bsdDisk, "disk7")
        XCTAssertEqual(resolved?.bsdSlice, "disk7s1")
        XCTAssertEqual(resolved?.isMounted, true)
        XCTAssertEqual(resolved?.failureCode, "E-08")
    }

    func testMountedSuperfloppyResolvesToTheWholeDiskItself() {
        let resolved = resolve(connected: connected(), slice: nil)
        XCTAssertEqual(resolved?.bsdDisk, "disk7")
        XCTAssertEqual(resolved?.bsdSlice, "disk7",
                       "no mounted slice read back: the whole disk is the volume")
        XCTAssertEqual(resolved?.isMounted, true)
    }

    // MARK: - unmounted

    func testUnmountedSyncModeERepairTargetsTheSuperfloppy() {
        // E-08: nothing mounted, nothing in the plist — the whole disk is
        // the journal-replay target.
        let resolved = resolve(attached: attached(bsdDisks: ["disk7"]))
        XCTAssertEqual(resolved?.bsdDisk, "disk7")
        XCTAssertEqual(resolved?.bsdSlice, "disk7")
        XCTAssertEqual(resolved?.isMounted, false)
    }

    func testUnmountedSyncModeUsesThePlistSliceWhenListed() throws {
        let plist = try plistData([("Apple_HFS", "disk7s2")])
        let resolved = resolve(attached: attached(bsdDisks: ["disk7", "disk7s2"]),
                               plist: plist)
        XCTAssertEqual(resolved?.bsdDisk, "disk7")
        XCTAssertEqual(resolved?.bsdSlice, "disk7s2")
    }

    func testUnmountedServiceModeResolvesTheMBRHFSPlusSlice() throws {
        let plist = try plistData([
            ("DOS_FAT_32", "disk8s1"),
            ("Apple_HFS", "disk8s3"),
        ])
        let resolved = resolve(
            attached: attached(name: "DenPod Service",
                               bsdDisks: ["disk8", "disk8s1", "disk8s3"],
                               isServiceMode: true),
            plist: plist)
        XCTAssertEqual(resolved?.bsdDisk, "disk8")
        XCTAssertEqual(resolved?.bsdSlice, "disk8s3")
        XCTAssertEqual(resolved?.isMounted, false)
    }

    func testUnmountedServiceModeFallsBackToAnySlice() {
        let resolved = resolve(
            attached: attached(name: "DenPod Service",
                               bsdDisks: ["disk8", "disk8s1", "disk8s3"],
                               isServiceMode: true))
        XCTAssertEqual(resolved?.bsdDisk, "disk8")
        XCTAssertEqual(resolved?.bsdSlice, "disk8s1",
                       "with no plist answer, any slice the device carries")
    }

    // MARK: - refusals

    func testDFUDevicesResolveToNothing() throws {
        let plist = try plistData([("Apple_HFS", "disk9s1")])
        XCTAssertNil(resolve(attached: attached(bsdDisks: ["disk9"], isDFU: true),
                             plist: plist))
        XCTAssertNil(resolve(attached: attached(name: "iPod", bsdDisks: [],
                                                isDFU: true)))
    }

    func testTheStartupDiskIsRefusedInEverySpelling() throws {
        XCTAssertNil(resolve(attached: attached(bsdDisks: ["disk0", "disk0s1"])))
        XCTAssertNil(resolve(connected: connected(bSDDisk: "disk0", id: "disk0"),
                             slice: "disk0s2"))
        XCTAssertNil(resolve(connected: connected(bSDDisk: "disk00", id: "disk00"),
                             slice: "disk00s1"))
    }

    func testNoDeviceResolvesToNothing() {
        XCTAssertNil(resolve())
    }
}

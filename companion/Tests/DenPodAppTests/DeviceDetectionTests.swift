// DenPod companion app tests — §7.6's device detection.
//
// The bug these cover: the window only recognised a volume called exactly
// `iPod` or one carrying `.denpod`, so a DenPod whose music volume was named
// anything else — or one macOS had not mounted at all — read as "No DenPod".
//
// The rules that replaced that are pure (`DeviceSignature`), so a cable and a
// device are not needed to test them (§14.5's `tested`, not `run`).

import XCTest
@testable import DenPodApp
import DenPodCompanion

final class DeviceDetectionTests: XCTestCase {

    // MARK: - the USB identity

    func testDenPodsVendorProductPairIsTheDevice() {
        let device = USBIdentity(vendorID: 0x1209, productID: 0x0001,
                                 vendorName: "DenPod",
                                 productName: "DenPod Classic")
        XCTAssertTrue(DeviceSignature.isDenPod(device))
        XCTAssertTrue(DeviceSignature.isDevice(device))
    }

    func testDenPodNameIsEnoughWithoutTheDocumentedPair() {
        let device = USBIdentity(vendorID: 0x1234, productID: 0x5678,
                                 productName: "DenPod Classic")
        XCTAssertTrue(DeviceSignature.isDenPod(device))
        XCTAssertTrue(DeviceSignature.isDevice(device))
    }

    func testAppleIPodIsRecognisedByProductName() {
        let device = USBIdentity(vendorID: 0x05AC, productID: 0x1261,
                                 vendorName: "Apple Inc.",
                                 productName: "iPod")
        XCTAssertTrue(DeviceSignature.isIPod(device))
        XCTAssertTrue(DeviceSignature.isDevice(device))
    }

    func testApplesOtherAccessoriesAreNotDevices() {
        let keyboard = USBIdentity(vendorID: 0x05AC, productID: 0x0261,
                                   vendorName: "Apple Inc.",
                                   productName: "Apple Internal Keyboard / Trackpad")
        XCTAssertFalse(DeviceSignature.isDevice(keyboard))

        let hub = USBIdentity(vendorID: 0x05AC, productID: 0x1006,
                              vendorName: "Apple Inc.",
                              productName: "USB2.0 Hub")
        XCTAssertFalse(DeviceSignature.isDevice(hub))
    }

    func testAnotherVendorsMassStorageIsNotADevice() {
        let stick = USBIdentity(vendorID: 0x0781, productID: 0x5567,
                                vendorName: "SanDisk",
                                productName: "Cruzer Blade")
        XCTAssertFalse(DeviceSignature.isDevice(stick))
    }

    // MARK: - the volume's name

    func testVolumeNamesThatNameTheDevice() {
        for name in ["iPod", "DEANDRO'S IPOD", "DENPOD", "DenPod Classic",
                     "ipod nano", "deandros ipod"] {
            XCTAssertTrue(DeviceSignature.nameLooksLikeDevice(name), name)
        }
    }

    func testGenericVolumeNamesAreNotEvidence() {
        for name in ["NO NAME", "Untitled", "Macintosh HD", "Elements",
                     "SanDisk", ""] {
            XCTAssertFalse(DeviceSignature.nameLooksLikeDevice(name), name)
        }
    }

    // MARK: - the volume's contents

    func testTheMarkerAndTheIndexAndIPodControlAreEvidence() {
        XCTAssertTrue(DeviceSignature.volumeIsDevice(
            VolumeEvidence(name: "NO NAME", hasDenPodMarker: true)))
        XCTAssertTrue(DeviceSignature.volumeIsDevice(
            VolumeEvidence(name: "NO NAME", hasDenPodIndex: true)))
        XCTAssertTrue(DeviceSignature.volumeIsDevice(
            VolumeEvidence(name: "NO NAME", hasIPodControl: true)))
    }

    func testAnEmptyGenericallyNamedVolumeIsNotEvidence() {
        XCTAssertFalse(DeviceSignature.volumeIsDevice(
            VolumeEvidence(name: "NO NAME")))
        XCTAssertFalse(DeviceSignature.volumeIsDevice(
            VolumeEvidence(name: "Untitled")))
    }

    /// The case the old scan could never see: a person formatted the volume as
    /// `NO NAME`, it holds no DenPod file yet, but the USB bus confirms the
    /// disk belongs to a device.
    func testUSBConfirmationMakesAGenericVolumeADevice() {
        let evidence = VolumeEvidence(name: "NO NAME", usbConfirmed: true)
        XCTAssertTrue(DeviceSignature.volumeIsDevice(evidence))
    }

    func testAnIPodNamedVolumeIsStillAcceptedAsBefore() {
        XCTAssertTrue(DeviceSignature.volumeIsDevice(
            VolumeEvidence(name: "iPod")))
    }

    // MARK: - ranking

    func testUSBConfirmationOutranksEveryFileEvidence() {
        let confirmed = VolumeEvidence(name: "NO NAME", usbConfirmed: true)
        let marked = VolumeEvidence(name: "NO NAME", hasDenPodMarker: true)
        XCTAssertGreaterThan(DeviceSignature.rank(confirmed),
                             DeviceSignature.rank(marked))
    }

    func testMarkerOutranksIndexWhichOutranksAName() {
        let marked = VolumeEvidence(name: "NO NAME", hasDenPodMarker: true)
        let indexed = VolumeEvidence(name: "NO NAME", hasDenPodIndex: true)
        let named = VolumeEvidence(name: "iPod")
        let generic = VolumeEvidence(name: "NO NAME")

        XCTAssertGreaterThan(DeviceSignature.rank(marked),
                             DeviceSignature.rank(indexed))
        XCTAssertGreaterThan(DeviceSignature.rank(indexed),
                             DeviceSignature.rank(named))
        XCTAssertGreaterThan(DeviceSignature.rank(named),
                             DeviceSignature.rank(generic))
        XCTAssertEqual(DeviceSignature.rank(generic), 0)
    }

    // MARK: - disk names on both sides

    func testWholeDiskNamesAreComparedWithoutTheirSlice() {
        XCTAssertEqual(DeviceSignature.rootDisk("disk7s2"), "disk7")
        XCTAssertEqual(DeviceSignature.rootDisk("disk7s12"), "disk7")
        XCTAssertEqual(DeviceSignature.rootDisk("disk7"), "disk7")
        XCTAssertEqual(DeviceSignature.rootDisk("disk123456"), "disk123456")
    }

    // MARK: - the monitor and the store

    @MainActor
    func testMonitorStartsWithNothingAttached() {
        let monitor = DeviceMonitor()
        XCTAssertNil(monitor.connectedDevice)
        XCTAssertNil(monitor.attachedDevice)
        XCTAssertFalse(monitor.isScanning)
    }

    @MainActor
    func testScanNowCompletesAndLeavesTheMonitorCalm() {
        let monitor = DeviceMonitor()
        monitor.scanNow()
        XCTAssertFalse(monitor.isScanning)
    }

    @MainActor
    func testStoreHasNoAttachmentWithoutADevice() {
        let store = CompanionStore()
        XCTAssertNil(store.monitor.connectedDevice)
        XCTAssertNil(store.monitor.attachedDevice)
        XCTAssertNil(store.attachedButUnmounted)
        XCTAssertFalse(store.isServiceMode)
    }

    func testServiceModeUSBProductIsRecognizedAsDenPodAndServiceMode() {
        let serviceUSB = USBIdentity(vendorID: 0x1209,
                                     productID: 0x0001,
                                     vendorName: "DenPod",
                                     productName: "DenPod Service")
        XCTAssertTrue(DeviceSignature.isDenPod(serviceUSB))
        XCTAssertTrue(DeviceSignature.isDevice(serviceUSB))
        XCTAssertTrue(DeviceSignature.isServiceMode(serviceUSB))

        let normalUSB = USBIdentity(vendorID: 0x1209,
                                    productID: 0x0001,
                                    vendorName: "DenPod",
                                    productName: "DenPod Classic")
        XCTAssertTrue(DeviceSignature.isDenPod(normalUSB))
        XCTAssertFalse(DeviceSignature.isServiceMode(normalUSB))
    }
}

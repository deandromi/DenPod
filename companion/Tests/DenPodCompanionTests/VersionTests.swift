// DenPod companion tests — §15.6's version vocabulary.
//
// The section fixes the string and the three meanings before a release exists, so
// the cases are the consequences: the exact spelling, the numeric order, the
// dangerous previous-firmware comparison, and every malformed shape that a later
// release might otherwise be tempted to accept.

import XCTest
@testable import DenPodCompanion

final class VersionTests: XCTestCase {

    // MARK: - the document's own string

    func testParsesTheDocumentString() throws {
        let version = try DenPodVersion.parse("DenPod 0.0.0")
        XCTAssertEqual(version.major, 0)
        XCTAssertEqual(version.minor, 0)
        XCTAssertEqual(version.patch, 0)
        XCTAssertEqual(version.description, "DenPod 0.0.0")
    }

    func testTheStringAndTheNumberTextAreTheDocumentsTwoSpellings() throws {
        let version = try DenPodVersion.parse("DenPod 12.34.56")
        XCTAssertEqual(version.description, "DenPod 12.34.56")
        // §15.5's file name uses the numbers alone: denpod-<board>-<version>.img.
        XCTAssertEqual(version.numberText, "12.34.56")
    }

    // MARK: - comparison

    func testOrderingIsByEachComponentInSemverOrder() {
        XCTAssertLessThan(DenPodVersion(major: 1, minor: 0, patch: 0),
                          DenPodVersion(major: 1, minor: 0, patch: 1))
        XCTAssertLessThan(DenPodVersion(major: 1, minor: 0, patch: 9),
                          DenPodVersion(major: 1, minor: 1, patch: 0))
        XCTAssertLessThan(DenPodVersion(major: 1, minor: 9, patch: 9),
                          DenPodVersion(major: 2, minor: 0, patch: 0))
    }

    func testEqualVersionsCompareEqual() throws {
        let a = try DenPodVersion.parse("DenPod 1.2.3")
        let b = DenPodVersion(major: 1, minor: 2, patch: 3)
        XCTAssertEqual(a, b)
        XCTAssertFalse(a < b)
        XCTAssertFalse(b < a)
    }

    /// §7.8's dangerous moment: the firmware the device is running now is the
    /// "previous firmware" the new bootloader has to accept. It is older than the
    /// release's firmware, and that comparison is what makes the joint flow's
    /// condition name a real version rather than a guess.
    func testTheDangerousPreviousFirmwareComparesAsOlder() throws {
        let previous = try DenPodVersion.parse("DenPod 1.4.0")
        let available = try DenPodVersion.parse("DenPod 2.0.0")
        XCTAssertLessThan(previous, available)
        XCTAssertGreaterThan(available, previous)
    }

    // MARK: - malformed strings

    func testRefusesANameThatIsNotTheDocuments() {
        for text in ["1.2.3", "denpod 1.2.3", "DenPod1.2.3", "DenPod 1.2.3.4"] {
            XCTAssertThrowsError(try DenPodVersion.parse(text), text) { error in
                // "DenPod 1.2.3.4" is a count failure, not a name failure; the
                // rest are name failures.
                if text == "DenPod 1.2.3.4" {
                    XCTAssertEqual(error as? DenPodVersionRefusal, .notThreeNumbers(4))
                } else {
                    XCTAssertEqual(error as? DenPodVersionRefusal, .missingName)
                }
            }
        }
    }

    func testRefusesAComponentCountThatIsNotThree() {
        XCTAssertThrowsError(try DenPodVersion.parse("DenPod 1.2")) { error in
            XCTAssertEqual(error as? DenPodVersionRefusal, .notThreeNumbers(2))
        }
        XCTAssertThrowsError(try DenPodVersion.parse("DenPod 1")) { error in
            XCTAssertEqual(error as? DenPodVersionRefusal, .notThreeNumbers(1))
        }
        XCTAssertThrowsError(try DenPodVersion.parse("DenPod ")) { error in
            XCTAssertEqual(error as? DenPodVersionRefusal, .notThreeNumbers(1))
        }
    }

    func testRefusesAnEmptyComponent() {
        XCTAssertThrowsError(try DenPodVersion.parse("DenPod 1..3")) { error in
            XCTAssertEqual(error as? DenPodVersionRefusal, .emptyComponent)
        }
        XCTAssertThrowsError(try DenPodVersion.parse("DenPod .2.3")) { error in
            XCTAssertEqual(error as? DenPodVersionRefusal, .emptyComponent)
        }
    }

    func testRefusesLeadingZeros() {
        for text in ["DenPod 01.2.3", "DenPod 1.02.3", "DenPod 1.2.03"] {
            XCTAssertThrowsError(try DenPodVersion.parse(text), text) { error in
                guard case .leadingZero? = error as? DenPodVersionRefusal else {
                    return XCTFail("\(text) did not fail as a leading zero")
                }
            }
        }
    }

    func testAcceptsASingleZeroInEveryPosition() throws {
        XCTAssertNoThrow(try DenPodVersion.parse("DenPod 0.0.0"))
        XCTAssertNoThrow(try DenPodVersion.parse("DenPod 0.10.0"))
        XCTAssertNoThrow(try DenPodVersion.parse("DenPod 10.0.0"))
    }

    func testRefusesNonNumericComponents() {
        for text in ["DenPod 1.2.x", "DenPod 1.2.3-beta", "DenPod 1.2.3+build",
                     "DenPod 1.2.3 ", "DenPod 1. 2.3", "DenPod -1.2.3"] {
            XCTAssertThrowsError(try DenPodVersion.parse(text), text) { error in
                guard case .notNumeric? = error as? DenPodVersionRefusal else {
                    return XCTFail("\(text) did not fail as non-numeric")
                }
            }
        }
    }

    // MARK: - the record's field width

    func testAcceptsTheLargestComponentTheRecordCanHold() throws {
        let version = try DenPodVersion.parse("DenPod 65535.65535.65535")
        XCTAssertEqual(version.major, 65535)
        XCTAssertEqual(version.minor, 65535)
        XCTAssertEqual(version.patch, 65535)
    }

    func testRefusesAComponentTheRecordCannotHold() {
        XCTAssertThrowsError(try DenPodVersion.parse("DenPod 65536.0.0")) { error in
            XCTAssertEqual(error as? DenPodVersionRefusal, .outOfRange("65536"))
        }
        XCTAssertThrowsError(try DenPodVersion.parse("DenPod 0.0.99999999999999999999")) { error in
            XCTAssertEqual(error as? DenPodVersionRefusal,
                           .outOfRange("99999999999999999999"))
        }
    }
}

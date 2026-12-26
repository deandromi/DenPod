// DenPod companion app tests — the museum Storage & Device Health Ledger
// helpers: format/kind row projection, honest pending-sync Fit projection,
// header health summary and library-section mapping.

import XCTest
@testable import DenPodApp
import DenPodCompanion

final class DeviceMuseumTests: XCTestCase {

    private func hash(_ value: Int) -> ContentHash {
        ContentHash(String(format: "%064x", value))!
    }

    func testFormatTitlesCoverFormatsSidecarsAndNonAudioKinds() {
        XCTAssertEqual(StorageBreakdownFormatting.formatTitle(for: "Music/A.flac"), "FLAC")
        XCTAssertEqual(StorageBreakdownFormatting.formatTitle(for: "Music/A.alac"), "ALAC")
        XCTAssertEqual(StorageBreakdownFormatting.formatTitle(for: "Music/A.m4a"), "AAC")
        XCTAssertEqual(
            StorageBreakdownFormatting.formatTitle(for: "Music/A.m4a", format: .alac),
            "ALAC")
        XCTAssertEqual(StorageBreakdownFormatting.formatTitle(for: "Music/A.mp3"), "MP3")
        XCTAssertEqual(StorageBreakdownFormatting.formatTitle(for: "Music/A.aac"), "AAC")
        XCTAssertEqual(StorageBreakdownFormatting.formatTitle(for: "Music/A.lrc"), "Lyrics")
        XCTAssertEqual(
            StorageBreakdownFormatting.formatTitle(for: "Games/Rom.bin", kind: .games),
            "Games")
        XCTAssertEqual(
            StorageBreakdownFormatting.formatTitle(for: "Music/notes.txt"),
            "Other")
    }

    func testKindRowsAggregateFormatsAndCoversLargestFirst() {
        let entries = [
            DeviceEntry(sourceHash: hash(1), path: "Music/A.flac",
                        bytes: 4_000, kind: .music),
            DeviceEntry(sourceHash: hash(2), path: "Music/B.flac",
                        bytes: 1_500, kind: .music),
            DeviceEntry(sourceHash: hash(3), path: "Music/A.m4a",
                        bytes: 3_000, kind: .music, format: .alac),
            DeviceEntry(sourceHash: hash(4), path: "Music/A.mp3",
                        bytes: 2_000, kind: .music),
            DeviceEntry(sourceHash: hash(5), path: "Music/A.lrc",
                        bytes: 120, kind: .music),
            DeviceEntry(sourceHash: hash(6), path: "Games/Rom.bin",
                        bytes: 900, kind: .games),
        ]

        let rows = StorageBreakdownFormatting.kindRows(
            entries: entries, coverBytes: 750, coverFileCount: 2)

        XCTAssertEqual(
            rows.map(\.title),
            ["FLAC", "ALAC", "MP3", "Games", "Covers", "Lyrics"])

        let flac = rows.first { $0.title == "FLAC" }
        XCTAssertEqual(flac?.bytes, 5_500)
        XCTAssertEqual(flac?.fileCount, 2)

        let covers = rows.first { $0.title == "Covers" }
        XCTAssertEqual(covers?.bytes, 750)
        XCTAssertEqual(covers?.fileCount, 2)

        XCTAssertEqual(rows.map(\.bytes), rows.map(\.bytes).sorted(by: >))
    }

    func testKindRowsAggregateLyricSidecarsIntoLyricsRow() {
        let rows = StorageBreakdownFormatting.kindRows(
            entries: [
                DeviceEntry(sourceHash: hash(1), path: "Music/A.mp3",
                            bytes: 1_000, kind: .music),
            ],
            coverBytes: 0,
            coverFileCount: 0,
            lyrics: [
                LyricsDeviceEntry(sourceHash: hash(2), path: "Music/A.lrc",
                                  bytes: 80, kind: .music),
                LyricsDeviceEntry(sourceHash: hash(3), path: "Music/B.lrc",
                                  bytes: 40, kind: .music),
            ])
        XCTAssertEqual(rows.map(\.title), ["MP3", "Lyrics"])
        XCTAssertEqual(rows.first { $0.title == "Lyrics" }?.bytes, 120)
        XCTAssertEqual(rows.first { $0.title == "Lyrics" }?.fileCount, 2)
    }

    func testKindRowsIncludeCoversEvenWhenEntriesAreEmpty() {
        let rows = StorageBreakdownFormatting.kindRows(
            entries: [], coverBytes: 512, coverFileCount: 1)
        XCTAssertEqual(rows.map(\.title), ["Covers"])
        XCTAssertEqual(rows.first?.bytes, 512)
        XCTAssertEqual(rows.first?.fileCount, 1)
    }

    func testPendingSyncProjectionUsesFitNumbersHonestly() {
        let fits = SyncPlan(
            items: [], requiredBytes: 600, freedBytes: 200,
            unknownSizes: 0, freeBytes: 1_000)
        let fitProjection = StorageBreakdownFormatting.pendingSyncProjection(for: fits)
        XCTAssertTrue(fitProjection.headline.contains(
            StorageBreakdownFormatting.byteCount(600)))
        XCTAssertTrue(fitProjection.detail.contains(
            StorageBreakdownFormatting.byteCount(600)))
        XCTAssertTrue(fitProjection.detail.contains(
            StorageBreakdownFormatting.byteCount(200)))

        let exceeds = SyncPlan(
            items: [], requiredBytes: 1_500, freedBytes: 100,
            unknownSizes: 0, freeBytes: 1_000)
        let exceedProjection = StorageBreakdownFormatting.pendingSyncProjection(for: exceeds)
        XCTAssertTrue(exceedProjection.headline.lowercased().contains("over by"))
        XCTAssertTrue(exceedProjection.headline.contains(
            StorageBreakdownFormatting.byteCount(400)))

        let unknown = SyncPlan(
            items: [], requiredBytes: 500, freedBytes: 100,
            unknownSizes: 2, freeBytes: 1_000)
        let unknownProjection = StorageBreakdownFormatting.pendingSyncProjection(for: unknown)
        XCTAssertEqual(unknownProjection.headline,
                       "unknown until conversion is measured")
        XCTAssertTrue(unknownProjection.detail.contains(
            StorageBreakdownFormatting.byteCount(500)))
        XCTAssertTrue(unknownProjection.detail.contains(
            StorageBreakdownFormatting.byteCount(100)))
        XCTAssertTrue(unknownProjection.detail.contains(
            StorageBreakdownFormatting.byteCount(600)))
        XCTAssertTrue(unknownProjection.detail.contains("2 conversion size(s) unmeasured"))

        let noPlan = StorageBreakdownFormatting.pendingSyncProjection(for: nil)
        XCTAssertEqual(noPlan.headline, "No pending sync plan")
    }

    func testDeviceHealthSummaryAndSectionMapping() {
        let readOnly = StorageBreakdownFormatting.deviceHealthSummary(
            boardID: 0x0000_0001,
            firmware: DenPodVersion(major: 0, minor: 1, patch: 0),
            isServiceMode: true,
            serviceModeReadOnly: true,
            failureCode: nil)
        XCTAssertTrue(readOnly.contains("Board 0x00000001"))
        XCTAssertTrue(readOnly.contains("Firmware"))
        XCTAssertTrue(readOnly.contains("Service Mode · Read-Only"))

        let writable = StorageBreakdownFormatting.deviceHealthSummary(
            boardID: 0x0000_0002,
            firmware: DenPodVersion(major: 1, minor: 0, patch: 0),
            isServiceMode: true,
            serviceModeReadOnly: false,
            failureCode: nil)
        XCTAssertTrue(writable.contains("Service Mode · Write Unlocked"))

        let sync = StorageBreakdownFormatting.deviceHealthSummary(
            boardID: 0x0000_0003,
            firmware: DenPodVersion(major: 1, minor: 2, patch: 3),
            isServiceMode: false,
            serviceModeReadOnly: false,
            failureCode: "E-08")
        XCTAssertTrue(sync.contains("Failure E-08"))

        let normal = StorageBreakdownFormatting.deviceHealthSummary(
            boardID: 0x0000_0004,
            firmware: DenPodVersion(major: 1, minor: 2, patch: 3),
            isServiceMode: false,
            serviceModeReadOnly: false,
            failureCode: nil)
        XCTAssertTrue(normal.contains("Sync Mode"))

        XCTAssertEqual(StorageBreakdownFormatting.librarySection(for: .music), .tracks)
        XCTAssertEqual(StorageBreakdownFormatting.librarySection(for: .podcasts), .podcasts)
        XCTAssertEqual(StorageBreakdownFormatting.librarySection(for: .audiobooks), .audiobooks)
        XCTAssertEqual(StorageBreakdownFormatting.librarySection(for: .games), .games)
        XCTAssertEqual(StorageBreakdownFormatting.librarySection(for: .settings), .settings)
    }
}

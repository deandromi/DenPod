// DenPod companion — which cover is drawn, against the sentences in §7.5.
//
// The rule the cases defend is the last clause: nothing overwrites a cover a
// person put there. Everything else in the file is the order that clause implies,
// and the reason a lookup exists at all is that a file with no art should still
// get a tile rather than a hole.

import XCTest
@testable import DenPodCompanion

final class CoverTests: XCTestCase {

    // MARK: - nothing overwrites a cover a person put there

    func testAPersonsCoverBeatsTheFilesOwnArt() {
        let inputs = CoverInputs(personChose: true, hasEmbeddedCover: true,
                                 hasLookedUpCover: true, lookupAttempted: true)
        XCTAssertEqual(resolveCover(inputs), .use(.person))
    }

    func testAPersonsCoverBeatsADatabaseAnswer() {
        let inputs = CoverInputs(personChose: true, hasEmbeddedCover: false,
                                 hasLookedUpCover: true, lookupAttempted: true)
        XCTAssertEqual(resolveCover(inputs), .use(.person))
    }

    // MARK: - the file's own metadata first

    func testEmbeddedArtBeatsALookup() {
        let inputs = CoverInputs(hasEmbeddedCover: true, hasLookedUpCover: true,
                                 lookupAttempted: true)
        XCTAssertEqual(resolveCover(inputs), .use(.embedded))
    }

    func testEmbeddedArtIsUsedWithoutAnyLookup() {
        let inputs = CoverInputs(hasEmbeddedCover: true)
        XCTAssertEqual(resolveCover(inputs), .use(.embedded))
    }

    // MARK: - a lookup only when the file has none

    func testNoLocalCoverMeansTheAppMayLookOneUp() {
        XCTAssertEqual(resolveCover(CoverInputs()), .lookUp)
    }

    func testAPersonsCoverMeansNoLookupIsOffered() {
        // §7.4: nothing automatic. The check is that the decision is not
        // `.lookUp`, which is the only case in which the app may fetch at all.
        XCTAssertNotEqual(resolveCover(CoverInputs(personChose: true)), .lookUp)
    }

    func testAnAnsweredLookupIsDrawn() {
        let inputs = CoverInputs(hasLookedUpCover: true, lookupAttempted: true)
        XCTAssertEqual(resolveCover(inputs), .use(.lookedUp))
    }

    func testALookupThatFoundNothingIsNotRepeated() {
        let inputs = CoverInputs(lookupAttempted: true)
        XCTAssertEqual(resolveCover(inputs), .placeholder)
        // Asking again gives the same answer: a placeholder is a result, not a
        // prompt to retry on every scroll.
        XCTAssertEqual(resolveCover(inputs), .placeholder)
    }

    // MARK: - the precedence, spelled once

    func testThePrecedenceIsPersonThenFileThenDatabase() {
        XCTAssertEqual(coverPrecedence, [.person, .embedded, .lookedUp])
    }

    func testMetadataInputsCarryTheFilesOwnArt() {
        let metadata = TrackMetadata(title: "Song", hasEmbeddedCover: true)
        XCTAssertEqual(resolveCover(CoverInputs(metadata: metadata, personChose: false)),
                       .use(.embedded))
    }
}

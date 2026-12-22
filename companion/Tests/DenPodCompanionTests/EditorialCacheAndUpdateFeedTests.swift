// DenPod companion tests — the editorial/cover cache and the update feed's
// network step.
//
// Both suites stay offline: the cache is a temporary directory and every
// response comes from a fixed transport. The only real system work is the cover
// decoder, which is the same ImageIO path the device's cover pipeline uses.

import XCTest
import CoreGraphics
import ImageIO
@testable import DenPodCompanion

/// A transport with one fixed answer. `MockHTTPTransport` in
/// `NetworkClientsTests` records requests; this suite only needs a response, so
/// it has no mutable state and is safe to capture in an async call.
private final class FeedMockTransport: HTTPTransport, @unchecked Sendable {
    private let responder: @Sendable (URLRequest) throws -> (Data, HTTPURLResponse)

    init(responder: @escaping @Sendable (URLRequest) throws -> (Data, HTTPURLResponse)) {
        self.responder = responder
    }

    func data(for request: URLRequest) async throws -> (Data, HTTPURLResponse) {
        try responder(request)
    }
}

final class EditorialCacheAndUpdateFeedTests: XCTestCase {

    // MARK: - fixtures

    private func temporaryDirectory() throws -> URL {
        let directory = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodCacheTests-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: directory,
                                                withIntermediateDirectories: true)
        return directory
    }

    private func response(_ url: URL, status: Int) -> HTTPURLResponse {
        HTTPURLResponse(url: url, statusCode: status, httpVersion: nil,
                        headerFields: nil)!
    }

    /// A real PNG, so `DenPodCoverWriter.coverData` exercises ImageIO rather
    /// than a mocked decoder. A solid colour makes the RGB565 result exact.
    private func solidPNG(width: Int, height: Int,
                          red: CGFloat, green: CGFloat, blue: CGFloat) throws
        -> Data {
        let space = CGColorSpace(name: CGColorSpace.sRGB)!
        let context = try XCTUnwrap(CGContext(
            data: nil,
            width: width,
            height: height,
            bitsPerComponent: 8,
            bytesPerRow: width * 4,
            space: space,
            bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue
                | CGBitmapInfo.byteOrder32Big.rawValue))
        let colour = try XCTUnwrap(CGColor(colorSpace: space,
                                           components: [red, green, blue, 1]))
        context.setFillColor(colour)
        context.fill(CGRect(x: 0, y: 0, width: width, height: height))
        let image = try XCTUnwrap(context.makeImage())

        let output = NSMutableData()
        let destination = try XCTUnwrap(CGImageDestinationCreateWithData(
            output, "public.png" as CFString, 1, nil))
        CGImageDestinationAddImage(destination, image, nil)
        XCTAssertTrue(CGImageDestinationFinalize(destination))
        return output as Data
    }

    private func pixel(_ data: Data, x: Int, y: Int, size: Int) -> UInt16 {
        let index = (y * size + x) * 2
        return UInt16(data[data.startIndex + index])
            | (UInt16(data[data.startIndex + index + 1]) << 8)
    }

    // MARK: - editorial text

    func testEditorialRoundTripUsesANormalisedSafeKey() throws {
        let directory = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }
        let store = EditorialCacheStore(baseURL: directory)
        let key = "album::Talk Talk::Spirit of Eden"

        XCTAssertNil(store.loadEditorial(key: key))

        let first = "A record about silence, Eden and the colour blue."
        try store.saveEditorial(first, forKey: key)
        XCTAssertEqual(store.loadEditorial(key: key), first)

        // Surrounding whitespace and case are presentation, not identity.
        XCTAssertEqual(store.loadEditorial(key: "  ALBUM::talk talk::SPIRIT OF EDEN \n"),
                       first)

        // A second save replaces the first atomically.
        try store.saveEditorial("Revised.", forKey: key)
        XCTAssertEqual(store.loadEditorial(key: key), "Revised.")
        XCTAssertNil(store.loadEditorial(key: "album::another"))

        // The key is hashed, so no caller string becomes a path component.
        // The directory also holds the LRU index sidecar, which is metadata,
        // not a cache entry, so only entry files are counted here.
        let names = try entryFileNames(in: directory)
        XCTAssertEqual(names.count, 1)
        XCTAssertTrue(names[0].hasPrefix("editorial-"))
        XCTAssertTrue(names[0].hasSuffix(".txt"))

        try store.saveEditorial("outside", forKey: "../../escaped")
        XCTAssertFalse(FileManager.default.fileExists(
            atPath: directory.deletingLastPathComponent()
                .appendingPathComponent("escaped").path))
    }

    // MARK: - covers

    func testInvalidCoverBytesAreRefusedBeforeAnyFileExists() throws {
        let directory = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }
        let store = EditorialCacheStore(baseURL: directory)

        XCTAssertThrowsError(
            try store.saveCoverData(Data("this is not an image".utf8),
                                    forKey: "album::a::b")) {
            XCTAssertEqual($0 as? EditorialCacheError, .notAnImage)
        }
        XCTAssertNil(store.loadCoverData(forKey: "album::a::b"))
        XCTAssertEqual(try FileManager.default.contentsOfDirectory(
            atPath: directory.path), [])
    }

    func testValidCoverSaveReturnsDeviceSizesAndCachesOriginalBytes() throws {
        let directory = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }
        let store = EditorialCacheStore(baseURL: directory)
        let png = try solidPNG(width: 68, height: 68, red: 1, green: 0, blue: 0)

        let images = try store.saveCoverData(png, forKey: "album::a::b")
        XCTAssertEqual(images.cover68.count, DenPodCoverWriter.bytes68)
        XCTAssertEqual(images.cover112.count, DenPodCoverWriter.bytes112)
        XCTAssertEqual(pixel(images.cover68, x: 34, y: 34,
                             size: DenPodCoverWriter.size68), 0xF800)
        // The cache keeps the source, not the rendered pair.
        XCTAssertEqual(store.loadCoverData(forKey: "album::a::b"), png)
    }

    func testCoverDownloadValidatesRGB565AndCachesTheBody() async throws {
        let directory = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }
        let store = EditorialCacheStore(baseURL: directory)
        let png = try solidPNG(width: 120, height: 80, red: 1, green: 0, blue: 0)
        let url = URL(string: "https://covers.example/talk-talk.png")!

        let transport = FeedMockTransport { request in
            (png, HTTPURLResponse(url: request.url!, statusCode: 200,
                                  httpVersion: nil, headerFields: nil)!)
        }
        let images = try await store.fetchAndCacheCover(
            from: url, forKey: "album::Talk Talk::Spirit of Eden",
            transport: transport)

        XCTAssertEqual(images.cover68.count, 9_248)
        XCTAssertEqual(images.cover112.count, 25_088)
        XCTAssertEqual(pixel(images.cover68, x: 0, y: 0,
                             size: DenPodCoverWriter.size68), 0xF800)
        XCTAssertEqual(store.loadCoverData(
            forKey: "album::Talk Talk::Spirit of Eden"), png)
    }

    func testCoverDownloadRefusalsAndNoCacheEntry() async throws {
        let directory = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }
        let store = EditorialCacheStore(baseURL: directory)
        let url = URL(string: "https://covers.example/missing.png")!

        let notFound = FeedMockTransport { request in
            (Data(), HTTPURLResponse(url: request.url!, statusCode: 404,
                                     httpVersion: nil, headerFields: nil)!)
        }
        do {
            _ = try await store.fetchAndCacheCover(from: url, forKey: "a",
                                                   transport: notFound)
            XCTFail("expected HTTP 404")
        } catch let error as EditorialCacheError {
            XCTAssertEqual(error, .httpStatus(404))
        }
        XCTAssertNil(store.loadCoverData(forKey: "a"))

        let empty = FeedMockTransport { request in
            (Data(), HTTPURLResponse(url: request.url!, statusCode: 200,
                                     httpVersion: nil, headerFields: nil)!)
        }
        do {
            _ = try await store.fetchAndCacheCover(from: url, forKey: "a",
                                                   transport: empty)
            XCTFail("expected an empty-body refusal")
        } catch let error as EditorialCacheError {
            XCTAssertEqual(error, .emptyResponse)
        }

        let garbage = FeedMockTransport { request in
            (Data("GIF89a but not really".utf8),
             HTTPURLResponse(url: request.url!, statusCode: 200,
                             httpVersion: nil, headerFields: nil)!)
        }
        do {
            _ = try await store.fetchAndCacheCover(from: url, forKey: "a",
                                                   transport: garbage)
            XCTFail("expected a not-an-image refusal")
        } catch let error as EditorialCacheError {
            XCTAssertEqual(error, .notAnImage)
        }
        XCTAssertNil(store.loadCoverData(forKey: "a"))
    }

    // MARK: - the persistent bound (§7.3: no unbounded cache)

    /// Entry files only: the index sidecar and the artwork track map are
    /// metadata and never count toward the bound.
    private func entryFileNames(in directory: URL) throws -> [String] {
        try FileManager.default.contentsOfDirectory(atPath: directory.path)
            .filter {
                ($0.hasPrefix("editorial-") && $0.hasSuffix(".txt"))
                    || ($0.hasPrefix("cover-") && $0.hasSuffix(".img"))
            }
    }

    func testPersistentBoundEvictsOldestPast64UniqueKeys() throws {
        let directory = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }
        let store = EditorialCacheStore(baseURL: directory)

        // 70 unique keys against the 64-entry bound.
        for index in 0..<70 {
            try store.saveEditorial("text \(index)",
                                    forKey: "album::Artist::Album \(index)")
        }

        XCTAssertEqual(try entryFileNames(in: directory).count,
                       EditorialCacheStore.maxPersistentEntries)
        // Deterministic LRU over the write order: the six oldest writes were
        // evicted, everything written after them survives.
        for index in 0..<6 {
            XCTAssertNil(store.loadEditorial(
                key: "album::Artist::Album \(index)"), "key \(index)")
        }
        for index in 6..<70 {
            XCTAssertEqual(store.loadEditorial(
                key: "album::Artist::Album \(index)"), "text \(index)")
        }
    }

    func testPersistentBoundSurvivesReloadAndReadsRefreshRecency() throws {
        let directory = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }
        let store = EditorialCacheStore(baseURL: directory)
        for index in 0..<EditorialCacheStore.maxPersistentEntries {
            try store.saveEditorial("text \(index)", forKey: "key-\(index)")
        }

        // A relaunch: a fresh store over the same directory, driven by the
        // persisted index rather than any in-memory state.
        let reloaded = EditorialCacheStore(baseURL: directory)
        XCTAssertEqual(reloaded.loadEditorial(key: "key-0"), "text 0")
        try reloaded.saveEditorial("text 64", forKey: "key-64")

        // key-0 was read after all the writes, so the least-recently-used
        // entry is now key-1 — and the bound still holds after the reload.
        XCTAssertEqual(reloaded.loadEditorial(key: "key-0"), "text 0")
        XCTAssertNil(reloaded.loadEditorial(key: "key-1"))
        XCTAssertEqual(reloaded.loadEditorial(key: "key-2"), "text 2")
        XCTAssertEqual(reloaded.loadEditorial(key: "key-64"), "text 64")
        XCTAssertEqual(try entryFileNames(in: directory).count,
                       EditorialCacheStore.maxPersistentEntries)
    }

    func testEditorialAndCoverFilesShareOnePersistentBound() throws {
        let directory = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }
        let store = EditorialCacheStore(baseURL: directory)
        let png = try solidPNG(width: 68, height: 68, red: 0, green: 1, blue: 0)

        // 40 editorial + 30 cover files = 70 entries against ONE shared
        // bound, not one bound per kind.
        for index in 0..<40 {
            try store.saveEditorial("text \(index)", forKey: "editorial-\(index)")
        }
        for index in 0..<30 {
            try store.saveCoverData(png, forKey: "cover-\(index)")
        }

        XCTAssertEqual(try entryFileNames(in: directory).count,
                       EditorialCacheStore.maxPersistentEntries)
        // The six oldest writes overall (editorial 0…5) were evicted;
        // everything written after them survives, whichever kind it is.
        for index in 0..<6 {
            XCTAssertNil(store.loadEditorial(key: "editorial-\(index)"))
        }
        XCTAssertEqual(store.loadEditorial(key: "editorial-6"), "text 6")
        XCTAssertEqual(store.loadEditorial(key: "editorial-39"), "text 39")
        XCTAssertNotNil(store.loadCoverData(forKey: "cover-0"))
        XCTAssertNotNil(store.loadCoverData(forKey: "cover-29"))
    }

    // MARK: - the update feed

    func testFetchManifestRoundTripsAReleasedPayload() async throws {
        let manifest = UpdateFixtures.manifest()
        let url = URL(string: "https://updates.example/denpod-0.9.0.bin")!
        let transport = FeedMockTransport { request in
            (Data(manifest.encoded()),
             HTTPURLResponse(url: request.url!, statusCode: 200,
                             httpVersion: nil, headerFields: nil)!)
        }
        let client = UpdateFeedClient(transport: transport)
        let fetched = try await client.fetchManifest(from: url)
        XCTAssertEqual(fetched, manifest)
    }

    func testFetchManifestNamesHTTPAndMalformedRefusals() async throws {
        let url = URL(string: "https://updates.example/manifest.bin")!
        let missing = FeedMockTransport { request in
            (Data(), HTTPURLResponse(url: request.url!, statusCode: 404,
                                     httpVersion: nil, headerFields: nil)!)
        }
        do {
            _ = try await UpdateFeedClient(transport: missing)
                .fetchManifest(from: url)
            XCTFail("expected HTTP 404")
        } catch let error as UpdateFeedError {
            XCTAssertEqual(error, .httpStatus(404))
        }

        let garbage = FeedMockTransport { request in
            (Data(repeating: 0, count: 512),
             HTTPURLResponse(url: request.url!, statusCode: 200,
                             httpVersion: nil, headerFields: nil)!)
        }
        do {
            _ = try await UpdateFeedClient(transport: garbage)
                .fetchManifest(from: url)
            XCTFail("expected a malformed manifest")
        } catch let error as UpdateFeedError {
            XCTAssertEqual(error, .manifestInvalid)
        }
    }

    func testVerifiedFirmwareDownloadKeepsExactlyTheReleaseBytes() async throws {
        let directory = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }

        let bytes = [UInt8]("DenPod firmware image, 0x08000000".utf8)
        let hash = UpdateFixtures.contentHash(of: bytes)
        let manifest = UpdateFixtures.manifest(
            firmwareLength: UInt32(bytes.count),
            firmwareHash: hash)
        let url = URL(string: "https://updates.example/firmware.bin")!
        let transport = FeedMockTransport { request in
            (Data(bytes), HTTPURLResponse(url: request.url!, statusCode: 200,
                                          httpVersion: nil, headerFields: nil)!)
        }

        let artifact = try await UpdateFeedClient(transport: transport)
            .downloadAndVerify(from: url, manifest: manifest, role: .firmware,
                               destinationDirectory: directory)

        XCTAssertEqual(artifact.role, .firmware)
        XCTAssertEqual(artifact.sha256, hash)
        XCTAssertEqual(artifact.url.deletingLastPathComponent()
            .standardizedFileURL, directory.standardizedFileURL)
        XCTAssertEqual(try Data(contentsOf: artifact.url), Data(bytes))
        XCTAssertEqual(try FileManager.default.contentsOfDirectory(
            atPath: directory.path).count, 1)
    }

    func testCorruptDigestIsRefusedAndTheTemporaryFileIsDeleted() async throws {
        let directory = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }

        let good = [UInt8]("the release's firmware bytes".utf8)
        var corrupt = good
        corrupt[corrupt.count - 1] ^= 0xFF
        let corruptBytes = corrupt
        let expected = UpdateFixtures.contentHash(of: good)
        let actual = UpdateFixtures.contentHash(of: corruptBytes)
        let manifest = UpdateFixtures.manifest(
            firmwareLength: UInt32(good.count),
            firmwareHash: expected)
        let url = URL(string: "https://updates.example/firmware.bin")!
        let transport = FeedMockTransport { request in
            (Data(corruptBytes), HTTPURLResponse(url: request.url!, statusCode: 200,
                                                 httpVersion: nil, headerFields: nil)!)
        }

        do {
            _ = try await UpdateFeedClient(transport: transport)
                .downloadAndVerify(from: url, manifest: manifest,
                                   role: .firmware,
                                   destinationDirectory: directory)
            XCTFail("expected a digest refusal")
        } catch let error as UpdateFeedError {
            guard case .verificationRefused(.digest(let role, let wanted,
                                                    let measured)) = error else {
                XCTFail("expected a digest refusal, got \(error)")
                return
            }
            XCTAssertEqual(role, .firmware)
            XCTAssertEqual(wanted, expected)
            XCTAssertEqual(measured, actual)
        }
        XCTAssertEqual(try FileManager.default.contentsOfDirectory(
            atPath: directory.path), [])
    }

    func testTruncatedDownloadIsRefusedByLengthAndDeleted() async throws {
        let directory = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }

        let bytes = [UInt8]("short".utf8)
        let manifest = UpdateFixtures.manifest(
            firmwareLength: UInt32(bytes.count + 8),
            firmwareHash: UpdateFixtures.hash(2))
        let url = URL(string: "https://updates.example/firmware.bin")!
        let transport = FeedMockTransport { request in
            (Data(bytes), HTTPURLResponse(url: request.url!, statusCode: 200,
                                          httpVersion: nil, headerFields: nil)!)
        }

        do {
            _ = try await UpdateFeedClient(transport: transport)
                .downloadAndVerify(from: url, manifest: manifest,
                                   role: .firmware,
                                   destinationDirectory: directory)
            XCTFail("expected a length refusal")
        } catch let error as UpdateFeedError {
            guard case .verificationRefused(.length(let role, let wanted,
                                                    let measured)) = error else {
                XCTFail("expected a length refusal, got \(error)")
                return
            }
            XCTAssertEqual(role, .firmware)
            XCTAssertEqual(wanted, UInt32(bytes.count + 8))
            XCTAssertEqual(measured, UInt64(bytes.count))
        }
        XCTAssertEqual(try FileManager.default.contentsOfDirectory(
            atPath: directory.path), [])
    }

    func testArtifactHTTP404WritesNothing() async throws {
        let directory = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }
        let manifest = UpdateFixtures.manifest()
        let url = URL(string: "https://updates.example/firmware.bin")!
        let transport = FeedMockTransport { request in
            (Data("not here".utf8),
             HTTPURLResponse(url: request.url!, statusCode: 404,
                             httpVersion: nil, headerFields: nil)!)
        }

        do {
            _ = try await UpdateFeedClient(transport: transport)
                .downloadAndVerify(from: url, manifest: manifest,
                                   role: .firmware,
                                   destinationDirectory: directory)
            XCTFail("expected HTTP 404")
        } catch let error as UpdateFeedError {
            XCTAssertEqual(error, .httpStatus(404))
        }
        XCTAssertEqual(try FileManager.default.contentsOfDirectory(
            atPath: directory.path), [])
    }

    // MARK: - transport authentication and download bounds

    /// The feed names code that runs on the device, so a plaintext URL is
    /// refused before the transport is ever asked.
    func testPlaintextFeedURLsAreRefusedBeforeAnyRequest() async throws {
        let counter = RequestCounter()
        let transport = FeedMockTransport { request in
            counter.note()
            return (Data(), HTTPURLResponse(url: request.url!, statusCode: 200,
                                            httpVersion: nil, headerFields: nil)!)
        }
        let client = UpdateFeedClient(transport: transport)
        let httpURL = URL(string: "http://updates.example/manifest.bin")!

        do {
            _ = try await client.fetchManifest(from: httpURL)
            XCTFail("expected an insecure-transport refusal")
        } catch let error as UpdateFeedError {
            XCTAssertEqual(error, .insecureTransport(httpURL.absoluteString))
        }

        let directory = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }
        do {
            _ = try await client.downloadAndVerify(
                from: httpURL, manifest: UpdateFixtures.manifest(),
                role: .firmware, destinationDirectory: directory)
            XCTFail("expected an insecure-transport refusal")
        } catch let error as UpdateFeedError {
            XCTAssertEqual(error, .insecureTransport(httpURL.absoluteString))
        }
        XCTAssertEqual(counter.value, 0,
                       "a refused URL must not reach the transport at all")
    }

    /// The download is bounded by the release's declared length: a body that
    /// delivers more is refused before a byte is written to disk.
    func testOversizedDownloadIsRefusedBeforeAnythingIsWritten() async throws {
        let directory = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }

        let declared = [UInt8]("the release's firmware bytes".utf8)
        let oversized = declared + [UInt8]("plus attacker-controlled tail".utf8)
        let manifest = UpdateFixtures.manifest(
            firmwareLength: UInt32(declared.count),
            firmwareHash: UpdateFixtures.contentHash(of: declared))
        let url = URL(string: "https://updates.example/firmware.bin")!
        let transport = FeedMockTransport { request in
            (Data(oversized), HTTPURLResponse(url: request.url!, statusCode: 200,
                                              httpVersion: nil, headerFields: nil)!)
        }

        do {
            _ = try await UpdateFeedClient(transport: transport)
                .downloadAndVerify(from: url, manifest: manifest,
                                   role: .firmware,
                                   destinationDirectory: directory)
            XCTFail("expected a length refusal")
        } catch let error as UpdateFeedError {
            guard case .verificationRefused(.length(let role, let wanted,
                                                    let measured)) = error else {
                XCTFail("expected a length refusal, got \(error)")
                return
            }
            XCTAssertEqual(role, .firmware)
            XCTAssertEqual(wanted, UInt32(declared.count))
            XCTAssertEqual(measured, UInt64(oversized.count))
        }
        XCTAssertEqual(try FileManager.default.contentsOfDirectory(
            atPath: directory.path), [],
            "an oversized body is refused before it is written")
    }

    /// The same bound applied to the response's own promise, before the body
    /// is even considered.
    func testOversizedContentLengthPromiseIsRefused() async throws {
        let directory = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }

        let declared = [UInt8]("firmware".utf8)
        let manifest = UpdateFixtures.manifest(
            firmwareLength: UInt32(declared.count),
            firmwareHash: UpdateFixtures.contentHash(of: declared))
        let url = URL(string: "https://updates.example/firmware.bin")!
        let transport = FeedMockTransport { request in
            (Data(declared),
             HTTPURLResponse(url: request.url!, statusCode: 200, httpVersion: nil,
                             headerFields: ["Content-Length": "999999"])!)
        }

        do {
            _ = try await UpdateFeedClient(transport: transport)
                .downloadAndVerify(from: url, manifest: manifest,
                                   role: .firmware,
                                   destinationDirectory: directory)
            XCTFail("expected a length refusal")
        } catch let error as UpdateFeedError {
            guard case .verificationRefused(.length) = error else {
                XCTFail("expected a length refusal, got \(error)")
                return
            }
        }
        XCTAssertEqual(try FileManager.default.contentsOfDirectory(
            atPath: directory.path), [])
    }
}

/// A sendable request counter for transports that must prove they were
/// never asked.
private final class RequestCounter: @unchecked Sendable {
    private let lock = NSLock()
    private var count = 0

    func note() {
        lock.lock()
        count += 1
        lock.unlock()
    }

    var value: Int {
        lock.lock()
        defer { lock.unlock() }
        return count
    }
}

// DenPod companion tests — batch cover fetch, cache persistence and
// cancellation, all against an offline mock transport and a temp cache.

import XCTest
import CoreGraphics
import ImageIO
@testable import DenPodCompanion

private let artworkSearchJSON = """
{"releases":[{"id":"mbid-1","title":"Spirit of Eden","date":"1988",
  "artist-credit":[{"name":"Talk Talk"}]}]}
"""

private func httpResponse(_ url: URL, status: Int = 200) -> HTTPURLResponse {
    HTTPURLResponse(url: url, statusCode: status, httpVersion: nil,
                    headerFields: nil)!
}

private final class ArtworkMockTransport: HTTPTransport, @unchecked Sendable {
    private let lock = NSLock()
    private var _requests: [URLRequest] = []
    private let handler: @Sendable (URLRequest) throws -> (Data, HTTPURLResponse)

    init(handler: @escaping @Sendable (URLRequest) throws -> (Data, HTTPURLResponse)) {
        self.handler = handler
    }

    var requests: [URLRequest] {
        lock.lock()
        defer { lock.unlock() }
        return _requests
    }

    private func record(_ request: URLRequest) {
        lock.lock()
        _requests.append(request)
        lock.unlock()
    }

    func data(for request: URLRequest) async throws -> (Data, HTTPURLResponse) {
        record(request)
        return try handler(request)
    }
}

private final class ArtworkProgressBox: @unchecked Sendable {
    private let lock = NSLock()
    private var _events: [ArtworkBatchProgress] = []

    func append(_ event: ArtworkBatchProgress) {
        lock.lock()
        _events.append(event)
        lock.unlock()
    }

    var events: [ArtworkBatchProgress] {
        lock.lock()
        defer { lock.unlock() }
        return _events
    }
}

final class ArtworkBatchServiceTests: XCTestCase {

    private func temporaryDirectory() throws -> URL {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodArtworkBatch-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: dir,
                                                withIntermediateDirectories: true)
        return dir
    }

    private func solidPNG(width: Int = 68, height: Int = 68) throws -> Data {
        let space = CGColorSpace(name: CGColorSpace.sRGB)!
        let context = try XCTUnwrap(CGContext(
            data: nil, width: width, height: height,
            bitsPerComponent: 8, bytesPerRow: width * 4, space: space,
            bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue
                | CGBitmapInfo.byteOrder32Big.rawValue))
        let colour = try XCTUnwrap(CGColor(colorSpace: space,
                                           components: [1, 0, 0, 1]))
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

    private func hash(_ value: Int) -> ContentHash {
        ContentHash(String(format: "%064x", value))!
    }

    private func track(_ value: Int, artist: String = "Talk Talk",
                       album: String = "Spirit of Eden",
                       title: String = "Eden",
                       hasLocalCover: Bool = false) -> ArtworkTrack {
        ArtworkTrack(contentHash: hash(value), artist: artist, album: album,
                     title: title, hasLocalCover: hasLocalCover)
    }

    // MARK: - batch fetch

    func testBatchFetchesOncePerAlbumAndMapsTracksAndSkipsLocalCovers() async throws {
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }
        let cache = EditorialCacheStore(baseURL: dir)
        let png = try solidPNG()
        let transport = ArtworkMockTransport { request in
            let url = request.url!
            if url.host == "musicbrainz.org" {
                return (Data(artworkSearchJSON.utf8), httpResponse(url))
            }
            if url.host == "coverartarchive.org" {
                return (png, httpResponse(url))
            }
            return (Data(), httpResponse(url, status: 404))
        }
        let service = ArtworkBatchService(cache: cache,
                                          metadataLookupEnabled: true,
                                          transport: transport)
        let progress = ArtworkProgressBox()
        let result = await service.fetchMissingCovers(
            for: [
                track(1),
                track(2),
                track(3, hasLocalCover: true),
            ],
            progress: { progress.append($0) })

        let expectedKey = "album::Talk Talk::Spirit of Eden"
        XCTAssertEqual(result.coversByTrack.count, 2)
        XCTAssertEqual(result.coversByTrack[hash(1)], png)
        XCTAssertEqual(result.coversByTrack[hash(2)], png)
        XCTAssertNil(result.coversByTrack[hash(3)])
        XCTAssertEqual(result.cacheKeysByTrack[hash(1)], expectedKey)
        XCTAssertEqual(result.cacheKeysByTrack[hash(2)], expectedKey)
        XCTAssertEqual(result.skippedTrackCount, 1)
        XCTAssertEqual(result.fetchedAlbumCount, 1)
        XCTAssertEqual(result.cachedAlbumCount, 0)
        XCTAssertEqual(result.failedAlbumCount, 0)
        XCTAssertTrue(result.failures.isEmpty)
        XCTAssertFalse(result.wasCancelled)
        XCTAssertEqual(result.coverData(for: hash(1)), png)

        // One MusicBrainz search and one cover download served both tracks.
        let requests = transport.requests
        XCTAssertEqual(requests.count, 2)
        XCTAssertTrue(requests.contains { $0.url?.host == "musicbrainz.org" })
        XCTAssertTrue(requests.contains { $0.url?.host == "coverartarchive.org" })

        XCTAssertEqual(cache.loadCoverData(forKey: expectedKey), png)

        let events = progress.events
        XCTAssertEqual(events.count, 1)
        XCTAssertEqual(events[0].completedAlbums, 1)
        XCTAssertEqual(events[0].totalAlbums, 1)
        XCTAssertEqual(events[0].artist, "Talk Talk")
        XCTAssertEqual(events[0].album, "Spirit of Eden")
        XCTAssertEqual(events[0].fetchedAlbumCount, 1)
        XCTAssertEqual(events[0].fractionCompleted, 1.0)
    }

    func testCachedCoverForTrackHashIsRestoredAfterRestart() async throws {
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }
        let png = try solidPNG()
        let transport = ArtworkMockTransport { request in
            let url = request.url!
            if url.host == "musicbrainz.org" {
                return (Data(artworkSearchJSON.utf8), httpResponse(url))
            }
            return (png, httpResponse(url))
        }
        let first = ArtworkBatchService(cache: EditorialCacheStore(baseURL: dir),
                                        metadataLookupEnabled: true,
                                        transport: transport)
        let result = await first.fetchMissingCovers(for: [track(10), track(11)])
        XCTAssertEqual(result.coversByTrack.count, 2)
        XCTAssertTrue(FileManager.default.fileExists(atPath: first.mappingFileURL.path))

        // A brand new service instance over the same cache directory: no
        // in-memory state carries over, only the persisted cache and map.
        let restarted = ArtworkBatchService(cache: EditorialCacheStore(baseURL: dir),
                                            metadataLookupEnabled: true,
                                            transport: ArtworkMockTransport { request in
            XCTFail("unexpected network request: \(request.url?.absoluteString ?? "")")
            return (Data(), httpResponse(request.url!, status: 500))
        })
        XCTAssertEqual(restarted.cachedCover(forTrackHash: hash(10)), png)
        XCTAssertEqual(restarted.cachedCover(forTrackHash: hash(11)), png)
        XCTAssertEqual(restarted.cacheKey(forTrackHash: hash(10)),
                       "album::Talk Talk::Spirit of Eden")
        XCTAssertEqual(restarted.cachedCovers(forTrackHashes: [hash(10), hash(99)]),
                       [hash(10): png])
        XCTAssertEqual(restarted.cachedCover(for: track(10)), png)
        XCTAssertEqual(ArtworkBatchService.loadCachedCover(
            forTrackHash: hash(10), from: EditorialCacheStore(baseURL: dir)), png)
        XCTAssertNil(restarted.cachedCover(forTrackHash: hash(99)))
    }

    func testSecondBatchUsesPersistentCacheWithoutNetwork() async throws {
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }
        let png = try solidPNG()
        let cache = EditorialCacheStore(baseURL: dir)
        try cache.saveCoverData(png, forKey: "album::Talk Talk::Spirit of Eden")

        let transport = ArtworkMockTransport { request in
            XCTFail("cache hit must not fetch: \(request.url?.absoluteString ?? "")")
            return (Data(), httpResponse(request.url!, status: 500))
        }
        let service = ArtworkBatchService(cache: cache,
                                          metadataLookupEnabled: true,
                                          transport: transport)
        let result = await service.fetchMissingCovers(for: [track(20), track(21)])

        XCTAssertEqual(result.fetchedAlbumCount, 0)
        XCTAssertEqual(result.cachedAlbumCount, 1)
        XCTAssertEqual(result.coversByTrack[hash(20)], png)
        XCTAssertEqual(result.coversByTrack[hash(21)], png)
        XCTAssertTrue(transport.requests.isEmpty)
        // The cache hit still records the hash-to-album map.
        XCTAssertEqual(service.cachedCover(forTrackHash: hash(20)), png)
    }

    func testTrackMapPrunesEntriesWhoseCoverTheBoundEvicted() async throws {
        // §7.3: neither the cache files nor the track map may grow without
        // bound. The cache's persistent 64-entry LRU bound evicts the oldest
        // cover here for real, and the next map persist must prune the
        // dangling entry instead of accumulating it forever.
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }
        let png = try solidPNG()
        let cache = EditorialCacheStore(baseURL: dir)
        let goneKey = "album::Talk Talk::Gone"
        let aliveKey = "album::Talk Talk::Alive"
        try cache.saveCoverData(png, forKey: goneKey)   // the oldest write
        try cache.saveCoverData(png, forKey: aliveKey)

        // Seed the track map with one entry per cover.
        let seeded: [String: String] = [
            hash(9).hex.lowercased(): goneKey,
            hash(2).hex.lowercased(): aliveKey,
        ]
        try JSONEncoder().encode(seeded)
            .write(to: dir.appendingPathComponent(ArtworkBatchService.mappingFileName))

        // Fill the cache past its bound: 2 covers + 63 editorial files, so
        // exactly one eviction — the oldest file, the gone cover.
        for index in 0..<63 {
            try cache.saveEditorial("text \(index)", forKey: "filler-\(index)")
        }
        XCTAssertNil(cache.loadCoverData(forKey: goneKey))
        XCTAssertNotNil(cache.loadCoverData(forKey: aliveKey))

        // A batch that persists mappings (a plain cache hit, no network)
        // prunes the dangling entry and keeps the live ones.
        let transport = ArtworkMockTransport { request in
            XCTFail("cache hit must not fetch: \(request.url?.absoluteString ?? "")")
            return (Data(), httpResponse(request.url!, status: 500))
        }
        let service = ArtworkBatchService(cache: cache,
                                          metadataLookupEnabled: true,
                                          transport: transport)
        let result = await service.fetchMissingCovers(
            for: [track(3, album: "Alive")])
        XCTAssertEqual(result.cachedAlbumCount, 1)
        XCTAssertTrue(transport.requests.isEmpty)

        let mapData = try Data(contentsOf:
            dir.appendingPathComponent(ArtworkBatchService.mappingFileName))
        let mappings = try JSONDecoder().decode([String: String].self,
                                                from: mapData)
        XCTAssertNil(mappings[hash(9).hex.lowercased()],
                     "the evicted cover's map entry is pruned")
        XCTAssertEqual(mappings[hash(2).hex.lowercased()], aliveKey)
        XCTAssertEqual(mappings[hash(3).hex.lowercased()], aliveKey)
    }

    func testLegacyTrackKeyCacheIsFoundByHashHelper() throws {
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }
        let png = try solidPNG()
        let cache = EditorialCacheStore(baseURL: dir)
        let hash = hash(30)
        try cache.saveCoverData(png, forKey: ArtworkBatchService.trackCacheKey(for: hash))

        let service = ArtworkBatchService(cache: cache)
        XCTAssertEqual(service.cachedCover(forTrackHash: hash), png)
        XCTAssertEqual(service.cacheKey(forTrackHash: hash),
                       ArtworkBatchService.trackCacheKey(for: hash))
        XCTAssertEqual(ArtworkBatchService.trackCacheKey(for: hash),
                       "track::\(hash.hex)")
    }

    // MARK: - refusals and per-album failures

    func testDisabledLookupMakesNoRequestsAndReportsFailures() async throws {
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }
        let transport = ArtworkMockTransport { request in
            XCTFail("disabled lookup must not fetch")
            return (Data(), httpResponse(request.url!, status: 500))
        }
        let service = ArtworkBatchService(cache: EditorialCacheStore(baseURL: dir),
                                          metadataLookupEnabled: false,
                                          transport: transport)
        let result = await service.fetchMissingCovers(for: [track(1), track(2)])

        XCTAssertTrue(result.coversByTrack.isEmpty)
        XCTAssertEqual(result.failedAlbumCount, 1)
        XCTAssertEqual(result.failures.count, 1)
        XCTAssertEqual(result.failures[0].trackHashes, [hash(1), hash(2)])
        XCTAssertTrue(result.failures[0].message.lowercased().contains("turned off")
            || result.failures[0].message.lowercased().contains("disabled"))
        XCTAssertTrue(transport.requests.isEmpty)
    }

    func testOneFailedAlbumDoesNotStopAnother() async throws {
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }
        let png = try solidPNG()
        let transport = ArtworkMockTransport { request in
            let url = request.url!
            if url.host == "musicbrainz.org" {
                if url.absoluteString.contains("Missing") {
                    return (Data("{\"releases\":[]}".utf8), httpResponse(url))
                }
                return (Data(artworkSearchJSON.utf8), httpResponse(url))
            }
            return (png, httpResponse(url))
        }
        let service = ArtworkBatchService(cache: EditorialCacheStore(baseURL: dir),
                                          metadataLookupEnabled: true,
                                          transport: transport)
        let result = await service.fetchMissingCovers(for: [
            track(1, artist: "Talk Talk", album: "Spirit of Eden"),
            track(2, artist: "Nobody", album: "Missing"),
        ])

        XCTAssertEqual(result.coversByTrack[hash(1)], png)
        XCTAssertNil(result.coversByTrack[hash(2)])
        XCTAssertEqual(result.fetchedAlbumCount, 1)
        XCTAssertEqual(result.failedAlbumCount, 1)
        XCTAssertEqual(result.failures.count, 1)
        XCTAssertEqual(result.failures[0].artist, "Nobody")
        XCTAssertEqual(result.failures[0].trackHashes, [hash(2)])
        XCTAssertTrue(result.failures[0].message.contains("no matching release"))
    }

    func testTracksWithoutMetadataFailWithoutNetwork() async throws {
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }
        let transport = ArtworkMockTransport { request in
            XCTFail("no metadata means no request")
            return (Data(), httpResponse(request.url!, status: 500))
        }
        let service = ArtworkBatchService(cache: EditorialCacheStore(baseURL: dir),
                                          metadataLookupEnabled: true,
                                          transport: transport)
        let result = await service.fetchMissingCovers(for: [
            ArtworkTrack(contentHash: hash(40))
        ])
        XCTAssertEqual(result.failedAlbumCount, 1)
        XCTAssertEqual(result.failures[0].message,
                       ArtworkBatchError.insufficientMetadata.localizedDescription)
        XCTAssertTrue(transport.requests.isEmpty)
    }

    // MARK: - cancellation

    func testCancellationStopsBeforeNextAlbumAndKeepsPartialState() async throws {
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }
        let png = try solidPNG()
        let transport = ArtworkMockTransport { request in
            let url = request.url!
            if url.host == "musicbrainz.org" {
                // The first search cancels the task running the batch.
                withUnsafeCurrentTask { task in task?.cancel() }
                return (Data(artworkSearchJSON.utf8), httpResponse(url))
            }
            return (png, httpResponse(url))
        }
        let service = ArtworkBatchService(cache: EditorialCacheStore(baseURL: dir),
                                          metadataLookupEnabled: true,
                                          transport: transport)
        let progress = ArtworkProgressBox()
        let first = track(1, artist: "Talk Talk", album: "Spirit of Eden")
        let second = track(2, artist: "Talk Talk", album: "The Colour of Spring")
        let task = Task {
            await service.fetchMissingCovers(for: [first, second],
                                             progress: { progress.append($0) })
        }
        let result = await task.value

        XCTAssertTrue(result.wasCancelled)
        XCTAssertTrue(result.coversByTrack.isEmpty)
        XCTAssertEqual(result.fetchedAlbumCount, 0)
        XCTAssertEqual(result.failedAlbumCount, 0)
        XCTAssertTrue(result.failures.isEmpty)
        // Only the first album's MusicBrainz search ran; the second was never
        // started and no cover download was attempted.
        let searches = transport.requests.filter { $0.url?.host == "musicbrainz.org" }
        XCTAssertEqual(searches.count, 1)
        XCTAssertFalse(transport.requests.contains { $0.url?.host == "coverartarchive.org" })
        XCTAssertTrue(progress.events.isEmpty)
    }
}

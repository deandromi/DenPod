// DenPod companion — LRCLIB lyrics lookup, strictly opt-in and offline in
// tests through the injectable HTTPTransport.

import XCTest
@testable import DenPodCompanion

private final class LyricsMockHTTPTransport: HTTPTransport, @unchecked Sendable {
    var recordedRequests: [URLRequest] = []
    var responder: @Sendable (URLRequest) throws -> (Data, HTTPURLResponse)

    init(responder: @escaping @Sendable (URLRequest) throws -> (Data, HTTPURLResponse)) {
        self.responder = responder
    }

    func data(for request: URLRequest) async throws -> (Data, HTTPURLResponse) {
        recordedRequests.append(request)
        return try responder(request)
    }
}

private func lyricsResponse(_ request: URLRequest, status: Int) -> HTTPURLResponse {
    HTTPURLResponse(url: request.url!, statusCode: status,
                    httpVersion: nil, headerFields: nil)!
}

final class LyricsLookupClientTests: XCTestCase {

    private func queryItems(of request: URLRequest) -> [String: String] {
        let items = URLComponents(url: request.url!,
                                  resolvingAgainstBaseURL: false)?.queryItems
            ?? []
        return Dictionary(uniqueKeysWithValues:
            items.map { ($0.name, $0.value ?? "") })
    }

    func testClientIsDisabledByDefaultAndRefusesWithoutTransport() async {
        let transport = LyricsMockHTTPTransport { request in
            (Data(), lyricsResponse(request, status: 200))
        }
        let client = LyricsLookupClient(transport: transport)

        XCTAssertFalse(client.isEnabled)
        do {
            _ = try await client.fetchLyrics(title: "Song", artist: "Artist",
                                             album: "Album",
                                             durationSeconds: 200)
            XCTFail("expected LyricsLookupError.disabled")
        } catch let error as LyricsLookupError {
            XCTAssertEqual(error, .disabled)
        } catch {
            XCTFail("unexpected error: \(error)")
        }
        XCTAssertTrue(transport.recordedRequests.isEmpty)

        do {
            _ = try await client.searchLyrics(title: "Song", artist: "Artist")
            XCTFail("expected LyricsLookupError.disabled")
        } catch let error as LyricsLookupError {
            XCTAssertEqual(error, .disabled)
        } catch {
            XCTFail("unexpected error: \(error)")
        }
        XCTAssertTrue(transport.recordedRequests.isEmpty)
    }

    func testFetchPrefersExactDurationMatchAndDecodesLRCLIBJSON() async throws {
        let json = """
        [
          {
            "id": 2,
            "trackName": "Song",
            "artistName": "Artist",
            "albumName": "Album",
            "duration": 201,
            "instrumental": false,
            "plainLyrics": "plain words",
            "syncedLyrics": null
          },
          {
            "id": 1,
            "trackName": "Song",
            "artistName": "Artist",
            "albumName": "Album",
            "duration": 200,
            "instrumental": false,
            "plainLyrics": "plain words",
            "syncedLyrics": "[00:01.00]first line\\n[00:05.50]second line"
          }
        ]
        """
        let transport = LyricsMockHTTPTransport { request in
            (Data(json.utf8), lyricsResponse(request, status: 200))
        }
        let client = LyricsLookupClient(isEnabled: true, transport: transport)

        let fetched = try await client.fetchLyrics(
            title: "Song", artist: "Artist", album: "Album",
            durationSeconds: 200)

        let result = try XCTUnwrap(fetched)
        XCTAssertEqual(result.id, 1)
        XCTAssertEqual(result.title, "Song")
        XCTAssertEqual(result.artist, "Artist")
        XCTAssertEqual(result.album, "Album")
        XCTAssertEqual(result.durationSeconds, 200)
        XCTAssertFalse(result.instrumental)
        XCTAssertTrue(result.hasLyrics)
        XCTAssertTrue(result.hasSyncedLyrics)
        XCTAssertEqual(result.plainLyrics, "plain words")
        XCTAssertEqual(result.syncedLyrics,
                       "[00:01.00]first line\n[00:05.50]second line")

        let prepared = try XCTUnwrap(result.preparedSyncedLyrics)
        XCTAssertEqual(String(decoding: prepared.normalizedData!, as: UTF8.self),
                       "[00:01.000]first line\n[00:05.500]second line\n")
        XCTAssertEqual(prepared.warnings, [])

        XCTAssertEqual(transport.recordedRequests.count, 1)
        let request = try XCTUnwrap(transport.recordedRequests.first)
        XCTAssertEqual(request.url?.host, "lrclib.net")
        XCTAssertEqual(request.url?.path, "/api/search")
        XCTAssertEqual(request.value(forHTTPHeaderField: "User-Agent"),
                       client.userAgent)
        XCTAssertEqual(request.value(forHTTPHeaderField: "Accept"),
                       "application/json")
        let query = queryItems(of: request)
        XCTAssertEqual(query["track_name"], "Song")
        XCTAssertEqual(query["artist_name"], "Artist")
        XCTAssertEqual(query["album_name"], "Album")
    }

    func testGetLyricsDecodesSingleRecordAndMapsNotFound() async throws {
        let json = """
        {
          "id": 7,
          "trackName": "Song",
          "artistName": "Artist",
          "albumName": "Album",
          "duration": 200,
          "instrumental": false,
          "plainLyrics": null,
          "syncedLyrics": "[00:02.00]line"
        }
        """
        let transport = LyricsMockHTTPTransport { request in
            (Data(json.utf8), lyricsResponse(request, status: 200))
        }
        let client = LyricsLookupClient(isEnabled: true, transport: transport)

        let result = try await client.getLyrics(
            title: "Song", artist: "Artist", album: "Album",
            durationSeconds: 200)

        XCTAssertEqual(result.id, 7)
        XCTAssertEqual(result.syncedLyrics, "[00:02.00]line")
        XCTAssertNil(result.plainLyrics)
        let request = try XCTUnwrap(transport.recordedRequests.first)
        XCTAssertEqual(request.url?.path, "/api/get")
        let query = queryItems(of: request)
        XCTAssertEqual(query["track_name"], "Song")
        XCTAssertEqual(query["artist_name"], "Artist")
        XCTAssertEqual(query["album_name"], "Album")
        XCTAssertEqual(query["duration"], "200")

        let missingTransport = LyricsMockHTTPTransport { request in
            (Data("{}".utf8), lyricsResponse(request, status: 404))
        }
        let missing = LyricsLookupClient(isEnabled: true,
                                         transport: missingTransport)
        do {
            _ = try await missing.getLyrics(title: "Song", artist: "Artist",
                                            album: "Album",
                                            durationSeconds: 200)
            XCTFail("expected LyricsLookupError.notFound")
        } catch let error as LyricsLookupError {
            XCTAssertEqual(error, .notFound)
        } catch {
            XCTFail("unexpected error: \(error)")
        }
    }

    func testFetchFallsBackToGetWhenSearchIsEmpty() async throws {
        let single = """
        {
          "id": 9,
          "trackName": "Song",
          "artistName": "Artist",
          "albumName": "Album",
          "duration": 200,
          "instrumental": false,
          "plainLyrics": "plain only",
          "syncedLyrics": null
        }
        """
        let transport = LyricsMockHTTPTransport { request in
            if request.url?.path == "/api/search" {
                return (Data("[]".utf8), lyricsResponse(request, status: 200))
            }
            return (Data(single.utf8), lyricsResponse(request, status: 200))
        }
        let client = LyricsLookupClient(isEnabled: true, transport: transport)

        let fetched = try await client.fetchLyrics(
            title: "Song", artist: "Artist", album: "Album",
            durationSeconds: 200)

        let result = try XCTUnwrap(fetched)
        XCTAssertEqual(result.id, 9)
        XCTAssertEqual(result.plainLyrics, "plain only")
        XCTAssertFalse(result.hasSyncedLyrics)
        XCTAssertEqual(result.lyricsText, "plain only")
        XCTAssertNil(result.preparedSyncedLyrics)
        XCTAssertEqual(transport.recordedRequests.map { $0.url?.path },
                       ["/api/search", "/api/get"])
        let getRequest = transport.recordedRequests[1]
        XCTAssertEqual(queryItems(of: getRequest)["duration"], "200")
    }

    func testFetchPrefersNearSyncedLyricsOverExactDurationPlain() async throws {
        let json = """
        [
          {
            "id": 1,
            "trackName": "Song",
            "artistName": "Artist",
            "albumName": "Album",
            "duration": 200,
            "instrumental": false,
            "plainLyrics": "exact duration but plain",
            "syncedLyrics": null
          },
          {
            "id": 2,
            "trackName": "Song",
            "artistName": "Artist",
            "albumName": "Album",
            "duration": 205,
            "instrumental": false,
            "plainLyrics": null,
            "syncedLyrics": "[00:01.00]near duration but timed"
          }
        ]
        """
        let transport = LyricsMockHTTPTransport { request in
            (Data(json.utf8), lyricsResponse(request, status: 200))
        }
        let client = LyricsLookupClient(isEnabled: true, transport: transport)

        let fetched = try await client.fetchLyrics(
            title: "Song", artist: "Artist", album: "Album",
            durationSeconds: 200)

        let result = try XCTUnwrap(fetched)
        XCTAssertEqual(result.id, 2,
                       "timed lyrics win over a plain-only exact-duration record")
        XCTAssertTrue(result.hasSyncedLyrics)
        XCTAssertEqual(transport.recordedRequests.map { $0.url?.path },
                       ["/api/search"],
                       "a timed search match needs no /api/get fallback")
    }

    func testFetchTriesGetForTimedLyricsWhenSearchReturnsOnlyPlain() async throws {
        let plain = """
        {
          "id": 1,
          "trackName": "Song",
          "artistName": "Artist",
          "albumName": "Album",
          "duration": 200,
          "instrumental": false,
          "plainLyrics": "plain only",
          "syncedLyrics": null
        }
        """
        let synced = """
        {
          "id": 2,
          "trackName": "Song",
          "artistName": "Artist",
          "albumName": "Album",
          "duration": 200,
          "instrumental": false,
          "plainLyrics": null,
          "syncedLyrics": "[00:01.00]timed fallback"
        }
        """
        let transport = LyricsMockHTTPTransport { request in
            if request.url?.path == "/api/search" {
                return (Data("[\(plain)]".utf8),
                        lyricsResponse(request, status: 200))
            }
            return (Data(synced.utf8), lyricsResponse(request, status: 200))
        }
        let client = LyricsLookupClient(isEnabled: true, transport: transport)

        let fetched = try await client.fetchLyrics(
            title: "Song", artist: "Artist", album: "Album",
            durationSeconds: 200)

        XCTAssertEqual(try XCTUnwrap(fetched).id, 2)
        XCTAssertEqual(try XCTUnwrap(fetched).preparedSyncedLyrics?.normalizedData,
                       Data("[00:01.000]timed fallback\n".utf8))
        XCTAssertEqual(transport.recordedRequests.map { $0.url?.path },
                       ["/api/search", "/api/get"])
    }

    func testHTTPErrorsInvalidResponseAndInvalidQuery() async throws {
        let errorTransport = LyricsMockHTTPTransport { request in
            (Data(), lyricsResponse(request, status: 503))
        }
        let errorClient = LyricsLookupClient(isEnabled: true,
                                             transport: errorTransport)
        do {
            _ = try await errorClient.fetchLyrics(title: "Song",
                                                  artist: "Artist")
            XCTFail("expected LyricsLookupError.httpStatus(503)")
        } catch let error as LyricsLookupError {
            XCTAssertEqual(error, .httpStatus(503))
        } catch {
            XCTFail("unexpected error: \(error)")
        }

        let badTransport = LyricsMockHTTPTransport { request in
            (Data("not json".utf8), lyricsResponse(request, status: 200))
        }
        let badClient = LyricsLookupClient(isEnabled: true,
                                           transport: badTransport)
        do {
            _ = try await badClient.fetchLyrics(title: "Song", artist: "Artist")
            XCTFail("expected LyricsLookupError.invalidResponse")
        } catch let error as LyricsLookupError {
            XCTAssertEqual(error, .invalidResponse)
        } catch {
            XCTFail("unexpected error: \(error)")
        }

        let idleTransport = LyricsMockHTTPTransport { request in
            (Data("[]".utf8), lyricsResponse(request, status: 200))
        }
        let idleClient = LyricsLookupClient(isEnabled: true,
                                            transport: idleTransport)
        do {
            _ = try await idleClient.fetchLyrics(title: "  ",
                                                 artist: "Artist")
            XCTFail("expected LyricsLookupError.invalidQuery")
        } catch let error as LyricsLookupError {
            XCTAssertEqual(error, .invalidQuery)
        } catch {
            XCTFail("unexpected error: \(error)")
        }
        XCTAssertTrue(idleTransport.recordedRequests.isEmpty)
    }

    func testExtremeJSONDurationsRankWithoutTrapping() throws {
        // Durations are untrusted JSON numbers and can sit at Int's
        // extremes; ranking subtracts them, which used to trap on overflow.
        let json = """
        [
          {
            "id": 1,
            "trackName": "Song",
            "artistName": "Artist",
            "duration": 9223372036854775807,
            "instrumental": false,
            "plainLyrics": "max",
            "syncedLyrics": null
          },
          {
            "id": 2,
            "trackName": "Song",
            "artistName": "Artist",
            "duration": -9223372036854775808,
            "instrumental": false,
            "plainLyrics": "min",
            "syncedLyrics": null
          },
          {
            "id": 3,
            "trackName": "Song",
            "artistName": "Artist",
            "duration": 200,
            "instrumental": false,
            "plainLyrics": "normal",
            "syncedLyrics": null
          }
        ]
        """
        let records = try LyricsLookupClient.decodeSearchResults(Data(json.utf8))
        XCTAssertEqual(records.count, 3)
        XCTAssertEqual(records[0].durationSeconds, Int.max)
        XCTAssertEqual(records[1].durationSeconds, Int.min)

        // An ordinary query duration picks the closest record.
        XCTAssertEqual(
            LyricsLookupClient.selectBest(from: records, durationSeconds: 200)?.id,
            3)
        // Extreme query durations rank exactly and never trap.
        XCTAssertEqual(
            LyricsLookupClient.selectBest(from: records,
                                          durationSeconds: Int.max)?.id,
            1)
        XCTAssertEqual(
            LyricsLookupClient.selectBest(from: records,
                                          durationSeconds: Int.min)?.id,
            2)
    }

    func testFetchLyricsWithAnExtremeJSONDurationDoesNotTrap() async throws {
        // The public path: a search record whose JSON duration is Int.min,
        // ranked against an ordinary requested duration. The subtraction
        // Int64.min - 200 overflowed and trapped before the fix.
        let json = """
        [
          {
            "id": 1,
            "trackName": "Song",
            "artistName": "Artist",
            "duration": -9223372036854775808,
            "instrumental": false,
            "plainLyrics": "extreme",
            "syncedLyrics": null
          },
          {
            "id": 2,
            "trackName": "Song",
            "artistName": "Artist",
            "duration": 200,
            "instrumental": false,
            "plainLyrics": "normal",
            "syncedLyrics": null
          }
        ]
        """
        let transport = LyricsMockHTTPTransport { request in
            (Data(json.utf8), lyricsResponse(request, status: 200))
        }
        let client = LyricsLookupClient(isEnabled: true, transport: transport)

        let fetched = try await client.fetchLyrics(
            title: "Song", artist: "Artist", durationSeconds: 200)

        XCTAssertEqual(fetched?.id, 2)
    }
}

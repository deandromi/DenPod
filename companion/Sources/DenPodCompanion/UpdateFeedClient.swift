// DenPod companion — the network half of §7.8's update check.
//
// `UpdateManifest` parses the release, `UpdateDownload` compares a local file
// with it, and `UpdateDecision` decides what the device needs. None of them
// touches the network, which is what keeps every refusal testable offline. This
// file is the small piece between them: fetch the manifest, fetch one image, and
// hand back a file only if `UpdateDownload` verified it.
//
// The order is deliberate:
//
//   1. A response that is not 2xx is a refusal before a byte is written.
//   2. The body goes to a unique file in the caller's destination directory.
//      Same volume, so a later install can move it without a copy; unique, so
//      two releases can be downloaded side by side and neither can overwrite the
//      other's bytes while verification is reading them.
//   3. `UpdateManifest.checkDownload` is the one verifier. It checks the
//      manifest's length first and its SHA-256 second.
//   4. A refusal deletes the file immediately. The app never holds a file that
//      failed verification next to one that passed, because "clean up the bad
//      one" is the step a person skips at exactly the wrong moment.
//
// The digest in `VerifiedUpdateArtifact` is the one `checkDownload` measured,
// not a third computation here. If the artifact is returned, this file's whole
// claim is: the bytes at `url` are the release's bytes.

import Foundation

/// A downloaded image that has been checked against the release.
public struct VerifiedUpdateArtifact: Equatable, Sendable {
    /// The unique file `downloadAndVerify` wrote. It is still in the destination
    /// directory; the caller owns moving or removing it.
    public let url: URL
    /// Which of the release's two images this file is.
    public let role: UpdateImageRole
    /// The SHA-256 the verifier measured, equal to the manifest's expected hash.
    public let sha256: ContentHash

    public init(url: URL, role: UpdateImageRole, sha256: ContentHash) {
        self.url = url
        self.role = role
        self.sha256 = sha256
    }
}

/// Why the update feed could not produce a usable manifest or image.
public enum UpdateFeedError: Error, Equatable, LocalizedError {
    /// The server answered with a status outside 2xx.
    case httpStatus(Int)
    /// The URL is not HTTPS. The update check is §3.10's one named network
    /// exception, and it fetches code that runs on the device; a plaintext
    /// transport would let anyone on the path choose that code, so the
    /// companion refuses it before a byte is requested.
    case insecureTransport(String)
    /// The 512 bytes were not an update payload this companion understands.
    case manifestInvalid
    /// The bytes arrived but are not the release's bytes. The temporary file has
    /// already been removed when this is thrown.
    case verificationRefused(UpdateDownloadRefusal)

    public var errorDescription: String? {
        switch self {
        case .httpStatus(let code):
            return "the update server returned HTTP \(code)"
        case .insecureTransport(let url):
            return "the update feed must be HTTPS, refusing \(url)"
        case .manifestInvalid:
            return "the update manifest is not a valid DenPod release"
        case .verificationRefused(let refusal):
            switch refusal {
            case .length(let role, let expected, let actual):
                return "the \(role.rawValue) download is \(actual) bytes, not \(expected)"
            case .digest(let role, _, _):
                return "the \(role.rawValue) download does not match the release's SHA-256"
            }
        }
    }
}

/// Fetches a release and verifies one image, over an injectable transport.
public struct UpdateFeedClient: Sendable {
    private let transport: any HTTPTransport

    public init(transport: any HTTPTransport = URLSessionHTTPTransport()) {
        self.transport = transport
    }

    /// Fetch and parse the release payload. Every malformed shape collapses to
    /// `manifestInvalid`: the caller's next step is the same for all of them, and
    /// `UpdateManifest.decode`'s named refusals remain available to a suite that
    /// wants the specific one.
    /// A request with a short timeout, so an offline or unreachable feed
    /// stalls a connect for seconds rather than the 60-second default.
    private func makeRequest(url: URL) throws -> URLRequest {
        try requireHTTPS(url)
        var request = URLRequest(url: url)
        request.timeoutInterval = 8
        return request
    }

    /// The update feed is code that runs on the device, so it is fetched over
    /// HTTPS only — §3.10's named exception grants the fetch, not a
    /// plaintext transport for it.
    private func requireHTTPS(_ url: URL) throws {
        guard url.scheme?.lowercased() == "https" else {
            throw UpdateFeedError.insecureTransport(url.absoluteString)
        }
    }

    public func fetchManifest(from url: URL) async throws -> UpdateManifest {
        let (data, response) = try await transport.data(for: makeRequest(url: url))
        guard (200..<300).contains(response.statusCode) else {
            throw UpdateFeedError.httpStatus(response.statusCode)
        }
        do {
            return try UpdateManifest.decode([UInt8](data))
        } catch {
            throw UpdateFeedError.manifestInvalid
        }
    }

    /// Download one image of `manifest` and keep it only if it verifies.
    ///
    /// The file is written inside `destinationDirectory` under a unique hidden
    /// name. On `.verified` it stays there and its URL is returned; on
    /// `.refused` it is removed before this function throws, so the caller can
    /// never mistake an unverified download for a staged update.
    public func downloadAndVerify(
        from url: URL,
        manifest: UpdateManifest,
        role: UpdateImageRole,
        destinationDirectory: URL
    ) async throws -> VerifiedUpdateArtifact {
        let (data, response) = try await transport.data(for: makeRequest(url: url))
        guard (200..<300).contains(response.statusCode) else {
            throw UpdateFeedError.httpStatus(response.statusCode)
        }

        // The download is bounded by the release's own declared length,
        // checked before a byte is written: a body that promises or delivers
        // more than the manifest names is refused here, not buffered to disk
        // and measured afterwards. The transport answers a whole body, so
        // this bound is the earliest seam this architecture has.
        let expectedLength = Int(manifest.imageLength(for: role))
        if response.expectedContentLength > Int64(expectedLength) {
            throw UpdateFeedError.verificationRefused(.length(
                role: role, expected: manifest.imageLength(for: role),
                actual: UInt64(max(0, response.expectedContentLength))))
        }
        guard data.count <= expectedLength else {
            throw UpdateFeedError.verificationRefused(.length(
                role: role, expected: manifest.imageLength(for: role),
                actual: UInt64(data.count)))
        }

        do {
            try FileManager.default.createDirectory(
                at: destinationDirectory, withIntermediateDirectories: true)
        } catch {
            throw error
        }

        let temporary = destinationDirectory.appendingPathComponent(
            ".denpod-\(role.rawValue)-\(UUID().uuidString).download",
            isDirectory: false)
        try data.write(to: temporary, options: .withoutOverwriting)

        let verdict: UpdateDownload
        do {
            verdict = try manifest.checkDownload(at: temporary, for: role)
        } catch {
            try? FileManager.default.removeItem(at: temporary)
            throw error
        }

        switch verdict {
        case .verified(let hash):
            return VerifiedUpdateArtifact(url: temporary, role: role,
                                          sha256: hash)
        case .refused(let refusal):
            // Remove before throwing: no caller can reach a file this function
            // has already called wrong.
            try? FileManager.default.removeItem(at: temporary)
            throw UpdateFeedError.verificationRefused(refusal)
        }
    }
}

// DenPod companion — CompanionStore extension.

import Foundation
import SwiftUI
import DenPodCompanion

extension CompanionStore {
    /// Persist the podcast subscriptions on every mutation after the initial
    /// load, including a direct `podcastFeeds.append(...)` from a view.
    /// Returns the readable failure message when the save failed (and records
    /// it for callers whose own success status would otherwise overwrite it).
    @discardableResult
    func persistPodcastFeeds() -> String? {
        guard podcastFeedsLoaded else { return nil }
        do {
            try podcastStore.save(podcastFeeds)
            lastPodcastPersistFailure = nil
            return nil
        } catch {
            let message = "Podcast subscriptions could not be saved: "
                + error.localizedDescription
            lastPodcastPersistFailure = message
            statusMessage = message
            return message
        }
    }
    static func legacyPodcastEpisodeFileName(for episode: PodcastEpisode) -> String {
        let rawExt = episode.enclosureURL.pathExtension
        let ext = rawExt.isEmpty ? "mp3" : rawExt
        let safeStem = episode.title
            .map { $0.isLetter || $0.isNumber || $0 == "-" || $0 == " " ? $0 : "_" }
            .reduce("") { $0 + String($1) }
            .trimmingCharacters(in: .whitespacesAndNewlines)
        return (safeStem.isEmpty ? "episode" : safeStem) + ".\(ext)"
    }

    /// A deterministic, episode-specific file name: the sanitised title plus a
    /// short hash of the episode identity so same-title episodes (and titles
    /// that are prefixes of one another) never collide or match each other.
    internal static func podcastEpisodeFileName(for episode: PodcastEpisode) -> String {
        let legacy = legacyPodcastEpisodeFileName(for: episode)
        let stem = (legacy as NSString).deletingPathExtension
        let ext = (legacy as NSString).pathExtension
        let identity = [episode.id, episode.guid,
                        episode.enclosureURL.absoluteString]
            .joined(separator: "\u{1F}")
        let short = String(ContentHash.of(data: Data(identity.utf8)).hex.prefix(8))
        return "\(stem)-\(short).\(ext)"
    }

    enum PodcastEpisodeDownloadOutcome {
        case staged
        case failed
        case skipped
    }

    func downloadPodcastEpisode(
        _ episode: PodcastEpisode,
        client: PodcastFeedClient
    ) async -> PodcastEpisodeDownloadOutcome {
        guard !isSyncing, !isSyncStarting else { return .skipped }
        guard !downloadingEpisodeIDs.contains(episode.id) else { return .skipped }
        downloadingEpisodeIDs.insert(episode.id)
        defer { downloadingEpisodeIDs.remove(episode.id) }

        let fileName = Self.podcastEpisodeFileName(for: episode)
        let stagingDir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPod-Podcasts", isDirectory: true)
        let dest = stagingDir.appendingPathComponent(fileName)

        do {
            _ = try await client.downloadEpisode(episode, to: dest)
            let added = await addFiles(urls: [dest], kind: .podcasts)
            guard added > 0 else {
                statusMessage = "Podcast download skipped: the episode could not be staged."
                return .skipped
            }
            return .staged
        } catch {
            statusMessage = "Podcast download failed: \(error.localizedDescription)"
            return .failed
        }
    }

    public func downloadAndStagePodcastEpisode(
        _ episode: PodcastEpisode,
        client: PodcastFeedClient = PodcastFeedClient()
    ) async {
        _ = await downloadPodcastEpisode(episode, client: client)
    }

    /// Refresh every subscribed feed through `PodcastFeedRefresher`, keeping
    /// the old copy of any unreachable feed and persisting the result.
    ///
    /// The refreshed list is computed from the subscriptions as they were
    /// when the refresh started. When a feed was added, removed or reordered
    /// while the network was in flight, the result is merged into the current
    /// list by feed URL instead of replacing it, so the concurrent edit
    /// survives: a refreshed copy takes its own feed's place, a feed added
    /// mid-refresh keeps its place, and a feed removed mid-refresh stays
    /// removed.
    public func refreshPodcastFeeds(
        client: PodcastFeedClient = PodcastFeedClient()
    ) async {
        guard !isRefreshingPodcasts else { return }
        guard !podcastFeeds.isEmpty else {
            statusMessage = "No podcast feeds to refresh."
            return
        }
        isRefreshingPodcasts = true
        defer { isRefreshingPodcasts = false }
        statusMessage = "Refreshing \(podcastFeeds.count) podcast feed"
            + (podcastFeeds.count == 1 ? "…" : "s…")
        let generationAtStart = podcastFeedsGeneration
        let result = await PodcastFeedRefresher(client: client).refreshAll(podcastFeeds)
        if podcastFeedsGeneration == generationAtStart {
            podcastFeeds = result.feeds
        } else {
            let refreshedByURL = Dictionary(
                result.feeds.map { ($0.feedURL.absoluteString, $0) },
                uniquingKeysWith: { _, latest in latest })
            podcastFeeds = podcastFeeds.map {
                refreshedByURL[$0.feedURL.absoluteString] ?? $0
            }
        }
        if let saveFailure = lastPodcastPersistFailure {
            statusMessage = saveFailure
        } else if Task.isCancelled {
            statusMessage = "Podcast refresh cancelled."
        } else if result.failures.isEmpty {
            statusMessage = "Refreshed \(result.feeds.count) podcast feed"
                + (result.feeds.count == 1 ? "." : "s.")
        } else {
            let first = result.failures.first?.message ?? ""
            statusMessage = "Refreshed \(result.feeds.count) podcast feed"
                + (result.feeds.count == 1 ? "" : "s")
                + "; \(result.failures.count) could not be refreshed"
                + (first.isEmpty ? "." : ": \(first)")
        }
    }

    /// Import OPML subscriptions from `url`, merging by feed URL and keeping
    /// existing episodes. Returns the readable status or error sentence.
    public func importPodcastOPML(from url: URL) async -> String {
        let scoped = url.startAccessingSecurityScopedResource()
        defer {
            if scoped { url.stopAccessingSecurityScopedResource() }
        }
        do {
            let imported = try OPMLCodec.read(from: url)
            var known = Set(podcastFeeds.map { $0.feedURL.absoluteString })
            var additions: [PodcastFeed] = []
            for feed in imported
            where known.insert(feed.feedURL.absoluteString).inserted {
                additions.append(feed)
            }
            if !additions.isEmpty {
                podcastFeeds.append(contentsOf: additions)
                if let saveFailure = lastPodcastPersistFailure {
                    statusMessage = saveFailure
                    return saveFailure
                }
            }
            let message = additions.isEmpty
                ? "No new podcast feeds were imported."
                : "Imported \(additions.count) podcast feed"
                    + (additions.count == 1 ? "." : "s.")
            statusMessage = message
            return message
        } catch {
            let message = "Podcast import failed: \(error.localizedDescription)"
            statusMessage = message
            return message
        }
    }

    /// The OPML 2.0 document for the current subscriptions, or "" when there
    /// is nothing to export.
    public func exportPodcastOPML() -> String {
        guard !podcastFeeds.isEmpty else { return "" }
        return OPMLCodec.write(podcastFeeds)
    }

    /// Download and stage every subscribed episode that is not already staged
    /// or on the device. Returns how many episodes were actually staged.
    public func downloadAllNewPodcastEpisodes(
        client: PodcastFeedClient = PodcastFeedClient()
    ) async -> Int {
        guard !isSyncing, !isSyncStarting else { return 0 }
        var seenIDs = Set<String>()
        var candidates: [PodcastEpisode] = []
        for feed in podcastFeeds {
            for episode in feed.episodes {
                guard seenIDs.insert(episode.id).inserted else { continue }
                guard !downloadingEpisodeIDs.contains(episode.id),
                      !isPodcastEpisodeDownloaded(episode) else { continue }
                candidates.append(episode)
            }
        }
        guard !candidates.isEmpty else {
            statusMessage = "No new podcast episodes to download."
            return 0
        }

        var downloaded = 0
        var failed = 0
        var skipped = 0
        for episode in candidates {
            if Task.isCancelled { break }
            if isPodcastEpisodeDownloaded(episode) { continue }
            switch await downloadPodcastEpisode(episode, client: client) {
            case .staged:
                downloaded += 1
            case .failed:
                failed += 1
            case .skipped:
                skipped += 1
            }
        }
        let message: String
        if downloaded > 0 {
            var details: [String] = []
            if failed > 0 { details.append("\(failed) failed") }
            if skipped > 0 { details.append("\(skipped) skipped") }
            message = "Downloaded \(downloaded) new podcast episode"
                + (downloaded == 1 ? "" : "s")
                + (details.isEmpty ? "." : "; " + details.joined(separator: ", ") + ".")
        } else if failed > 0 {
            message = "Podcast download failed for \(failed) episode"
                + (failed == 1 ? "" : "s")
                + (skipped > 0 ? "; \(skipped) skipped." : ".")
        } else if skipped > 0 {
            message = "Podcast download skipped for \(skipped) episode"
                + (skipped == 1 ? "." : "s.")
        } else if Task.isCancelled {
            message = "Podcast download cancelled."
        } else {
            message = "No new podcast episodes to download."
        }
        statusMessage = message
        return downloaded
    }

    /// True when the episode's exact generated file name — or its legacy
    /// title-only exact name — is already among the staged or device podcast
    /// tracks. Prefix matching is deliberately gone: `Episode 1` must not
    /// match `Episode 1.5`.
    public func isPodcastEpisodeDownloaded(_ episode: PodcastEpisode) -> Bool {
        let generated = Self.foldedPathKey(
            Self.podcastEpisodeFileName(for: episode))
        let legacy = Self.foldedPathKey(
            Self.legacyPodcastEpisodeFileName(for: episode))
        func pathMatches(_ path: String) -> Bool {
            let last = Self.foldedPathKey((path as NSString).lastPathComponent)
            return last == generated || last == legacy
        }
        if stagedTracks.contains(where: {
            $0.kind == .podcasts && pathMatches($0.path)
        }) {
            return true
        }
        return deviceSnapshot.entries.contains(where: {
            $0.kind == .podcasts && pathMatches($0.path)
        })
    }
}

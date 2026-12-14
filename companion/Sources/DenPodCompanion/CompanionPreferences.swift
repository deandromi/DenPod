// DenPod companion — local, companion-only preferences.
//
// These are decisions the Mac app remembers for itself (density, the blanket
// AAC 320 conversion switch, opt-in metadata and lyrics lookup, scrobbling,
// recent import folders, and the update feed URL). They are not device settings:
// `DeviceSettings` and
// `.denpod/settings.{json,bin}` remain the only truth for what the device
// carries (§7.3, §9). Keeping this separate means a preference cannot silently
// become a file on the device volume, and losing it costs only a preference.
//
// The store has an injectable `UserDefaults` and key prefix so tests never
// touch `.standard` and two stores cannot collide. Every default preserves the
// behaviour the app had before preferences were persisted: compact density,
// no blanket conversion, metadata lookup off, scrobbling off, ListenBrainz,
// and the official update feed (with `DENPOD_UPDATE_URL` still able to point
// an individual run at another feed).

import Foundation

/// Local preferences owned by the companion app, never written to a device.
public struct CompanionPreferences: Codable, Equatable, Sendable {
    /// §5.5's three densities. The raw values match `LibraryDensity` in the
    /// app, so integration can map with `LibraryDensity(rawValue:)` and back.
    public enum Density: String, Codable, CaseIterable, Identifiable, Sendable {
        case compact
        case standard
        case covers

        public var id: String { rawValue }
    }

    public static let defaultScrobbleProvider = "listenBrainz"
    public static let defaultUpdateFeedURL =
        "https://github.com/deandromi/DenPod/releases/latest/download/denpod-update-manifest"

    public var density: Density
    public var convertAllToAAC320: Bool
    public var metadataLookupEnabled: Bool
    public var scrobblingEnabled: Bool
    /// The provider's raw value, kept as a string so the library does not depend
    /// on the app's `ScrobbleProviderKind`. Defaults to `"listenBrainz"`.
    public var scrobbleProvider: String
    /// The release manifest URL §7.8's startup check reads. Defaults to the
    /// project's official latest-release URL.
    public var updateFeedURL: String
    /// Opt-in LRCLIB lyrics lookup for staged tracks. Off by default: no
    /// lyrics request is made until the person turns this on and explicitly
    /// asks for lyrics. Metadata lookup does not enable lyrics network access.
    public var lyricsLookupEnabled: Bool
    /// Folders the person recently chose for import, most recent first.
    public var recentFolders: [String]

    public init(
        density: Density = .compact,
        convertAllToAAC320: Bool = false,
        metadataLookupEnabled: Bool = false,
        scrobblingEnabled: Bool = false,
        scrobbleProvider: String = CompanionPreferences.defaultScrobbleProvider,
        updateFeedURL: String = CompanionPreferences.defaultUpdateFeedURL,
        lyricsLookupEnabled: Bool = false,
        recentFolders: [String] = []
    ) {
        self.density = density
        self.convertAllToAAC320 = convertAllToAAC320
        self.metadataLookupEnabled = metadataLookupEnabled
        self.scrobblingEnabled = scrobblingEnabled
        let trimmedProvider = scrobbleProvider
            .trimmingCharacters(in: .whitespacesAndNewlines)
        self.scrobbleProvider = trimmedProvider.isEmpty
            ? Self.defaultScrobbleProvider : trimmedProvider
        let trimmedFeed = updateFeedURL
            .trimmingCharacters(in: .whitespacesAndNewlines)
        self.updateFeedURL = trimmedFeed.isEmpty
            ? Self.defaultUpdateFeedURL : trimmedFeed
        self.lyricsLookupEnabled = lyricsLookupEnabled
        self.recentFolders = recentFolders
    }

    /// The defaults the app has always started with.
    public static let `default` = CompanionPreferences()
}

/// Reads and writes `CompanionPreferences` in an injectable `UserDefaults`.
///
/// Each preference is stored under its own key rather than as one opaque blob,
/// so a partially written or future-removed preference cannot make every other
/// preference fail to load. Unknown raw values fall back to their defaults.
public final class CompanionPreferencesStore: @unchecked Sendable {
    public static let defaultKeyPrefix = "denpod.preferences."

    /// The suffixes appended to `keyPrefix`; public so a test or migration can
    /// inspect exactly what the store owns.
    public enum KeyName {
        public static let density = "density"
        public static let convertAllToAAC320 = "convertAllToAAC320"
        public static let metadataLookupEnabled = "metadataLookupEnabled"
        public static let scrobblingEnabled = "scrobblingEnabled"
        public static let scrobbleProvider = "scrobbleProvider"
        public static let updateFeedURL = "updateFeedURL"
        public static let lyricsLookupEnabled = "lyricsLookupEnabled"
        public static let recentFolders = "recentFolders"
    }

    public let defaults: UserDefaults
    public let keyPrefix: String
    private let environment: [String: String]

    /// - Parameters:
    ///   - defaults: The suite to read and write. Pass an isolated suite in
    ///     tests; `.standard` is the app default.
    ///   - keyPrefix: Prefix for every key written by this store.
    ///   - environment: Where `DENPOD_UPDATE_URL` is read when no custom feed
    ///     URL has been saved. Injectable so tests are hermetic.
    public init(
        defaults: UserDefaults = .standard,
        keyPrefix: String = CompanionPreferencesStore.defaultKeyPrefix,
        environment: [String: String] = ProcessInfo.processInfo.environment
    ) {
        self.defaults = defaults
        self.keyPrefix = keyPrefix
        self.environment = environment
    }

    // MARK: - loading and saving

    /// Load the stored preferences, applying defaults for missing or malformed
    /// values. This never throws: a preference is a convenience, not a record
    /// whose corruption should block the window.
    public func load() -> CompanionPreferences {
        let densityRaw = string(for: KeyName.density)
        let density = densityRaw
            .flatMap { CompanionPreferences.Density(rawValue: $0) } ?? .compact

        let providerRaw = string(for: KeyName.scrobbleProvider)
        let provider = providerRaw ?? CompanionPreferences.defaultScrobbleProvider

        let storedFeed = string(for: KeyName.updateFeedURL)
        let environmentFeed = environment["DENPOD_UPDATE_URL"]?
            .trimmingCharacters(in: .whitespacesAndNewlines)
        let fallbackFeed = environmentFeed.flatMap {
            $0.isEmpty ? nil : $0
        } ?? CompanionPreferences.defaultUpdateFeedURL

        let recentFolders = defaults.stringArray(
            forKey: fullKey(KeyName.recentFolders)) ?? []

        return CompanionPreferences(
            density: density,
            convertAllToAAC320: bool(for: KeyName.convertAllToAAC320),
            metadataLookupEnabled: bool(for: KeyName.metadataLookupEnabled),
            scrobblingEnabled: bool(for: KeyName.scrobblingEnabled),
            scrobbleProvider: provider,
            updateFeedURL: storedFeed ?? fallbackFeed,
            lyricsLookupEnabled: bool(for: KeyName.lyricsLookupEnabled),
            recentFolders: recentFolders
        )
    }

    /// Persist every preference field.
    public func save(_ preferences: CompanionPreferences) {
        defaults.set(preferences.density.rawValue, forKey: fullKey(KeyName.density))
        defaults.set(preferences.convertAllToAAC320,
                     forKey: fullKey(KeyName.convertAllToAAC320))
        defaults.set(preferences.metadataLookupEnabled,
                     forKey: fullKey(KeyName.metadataLookupEnabled))
        defaults.set(preferences.scrobblingEnabled,
                     forKey: fullKey(KeyName.scrobblingEnabled))
        defaults.set(preferences.scrobbleProvider,
                     forKey: fullKey(KeyName.scrobbleProvider))
        if shouldPersistUpdateFeedURL(preferences.updateFeedURL) {
            defaults.set(preferences.updateFeedURL,
                         forKey: fullKey(KeyName.updateFeedURL))
        }
        defaults.set(preferences.lyricsLookupEnabled,
                     forKey: fullKey(KeyName.lyricsLookupEnabled))
        defaults.set(preferences.recentFolders,
                     forKey: fullKey(KeyName.recentFolders))
    }

    /// Remove every key this store owns, returning the defaults that result.
    @discardableResult
    public func reset() -> CompanionPreferences {
        for suffix in [
            KeyName.density,
            KeyName.convertAllToAAC320,
            KeyName.metadataLookupEnabled,
            KeyName.scrobblingEnabled,
            KeyName.scrobbleProvider,
            KeyName.updateFeedURL,
            KeyName.lyricsLookupEnabled,
            KeyName.recentFolders,
        ] {
            defaults.removeObject(forKey: fullKey(suffix))
        }
        return load()
    }

    /// The full `UserDefaults` key for one preference suffix.
    public func fullKey(_ suffix: String) -> String {
        keyPrefix + suffix
    }

    /// The environment feed is a run-time override, not a stored preference.
    /// Saving an unrelated preference must not turn the value `load()` just
    /// returned from `DENPOD_UPDATE_URL` into an explicit stored choice: if
    /// nothing is stored and the value is the environment (or default)
    /// fallback, leave the key absent. A user-chosen feed still persists.
    private func shouldPersistUpdateFeedURL(_ value: String) -> Bool {
        let stored = string(for: KeyName.updateFeedURL)
        guard stored == nil,
              let environmentFeed = environment["DENPOD_UPDATE_URL"]?
                .trimmingCharacters(in: .whitespacesAndNewlines),
              !environmentFeed.isEmpty,
              value == environmentFeed
                || value == CompanionPreferences.defaultUpdateFeedURL else {
            return true
        }
        return false
    }

    // MARK: - typed reads

    private func string(for suffix: String) -> String? {
        guard let raw = defaults.string(forKey: fullKey(suffix)) else {
            return nil
        }
        let trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        return trimmed.isEmpty ? nil : trimmed
    }

    private func bool(for suffix: String) -> Bool {
        let key = fullKey(suffix)
        guard defaults.object(forKey: key) != nil else { return false }
        return defaults.bool(forKey: key)
    }
}

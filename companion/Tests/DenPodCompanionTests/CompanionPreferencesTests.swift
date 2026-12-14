// DenPod companion tests — local companion preferences persistence.

import XCTest
@testable import DenPodCompanion

final class CompanionPreferencesTests: XCTestCase {

    private func isolatedDefaults() -> (UserDefaults, String) {
        let suite = "DenPodCompanionPreferencesTests-\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suite)!
        defaults.removePersistentDomain(forName: suite)
        return (defaults, suite)
    }

    func testDefaultsPreserveCurrentBehavior() {
        let (defaults, suite) = isolatedDefaults()
        defer { defaults.removePersistentDomain(forName: suite) }

        let store = CompanionPreferencesStore(defaults: defaults, environment: [:])
        let loaded = store.load()
        XCTAssertEqual(loaded, CompanionPreferences.default)
        XCTAssertEqual(loaded.density, .compact)
        XCTAssertFalse(loaded.convertAllToAAC320)
        XCTAssertFalse(loaded.metadataLookupEnabled)
        XCTAssertFalse(loaded.scrobblingEnabled)
        XCTAssertEqual(loaded.scrobbleProvider, "listenBrainz")
        XCTAssertEqual(loaded.updateFeedURL,
                       CompanionPreferences.defaultUpdateFeedURL)
    }

    func testSaveAndLoadRoundTripAcrossStoreInstances() {
        let (defaults, suite) = isolatedDefaults()
        defer { defaults.removePersistentDomain(forName: suite) }

        let preferences = CompanionPreferences(
            density: .covers,
            convertAllToAAC320: true,
            metadataLookupEnabled: true,
            scrobblingEnabled: true,
            scrobbleProvider: "lastFM",
            updateFeedURL: "https://updates.example/custom-manifest")
        let writer = CompanionPreferencesStore(defaults: defaults, environment: [:])
        writer.save(preferences)

        // A fresh store over the same suite simulates an app relaunch.
        let reader = CompanionPreferencesStore(defaults: defaults, environment: [:])
        XCTAssertEqual(reader.load(), preferences)
    }

    func testEnvironmentUpdateFeedAppliesOnlyWithoutStoredPreference() {
        let (defaults, suite) = isolatedDefaults()
        defer { defaults.removePersistentDomain(forName: suite) }

        let env = ["DENPOD_UPDATE_URL": "https://env.example/manifest"]
        let envStore = CompanionPreferencesStore(defaults: defaults, environment: env)
        XCTAssertEqual(envStore.load().updateFeedURL,
                       "https://env.example/manifest")

        var saved = CompanionPreferences()
        saved.updateFeedURL = "https://saved.example/manifest"
        envStore.save(saved)
        XCTAssertEqual(envStore.load().updateFeedURL,
                       "https://saved.example/manifest")
    }

    func testMalformedAndEmptyValuesFallBackToDefaults() {
        let (defaults, suite) = isolatedDefaults()
        defer { defaults.removePersistentDomain(forName: suite) }

        let store = CompanionPreferencesStore(defaults: defaults, environment: [:])
        defaults.set("ultra-dense", forKey: store.fullKey(CompanionPreferencesStore.KeyName.density))
        defaults.set("   ", forKey: store.fullKey(CompanionPreferencesStore.KeyName.scrobbleProvider))
        defaults.set("", forKey: store.fullKey(CompanionPreferencesStore.KeyName.updateFeedURL))
        defaults.set(true, forKey: store.fullKey(CompanionPreferencesStore.KeyName.convertAllToAAC320))

        let loaded = store.load()
        XCTAssertEqual(loaded.density, .compact)
        XCTAssertTrue(loaded.convertAllToAAC320)
        XCTAssertFalse(loaded.metadataLookupEnabled)
        XCTAssertFalse(loaded.scrobblingEnabled)
        XCTAssertEqual(loaded.scrobbleProvider, CompanionPreferences.defaultScrobbleProvider)
        XCTAssertEqual(loaded.updateFeedURL, CompanionPreferences.defaultUpdateFeedURL)
    }

    func testResetRemovesEveryOwnedKeyAndReturnsDefaults() {
        let (defaults, suite) = isolatedDefaults()
        defer { defaults.removePersistentDomain(forName: suite) }

        let store = CompanionPreferencesStore(defaults: defaults, environment: [:])
        store.save(CompanionPreferences(density: .standard,
                                        convertAllToAAC320: true,
                                        metadataLookupEnabled: true,
                                        scrobblingEnabled: true,
                                        scrobbleProvider: "lastFM",
                                        updateFeedURL: "https://example.test/feed"))
        let reset = store.reset()
        XCTAssertEqual(reset, CompanionPreferences.default)
        for suffix in [
            CompanionPreferencesStore.KeyName.density,
            CompanionPreferencesStore.KeyName.convertAllToAAC320,
            CompanionPreferencesStore.KeyName.metadataLookupEnabled,
            CompanionPreferencesStore.KeyName.scrobblingEnabled,
            CompanionPreferencesStore.KeyName.scrobbleProvider,
            CompanionPreferencesStore.KeyName.updateFeedURL,
        ] {
            XCTAssertNil(defaults.object(forKey: store.fullKey(suffix)), suffix)
        }
    }

    func testEnvironmentUpdateFeedIsNotPersistedByUnrelatedSave() {
        let (defaults, suite) = isolatedDefaults()
        defer { defaults.removePersistentDomain(forName: suite) }

        let env = ["DENPOD_UPDATE_URL": "https://env.example/manifest"]
        let envStore = CompanionPreferencesStore(defaults: defaults,
                                                 environment: env)
        var loaded = envStore.load()
        XCTAssertEqual(loaded.updateFeedURL, "https://env.example/manifest")

        loaded.density = .covers
        envStore.save(loaded)

        XCTAssertNil(defaults.object(
            forKey: envStore.fullKey(
                CompanionPreferencesStore.KeyName.updateFeedURL)),
            "the environment fallback must not become a stored preference")
        let plain = CompanionPreferencesStore(defaults: defaults, environment: [:])
        let reloaded = plain.load()
        XCTAssertEqual(reloaded.density, .covers)
        XCTAssertEqual(reloaded.updateFeedURL,
                       CompanionPreferences.defaultUpdateFeedURL)
    }

    func testExplicitCustomUpdateFeedPersistsWithEnvironmentPresent() {
        let (defaults, suite) = isolatedDefaults()
        defer { defaults.removePersistentDomain(forName: suite) }

        let env = ["DENPOD_UPDATE_URL": "https://env.example/manifest"]
        let envStore = CompanionPreferencesStore(defaults: defaults,
                                                 environment: env)
        var preferences = envStore.load()
        preferences.updateFeedURL = "https://custom.example/manifest"
        envStore.save(preferences)

        let plain = CompanionPreferencesStore(defaults: defaults, environment: [:])
        XCTAssertEqual(plain.load().updateFeedURL,
                       "https://custom.example/manifest")
    }

    func testCustomKeyPrefixIsolatesDefaultKeys() {
        let (defaults, suite) = isolatedDefaults()
        defer { defaults.removePersistentDomain(forName: suite) }

        let keyed = CompanionPreferencesStore(defaults: defaults,
                                              keyPrefix: "test.other.",
                                              environment: [:])
        keyed.save(CompanionPreferences(density: .covers))
        let standard = CompanionPreferencesStore(defaults: defaults,
                                                 environment: [:])
        XCTAssertEqual(standard.load().density, .compact)
        XCTAssertEqual(keyed.load().density, .covers)
        XCTAssertNotNil(defaults.object(forKey: "test.other.density"))
    }
}

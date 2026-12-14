// DenPod companion app — whether the first-install onboarding has completed.

import Foundation
import os

public protocol FirstInstallPreferenceStoring: Sendable {
    var hasCompletedFirstInstall: Bool { get }
    func markFirstInstallCompleted()
}

public final class UserDefaultsFirstInstallPreferenceStore: FirstInstallPreferenceStoring, @unchecked Sendable {
    public static let completedKey = "denpod.firstInstallCompleted.v1"

    public let defaults: UserDefaults
    public let key: String

    public init(defaults: UserDefaults = .standard, key: String = completedKey) {
        self.defaults = defaults
        self.key = key
    }

    public var hasCompletedFirstInstall: Bool {
        defaults.bool(forKey: key)
    }

    public func markFirstInstallCompleted() {
        defaults.set(true, forKey: key)
    }
}

public final class InMemoryFirstInstallPreferenceStore: FirstInstallPreferenceStoring, @unchecked Sendable {
    private let completedLock: OSAllocatedUnfairLock<Bool>

    public init(completed: Bool = false) {
        self.completedLock = OSAllocatedUnfairLock(initialState: completed)
    }

    public var hasCompletedFirstInstall: Bool {
        completedLock.withLock { $0 }
    }

    public func markFirstInstallCompleted() {
        completedLock.withLock { $0 = true }
    }
}

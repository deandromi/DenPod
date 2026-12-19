// swift-tools-version: 6.2
// DenPod — the companion.
//
// Three products, one of them the arithmetic:
//
//   * `DenPodCompanion` is §7.3's sync arithmetic: a library with no dependencies
//     and no UI, so it can be tested without a Mac window, a cable or a device.
//   * `DenPodApp` is §7.2's native SwiftUI app. It imports the library and owns
//     the window, never a second library (§7.3).
//   * `DenPodHelper` is §7.9's privileged helper, a separate executable so the
//     allowlist can be read, signed and audited on its own. It has no dependency
//     on the app or on the library: the smaller its import graph, the smaller the
//     thing that runs as root.
//
// Swift only because §7.2 settles the companion as native SwiftUI. The library
// still imports neither AppKit nor SwiftUI, which is what lets `swift test` run on
// a machine with no window server and keeps the arithmetic independent of the
// window that draws it.
import PackageDescription

let package = Package(
    name: "DenPodCompanion",
    platforms: [
        // §7.2: macOS only in the first version, and Liquid Glass needs 26.
        .macOS(.v26)
    ],
    products: [
        .library(name: "DenPodCompanion", targets: ["DenPodCompanion"]),
        .executable(name: "DenPodApp", targets: ["DenPodApp"]),
        .executable(name: "DenPodHelper", targets: ["DenPodHelper"])
    ],
    targets: [
        .target(name: "DenPodCompanion"),
        .executableTarget(name: "DenPodApp",
                          dependencies: ["DenPodCompanion"]),
        .target(name: "DenPodUSB"),
        .executableTarget(name: "DenPodHelper", dependencies: ["DenPodUSB"]),
        .testTarget(name: "DenPodCompanionTests",
                    dependencies: ["DenPodCompanion"]),
        // The app's tests need all three: the design system and store live in
        // `DenPodApp`, the model in `DenPodCompanion`, and §7.9's allowlist in
        // `DenPodHelper`. SwiftPM can import an executable target from a test
        // target, so the helper does not need a second copy as a library.
        .testTarget(name: "DenPodAppTests",
                    dependencies: ["DenPodApp", "DenPodCompanion", "DenPodHelper"])
    ]
)

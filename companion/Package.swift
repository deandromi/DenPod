// swift-tools-version: 6.2
// DenPod — the companion's sync arithmetic.
//
// A library with no dependencies and no UI, for the reason §7.3 gives: the app
// reads the device, computes what differs, and writes the difference. The
// computing is the part that can be tested without a Mac window, a cable or a
// device, so it is the part that exists first.
//
// Swift only because §7.2 settles the companion as native SwiftUI. Nothing in
// this package imports AppKit or SwiftUI, which is what lets `swift test` run on
// a machine with no window server and lets the same code be compiled into the
// app later.
import PackageDescription

let package = Package(
    name: "DenPodCompanion",
    platforms: [
        // §7.2: macOS only in the first version, and Liquid Glass needs 26.
        .macOS(.v26)
    ],
    products: [
        .library(name: "DenPodCompanion", targets: ["DenPodCompanion"])
    ],
    targets: [
        .target(name: "DenPodCompanion"),
        .testTarget(name: "DenPodCompanionTests",
                    dependencies: ["DenPodCompanion"])
    ]
)

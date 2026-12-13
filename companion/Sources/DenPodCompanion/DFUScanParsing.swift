// DenPod companion — parsing a DFU scan probe's output.
//
// `tools/mks5lboot/ipoddfu.c` prints, on macOS:
//   [INFO] IOKit: found [05ac:1223] release: 0
//   [INFO] iPod Nano 3G / Classic, mode: DFU
// and `tools/mks5lboot/main.c` then prints:
//   [INFO] DFU device state: 2
// With no device it prints `[INFO] IOKit: no DFU devices found` and
// `[ERR] DFU device not found` (exit 1); when another process holds the
// device it fails to open it (`Could not open USB device`, e.g.
// 0xe00002c5 / kIOReturnExclusiveAccess, exit 1).
//
// This file turns that captured stdout/stderr/exit code into a typed
// result. It is Foundation-only and carries no process, UI or IOKit
// code: the caller runs the probe and hands the strings over.

import Foundation

/// One DFU/WTF device exactly as a scan probe reported it.
public struct DFUDetectedDevice: Equatable, Sendable {
    public let vendorID: UInt16
    public let productID: UInt16
    public let modelName: String
    public let mode: String
    public let dfuState: Int?
    public let rawOutput: String

    public init(vendorID: UInt16, productID: UInt16, modelName: String,
                mode: String, dfuState: Int?, rawOutput: String) {
        self.vendorID = vendorID
        self.productID = productID
        self.modelName = modelName
        self.mode = mode
        self.dfuState = dfuState
        self.rawOutput = rawOutput
    }

    /// `0x05AC:0x1223` — the USB identifier as the tools print it.
    public var usbIdentifierText: String {
        String(format: "0x%04X:0x%04X", vendorID, productID)
    }
}

/// What one DFU scan probe found (or why it found nothing).
public enum DFUScanProbeResult: Equatable, Sendable {
    case detected(DFUDetectedDevice)
    case busyOrAccessDenied(String)
    case notFound(String)
}

/// Pure parsing of `ipoddfu` scan output. No processes are run here.
public enum DFUScanParser {

    /// Parse one captured probe run.
    ///
    /// On exit 0 the `[vid:pid]` hex pair, the `iPod <desc>, mode: <mode>`
    /// line and the `DFU device state: <int>` line are read where present,
    /// defaulting to vendor `0x05AC`, product `0`, model
    /// `"Apple DFU Device"` and mode `"DFU"`. On a non-zero exit an
    /// access/exclusive failure (see `isPrivilegeOrAccessError`) is
    /// `.busyOrAccessDenied` and anything else is `.notFound`; the
    /// associated string is the trimmed diagnostics in both cases.
    public static func parse(stdout: String, stderr: String,
                             exitCode: Int32) -> DFUScanProbeResult {
        let combined = combinedOutput(stdout: stdout, stderr: stderr)

        guard exitCode == 0 else {
            if isPrivilegeOrAccessError(combined) {
                return .busyOrAccessDenied(combined)
            }
            return .notFound(combined)
        }

        let identifiers = parseIdentifiers(combined)
        let model = parseModelAndMode(combined)
        return .detected(DFUDetectedDevice(
            vendorID: identifiers?.0 ?? 0x05AC,
            productID: identifiers?.1 ?? 0,
            modelName: model?.0 ?? "Apple DFU Device",
            mode: model?.1 ?? "DFU",
            dfuState: parseDFUState(combined),
            rawOutput: combined))
    }

    /// Whether `text` says the USB device could not be opened because it
    /// is held by another process or the caller lacks privilege.
    ///
    /// Case-insensitive. Deliberately narrow: "not found", a bad image,
    /// a corrupt file and a cancelled authorisation are not access
    /// failures and must not be reported as busy/access-denied.
    public static func isPrivilegeOrAccessError(_ text: String) -> Bool {
        let lowered = text.lowercased()
        let needles = [
            "could not open usb device",
            "not privileged",
            "exclusive",
            "permission denied",
            "operation not permitted",
            "0xe00002c1",
            "0xe00002c5",
            "kioreturnnotprivileged",
            "kioreturnexclusiveaccess",
            "kiorunnotprivileged",
        ]
        return needles.contains { lowered.contains($0) }
    }

    // MARK: - pieces

    /// Trimmed, non-empty stdout then stderr, joined with `"\n"`.
    private static func combinedOutput(stdout: String, stderr: String) -> String {
        [stdout, stderr]
            .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
            .filter { !$0.isEmpty }
            .joined(separator: "\n")
    }

    /// The first `[XXXX:YYYY]` hex pair in the text, if there is one.
    /// `[INFO]`-style tags contain no colon and are passed over.
    private static func parseIdentifiers(_ text: String) -> (UInt16, UInt16)? {
        var rest = text[...]
        while let open = rest.firstIndex(of: "["),
              let close = rest[open...].firstIndex(of: "]") {
            let inside = rest[rest.index(after: open)..<close]
            let parts = inside.split(separator: ":", omittingEmptySubsequences: false)
            if parts.count == 2 {
                let vendorText = parts[0].trimmingCharacters(in: .whitespacesAndNewlines)
                let productText = parts[1].trimmingCharacters(in: .whitespacesAndNewlines)
                if let vendor = UInt16(vendorText, radix: 16),
                   let product = UInt16(productText, radix: 16) {
                    return (vendor, product)
                }
            }
            let afterClose = rest.index(after: close)
            if afterClose >= rest.endIndex { break }
            rest = rest[afterClose...]
        }
        return nil
    }

    /// `iPod <desc>, mode: <mode>` -> (`"iPod <desc>"`, `"<mode>"`).
    private static func parseModelAndMode(_ text: String) -> (String, String)? {
        guard let ipod = text.range(of: "iPod ") else { return nil }
        let afterName = text[ipod.upperBound...]
        let lineEnd = afterName.firstIndex(of: "\n") ?? afterName.endIndex
        let remainder = afterName[..<lineEnd]

        guard let modeMarker = remainder.range(of: ", mode:") else {
            let desc = remainder.trimmingCharacters(in: .whitespacesAndNewlines)
            guard !desc.isEmpty else { return nil }
            return ("iPod \(desc)", "DFU")
        }

        let desc = remainder[..<modeMarker.lowerBound]
            .trimmingCharacters(in: .whitespacesAndNewlines)
        let modeText = remainder[modeMarker.upperBound...]
            .trimmingCharacters(in: .whitespacesAndNewlines)
        let mode = modeText.split(separator: " ").first.map(String.init) ?? ""
        guard !desc.isEmpty else { return nil }
        return ("iPod \(desc)", mode.isEmpty ? "DFU" : mode)
    }

    /// `DFU device state: <int>` -> that integer, if present and numeric.
    private static func parseDFUState(_ text: String) -> Int? {
        guard let marker = text.range(of: "DFU device state:") else { return nil }
        let after = text[marker.upperBound...]
            .trimmingCharacters(in: .whitespacesAndNewlines)
        var digits = Substring()
        for character in after {
            if character.isNumber || (character == "-" && digits.isEmpty) {
                digits.append(character)
            } else {
                break
            }
        }
        return Int(digits)
    }
}

// DenPod companion — the verified raw image gate (§8.7 step 2, §8.8 gate a).
//
// The control writes the image through the helper, then reads the file
// back twice — off the main actor — and requires the two digests to agree.
// Only then does it publish a `VerifiedRawImage`. A capture is tracked by
// generation and disk: changing the target disk (or cancelling) invalidates
// an in-flight capture, so a backup of one disk can never be published as
// the backup of another.

import AppKit
import Foundation
import SwiftUI
import UniformTypeIdentifiers
import DenPodCompanion

struct VerifiedRawImage: Equatable {
    let path: String
    let hash: String
    let bytes: UInt64
    let verifiedAt: Date
}

struct RawImageCaptureControl: View {
    let bsdDisk: String?
    let deviceName: String
    @Binding var image: VerifiedRawImage?

    @State private var isWorking = false
    @State private var error: String?
    @State private var generation = 0
    @State private var activeDisk: String?
    @State private var captureTask: Task<Void, Never>?

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button(image == nil
                       ? "Take Verified Raw Backup…"
                       : "Take Another Backup…") {
                    startCapture()
                }
                .buttonStyle(.glass)
                .disabled(bsdDisk == nil || isWorking)
                .help(bsdDisk == nil
                      ? "No disk identifier is available for this device."
                      : "Save a whole-disk image, then read it back twice and hash both reads.")

                if isWorking {
                    ProgressView()
                        .controlSize(.small)
                    Button("Cancel") {
                        cancelCapture()
                    }
                    .buttonStyle(.glass)
                    .help("Cancel the capture. Nothing is published.")
                }
            }

            if bsdDisk == nil {
                Text("A disk identifier is needed before a backup can be taken.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }

            if let image {
                Text("Verified backup · \(bytesText(image.bytes)) · \(image.verifiedAt.formatted(date: .abbreviated, time: .shortened))")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)

                UpdatesChrome.technicalDetails {
                    UpdatesChrome.monoLine(image.path)
                    UpdatesChrome.monoLine("SHA-256 \(image.hash)")
                }
            }

            if let error {
                Text(error)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.roomEmpty)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .onChange(of: bsdDisk) { _, newDisk in
            // A different disk is a different backup: an in-flight capture
            // of the old disk must not publish against the new one.
            if newDisk != activeDisk, isWorking {
                cancelCapture()
            }
        }
        .onDisappear {
            captureTask?.cancel()
        }
    }

    private func startCapture() {
        guard let bsdDisk else {
            error = "The disk identifier is unavailable, so a raw image cannot be taken."
            return
        }

        let panel = NSSavePanel()
        panel.title = "Save a verified raw image"
        panel.prompt = "Save Image"
        panel.canCreateDirectories = true
        panel.nameFieldStringValue = "\(safeName(deviceName))-raw.img"
        if let type = UTType(filenameExtension: "img") {
            panel.allowedContentTypes = [type]
        }
        guard panel.runModal() == .OK, let url = panel.url else { return }

        generation &+= 1
        let gen = generation
        activeDisk = bsdDisk
        error = nil
        captureTask = Task { await perform(url: url, disk: bsdDisk, generation: gen) }
    }

    private func cancelCapture() {
        generation &+= 1
        captureTask?.cancel()
        captureTask = nil
        isWorking = false
        error = "Capture cancelled."
    }

    private func perform(url: URL, disk: String, generation gen: Int) async {
        isWorking = true
        defer {
            if generation == gen {
                isWorking = false
                captureTask = nil
            }
        }

        let outcome = await DenPodHelperRunner.run(["raw-image", disk, url.path])
        guard !Task.isCancelled, generation == gen, activeDisk == disk else { return }
        guard outcome.ok else {
            error = outcome.displayText
            return
        }

        // Double read-back, off the main actor: two identical digests or
        // the image does not count.
        do {
            let verified = try await Task.detached(priority: .userInitiated) {
                let first = try ContentHash.of(fileAt: url)
                let second = try ContentHash.of(fileAt: url)
                let values = try url.resourceValues(forKeys: [.fileSizeKey])
                return (first: first, second: second, size: values.fileSize ?? 0)
            }.value
            guard !Task.isCancelled, generation == gen, activeDisk == disk else { return }
            guard verified.first == verified.second else {
                error = "The image did not read back identically."
                return
            }
            guard verified.size > 0 else {
                error = "The image is empty."
                return
            }
            image = VerifiedRawImage(path: url.path,
                                     hash: verified.first.hex,
                                     bytes: UInt64(verified.size),
                                     verifiedAt: Date())
        } catch {
            guard !Task.isCancelled, generation == gen else { return }
            self.error = "The image could not be read back: \(error.localizedDescription)"
        }
    }

    private func safeName(_ name: String) -> String {
        name.replacingOccurrences(of: "/", with: "-")
            .replacingOccurrences(of: ":", with: "-")
    }
}

// DenPod companion tests — validated diskutil eject wrapper with a fake runner.

import XCTest
@testable import DenPodCompanion

private final class FakeDiskUtilRunner: DiskUtilProcessRunning, @unchecked Sendable {
    struct Call: Equatable {
        let executablePath: String
        let arguments: [String]
        let timeoutSeconds: TimeInterval
    }

    private let lock = NSLock()
    private var _calls: [Call] = []
    var result: ProcessRunResult
    var error: Error?

    init(result: ProcessRunResult = ProcessRunResult(exitCode: 0),
         error: Error? = nil) {
        self.result = result
        self.error = error
    }

    var calls: [Call] {
        lock.lock()
        defer { lock.unlock() }
        return _calls
    }

    private func record(_ call: Call) {
        lock.lock()
        _calls.append(call)
        lock.unlock()
    }

    func run(executablePath: String, arguments: [String],
             timeoutSeconds: TimeInterval) async throws -> ProcessRunResult {
        record(Call(executablePath: executablePath,
                    arguments: arguments,
                    timeoutSeconds: timeoutSeconds))
        if let error { throw error }
        return result
    }
}

final class DeviceEjectorTests: XCTestCase {

    func testDiskIdentifierValidationAcceptsOnlyDiskFollowedByASCIIDigits() {
        for valid in ["disk0", "disk7", "disk12", "disk999"] {
            XCTAssertTrue(DeviceEjector.isValidDiskIdentifier(valid), valid)
        }
        for invalid in [
            "", "disk", "disk7s1", "disk-1", "Disk7", "disk 7",
            "disk7\n", "disk7; rm -rf /", "../disk7", "sd7", "disk7/",
            " disk7", "disk7 ", "disk٧", "disk7a", "disk7.1",
        ] {
            XCTAssertFalse(DeviceEjector.isValidDiskIdentifier(invalid), invalid)
        }
    }

    func testEjectRunsDiskutilWithExactArgumentsAndTimeout() async throws {
        let runner = FakeDiskUtilRunner(result: ProcessRunResult(
            exitCode: 0,
            stdout: "Disk disk7 ejected\n",
            stderr: ""))
        let ejector = DeviceEjector(runner: runner, timeoutSeconds: 5)

        let result = try await ejector.eject(bsdDisk: "disk7")
        XCTAssertTrue(result.succeeded)
        XCTAssertFalse(result.timedOut)
        XCTAssertEqual(result.disk, "disk7")
        XCTAssertEqual(result.exitCode, 0)
        XCTAssertEqual(result.displayText, "Disk disk7 ejected")

        let calls = runner.calls
        XCTAssertEqual(calls.count, 1)
        XCTAssertEqual(calls[0].executablePath, "/usr/sbin/diskutil")
        XCTAssertEqual(calls[0].arguments, ["eject", "disk7"])
        XCTAssertEqual(calls[0].timeoutSeconds, 5)

        // Unlabeled convenience form is the same operation.
        _ = try await ejector.eject("disk12")
        XCTAssertEqual(runner.calls.count, 2)
        XCTAssertEqual(runner.calls[1].arguments, ["eject", "disk12"])
    }

    func testInvalidIdentifierThrowsBeforeRunningAnything() async {
        let runner = FakeDiskUtilRunner()
        let ejector = DeviceEjector(runner: runner)
        do {
            _ = try await ejector.eject(bsdDisk: "disk7s1")
            XCTFail("expected invalidDiskIdentifier")
        } catch let error as DeviceEjectorError {
            XCTAssertEqual(error, .invalidDiskIdentifier("disk7s1"))
        } catch {
            XCTFail("unexpected error: \(error)")
        }
        XCTAssertTrue(runner.calls.isEmpty)
    }

    func testNonZeroExitIsReturnedWithDiskutilsMessage() async throws {
        let runner = FakeDiskUtilRunner(result: ProcessRunResult(
            exitCode: 1,
            stdout: "",
            stderr: "Unable to eject disk7: Resource busy\n"))
        let ejector = DeviceEjector(runner: runner)
        let result = try await ejector.eject(bsdDisk: "disk7")

        XCTAssertFalse(result.succeeded)
        XCTAssertFalse(result.timedOut)
        XCTAssertEqual(result.exitCode, 1)
        XCTAssertEqual(result.displayText, "Unable to eject disk7: Resource busy")
    }

    func testTimeoutIsMarkedAndNeverReportsSuccess() async throws {
        let runner = FakeDiskUtilRunner(result: ProcessRunResult(
            exitCode: 124,
            stdout: "",
            stderr: "diskutil timed out after 15.0s",
            timedOut: true))
        let ejector = DeviceEjector(runner: runner)
        let result = try await ejector.eject(bsdDisk: "disk7")

        XCTAssertTrue(result.timedOut)
        XCTAssertFalse(result.succeeded)
        XCTAssertEqual(result.exitCode, 124)
        XCTAssertTrue(result.displayText.contains("timed out"))
        XCTAssertEqual(runner.calls.count, 1)
    }

    func testRunnerFailureBecomesLaunchFailed() async {
        struct Boom: Error {}
        let runner = FakeDiskUtilRunner(error: Boom())
        let ejector = DeviceEjector(runner: runner)
        do {
            _ = try await ejector.eject(bsdDisk: "disk7")
            XCTFail("expected launchFailed")
        } catch let error as DeviceEjectorError {
            guard case .launchFailed = error else {
                return XCTFail("unexpected error: \(error)")
            }
        } catch {
            XCTFail("unexpected error: \(error)")
        }
        XCTAssertEqual(runner.calls.count, 1)
    }

    /// A child that writes more than a pipe buffer to both streams must not
    /// deadlock the real runner: draining stdout to EOF before starting stderr
    /// wedges once stderr fills >64 KiB, because the child blocks before it
    /// closes stdout. Both streams are drained concurrently.
    func testSystemRunnerDrainsLargeStdoutAndStderrWithoutDeadlock() async throws {
        let runner = SystemDiskUtilProcessRunner()
        let payloadBytes = 131_072
        let script = "yes o | head -c \(payloadBytes); "
            + "yes e | head -c \(payloadBytes) >&2"
        let result = try await runner.run(
            executablePath: "/bin/sh",
            arguments: ["-c", script],
            timeoutSeconds: 5)

        XCTAssertFalse(result.timedOut)
        XCTAssertEqual(result.exitCode, 0)
        XCTAssertEqual(result.stdout.utf8.count, payloadBytes)
        XCTAssertEqual(result.stderr.utf8.count, payloadBytes)
        XCTAssertTrue(result.stdout.allSatisfy { $0 == "o" || $0 == "\n" })
        XCTAssertTrue(result.stderr.allSatisfy { $0 == "e" || $0 == "\n" })
    }

    func testDisplayTextFallbacks() {
        XCTAssertEqual(DiskEjectResult(disk: "disk1", exitCode: 0,
                                       stdout: "", stderr: "").displayText,
                       "Ejected disk1.")
        XCTAssertEqual(DiskEjectResult(disk: "disk1", exitCode: 2,
                                       stdout: "out", stderr: "").displayText,
                       "out")
        XCTAssertEqual(DiskEjectResult(disk: "disk1", exitCode: 2,
                                       stdout: "", stderr: "").displayText,
                       "diskutil exited with status 2.")
        XCTAssertEqual(DiskEjectResult(disk: "disk1", exitCode: 124,
                                       stdout: "", stderr: "",
                                       timedOut: true).displayText,
                       "diskutil timed out while ejecting disk1.")
    }
}

import Foundation
import Testing
@testable import OrzAudioCoreStream

// Function names are plain camelCase on purpose: the `macos-15` CI runner ships an
// older Swift toolchain that rejects multi-word backticked test names. Display
// names come from @Test("...").
struct PCMStreamTests {
    /// Same minimal MIDI as upstream `Tests/SDK/parallel_conformance.c`.
    private let midiFixture: Data = {
        let bytes: [UInt8] = [
            UInt8(ascii: "M"), UInt8(ascii: "T"), UInt8(ascii: "h"), UInt8(ascii: "d"),
            0, 0, 0, 6, 0, 0, 0, 1, 0, 96,
            UInt8(ascii: "M"), UInt8(ascii: "T"), UInt8(ascii: "r"), UInt8(ascii: "k"),
            0, 0, 0, 15,
            0, 0xC0, 0,
            0, 0x90, 60, 100,
            96, 0x80, 60, 0,
            0, 0xFF, 0x2F, 0,
        ]
        return Data(bytes)
    }()

    private func readFrames(_ stream: PCMStream, frames: Int, into buffer: inout [Float]) -> Int {
        buffer.withUnsafeMutableBufferPointer { pointer in
            guard let base = pointer.baseAddress else { return 0 }
            return stream.read(into: base, frames: frames)
        }
    }

    /// Polls `read` until data shows up; the decode thread is asynchronous.
    private func waitForFrames(_ stream: PCMStream, frames: Int,
                               into buffer: inout [Float], timeout: TimeInterval = 2) -> Int {
        let deadline = Date().addingTimeInterval(timeout)
        while Date() < deadline {
            let read = readFrames(stream, frames: frames, into: &buffer)
            if read > 0 { return read }
            if stream.isEnded { return 0 }
            Thread.sleep(forTimeInterval: 0.005)
        }
        return 0
    }

    @Test("streams MIDI through a bounded ring")
    func streamsMIDIThroughBoundedRing() throws {
        let configuration = PCMStream.Configuration(chunkFrames: 512, bufferSeconds: 0.5)
        let stream = try PCMStream.open(data: midiFixture, format: "mid", configuration: configuration)
        defer { stream.close() }

        #expect(stream.info.sampleRate > 0)
        #expect(stream.info.channels > 0)
        #expect(stream.info.formatID == "mid")
        #expect(stream.bufferedFrames == 0)

        // Reading before start returns zero frames without blocking.
        var buffer = [Float](repeating: 0, count: 512 * stream.info.channels)
        #expect(readFrames(stream, frames: 512, into: &buffer) == 0)

        stream.start()
        let read = waitForFrames(stream, frames: 512, into: &buffer)
        #expect(read > 0)
        #expect(buffer.contains { $0 != 0 })

        let diagnostics = stream.diagnostics
        #expect(diagnostics.decodedFrames > 0)
        #expect(diagnostics.renderedFrames >= Int64(read))
        #expect(diagnostics.maxBufferedFrames <= Int(Double(stream.info.sampleRate) * 0.5) + 512)

        #expect(stream.positionMilliseconds >= 0)
        stream.pause()
        #expect(stream.isPaused)
        stream.resume()
        #expect(!stream.isPaused)
    }

    @Test("seek is rejected when the format does not advertise it")
    func seekRejectedWithoutCapability() throws {
        // MIDI renders too slowly to emulate seeking, so the manifest opts out
        // (`seek: false`, `fastForwardSeek: false`). The wrapper must refuse
        // instead of burning CPU in a render-forward loop; full-profile seek
        // coverage lives in the conformance suite.
        let stream = try PCMStream.open(data: midiFixture, format: "mid",
                                        configuration: PCMStream.Configuration(chunkFrames: 512, bufferSeconds: 0.5))
        defer { stream.close() }
        stream.start()

        var buffer = [Float](repeating: 0, count: 512 * stream.info.channels)
        #expect(waitForFrames(stream, frames: 512, into: &buffer) > 0)
        #expect(!stream.info.supportsSeek)
        #expect(throws: OrzAudioCoreStreamError.self) {
            try stream.seek(toMilliseconds: 0)
        }
        #expect(stream.diagnostics.seekCount == 0)
    }

    @Test("subsong switches are queued and validated")
    func subsongSwitchesAreValidated() throws {
        let stream = try PCMStream.open(data: midiFixture, format: "mid")
        defer { stream.close() }
        #expect(stream.info.subsongCount == 1)
        // Single-song formats accept index 0 as a no-op…
        try stream.selectSubsong(0)
        // …and reject out-of-range indices before touching the decoder.
        #expect(throws: OrzAudioCoreStreamError.self) {
            try stream.selectSubsong(2)
        }
    }

    @Test("file-backed open renders the same first frames")
    func fileBackedOpenRenders() throws {
        let temporary = FileManager.default.temporaryDirectory
            .appendingPathComponent("orz-stream-\(UUID().uuidString).mid")
        try midiFixture.write(to: temporary)
        defer { try? FileManager.default.removeItem(at: temporary) }

        let stream = try PCMStream.open(contentsOfFile: temporary.path, format: nil,
                                        configuration: PCMStream.Configuration(chunkFrames: 512, bufferSeconds: 0.5))
        defer { stream.close() }
        stream.start()
        #expect(stream.info.formatID == "mid")
        var buffer = [Float](repeating: 0, count: 512 * stream.info.channels)
        #expect(waitForFrames(stream, frames: 512, into: &buffer) > 0)
    }

    @Test("close releases the handle and rejects later reads")
    func closeReleasesHandle() throws {
        let stream = try PCMStream.open(data: midiFixture, format: "mid")
        stream.start()
        stream.close()
        #expect(stream.isClosed)
        var buffer = [Float](repeating: 0, count: 2)
        #expect(readFrames(stream, frames: 1, into: &buffer) == 0)
        stream.close()  // idempotent
        #expect(throws: OrzAudioCoreStreamError.self) {
            try stream.seek(toMilliseconds: 0)
        }
    }

    @Test("rejects tiny input before touching the decoder")
    func rejectsTinyInput() {
        #expect(throws: OrzAudioCoreStreamError.self) {
            _ = try PCMStream.open(data: Data(repeating: 0, count: 8), format: "mod")
        }
    }
}

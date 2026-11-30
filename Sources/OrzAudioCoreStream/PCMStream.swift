// Official streaming wrapper for OrzAudioCore.
//
// Decode thread → bounded ring buffer → caller (AVAudioSourceNode, AudioTrack
// or a test loop). The wrapper owns the decoder handle, so both creation styles
// (memory / file) go through it and the platform layer only keeps the audio
// sink and its session configuration.
//
// Module name for the C ABI depends on the distribution:
//   - SwiftPM source package: C module `OrzAudioKitCXX`
//   - XCFramework package:    C module `OrzAudioCore` (binary target)
#if canImport(OrzAudioKitCXX)
import OrzAudioKitCXX
#elseif canImport(OrzAudioCore)
import OrzAudioCore
#endif
import Foundation
#if canImport(os.lock)
import os.lock
#elseif canImport(Glibc)
import Glibc
#endif

public enum OrzAudioCoreStreamError: LocalizedError, Sendable {
    case status(Int32, String)
    case invalidArgument(String)
    case closed

    public var errorDescription: String? {
        switch self {
        case let .status(code, message): return "OrzAudioCore error \(code): \(message)"
        case let .invalidArgument(message): return "OrzAudioCoreStream: \(message)"
        case .closed: return "OrzAudioCoreStream: stream is closed"
        }
    }
}

/// One decoder handle with a bounded PCM ring buffer fed by a single decode
/// thread.
///
/// Threading contract:
/// - `read(into:frames:)` never blocks and is safe on a realtime audio callback.
/// - `seek`, `selectSubsong`, `pause`, `resume` only enqueue work; the decode
///   thread applies it between chunks.
/// - Everything else is safe from any thread, but calls on one stream should be
///   serialized by the caller (the C ABI requires serial access per handle).
public final class PCMStream: @unchecked Sendable {
    public struct Configuration: Sendable {
        /// Frames requested from the decoder per iteration.
        public var chunkFrames: Int
        /// Ring buffer size in seconds of PCM; also bounds first-play latency.
        public var bufferSeconds: Double
        /// Sleep used when the ring is full or the stream is paused.
        public var idleSleepMilliseconds: Int
        /// How long `close()` waits for the decode thread before giving up.
        public var closeTimeoutMilliseconds: Int

        public init(chunkFrames: Int = 2048,
                    bufferSeconds: Double = 2.0,
                    idleSleepMilliseconds: Int = 4,
                    closeTimeoutMilliseconds: Int = 1_000) {
            self.chunkFrames = chunkFrames
            self.bufferSeconds = bufferSeconds
            self.idleSleepMilliseconds = idleSleepMilliseconds
            self.closeTimeoutMilliseconds = closeTimeoutMilliseconds
        }
    }

    public struct StreamInfo: Sendable {
        public let sampleRate: Int
        public let channels: Int
        public let duration: Double
        public let subsongCount: Int
        public let capabilities: UInt32
        public let formatID: String

        public var supportsNativeSeek: Bool { capabilities & UInt32(ORZ_CAP_SEEK.rawValue) != 0 }
        public var supportsFastForwardSeek: Bool { capabilities & UInt32(ORZ_CAP_SEEK_FAST_FORWARD.rawValue) != 0 }
        public var supportsSeek: Bool { supportsNativeSeek || supportsFastForwardSeek }
    }

    public struct Diagnostics: Sendable {
        public let decodedFrames: Int64
        public let renderedFrames: Int64
        public let underrunCount: Int
        public let seekCount: Int
        public let maxBufferedFrames: Int
        public let ended: Bool
    }

    public let info: StreamInfo
    public let configuration: Configuration

    private var handle: OpaquePointer?
    private let ring: Ring
    private let decodeQueue = DispatchQueue(label: "com.orzgeeker.audiocore.stream")
    private let stateLock = UnfairLock()
    private let ringLock = UnfairLock()

    private var scratch: UnsafeMutablePointer<Float>?
    private var scratchFrames = 0
    private var workItem: DispatchWorkItem?
    private var paused = false
    private var closed = false
    private var ended = false
    private var pendingSeek: UInt64?
    private var pendingSubsong: Int?
    private var positionFrames: Int64 = 0
    private var decodedFrames: Int64 = 0
    private var renderedFrames: Int64 = 0
    private var underrunCount = 0
    private var seekCount = 0
    private var maxBufferedFrames = 0

    // MARK: - Creation

    /// Opens a decoder from memory. `format` may be nil: the SDK probes it.
    public static func open(data: Data, format: String? = nil,
                            subsong: UInt32 = 0,
                            configuration: Configuration = Configuration()) throws -> PCMStream {
        guard data.count >= 32 else {
            throw OrzAudioCoreStreamError.invalidArgument("input is too small")
        }
        var config = orz_decoder_config()
        config.struct_size = UInt32(MemoryLayout<orz_decoder_config>.size)
        config.abi_version = orz_abi_version()
        config.subsong = subsong

        var created: OpaquePointer?
        let status: orz_status = data.withUnsafeBytes { bytes in
            let base = bytes.bindMemory(to: UInt8.self).baseAddress
            if let format {
                return format.withCString { hint in
                    orz_decoder_create_memory(base, data.count, hint, &config, &created)
                }
            }
            return orz_decoder_create_memory(base, data.count, nil, &config, &created)
        }
        try check(status)
        guard let created else { throw OrzAudioCoreStreamError.status(-7, "missing decoder handle") }
        return try PCMStream(handle: created, configuration: configuration)
    }

    #if !os(WASI)
    /// Opens a decoder straight from a file (memory-mapped by the SDK).
    public static func open(contentsOfFile path: String, format: String? = nil,
                            subsong: UInt32 = 0,
                            configuration: Configuration = Configuration()) throws -> PCMStream {
        var config = orz_decoder_config()
        config.struct_size = UInt32(MemoryLayout<orz_decoder_config>.size)
        config.abi_version = orz_abi_version()
        config.subsong = subsong

        var created: OpaquePointer?
        let status: orz_status = path.withCString { pathPointer in
            if let format {
                return format.withCString { hint in
                    orz_decoder_create_file_v1(pathPointer, hint, &config, &created)
                }
            }
            return orz_decoder_create_file_v1(pathPointer, nil, &config, &created)
        }
        try check(status)
        guard let created else { throw OrzAudioCoreStreamError.status(-7, "missing decoder handle") }
        return try PCMStream(handle: created, configuration: configuration)
    }
    #endif

    private init(handle: OpaquePointer, configuration: Configuration) throws {
        self.handle = handle
        self.configuration = configuration

        var stream = orz_stream_info()
        stream.struct_size = UInt32(MemoryLayout<orz_stream_info>.size)
        stream.abi_version = orz_abi_version()
        try Self.check(orz_decoder_get_stream_info(handle, &stream))
        guard stream.sample_rate > 0, stream.channels > 0 else {
            orz_decoder_destroy_v1(handle)
            throw OrzAudioCoreStreamError.status(-7, "decoder reported an empty stream")
        }
        info = StreamInfo(
            sampleRate: Int(stream.sample_rate),
            channels: Int(stream.channels),
            duration: stream.duration_seconds,
            subsongCount: Int(stream.subsong_count),
            capabilities: stream.capabilities,
            formatID: stream.format_id.map { String(cString: $0) } ?? ""
        )
        let channels = Int(info.channels)
        let capacityFrames = max(Int(Double(info.sampleRate) * max(configuration.bufferSeconds, 0.25)), 4_096)
        ring = Ring(capacityFloats: capacityFrames * channels, channels: channels)
        scratchFrames = max(configuration.chunkFrames, 1_024)
        scratch = UnsafeMutablePointer<Float>.allocate(capacity: scratchFrames * channels)
    }

    deinit { close() }

    // MARK: - Lifecycle

    public var isClosed: Bool { stateLock.withLock { closed } }
    public var isEnded: Bool { stateLock.withLock { ended } }
    public var isPaused: Bool { stateLock.withLock { paused } }

    /// Milliseconds of PCM consumed since the last seek.
    public var positionMilliseconds: Int {
        let frames = stateLock.withLock { positionFrames }
        return Int(Double(frames) / Double(info.sampleRate) * 1_000)
    }

    public var bufferedFrames: Int { ring.bufferedFrames }

    public var diagnostics: Diagnostics {
        stateLock.withLock {
            Diagnostics(decodedFrames: decodedFrames, renderedFrames: renderedFrames,
                        underrunCount: underrunCount, seekCount: seekCount,
                        maxBufferedFrames: maxBufferedFrames, ended: ended)
        }
    }

    /// Starts the decode thread. Safe to call once; later calls are ignored.
    public func start() {
        let shouldStart = stateLock.withLock { () -> Bool in
            guard !closed, workItem == nil else { return false }
            paused = false
            return true
        }
        guard shouldStart else { return }
        let item = DispatchWorkItem { [weak self] in self?.decodeLoop() }
        stateLock.withLock { workItem = item }
        decodeQueue.async(execute: item)
    }

    /// Stops pulling PCM from the decoder without releasing the handle. The ring
    /// keeps whatever was already decoded so `resume()` continues seamlessly.
    public func pause() { stateLock.withLock { paused = true } }

    public func resume() { stateLock.withLock { paused = false } }

    /// Clears the ring and moves the decoder. Out-of-range targets are clamped by
    /// the SDK; unsupported formats report the ABI's status.
    public func seek(toMilliseconds milliseconds: UInt64) throws {
        guard !isClosed else { throw OrzAudioCoreStreamError.closed }
        guard info.supportsSeek else {
            throw OrzAudioCoreStreamError.status(Int32(ORZ_ERROR_UNSUPPORTED_OPERATION.rawValue),
                                                "format does not advertise seek")
        }
        let target = info.duration > 0 ? min(milliseconds, UInt64(info.duration * 1_000)) : milliseconds
        stateLock.withLock {
            pendingSeek = target
            pendingSubsong = nil
            positionFrames = Int64(Double(target) / 1_000 * Double(info.sampleRate))
            seekCount += 1
            ended = false
        }
        ring.clear()
    }

    /// Queues a subsong switch; the decode thread applies it and clears the ring.
    public func selectSubsong(_ index: Int) throws {
        guard !isClosed else { throw OrzAudioCoreStreamError.closed }
        guard index >= 0, index < max(info.subsongCount, 1) else {
            throw OrzAudioCoreStreamError.invalidArgument("subsong \(index) out of range")
        }
        guard index != 0 || info.subsongCount > 1 else { return }
        stateLock.withLock {
            pendingSubsong = index
            pendingSeek = nil
            positionFrames = 0
            ended = false
        }
        ring.clear()
    }

    public func close() {
        let shouldClose = stateLock.withLock { () -> Bool in
            guard !closed else { return false }
            closed = true
            return true
        }
        guard shouldClose else { return }
        if let handle { _ = orz_decoder_cancel(handle) }
        decodeQueue.sync {}   // bounded by one chunk: the loop exits on `closed`
        workItem = nil
        if let handle {
            orz_decoder_destroy_v1(handle)
            self.handle = nil
        }
        if let scratch {
            scratch.deallocate()
            self.scratch = nil
        }
    }

    // MARK: - Consumer side

    /// Copies up to `frames` frames of interleaved float32 into `output`.
    /// Returns 0 when nothing is buffered (underrun) or the stream ended.
    /// Never blocks and never waits for the decode thread.
    public func read(into output: UnsafeMutablePointer<Float>, frames: Int) -> Int {
        guard frames > 0, !isClosed else { return 0 }
        let read = ringLock.tryWithLock {
            ring.readUnlocked(into: output, frames: frames)
        } ?? 0
        let running = stateLock.withLock { !paused && !ended }
        stateLock.withLock {
            if read > 0 {
                positionFrames += Int64(read)
                renderedFrames += Int64(read)
            } else if running {
                underrunCount += 1
            }
        }
        return read
    }

    // MARK: - Decode thread

    private func decodeLoop() {
        let chunk = max(configuration.chunkFrames, 1)
        let sleepSeconds = Double(max(configuration.idleSleepMilliseconds, 1)) / 1_000

        while true {
            let state = stateLock.withLock { (closed: closed, paused: paused) }
            if state.closed { return }
            if state.paused {
                Thread.sleep(forTimeInterval: sleepSeconds)
                continue
            }

            if let request = takePendingControl() {
                do {
                    if let seek = request.seek {
                        try Self.check(orz_decoder_seek(handle, seek))
                    }
                    if let subsong = request.subsong {
                        try Self.check(orz_decoder_select_subsong_v1(handle, UInt32(subsong)))
                    }
                } catch {
                    stateLock.withLock { ended = true }
                    return
                }
            }

            guard let handle, let scratch else { return }
            if ring.freeFrames < chunk {
                Thread.sleep(forTimeInterval: sleepSeconds)
                continue
            }

            var rendered: UInt32 = 0
            let status = orz_decoder_render_f32(handle, scratch, UInt32(chunk), &rendered)
            if status == ORZ_END_OF_STREAM || (status == ORZ_OK && rendered == 0) {
                stateLock.withLock { ended = true }
                return
            }
            if status != ORZ_OK {
                stateLock.withLock { ended = true }
                return
            }
            let samples = Int(rendered) * Int(info.channels)
            ringLock.withLock { ring.write(scratch, count: samples) }
            let buffered = ring.bufferedFrames
            stateLock.withLock {
                decodedFrames += Int64(rendered)
                maxBufferedFrames = max(maxBufferedFrames, buffered)
            }
        }
    }

    private func takePendingControl() -> (seek: UInt64?, subsong: Int?)? {
        stateLock.withLock {
            guard pendingSeek != nil || pendingSubsong != nil else { return nil }
            defer {
                pendingSeek = nil
                pendingSubsong = nil
            }
            return (pendingSeek, pendingSubsong)
        }
    }

    private static func check(_ status: orz_status) throws {
        guard status == ORZ_OK else {
            throw OrzAudioCoreStreamError.status(Int32(status.rawValue),
                                                 String(cString: orz_status_message(status)))
        }
    }
}

// MARK: - Ring buffer

/// Single-producer / single-consumer ring of interleaved float32. The consumer
/// uses `tryWithLock` so a realtime callback never blocks on the decode thread.
private final class Ring {
    private let capacityFloats: Int
    private let channels: Int
    private var storage: [Float]
    private var readIndex = 0
    private var writeIndex = 0
    private var count = 0
    private let lock = UnfairLock()

    init(capacityFloats: Int, channels: Int) {
        self.channels = max(channels, 1)
        self.capacityFloats = max(capacityFloats, 4_096)
        storage = [Float](repeating: 0, count: self.capacityFloats)
    }

    var freeFrames: Int { lock.withLock { (capacityFloats - count) / channels } }
    var bufferedFrames: Int { lock.withLock { count / channels } }

    func clear() {
        lock.withLock {
            readIndex = 0
            writeIndex = 0
            count = 0
        }
    }

    func write(_ samples: UnsafePointer<Float>, count sampleCount: Int) {
        guard sampleCount > 0 else { return }
        lock.withLock {
            let writable = min(sampleCount, capacityFloats - count)
            guard writable > 0 else { return }
            for index in 0..<writable {
                storage[writeIndex] = samples[index]
                writeIndex = (writeIndex + 1) % capacityFloats
            }
            count += writable
        }
    }

    func readUnlocked(into destination: UnsafeMutablePointer<Float>, frames: Int) -> Int {
        let requested = min(frames * channels, count)
        let readable = requested - (requested % channels)
        for index in 0..<readable {
            destination[index] = storage[readIndex]
            readIndex = (readIndex + 1) % capacityFloats
        }
        count -= readable
        return readable / channels
    }
}

/// Lock that never blocks on the realtime path (`tryWithLock`).
///
/// Darwin uses `os_unfair_lock`; Linux (SwiftPM CI builds the package there)
/// uses a static `pthread_mutex_t`, which also has a non-blocking trylock.
private final class UnfairLock {
#if canImport(os.lock)
    private var lock = os_unfair_lock_s()

    func withLock<T>(_ body: () -> T) -> T {
        os_unfair_lock_lock(&lock)
        defer { os_unfair_lock_unlock(&lock) }
        return body()
    }

    func tryWithLock<T>(_ body: () -> T) -> T? {
        guard os_unfair_lock_trylock(&lock) else { return nil }
        defer { os_unfair_lock_unlock(&lock) }
        return body()
    }
#else
    private var lock = pthread_mutex_t()

    init() { pthread_mutex_init(&lock, nil) }
    deinit { pthread_mutex_destroy(&lock) }

    func withLock<T>(_ body: () -> T) -> T {
        pthread_mutex_lock(&lock)
        defer { pthread_mutex_unlock(&lock) }
        return body()
    }

    func tryWithLock<T>(_ body: () -> T) -> T? {
        guard pthread_mutex_trylock(&lock) == 0 else { return nil }
        defer { pthread_mutex_unlock(&lock) }
        return body()
    }
#endif
}

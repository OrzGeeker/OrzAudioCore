import Foundation
import OrzAudioKitCXX

public struct DecoderStreamInfo: Sendable, Equatable {
    public let sampleRate: Int
    public let channels: Int
    public let duration: Double
    public let subsongCount: Int
    public let capabilities: UInt32
    /// Format that actually opened the stream (ABI 1.1). Can differ from the
    /// caller's hint when the hint was missing or wrong.
    public let formatID: String

    /// The backing library can seek without decoding forward.
    public var supportsNativeSeek: Bool { capabilities & UInt32(ORZ_CAP_SEEK.rawValue) != 0 }
    /// `seek` works by re-creating the decoder and rendering forward. Usable
    /// for a progress bar, but not instant on long files.
    public var supportsFastForwardSeek: Bool { capabilities & UInt32(ORZ_CAP_SEEK_FAST_FORWARD.rawValue) != 0 }
    public var supportsSeek: Bool { supportsNativeSeek || supportsFastForwardSeek }
}

/// Metadata for one subsong (ABI 1.1).
public struct DecoderSubsongInfo: Sendable, Equatable {
    public let index: Int
    public let title: String?
    /// Negative when the format cannot report it without playback.
    public let duration: Double
    public let isDefault: Bool
}

public struct DecoderFormatInfo: Sendable, Equatable {
    public let id: String
    public let displayName: String
    public let decoderID: String
    public let decoderVersion: String
    public let category: String
    /// Presentation bucket from the SDK manifest: `modules` / `retro` /
    /// `synth` / `standard` / `other` (ABI 1.1).
    public let group: String
    public let capabilities: UInt32
}

/// Per-handle counters (ABI 1.1) for pressure tests and performance baselines.
public struct DecoderStats: Sendable, Equatable {
    public let renderCalls: UInt64
    public let renderedFrames: UInt64
    public let seekCalls: UInt64
    public let fastForwardSeeks: UInt64
    public let subsongSelects: UInt64
    public let endOfStreamCount: UInt64
    public let inputBytes: UInt64
}

public enum OrzAudioCoreError: Error, Sendable, CustomStringConvertible {
    case status(Int32, String)

    public var description: String {
        switch self { case let .status(code, message): return "OrzAudioCore error \(code): \(message)" }
    }
}

/// Official Swift binding for the stable OrzAudioCore C ABI.
///
/// Each object owns one decoder handle. Calls on one object are serialized;
/// separate objects can render concurrently.
public final class AudioDecoder: @unchecked Sendable {
    private var handle: OpaquePointer?
    private let lock = NSLock()
    public let info: DecoderStreamInfo

    public static var abiVersion: UInt32 { orz_abi_version() }
    public static var buildInfo: String { String(cString: orz_build_info()) }

    public struct DecoderDependency: Sendable, Equatable {
        public let id: String
        public let version: String
    }

    /// Parsed projection of `orz_build_info()`. The raw JSON stays available
    /// through `buildInfo` for consumers that prefer to parse it themselves.
    public struct BuildInfo: Sendable, Equatable {
        public let sdk: String
        public let version: String
        public let abi: String
        public let profile: String
        public let fingerprint: String
        public let cacheNamespace: String
        public let formats: [String]
        public let decoders: [DecoderDependency]
    }

    public static let buildInfoObject: BuildInfo = {
        guard let data = buildInfo.data(using: .utf8),
              let object = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            return BuildInfo(sdk: "OrzAudioCore", version: "unknown", abi: "unknown",
                             profile: "unknown", fingerprint: "orzcore-abi-\(abiVersion)",
                             cacheNamespace: "orzcore-abi-\(abiVersion)", formats: [], decoders: [])
        }
        let rawDecoders: [[String: Any]] = object["decoders"] as? [[String: Any]] ?? []
        let decoders: [DecoderDependency] = rawDecoders.compactMap { entry in
            guard let id = entry["id"] as? String, let version = entry["version"] as? String else { return nil }
            return DecoderDependency(id: id, version: version)
        }
        let fingerprint = object["fingerprint"] as? String ?? "orzcore-abi-\(abiVersion)"
        return BuildInfo(
            sdk: object["sdk"] as? String ?? "OrzAudioCore",
            version: object["version"] as? String ?? "unknown",
            abi: object["abi"] as? String ?? "unknown",
            profile: object["profile"] as? String ?? "unknown",
            fingerprint: fingerprint,
            cacheNamespace: object["cacheNamespace"] as? String ?? fingerprint,
            formats: (object["formats"] as? [String]) ?? [],
            decoders: decoders
        )
    }()

    public static var profile: String { buildInfoObject.profile }
    public static var cacheNamespace: String { buildInfoObject.cacheNamespace }
    public static var cacheFingerprint: String { buildInfoObject.fingerprint }

    public static var supportedFormats: [DecoderFormatInfo] {
        (0..<orz_get_format_count()).compactMap { index in
            var value = orz_format_info()
            value.struct_size = UInt32(MemoryLayout<orz_format_info>.size)
            value.abi_version = orz_abi_version()
            guard orz_get_format_info(index, &value) == ORZ_OK,
                  let id = value.format_id, let name = value.display_name,
                  let decoder = value.decoder_id, let version = value.decoder_version,
                  let category = value.category else { return nil }
            return DecoderFormatInfo(id: String(cString: id), displayName: String(cString: name),
                                     decoderID: String(cString: decoder), decoderVersion: String(cString: version),
                                     category: String(cString: category),
                                     group: value.group.map { String(cString: $0) } ?? "",
                                     capabilities: value.capabilities)
        }
    }

    public static func probe(_ data: Data, extensionHint: String? = nil) throws -> (format: String, confidence: Int) {
        var result = orz_probe_result()
        result.struct_size = UInt32(MemoryLayout<orz_probe_result>.size)
        result.abi_version = orz_abi_version()
        let status = data.withUnsafeBytes { bytes in
            if let extensionHint {
                return extensionHint.withCString { orz_probe(bytes.bindMemory(to: UInt8.self).baseAddress, bytes.count, $0, &result) }
            }
            return orz_probe(bytes.bindMemory(to: UInt8.self).baseAddress, bytes.count, nil, &result)
        }
        try check(status)
        guard let format = result.format_id else { throw OrzAudioCoreError.status(-7, "probe returned no format") }
        return (String(cString: format), Int(result.confidence))
    }

    public init(data: Data, format: String, subsong: Int = 0, maxInputBytes: UInt64 = 0) throws {
        var config = orz_decoder_config()
        config.struct_size = UInt32(MemoryLayout<orz_decoder_config>.size)
        config.abi_version = orz_abi_version()
        config.subsong = UInt32(clamping: subsong)
        config.max_input_bytes = maxInputBytes
        var created: OpaquePointer?
        let status = data.withUnsafeBytes { bytes in
            format.withCString { formatPointer in
                orz_decoder_create_memory(
                    bytes.baseAddress?.assumingMemoryBound(to: UInt8.self),
                    bytes.count,
                    formatPointer,
                    &config,
                    &created
                )
            }
        }
        try Self.check(status)
        guard let created else { throw OrzAudioCoreError.status(Int32(ORZ_ERROR_INTERNAL.rawValue), "missing decoder handle") }
        handle = created
        do {
            info = try Self.readInfo(created)
        } catch {
            orz_decoder_destroy_v1(created)
            handle = nil
            throw error
        }
    }

    deinit { if let handle { orz_decoder_destroy_v1(handle) } }

    /// Opens a file directly (ABI 1.1) instead of loading it into `Data`.
    /// The handle keeps the file mapped for its lifetime.
    public convenience init(contentsOfFile path: String, format: String?, subsong: Int = 0,
                            maxInputBytes: UInt64 = 0) throws {
        var config = orz_decoder_config()
        config.struct_size = UInt32(MemoryLayout<orz_decoder_config>.size)
        config.abi_version = orz_abi_version()
        config.subsong = UInt32(clamping: subsong)
        config.max_input_bytes = maxInputBytes
        var created: OpaquePointer?
        let status: orz_status = path.withCString { pathPointer in
            if let format {
                return format.withCString { formatPointer in
                    orz_decoder_create_file_v1(pathPointer, formatPointer, &config, &created)
                }
            }
            return orz_decoder_create_file_v1(pathPointer, nil, &config, &created)
        }
        try Self.check(status)
        guard let created else { throw OrzAudioCoreError.status(Int32(ORZ_ERROR_INTERNAL.rawValue), "missing decoder handle") }
        do {
            self.init(handle: created, info: try Self.readInfo(created))
        } catch {
            orz_decoder_destroy_v1(created)
            throw error
        }
    }

    private init(handle: OpaquePointer, info: DecoderStreamInfo) {
        self.handle = handle
        self.info = info
    }

    public func render(maxFrames: Int) throws -> [Float] {
        try lock.withLock {
            guard let handle, maxFrames > 0 else {
                throw OrzAudioCoreError.status(Int32(ORZ_ERROR_INVALID_ARGUMENT.rawValue), "invalid decoder or frame count")
            }
            var output = [Float](repeating: 0, count: maxFrames * info.channels)
            var rendered: UInt32 = 0
            let status = orz_decoder_render_f32(handle, &output, UInt32(clamping: maxFrames), &rendered)
            if status == ORZ_END_OF_STREAM { return [] }
            try Self.check(status)
            output.removeSubrange(Int(rendered) * info.channels..<output.count)
            return output
        }
    }

    public func seek(milliseconds: UInt64) throws {
        try lock.withLock { guard let handle else { return }; try Self.check(orz_decoder_seek(handle, milliseconds)) }
    }

    public func selectSubsong(_ subsong: Int) throws {
        try lock.withLock {
            guard let handle, subsong >= 0 else { throw OrzAudioCoreError.status(Int32(ORZ_ERROR_INVALID_ARGUMENT.rawValue), "invalid subsong") }
            try Self.check(orz_decoder_select_subsong_v1(handle, UInt32(subsong)))
        }
    }

    /// Subsong metadata. `index` 0 is not necessarily the default song: check
    /// `isDefault` (SAP/SC68 disks pick their own default track).
    public func subsongInfo(_ index: Int) throws -> DecoderSubsongInfo {
        try lock.withLock {
            guard let handle, index >= 0 else {
                throw OrzAudioCoreError.status(Int32(ORZ_ERROR_INVALID_ARGUMENT.rawValue), "invalid subsong")
            }
            var value = orz_subsong_info()
            value.struct_size = UInt32(MemoryLayout<orz_subsong_info>.size)
            value.abi_version = orz_abi_version()
            try Self.check(orz_get_subsong_info(handle, UInt32(index), &value))
            let title = value.title.map { String(cString: $0) }
            return DecoderSubsongInfo(
                index: Int(value.index),
                title: (title?.isEmpty ?? true) ? nil : title,
                duration: value.duration_seconds,
                isDefault: value.flags & UInt32(ORZ_SUBSONG_FLAG_DEFAULT) != 0
            )
        }
    }

    /// Snapshot of this handle's counters (ABI 1.1).
    public func stats() throws -> DecoderStats {
        try lock.withLock {
            guard let handle else {
                throw OrzAudioCoreError.status(Int32(ORZ_ERROR_INVALID_ARGUMENT.rawValue), "decoder is closed")
            }
            var value = orz_decoder_stats()
            value.struct_size = UInt32(MemoryLayout<orz_decoder_stats>.size)
            value.abi_version = orz_abi_version()
            try Self.check(orz_decoder_get_stats(handle, &value))
            return DecoderStats(renderCalls: value.render_calls, renderedFrames: value.rendered_frames,
                                seekCalls: value.seek_calls, fastForwardSeeks: value.seek_fast_forward_calls,
                                subsongSelects: value.subsong_selects, endOfStreamCount: value.end_of_stream_count,
                                inputBytes: value.input_bytes)
        }
    }

    public func reset() throws {
        try lock.withLock { guard let handle else { return }; try Self.check(orz_decoder_reset(handle)) }
    }

    /// Cancellation is intentionally not locked so another task can request it
    /// while a render call is in progress. Decoders observe it between chunks.
    public func cancel() { if let handle { _ = orz_decoder_cancel(handle) } }

    private static func readInfo(_ handle: OpaquePointer) throws -> DecoderStreamInfo {
        var value = orz_stream_info()
        value.struct_size = UInt32(MemoryLayout<orz_stream_info>.size)
        value.abi_version = orz_abi_version()
        try check(orz_decoder_get_stream_info(handle, &value))
        return DecoderStreamInfo(sampleRate: Int(value.sample_rate), channels: Int(value.channels),
                                 duration: value.duration_seconds, subsongCount: Int(value.subsong_count),
                                 capabilities: value.capabilities,
                                 formatID: value.format_id.map { String(cString: $0) } ?? "")
    }

    private static func check(_ status: orz_status) throws {
        guard status == ORZ_OK else {
            throw OrzAudioCoreError.status(Int32(status.rawValue), String(cString: orz_status_message(status)))
        }
    }
}

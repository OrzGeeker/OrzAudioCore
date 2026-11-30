import Testing
@testable import OrzAudioCore

@Test func exposesVersionedABIAndBuiltinFormats() {
    #expect((AudioDecoder.abiVersion >> 16) == 1)  // major must stay 1; minor tracks ABI 1.x
    let formats = Set(AudioDecoder.supportedFormats.map(\.id))
    #expect(formats.isSuperset(of: ["ym", "mid", "bp"]))
    #expect(!AudioDecoder.buildInfo.isEmpty)
    #expect(!AudioDecoder.cacheFingerprint.isEmpty)
    #expect(AudioDecoder.profile == "builtin-lite")
    #expect(AudioDecoder.cacheNamespace.hasPrefix("orzaudio-"))
    #expect(AudioDecoder.cacheNamespace == AudioDecoder.cacheFingerprint)
    #expect(!AudioDecoder.buildInfoObject.formats.isEmpty)
    #expect(Set(AudioDecoder.buildInfoObject.formats).isSubset(of: Set(AudioDecoder.supportedFormats.map(\.id))))
}

@Test func fileCreationReportsMissingPaths() {
    // ABI 1.1 keeps the file-mapping path out of the caller; a missing file is
    // an argument error, not a crash or a half-open handle.
    #expect(throws: OrzAudioCoreError.self) {
        _ = try AudioDecoder(contentsOfFile: "/nonexistent/orz-audio-core-fixture.ym", format: "ym")
    }
}

@Test func formatGroupsComeFromTheManifest() {
    let groups = Set(AudioDecoder.supportedFormats.map(\.group))
    #expect(!groups.contains(""))
    #expect(groups.isSubset(of: ["modules", "retro", "synth", "standard", "other"]))
    // builtin-lite: YM is a retro console format, MIDI/BP are synths.
    #expect(AudioDecoder.supportedFormats.first { $0.id == "ym" }?.group == "retro")
    #expect(AudioDecoder.supportedFormats.first { $0.id == "mid" }?.group == "synth")
}

@Test func capabilityBitsMatchManifestSemantics() {
    // Header values for ABI 1.1: the test target does not link the C module,
    // so keep the numbers explicit. Ranges from orz_capability.
    let base: UInt32 = 1 << 0 | 1 << 1 | 1 << 4 | 1 << 5   // render/duration/probe/concurrent
    let nativeSeek: UInt32 = 1 << 2
    let fastForwardSeek: UInt32 = 1 << 6
    #expect(base | nativeSeek | fastForwardSeek == 119)
    // Every profile advertises render+probe+concurrency at minimum.
    for format in AudioDecoder.supportedFormats {
        #expect(format.capabilities & base == base)
    }
}

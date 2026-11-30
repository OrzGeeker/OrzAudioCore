# Streaming contract (`PCMStream` / `OrzAudioCoreStream`)

The streaming layer sits between the decoder and the platform audio sink. Every
official binding implements the same contract so a bug report, a stress test or
a tuning decision transfers between platforms.

```
decode thread → bounded ring (float32 interleaved) → platform sink
     ↑ one thread owns every call on the C handle
```

## Non-negotiables

| Rule | Why |
|---|---|
| Exactly one thread calls `orz_decoder_*` for a handle | The ABI requires serial access per handle; the wrapper is the only place that guarantees it. |
| The consumer path never blocks on the decode thread | `AVAudioSourceNode` / `AudioWorklet` run on a realtime callback; blocking there produces dropouts. |
| `seek` / `selectSubsong` are requests, never inline calls | A render-forward seek can take tens of milliseconds; applying it inline would stall the caller. |
| A seek clears the buffer before new PCM is published | Otherwise stale audio from before the seek plays after it. |
| End of stream is `read() == 0` plus `isEnded == true`, not an exception | Decoders signal EOS by rendering zero frames; the wrapper keeps that as data, not an error. |
| `close()` is idempotent and bounded | Teardown may run on a UI thread; it must not hang on a decoder that ignores cancellation. |
| The sink owns its session/device configuration | `AVAudioSession`, `AudioTrack`, `AudioContext` stay in the app; the SDK never touches them. |

## Tuning parameters

| Parameter | Apple `PCMStream` | Android `PcmStream` | Web worker + worklet |
|---|---|---|---|
| Buffer | `bufferSeconds = 2.0` (default) | `capacityFrames = sampleRate * 2` | `capacityFrames` from the host (2 s recommended) |
| Decode chunk | `chunkFrames = 2048` | `chunkFrames = 4096` | `chunkFrames = 2048` |
| Consumer read | non-blocking, `0` on underrun | blocks ≤ `readTimeoutMs = 200` | `Atomics` ring, `0`-cost trylock equivalent |
| Control timeout | `closeTimeoutMilliseconds = 1000` | `controlTimeoutMs = 500` | generation counter + worker message |
| Idle wait | `idleSleepMilliseconds = 4` | lock + condition | `Atomics.wait` / yields |

Chunk size is a tuning knob, not part of the contract: anything in
2048–4096 frames validated to the same underrun numbers is acceptable. The
buffer **duration** is the contract; 2 seconds is the shipped default because it
is the compromise between first-play latency and seek/underrun stability.

## Behaviour details worth keeping aligned

- **Pause**: stop pulling PCM but keep what is already buffered, so resume is
  instant. Apple additionally pauses the `AVAudioEngine` after a 1.5 s grace
  period to stop burning CPU, and restarts it on resume.
- **EOS**: reporting EOS must not clear `position`/`duration`; the UI still shows
  the finished track. The Apple client releases `AVAudioEngine` and deactivates
  `AVAudioSession` at this point.
- **Seek gating**: check `ORZ_CAP_SEEK | ORZ_CAP_SEEK_FAST_FORWARD` before
  showing a progress bar. SID, V2M, MIDI, AHX/THX and AdPlug opt out of
  fast-forward seeking because emulation is too slow to feel like a seek.
- **Diagnostics**: `decodedFrames`, `renderedFrames`, `underrunCount`,
  `maxBufferedFrames`, `seekCount` use the same definitions everywhere; the C
  ABI also exposes per-handle counters through `orz_decoder_get_stats()`.

## Where each implementation lives

| Platform | Implementation | Published as |
|---|---|---|
| Apple | `Sources/OrzAudioCoreStream/PCMStream.swift` | `OrzAudioCoreStream` SwiftPM product; source target inside the Apple full archive |
| Android | `SDK/Android/audio-core/.../PcmStream.kt` | part of `com.orzgeeker:audio-core-android` |
| Web | `SDK/Web/src/worker.ts` + `worklet.ts` + `protocol.ts` | part of `@orzmusic/audio-core` |

Adding a rule here means updating all three; keeping the table above honest is
part of the review checklist for this layer.

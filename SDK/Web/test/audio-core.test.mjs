import assert from 'node:assert/strict';
import test from 'node:test';
import { AudioDecoder, ORZ_ABI_VERSION, ORZ_END_OF_STREAM, ORZ_SUBSONG_FLAG_DEFAULT, OrzAudioCoreError, createDecoder } from '../dist/index.js';

function mockModule(overrides = {}) {
  const buffer = new ArrayBuffer(64 * 1024);
  let next = 256;
  const freed = [];
  const destroyed = [];
  const module = {
    HEAPU8: new Uint8Array(buffer), HEAPU32: new Uint32Array(buffer),
    HEAPF64: new Float64Array(buffer), HEAPF32: new Float32Array(buffer),
    _malloc(size) { const pointer = next; next += Math.ceil(Math.max(size, 1) / 8) * 8; return pointer; },
    _free(pointer) { freed.push(pointer); },
    _orz_abi_version() { return ORZ_ABI_VERSION; },
    _orz_decoder_create_memory(_data, _size, _format, _config, output) { module.HEAPU32[output >>> 2] = 77; return 0; },
    _orz_decoder_get_stream_info(_handle, output) {
      module.HEAPU32[(output + 8) >>> 2] = 44100;
      module.HEAPU32[(output + 12) >>> 2] = 2;
      module.HEAPF64[(output + 16) >>> 3] = 12.5;
      module.HEAPU32[(output + 24) >>> 2] = 1;
      module.HEAPU32[(output + 28) >>> 2] = (1 << 2) | (1 << 6);   // native + fast-forward seek
      module.HEAPU32[(output + 64) >>> 2] = 1024;                  // format_id pointer
      return 0;
    },
    _orz_decoder_render_f32(_handle, output, _frames, rendered) {
      module.HEAPU32[rendered >>> 2] = 2;
      module.HEAPF32[output >>> 2] = 0.25;
      module.HEAPF32[(output >>> 2) + 1] = -0.25;
      module.HEAPF32[(output >>> 2) + 2] = 0.5;
      module.HEAPF32[(output >>> 2) + 3] = -0.5;
      return 0;
    },
    _orz_decoder_seek() { return 0; }, _orz_decoder_select_subsong_v1() { return 0; },
    _orz_get_subsong_info(_handle, index, output) {
      module.HEAPU32[(output + 8) >>> 2] = index;
      module.HEAPU32[(output + 12) >>> 2] = index === 0 ? ORZ_SUBSONG_FLAG_DEFAULT : 0;
      module.HEAPF64[(output + 16) >>> 3] = 61.5;
      module.HEAPU32[(output + 24) >>> 2] = index === 0 ? 2048 : 0;
      return 0;
    },
    _orz_decoder_reset() { return 0; }, _orz_decoder_cancel() { return 0; },
    _orz_decoder_destroy_v1(handle) { destroyed.push(handle); },
    UTF8ToString(pointer) { return pointer === 1024 ? 'xm' : pointer === 2048 ? 'Track 1' : ''; },
    stringToUTF8(value, pointer) { new TextEncoder().encodeInto(`${value}\0`, module.HEAPU8.subarray(pointer)); },
    lengthBytesUTF8(value) { return new TextEncoder().encode(value).length; },
    ...overrides,
  };
  return { module, freed, destroyed };
}

test('creates, describes, renders and closes an isolated decoder', () => {
  const { module, destroyed } = mockModule();
  const decoder = createDecoder(module, new Uint8Array([1, 2, 3]), 'ym');
  assert.deepEqual(decoder.info, {
    sampleRate: 44100, channels: 2, duration: 12.5, subsongCount: 1, capabilities: 68,
    formatId: 'xm', supportsNativeSeek: true, supportsFastForwardSeek: true, supportsSeek: true
  });
  assert.deepEqual([...decoder.render(2)], [0.25, -0.25, 0.5, -0.5]);
  decoder.seek(1000); decoder.selectSubsong(0); decoder.reset(); decoder.cancel();
  decoder.close(); decoder.close();
  assert.deepEqual(destroyed, [77]);
  assert.throws(() => decoder.render(1), error => error instanceof OrzAudioCoreError && error.status === -1);
});

test('reads ABI 1.1 subsong metadata', () => {
  const { module } = mockModule();
  const decoder = createDecoder(module, new Uint8Array([1]), 'ym');
  assert.deepEqual(decoder.subsongInfo(0), { index: 0, title: 'Track 1', duration: 61.5, isDefault: true });
  assert.deepEqual(decoder.subsongInfo(1), { index: 1, title: null, duration: 61.5, isDefault: false });
  decoder.close();
});

test('explains a WASM bundle that predates ABI 1.1', () => {
  const { module } = mockModule({ _orz_get_subsong_info: undefined });
  const decoder = createDecoder(module, new Uint8Array([1]), 'ym');
  assert.throws(() => decoder.subsongInfo(0),
    error => error instanceof OrzAudioCoreError && error.status === -3);
  decoder.close();
});

test('returns an empty PCM block at end of stream', () => {
  const { module } = mockModule({_orz_decoder_render_f32() { return ORZ_END_OF_STREAM; }});
  const decoder = createDecoder(module, new Uint8Array([1]), 'bp');
  assert.equal(decoder.render(128).length, 0);
  decoder.close();
});

test('rejects an incompatible ABI before allocating memory', () => {
  let allocations = 0;
  const { module } = mockModule({_orz_abi_version() { return 0x0002_0000; }, _malloc() { allocations++; return 256; }});
  assert.throws(() => createDecoder(module, new Uint8Array([1]), 'ym'), error => error instanceof OrzAudioCoreError && error.status === -8);
  assert.equal(allocations, 0);
});

test('destroys the native handle when stream metadata initialization fails', () => {
  const { module, destroyed } = mockModule({_orz_decoder_get_stream_info() { return -4; }});
  assert.throws(() => createDecoder(module, new Uint8Array([1]), 'ym'), error => error instanceof OrzAudioCoreError && error.status === -4);
  assert.deepEqual(destroyed, [77]);
});

test('parses build info and runtime formats from the binary', async () => {
  const { buildInfo, supportedFormats } = await import('../dist/index.js');
  const strings = [];
  const { module } = mockModule({
    _orz_build_info() {
      strings[256] = JSON.stringify({
        sdk: 'OrzAudioCore', version: '1.4.0', abi: '1.0', profile: 'builtin-lite',
        fingerprint: 'orzaudio-1.4.0-builtin-lite-abc', cacheNamespace: 'orzaudio-1.4.0-builtin-lite-abc',
        formats: ['ym', 'mid', 'bp'], decoders: [{id: 'ym6', version: '1'}],
      });
      return 256;
    },
    _orz_get_format_count() { return 1; },
    _orz_get_format_info(_index, output) {
      const put = (offset, value) => { strings[300 + offset] = value; module.HEAPU32[(output + offset) >>> 2] = 300 + offset; };
      put(8, 'ym'); put(12, 'YM'); put(16, 'ym6'); put(20, '1'); put(24, 'console');
      put(56, 'retro');
      module.HEAPU32[(output + 28) >>> 2] = 3;
      return 0;
    },
    UTF8ToString(pointer) { return strings[pointer] ?? ''; },
  });
  assert.equal(buildInfo(module).profile, 'builtin-lite');
  assert.equal(buildInfo(module).cacheNamespace, 'orzaudio-1.4.0-builtin-lite-abc');
  assert.deepEqual(buildInfo(module).formats, ['ym', 'mid', 'bp']);
  assert.deepEqual(supportedFormats(module), [{id: 'ym', displayName: 'YM', decoderID: 'ym6', decoderVersion: '1', category: 'console', group: 'retro', capabilities: 3}]);
});

test('reads ABI 1.1 decoder stats', () => {
  const { module } = mockModule({
    _orz_decoder_get_stats(_handle, output) {
      // wasm32: seven uint64 counters start at offset 8.
      const put = (offset, value) => {
        module.HEAPU32[(output + offset) >>> 2] = value >>> 0;
        module.HEAPU32[(output + offset + 4) >>> 2] = Math.floor(value / 0x1_0000_0000);
      };
      put(8, 5); put(16, 9216); put(24, 1); put(32, 0); put(40, 0); put(48, 0); put(56, 90962);
      return 0;
    },
  });
  const decoder = createDecoder(module, new Uint8Array([1]), 'mod');
  assert.deepEqual(decoder.stats(), {
    renderCalls: 5, renderedFrames: 9216, seekCalls: 1, fastForwardSeeks: 0,
    subsongSelects: 0, endOfStreamCount: 0, inputBytes: 90962
  });
  decoder.close();
});

test('protocol helpers keep the ring-buffer accounting in sync', async () => {
  const { ControlIndex, StreamState, freeFrames, resetRing, usedFrames } = await import('../dist/protocol.js');
  assert.equal(usedFrames(10, 4, 16), 6);
  assert.equal(usedFrames(1, 15, 16), 2);
  const control = new Int32Array(new SharedArrayBuffer(ControlIndex.underruns * 4 + 4));
  control[ControlIndex.write] = 10; control[ControlIndex.read] = 4; control[ControlIndex.state] = StreamState.Running;
  assert.equal(freeFrames(control, 16), 9);
  resetRing(control, 7);
  assert.equal(control[ControlIndex.write], 0);
  assert.equal(control[ControlIndex.read], 0);
  assert.equal(control[ControlIndex.state], StreamState.Priming);
  assert.equal(control[ControlIndex.generation], 7);
});

package com.orzgeeker.audiocore

import androidx.test.ext.junit.runners.AndroidJUnit4
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Assume.assumeTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File

/**
 * End-to-end JNI coverage for the published AAR: create → stream info → render →
 * stats → subsong metadata → file-backed create → destroy.
 *
 * Runs on an Android emulator/device (`:audio-core:connectedDebugAndroidTest`).
 * A missing `liborzaudio.so` for the test ABI skips instead of failing, so the
 * suite is also usable on a developer machine without the right slice.
 */
@RunWith(AndroidJUnit4::class)
class OrzAudioCoreInstrumentedTest {

    private val midi: ByteArray = byteArrayOf(
        0x4D, 0x54, 0x68, 0x64, 0, 0, 0, 6, 0, 0, 0, 1, 0, 96,
        0x4D, 0x54, 0x72, 0x6B, 0, 0, 0, 15,
        0, 0xC0.toByte(), 0,
        0, 0x90.toByte(), 60, 100,
        96, 0x80.toByte(), 60, 0,
        0, 0xFF.toByte(), 0x2F, 0,
    )

    @Before
    fun requireNativeLibrary() {
        assumeTrue("liborzaudio.so missing for this ABI", OrzAudioCore.isAvailable)
    }

    @Test
    fun buildInfoReportsAbi11AndFullProfile() {
        val info = OrzAudioCore.buildInfoObject
        assertNotNull(info)
        assertEquals("OrzAudioCore", info!!.sdk)
        assertEquals("1.6.0", info.version)
        assertEquals("1.1", info.abi)
        assertEquals("full", info.profile)
        assertTrue(info.cacheNamespace.startsWith("orzaudio-1.6.0-full-"))
        assertEquals(1, OrzAudioCore.abiVersionMajor)
        assertEquals(1, OrzAudioCore.abiVersionMinor)
        assertEquals(23, OrzAudioCore.nativeFormats.size)
    }

    @Test
    fun createRenderStatsAndClose() {
        val decoder = OrzAudioCore.createDecoder(midi, "mid")
        decoder.use {
            assertEquals("mid", it.info.formatID)
            assertTrue(it.info.sampleRate > 0)
            assertTrue(it.info.channels > 0)
            assertTrue(it.info.subsongCount >= 1)

            val pcm = FloatArray(512 * it.info.channels)
            val frames = it.renderF32(pcm, 512)
            assertTrue("expected decoded frames", frames > 0)
            assertTrue("expected non-silent PCM", pcm.any { sample -> kotlin.math.abs(sample) > 0.0001f })

            val stats = it.stats()
            assertNotNull(stats)
            assertEquals(1L, stats!!.renderCalls)
            assertEquals(frames.toLong(), stats.renderedFrames)
            assertEquals(midi.size.toLong(), stats.inputBytes)

            val subsong = it.subsongInfo(0)
            assertNotNull(subsong)
            assertTrue(subsong!!.isDefault)
            assertEquals(null, it.subsongInfo(it.info.subsongCount))
        }
    }

    @Test
    fun fileBackedCreateReadsTheSameStream() {
        val file = File.createTempFile("orz-aar-test", ".mid")
        file.writeBytes(midi)
        try {
            OrzAudioCore.createDecoderFromFile(file, format = null).use { decoder ->
                assertEquals("mid", decoder.info.formatID)
                val pcm = FloatArray(256 * decoder.info.channels)
                assertTrue(decoder.renderF32(pcm, 256) > 0)
            }
        } finally {
            file.delete()
        }
    }

    @Test
    fun formatsWithoutSeekReportTheCapabilityHonestly() {
        val decoder = OrzAudioCore.createDecoder(midi, "mid")
        decoder.use {
            assertTrue(!it.info.supportsSeek)
            assertTrue(!it.seekMs(1_000))
        }
    }
}

package com.orzgeeker.audiocore

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * JVM-side checks for the generated manifest and the capability math. Nothing
 * here touches JNI, so it runs on every build without an emulator.
 */
class DecoderManifestTest {

    @Test
    fun `full profile exposes the 23 manifest formats`() {
        assertEquals("full", DecoderManifest.PROFILE)
        assertEquals(23, DecoderManifest.formats.size)
        assertEquals(DecoderManifest.formats.size, DecoderManifest.supportedIds.size)
        assertEquals("1.6.0", DecoderManifest.SDK_VERSION)
        assertEquals("1.1", DecoderManifest.ABI_VERSION)
        assertTrue(DecoderManifest.CACHE_NAMESPACE.startsWith("orzaudio-1.6.0-full-"))
    }

    @Test
    fun `format groups come from the manifest`() {
        val groups = DecoderManifest.formats.map { it.group }.toSet()
        assertTrue(groups.all { it in setOf("modules", "retro", "synth", "standard", "other") })
        assertEquals("modules", DecoderManifest.formats.first { it.id == "xm" }.group)
        assertEquals("retro", DecoderManifest.formats.first { it.id == "nsf" }.group)
        assertEquals("synth", DecoderManifest.formats.first { it.id == "v2m" }.group)
    }

    @Test
    fun `capability bits mirror the manifest flags`() {
        // 1 << 2 = ORZ_CAP_SEEK, 1 << 3 = ORZ_CAP_SUBSONG,
        // 1 << 6 = ORZ_CAP_SEEK_FAST_FORWARD.
        val mod = DecoderManifest.formats.first { it.id == "mod" }
        assertTrue(mod.seek && mod.subsong && mod.fastForwardSeek)
        assertEquals((1 shl 2) or (1 shl 3) or (1 shl 6), mod.capabilities)

        val sid = DecoderManifest.formats.first { it.id == "sid" }
        assertEquals((1 shl 3), sid.capabilities)

        // D00 is the only AdPlug format whose player enumerates subsongs.
        val d00 = DecoderManifest.formats.first { it.id == "d00" }
        assertTrue(d00.subsong)
        assertEquals(1 shl 3, d00.capabilities)

        // AdPlug formats without subsong support and without seek stay at 0.
        val rad = DecoderManifest.formats.first { it.id == "rad" }
        assertEquals(0, rad.capabilities)
    }

    @Test
    fun `supports is case insensitive`() {
        assertTrue(DecoderManifest.supports("MOD"))
        assertTrue(DecoderManifest.supports("d00"))
        assertTrue(!DecoderManifest.supports("mp3"))
    }
}

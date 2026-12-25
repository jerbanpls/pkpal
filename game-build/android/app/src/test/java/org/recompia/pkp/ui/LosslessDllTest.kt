// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp.ui

import java.nio.ByteBuffer
import java.nio.ByteOrder
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test
import org.recompia.pkp.ui.LosslessDll.Kind

/** Made-up resource lists and a made-up library file; nothing here comes from a real Lossless.dll. */
class LosslessDllTest {
    private val v31 = (255..302).associateWith { Kind.DXBC }
    private val half = (304..351).associateWith { Kind.SPIRV }
    private val full = (353..400).associateWith { Kind.SPIRV }
    private val v40 = (401..432).associateWith { Kind.DXBC }

    private fun names(kinds: Map<Int, Kind>) = LosslessDll.summarise(kinds).names

    @Test
    fun setsAreFoundByWhatIsThere() {
        assertEquals(listOf("LSFG 4.0", "LSFG 3.1"), names(v31 + v40))
        assertEquals(listOf("LSFG 3.1"), names(v31 + half + full))
        assertEquals(listOf("LSFG 3.1"), names(v31))
        assertEquals(listOf("LSFG 3.1"), names(full))
        assertEquals(listOf("LSFG 4.0"), names(v40))
        assertEquals(listOf("LSFG 4.0", "LSFG 3.1"), names(v31 + v40 + (433 to Kind.DXBC) + (900 to Kind.OTHER)))
    }

    @Test
    fun anIncompleteSetDoesNotCount() {
        assertEquals(listOf("LSFG 3.1"), names(v31 + v40 - 432))
        assertEquals(listOf("LSFG 3.1"), names(v31 + v40 + (404 to Kind.OTHER)))
        assertEquals(emptyList<String>(), names(v31 - 260))
        assertEquals(emptyList<String>(), names(emptyMap()))
        val c = LosslessDll.summarise(v31 - 260)
        assertEquals("LSFG 4.0 (32/32), LSFG 3.1 (1/48)", c.missing)
        assertFalse(c.hasV40 || c.hasV31)
    }

    /** A library with one section of RCDATA resources: id to bytes. */
    private fun library(resources: Map<Int, ByteArray>): ByteArray {
        val n = resources.size
        val lists = 24 + 16 + n * 8
        val data = lists + n * (24 + 16)
        val out = ByteBuffer.allocate(0x400 + data + resources.values.sumOf { it.size }).order(ByteOrder.LITTLE_ENDIAN)
        out.putShort(0, 0x5A4D).putInt(0x3C, 0x80).putInt(0x80, 0x4550).putShort(0x86, 1).putShort(0x94, 240).putShort(0x98, 0x20B)
        out.putInt(0x98 + 108, 16).putInt(0x98 + 112 + 16, 0x1000).putInt(0x98 + 112 + 20, data)
        val section = 0x98 + 240
        val size = out.capacity() - 0x400
        out.putInt(section + 12, 0x1000).putInt(section + 16, size).putInt(section + 20, 0x400)
        val dir = 0x80000000.toInt()
        val b = 0x400
        out.putShort(b + 14, 1).putInt(b + 16, 10).putInt(b + 20, dir or 24)
        out.putShort(b + 24 + 14, n.toShort())
        var at = data
        resources.entries.forEachIndexed { i, (id, bytes) ->
            val list = lists + i * 40
            out.putInt(b + 40 + i * 8, id).putInt(b + 44 + i * 8, dir or list)
            out.putShort(b + list + 14, 1).putInt(b + list + 16, 1033).putInt(b + list + 20, list + 24)
            out.putInt(b + list + 24, 0x1000 + at).putInt(b + list + 28, bytes.size)
            bytes.copyInto(out.array(), b + at)
            at += bytes.size
        }
        return out.array()
    }

    private fun dxbc() = ByteBuffer.allocate(44).order(ByteOrder.LITTLE_ENDIAN).putInt(0, 0x43425844).putInt(24, 44).putInt(28, 1).putInt(32, 36).array()
    private fun spirv() = ByteBuffer.allocate(20).order(ByteOrder.LITTLE_ENDIAN).putInt(0, 0x07230203).array()

    @Test
    fun aLibraryIsRead() {
        val c = LosslessDll.inspect(library((255..302).associateWith { dxbc() } + (353..400).associateWith { spirv() } + (401..432).associateWith { dxbc() }))
        assertEquals(LosslessDll.Contents(0, 48, 0, 0), c)
        assertEquals(1, LosslessDll.inspect(library((401..432).associateWith { if (it == 410) spirv() else dxbc() })).v40)
    }

    @Test
    fun aDamagedFileIsRefusedNotFatal() {
        val whole = library((401..432).associateWith { dxbc() })
        assertThrows(LosslessDll.Damaged::class.java) { LosslessDll.inspect(ByteArray(0)) }
        assertThrows(LosslessDll.Damaged::class.java) { LosslessDll.inspect("not a library".toByteArray()) }
        val random = java.util.Random(1)
        var read = 0
        repeat(4000) { round ->
            val bytes = if (round % 2 == 0) whole.copyOf(random.nextInt(whole.size)) else whole.copyOf().also { b -> repeat(6) { b[random.nextInt(0x900)] = random.nextInt().toByte() } }
            try {
                LosslessDll.inspect(bytes)
                read++
            } catch (_: LosslessDll.Damaged) {
            }
        }
        assertTrue(read in 1 until 4000)
    }
}

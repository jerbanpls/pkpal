// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp.ui

import android.content.Context
import android.net.Uri
import org.recompia.pkp.Paths
import org.recompia.pkp.Profiles
import java.io.File
import java.io.InputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * The player's own Lossless.dll for frame generation ([upscale] lossless_dll in controls.ini, runtime/src/gfx/extras/framegen.h). The app
 * neither contains nor downloads it. The picked file is copied into app-private storage, which no backup takes along, and read only for
 * which shader sets it holds: by its resources' numbers and kinds, never by its version. The runtime reads it the same way
 * (runtime/src/gfx/extras/lossless_dll.cpp) and decides what runs.
 */
object LosslessDll {
    enum class Kind { NONE, DXBC, SPIRV, OTHER }

    /** How many shaders of each set are missing; 0: the set is complete. */
    data class Contents(val v40: Int, val v31Half: Int, val v31Full: Int, val v31Dxbc: Int) {
        val hasV40 get() = v40 == 0
        val hasV31 get() = v31Half == 0 || v31Full == 0 || v31Dxbc == 0
        val names get() = listOfNotNull("LSFG 4.0".takeIf { hasV40 }, "LSFG 3.1".takeIf { hasV31 })
        val missing get() = "LSFG 4.0 ($v40/$V40_COUNT), LSFG 3.1 (${minOf(v31Half, v31Full, v31Dxbc)}/$V31_COUNT)"
    }

    class Damaged : Exception()
    class NoSet(val missing: String) : Exception()

    private const val V31_FIRST = 255
    private const val V31_COUNT = 48
    private const val HALF = 49
    private const val FULL = 98
    private const val V40_FIRST = 401
    private const val V40_COUNT = 32
    private const val MAX_FILE = 128 shl 20
    private const val MAX_ENTRIES = 4096
    private const val RC_DATA = 10

    fun summarise(kinds: Map<Int, Kind>): Contents {
        fun missing(first: Int, count: Int, want: Kind) = (first until first + count).count { kinds[it] != want }
        return Contents(missing(V40_FIRST, V40_COUNT, Kind.DXBC), missing(V31_FIRST + HALF, V31_COUNT, Kind.SPIRV),
            missing(V31_FIRST + FULL, V31_COUNT, Kind.SPIRV), missing(V31_FIRST, V31_COUNT, Kind.DXBC))
    }

    /** Reads the resources of a Windows library. Every offset is checked; [Damaged] when it is not one or does not hold together. */
    fun inspect(bytes: ByteArray): Contents {
        val b = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
        fun has(at: Long, len: Long) = at >= 0 && len >= 0 && at <= bytes.size && len <= bytes.size - at
        fun u16(at: Long) = if (has(at, 2)) b.getShort(at.toInt()).toInt() and 0xffff else throw Damaged()
        fun u32(at: Long) = if (has(at, 4)) b.getInt(at.toInt()).toLong() and 0xffffffffL else throw Damaged()
        if (u16(0) != 0x5A4D) throw Damaged()
        val pe = u32(0x3C)
        if (u32(pe) != 0x4550L) throw Damaged()
        val sectionCount = u16(pe + 6)
        val opt = pe + 24
        val sections = opt + u16(pe + 20)
        val dirs = opt + when (u16(opt)) { 0x20B -> 112; 0x10B -> 96; else -> throw Damaged() }
        if (sectionCount > 96 || !has(sections, sectionCount * 40L) || dirs + 24 > sections || u32(dirs - 4) < 3) throw Damaged()
        /** The file offset of [len] bytes at a memory address of the library, or -1. */
        fun offset(rva: Long, len: Long): Long {
            for (i in 0 until sectionCount) {
                val s = sections + i * 40L
                val va = u32(s + 12)
                val size = u32(s + 16)
                if (rva < va || rva - va >= size || len > size - (rva - va)) continue
                val at = u32(s + 20) + (rva - va)
                return if (has(at, len)) at else -1
            }
            return -1
        }
        val rsrc = u32(dirs + 16)
        if (rsrc == 0L || u32(dirs + 20) < 16) return summarise(emptyMap())
        val base = offset(rsrc, 16)
        if (base < 0) throw Damaged()
        fun isDir(v: Long) = v and 0x80000000L != 0L
        /** The entries of one table as (number, target). */
        fun entries(dir: Long): List<Pair<Long, Long>> {
            val t = base + (dir and 0x7fffffffL)
            val n = u16(t + 12) + u16(t + 14)
            if (n > MAX_ENTRIES) throw Damaged()
            return (0 until n).map { u32(t + 16 + it * 8L) to u32(t + 20 + it * 8L) }
        }
        val kinds = HashMap<Int, Kind>()
        for ((type, names) in entries(0)) {
            if (type != RC_DATA.toLong() || !isDir(names)) continue
            for ((id, languages) in entries(names)) {
                if (id !in V31_FIRST until V40_FIRST + V40_COUNT || !isDir(languages)) continue
                val leaf = entries(languages).firstOrNull()?.second ?: continue
                if (isDir(leaf)) continue
                val size = u32(base + leaf + 4)
                val at = offset(u32(base + leaf), size)
                kinds[id.toInt()] = when {
                    at < 0 -> Kind.OTHER
                    size == 0L -> Kind.NONE
                    size >= 32 && u32(at) == 0x43425844L && u32(at + 24) in 32..size -> Kind.DXBC   // "DXBC", whole
                    size >= 20 && size % 4 == 0L && u32(at) == 0x07230203L -> Kind.SPIRV
                    else -> Kind.OTHER
                }
            }
        }
        return summarise(kinds)
    }

    private fun slot(ctx: Context) = File(ctx.noBackupFilesDir, "lossless/Lossless.dll")

    /** What the chosen file holds, or null when none is chosen (or it is gone). */
    fun current(ctx: Context): Contents? =
        slot(ctx).takeIf { it.isFile }?.let { f -> runCatching { inspect(f.readBytes()) }.getOrNull() }

    fun install(ctx: Context, uri: Uri): Contents {
        val bytes = (ctx.contentResolver.openInputStream(uri) ?: throw java.io.IOException()).use { readAll(it) }
        val c = inspect(bytes)
        if (c.names.isEmpty()) throw NoSet(c.missing)
        val dst = slot(ctx)
        dst.parentFile!!.mkdirs()
        val tmp = File(dst.path + ".tmp")
        try {
            tmp.writeBytes(bytes)
            if (!tmp.renameTo(dst)) throw java.io.IOException()
        } finally {
            tmp.delete()
        }
        Profiles.playerSettings(ctx).writeKey(Paths.dataRoot, "controls", "upscale", "lossless_dll", dst.absolutePath)
        return c
    }

    /** Deletes the copy and turns frame generation off. */
    fun remove(ctx: Context) {
        val ps = Profiles.playerSettings(ctx)
        ps.writeKey(Paths.dataRoot, "controls", "upscale", "frame_generation", "off")
        ps.writeKey(Paths.dataRoot, "controls", "upscale", "lossless_dll", "")
        slot(ctx).parentFile!!.deleteRecursively()
    }

    private fun readAll(i: InputStream): ByteArray {
        val out = java.io.ByteArrayOutputStream()
        val buf = ByteArray(1 shl 16)
        while (true) {
            val n = i.read(buf)
            if (n < 0) return out.toByteArray()
            if (out.size() + n > MAX_FILE) throw Damaged()
            out.write(buf, 0, n)
        }
    }
}

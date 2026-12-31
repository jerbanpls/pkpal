// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
package org.recompia.pkp

import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.zip.DataFormatException
import java.util.zip.Inflater

/**
 * Whether a save that is about to take the present one's place is whole; the rule is the PC launcher's (launcher/app/src/players/check.rs).
 * Only a damaged or half-copied one is refused: what a newer version of the game or a mod wrote is taken as it is.
 */
object SaveCheck {
    /** The files with the game's progress start with this, then the version of their layout; at [END_AT] is where the compressed data ends. */
    private const val MAGIC = 0x31227687L
    private const val VERSION_AT = 4
    private const val END_AT = 0x10
    private const val COMMON = "CMNDAT.BIN"
    /** Where the compressed data starts (runtime/games/pkp/core/pkp_save_uuid.cpp). */
    private const val COMMON_START = 0x130
    private const val TOWN_START = 0x124
    private val COMMON_VERSIONS = setOf(0x2000046L, 0x20000b1L, 0x200017dL, 0x2000258L)
    private val TOWN_VERSIONS = setOf(0x300004bL, 0x300004cL, 0x300004dL, 0x300004eL, 0x30000baL, 0x300018bL, 0x300025dL)
    /** The system file is as long as this at least: it holds the player's id at 0x61. */
    private const val SYSTEM = "S00/SYDAT.BIN"
    private const val SYSTEM_BYTES = 0x71L

    /**
     * The first damaged file of the player's save in [save], null when it is whole. `B00` is the game's own copy of `G00`: a file that is
     * whole in one of them is enough. A file that is not there is no error. [note] gets what the log should hold.
     */
    fun damaged(save: File, note: (String) -> Unit): String? {
        val names = listOf("G00", "B00").flatMap { File(save, it).list().orEmpty().toList() }
            .filter { it == COMMON || (it.startsWith("STGDAT") && it.endsWith(".BIN")) }.toSortedSet()
        for (name in names) {
            val game = look(save, "G00/$name", note)
            val copy = look(save, "B00/$name", note)
            if (game != true && copy != true) return if (game == false) "G00/$name" else "B00/$name"
            if (game == false || copy == false) note("import: $name is taken, its other copy is whole")
        }
        return SYSTEM.takeIf { File(save, it).isFile && File(save, it).length() < SYSTEM_BYTES }
    }

    /** Null: the file is not there. */
    private fun look(save: File, path: String, note: (String) -> Unit): Boolean? {
        val data = File(save, path).takeIf { it.isFile }?.readBytes() ?: return null
        val own = path.endsWith(COMMON)
        val wrong = if (own) common(data) else town(data)
        val known = if (own) COMMON_VERSIONS else TOWN_VERSIONS
        val version = word(data, VERSION_AT)
        if (wrong != null) note("import: $path is damaged: $wrong")
        else if (version !in known) note("import: $path has version 0x%08x, unknown here; taken as it is".format(version))
        return wrong == null
    }

    /** What is wrong with the player's own file. */
    private fun common(data: ByteArray): String? {
        val end = word(data, END_AT)
        return when {
            data.size < COMMON_START || word(data, 0) != MAGIC -> "it does not start as a save does"
            end <= COMMON_START || end > data.size -> "it ends too early"
            !unpacks(data, COMMON_START, end.toInt()) -> "its data does not unpack"
            else -> null
        }
    }

    /** The same for a town's file. Its length only: its data is not unpacked here. */
    private fun town(data: ByteArray): String? =
        "it ends too early".takeIf { data.size < TOWN_START || (word(data, 0) == MAGIC && word(data, END_AT) > data.size) }

    private fun word(data: ByteArray, at: Int): Long =
        if (data.size < at + 4) 0 else ByteBuffer.wrap(data).order(ByteOrder.LITTLE_ENDIAN).getInt(at).toLong() and 0xFFFFFFFFL

    /** Whether [data] holds one zlib stream to its end; what it unpacks to is dropped. */
    private fun unpacks(data: ByteArray, start: Int, end: Int): Boolean {
        val zlib = Inflater()
        try {
            zlib.setInput(data, start, end - start)
            val out = ByteArray(1 shl 16)
            while (!zlib.finished()) if (zlib.inflate(out) == 0 && !zlib.finished()) return false
            return true
        } catch (_: DataFormatException) {
            return false
        } finally { zlib.end() }
    }
}

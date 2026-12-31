// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
package org.recompia.pkp

import java.io.File
import java.io.IOException
import java.nio.channels.FileChannel
import java.nio.file.StandardOpenOption

/**
 * What the app may take away or replace in the save folder [dir]. PKPal's own `save/` is the game's as a whole ([ours]). A folder the
 * player chose in pkp.ini (`[fs] save_dir`) may hold other files too: there only the saves themselves are touched, the players' saves
 * with what belongs to them (`account/<32 hex digits>`, `.meta`, `.commit`, ...) and the device's save.
 */
class SaveFolder(val dir: File, val ours: Boolean) {
    /** The paths in [folder], a save folder like this one, that are the game's. */
    fun entries(folder: File = dir): List<String> {
        val top = folder.list().orEmpty().sorted()
        if (ours) return top
        val saves = File(folder, "account").list().orEmpty().filter { SAVE.matches(it) }.sorted()
        return saves.map { "account/$it" } + top.filter { it == "device" || it == "device.meta" }
    }

    fun size(): Long = entries().sumOf { e -> File(dir, e).walkTopDown().filter { it.isFile }.sumOf { it.length() } }

    fun delete() {
        for (e in entries()) if (!File(dir, e).deleteRecursively()) throw IOException("cannot delete ${File(dir, e)}")
        dir.mkdirs()
    }

    /** The game was cut off after it had decided on a save: that player's folder is part old, part new until the game's next start. */
    fun unfinished(): Boolean = File(dir, "account").list().orEmpty().any { SAVE.matches(it) && it.endsWith(".commit") }

    /** Puts a file or folder on the disk. A drive that cannot do that for a folder is no error. */
    private fun flush(f: File) {
        val folder = f.isDirectory
        try {
            FileChannel.open(f.toPath(), if (folder) StandardOpenOption.READ else StandardOpenOption.WRITE).use { it.force(true) }
        } catch (e: IOException) {
            if (!folder) throw e
        }
    }

    /**
     * Puts [content] in place, once all of it is on the disk; what was there goes to [backup]. All three are on one drive. When it fails,
     * the old save is back.
     */
    fun replace(content: File, backup: File) {
        content.walkBottomUp().forEach(::flush)
        if (ours) {
            if (dir.exists() && !dir.renameTo(backup)) throw IOException("cannot move $dir to $backup")
            if (!content.renameTo(dir)) { backup.renameTo(dir); throw IOException("cannot move the imported save into place") }
            return
        }
        val done = mutableListOf<Pair<File, File>>()
        fun move(entries: List<String>, from: File, to: File) {
            for (e in entries) {
                val (a, b) = File(from, e) to File(to, e)
                b.parentFile?.mkdirs()
                if (!a.renameTo(b)) throw IOException("cannot move $a to $b")
                done += a to b
            }
        }
        try {
            move(entries(), dir, backup)
            move(entries(content), content, dir)
        } catch (e: IOException) {
            for ((a, b) in done.asReversed()) b.renameTo(a)
            throw e
        }
    }

    companion object {
        private val SAVE = Regex("""[0-9a-fA-F]{32}(\..*)?""")

        /** The one the game plays from. */
        fun current(): SaveFolder = Paths.saveDir.let { SaveFolder(it, it.absoluteFile.normalize() == File(Paths.dataRoot, "save").absoluteFile.normalize()) }
    }
}

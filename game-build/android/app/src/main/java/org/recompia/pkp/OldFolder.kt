// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp

import org.recompia.pkp.ui.Ini
import java.io.File
import java.io.IOException

/**
 * The first start next to a Recompia install: `/sdcard/Recompia` is there and `/sdcard/PKPal` is not. The player is asked once what
 * to do with it (ui/OldFolderPage.kt); until then nothing creates PKPal's folder ([Storage.ensureLayout]), so the question is
 * [pending] exactly as long as the folder is missing, and nothing touches the old folder. Plain files in and out, so it is checked
 * off a phone (OldFolderTest).
 *
 * - [copySave]: the save and its players are copied; the old folder is only read.
 * - [move]: the old folder is renamed, then [finishMove] sets the paths inside pkp.ini right.
 * - [startFresh]: an empty folder.
 */
object OldFolder {
    /** The old app's private storage: a path into it (a GPU driver, the heap file's folder) cannot be opened by this app. */
    private val PRIVATE = Regex("""^/data/(user/\d+|data)/org\.recompia\.pkp(/.*)?$""")
    /** What the pkp.ini of a copied save keeps: whose save folder is played (Profiles.defaultProfile). */
    private val IDENTITY = listOf("account" to "uid", "account" to "nickname", "net" to "uid")

    fun pending(old: File, new: File): Boolean = !new.exists() && old.isDirectory

    /** The save folder the old install played from: pkp.ini [fs] save_dir (relative to the install), else save/. */
    fun saveOf(old: File): File {
        val set = Ini.load(File(old, "pkp.ini")).get("fs", "save_dir").orEmpty().trim().ifEmpty { "save" }
        return File(set).let { if (it.isAbsolute) it else File(old, set) }
    }

    /**
     * Copies the save, the player profiles and the played account's identity into a new [new]. Built beside it under another name and
     * renamed at the end, so a copy that stops half way leaves [new] missing and the question is asked again.
     */
    fun copySave(old: File, new: File) {
        val tmp = File(new.parentFile, new.name + "-copy.tmp")
        if (tmp.exists() && !tmp.deleteRecursively()) throw IOException("cannot clear $tmp")
        try {
            if (!tmp.mkdirs()) throw IOException("cannot create $tmp")
            val from = Ini.load(File(old, "pkp.ini"))
            if (from.unreadable) throw IOException("cannot read ${File(old, "pkp.ini")}")
            val save = saveOf(old)
            if (save.isDirectory) copyTree(save, File(tmp, "save"))
            val profiles = File(old, Profiles.DIR)
            if (profiles.isDirectory) copyTree(profiles, File(tmp, Profiles.DIR))
            File(old, Profiles.FILE).takeIf { it.isFile }?.copyTo(File(tmp, Profiles.FILE))
            val ini = Ini.empty()
            for ((s, k) in IDENTITY) from.get(s, k)?.trim()?.ifEmpty { null }?.let { ini.set(s, k, it) }
            ini.save(File(tmp, "pkp.ini"))
            if (!tmp.renameTo(new)) throw IOException("cannot rename $tmp to $new")
        } finally { if (tmp.exists()) tmp.deleteRecursively() }
    }

    /** kotlin's copyRecursively, but every file's size is compared and its time kept: a save is never copied short in silence. */
    private fun copyTree(from: File, to: File) {
        for (f in from.walkTopDown().onFail { _, e -> throw e }) {
            val out = File(to, f.relativeTo(from).path)
            if (f.isDirectory) { if (!out.isDirectory && !out.mkdirs()) throw IOException("cannot create $out"); continue }
            f.copyTo(out)
            if (out.length() != f.length()) throw IOException("$out is short: ${out.length()} of ${f.length()} bytes")
            out.setLastModified(f.lastModified())
        }
    }

    /** Renames the old folder. Nothing is copied, so there is no half way: it either has the new name or is untouched. */
    fun move(old: File, new: File) {
        if (new.exists() || !old.renameTo(new)) throw IOException("cannot rename $old to $new")
        finishMove(old, new)
    }

    /**
     * The files of a moved folder that name the old place: pkp.ini (values under [old] now name [new]; values in the old app's
     * private storage are removed, so the defaults apply) and the record of a .nup file read in place. Safe to run again: the
     * caller does when the app was closed between the rename and this.
     */
    fun finishMove(old: File, new: File) {
        val iniFile = File(new, "pkp.ini")
        val ini = Ini.loadForEdit(iniFile) ?: throw IOException("cannot read $iniFile")
        if (iniFile.isFile && ini.rewrite { v -> if (PRIVATE.matches(v)) null else moved(v, old, new) }) ini.save(iniFile)
        val nup = File(new, "dump/.nup_in_place")   // NupInPlace: the package's path, then its stamp
        if (nup.isFile) {
            val lines = nup.readText().split("\n")
            val path = moved(lines[0].trim(), old, new)
            if (path != lines[0].trim()) nup.writeText((listOf(path) + lines.drop(1)).joinToString("\n"))
        }
    }

    fun startFresh(new: File) { if (!new.isDirectory && !new.mkdirs()) throw IOException("cannot create $new") }

    /** [value] with [old] at its start replaced by [new]; both spellings of the storage (/sdcard, /storage/emulated/0), any letter case. */
    fun moved(value: String, old: File, new: File): String {
        val roots = listOf(old.path) + listOf("/sdcard/", "/storage/emulated/0/", "/storage/self/primary/").map { it + old.name }
        for (r in roots) {
            if (!value.startsWith(r, ignoreCase = true)) continue
            val rest = value.substring(r.length)
            if (rest.isEmpty() || rest[0] == '/') return new.path + rest
        }
        return value
    }
}

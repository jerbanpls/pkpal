// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp.build

import android.net.Uri
import android.os.ParcelFileDescriptor
import org.recompia.pkp.Storage
import java.io.File
import java.io.FileInputStream

/**
 * A .nup read in place: only what the game cannot read from the package is unpacked (exefs, the compressed romfs files, the
 * add-ons), and the game and the shader setup read its stored romfs files straight from it (pkp.ini
 * [fs] romfs_base = the .nup; the runtime's RomFS layering, runtime/docs/CONFIG.md). So the package must stay where it is.
 *
 * [RECORD] in the unpack folder says which package is read that way: its path, then its [Nup.stamp]. [NupUnpack] decides it
 * ([path]), keeps the record through its clearing and writes it ([record]); DumpScanner reads it back ([readBack]) to complete the
 * romfs from the package and to say when the package is gone or replaced.
 */
object NupInPlace {
    private const val RECORD = ".nup_in_place"

    /** The package read in place, checked: [files] the stored romfs files the game reads from it (path -> size), null when it is
     *  gone ([changed] false) or another or a damaged file is there ([changed] true). */
    class Read(val path: String, val files: Map<String, Long>?, val changed: Boolean)

    fun recordFile(dump: File) = File(dump, RECORD)

    /**
     * The package as a path the game can read [program] of [nup] from while it plays, or null (unpacked whole):
     * - no all-files access, or the picker's file has no plain path (a cloud file, a media store id). Tried: the file the uri names
     *   ([Copier.fileOf]: a file Uri, the storage providers' document ids), then the file the open descriptor points at; a path counts only when it is
     *   the same file: readable, a .nup, and of the descriptor's size;
     * - the game would serve another romfs from it: it reads the newest program's own (runtime nup::open), with no base merged in.
     */
    fun path(uri: Uri, fd: ParcelFileDescriptor, size: Long, nup: Nup, program: Nup.Program, log: (String) -> Unit): File? {
        if (!Storage.hasAllFilesAccess()) return null.also { log("nup: no all-files access: unpacked whole") }
        if (program !== nup.programs.first() || program.merged)
            return null.also { log("nup: unpacked whole: the game would read another program's romfs from the package") }
        val tried = listOfNotNull(
            Copier.fileOf(uri),
            runCatching { File(android.system.Os.readlink("/proc/self/fd/${fd.fd}")) }.getOrNull(),
        )
        val f = tried.firstOrNull { it.isFile && it.canRead() && it.length() == size && Nup.isNup(it) }
        log(if (f != null) "nup: read in place from $f" else "nup: no plain path to the package (tried ${tried.joinToString()}): unpacked whole")
        return f
    }

    /** The romfs files to unpack: all of them, or in place only the compressed ones. */
    fun toUnpack(program: Nup.Program, inPlace: Boolean) = if (inPlace) program.romfs.filter { it.zstd } else program.romfs

    /** Bytes of [program]'s romfs the game reads from the package when it is read in place. */
    fun storedBytes(program: Nup.Program) = program.romfs.filter { !it.zstd }.sumOf { it.size }

    /** Records the package read in place in [dump], or removes the record (unpacked whole). */
    fun record(dump: File, nup: Nup, path: File?) {
        if (path == null) recordFile(dump).delete() else recordFile(dump).writeText(path.path + "\n" + nup.stamp + "\n")
    }

    /** [dump] holds the files unpacked to read [nup] in place (the record names this same package). */
    fun recorded(dump: File, nup: Nup) = runCatching { recordFile(dump).readLines().getOrNull(1)?.trim() == nup.stamp }.getOrDefault(false)

    /** The package [dump] reads in place, checked against the record; null when it reads none. */
    fun readBack(dump: File): Read? {
        val l = runCatching { recordFile(dump).readLines() }.getOrNull() ?: return null
        val path = l.getOrNull(0)?.trim()?.takeIf { it.isNotEmpty() } ?: return null
        val f = File(path)
        val pkg = runCatching { FileInputStream(f).channel.use { Nup.read(it) } }.getOrNull()
        if (pkg == null || pkg.stamp != l.getOrNull(1)?.trim() || pkg.programs.isEmpty()) return Read(path, null, f.exists())
        return Read(path, pkg.programs.first().romfs.filter { !it.zstd }.associate { it.path to it.size }, false)
    }
}

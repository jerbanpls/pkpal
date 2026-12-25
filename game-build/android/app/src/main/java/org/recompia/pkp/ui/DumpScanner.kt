// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp.ui

import org.recompia.pkp.build.NupInPlace
import java.io.File
import java.io.RandomAccessFile

/**
 * Validates a decrypted game dump folder. Read-only. A port of the PC launcher's launcher/app/src/files/dump.rs, so the phone
 * accepts the same layouts: `<dump>/base/{exefs,romfs}` and `<dump>/updates/<version>/{exefs,romfs}` (the highest valid update
 * wins, else the base), a folder holding `exefs/` and `romfs/` directly, or `exefs/` itself. An update dumped without the base
 * game's files is completed from `base/romfs` (`romfs_base`). The exefs hash check stays with the build script.
 * Texts are not here: the UI turns [Check] and [Problem] into string resources.
 */
object DumpScanner {
    val EXEFS_FILES = listOf("main", "sdk", "subsdk0", "rtld", "main.npdm")
    private val NSO_FILES = listOf("main", "sdk", "subsdk0", "rtld")
    /** The start of the older game builds' main build ids: 2.0.1a, and one before it. */
    private val OLDER_MAIN_BUILDS = listOf("76a489f3bd3642fa5e18bd83d32c98ba", "816c5358e8178d802fcec4a7ce5a741a")
    /** Whether a main build id is one of an older game version, which is recognised only to say what to do (a .nup too, NupUnpack). */
    fun isOlder(mainBuildId: String?): Boolean = OLDER_MAIN_BUILDS.any { mainBuildId?.startsWith(it) == true }
    private val ROMFS_MARKER = listOf("motor_asset_re", "KIDS_PLATFORM_OUNCE")

    /** One game build of dump_hashes.json "builds". */
    data class Build(val id: String, val mainBuildId: String, val versionText: String, val romfsFiles: Long, val romfsBytes: Long)

    /** What this release supports (dump_hashes.json), the main build (the version to dump) first; no builds skips every version check, as in a launcher dev checkout. */
    data class Supported(val builds: List<Build>) {
        val versionsText: String get() = builds.joinToString(" or ") { it.versionText }
    }

    enum class CheckKind { FILE, ROMFS_DIR, ROMFS_NOT_EMPTY, ROMFS_GAME_DATA, ROMFS_COMPLETE, ROMFS_COMPLETED_FROM, TEXT_MODE, VERSION, OLDER }

    /** [arg]: a file name, a path, or the numbers of an incomplete romfs ("22 of 36 files, 1.20 of 7.25 GB"). */
    data class Check(val kind: CheckKind, val ok: Boolean, val arg: String = "")

    data class Candidate(
        val kind: String, // base, update, folder
        val version: String,
        val path: String,
        val exefs: String,
        val romfs: String,
        val romfsBase: String,
        val romfsFiles: Long,
        val romfsBytes: Long,
        val exefsBytes: Long,
        /** The supported build (Build.id) this exefs is, by its main's build id; null when it is none of them. */
        val build: String?,
        /** romfs files of the supported version that are absent or shorter here (relative paths), when the romfs is incomplete. */
        val romfsMissing: List<String>,
        val ok: Boolean,
        val checks: List<Check>,
    )

    sealed interface Problem {
        data object NoneChosen : Problem
        data object NotFound : Problem
        data object NoLayout : Problem
        data class Incomplete(val romfs: String, val files: Long, val needFiles: Long, val gb: String, val needGb: String, val missing: List<String>) : Problem
        /** [files]: the damaged files with the bytes they lack. */
        data class TextMode(val files: List<String>) : Problem
        data class Older(val version: String) : Problem
        data class BaseOnly(val version: String) : Problem
        data class Different(val versionText: String) : Problem
        /** [missing]: the failed checks, "<folder>: <check>". */
        data class RomfsBad(val missing: List<String>) : Problem
        data class NothingUsable(val missing: List<String>) : Problem
        /** The .nup the game reads its stored files from (a .nup read in place) is gone from [path], or ([changed]) another or a
         *  damaged file is there. */
        data class NupGone(val path: String, val changed: Boolean) : Problem
    }

    data class Report(
        val path: String,
        val exists: Boolean,
        val problems: List<Problem>,
        val candidates: List<Candidate>,
        val chosen: Candidate?,
        val aocDir: String,
        val aoc: List<String>,
        /** No game files are left (the folder is gone, or its exefs/ romfs/ base/ updates/ are missing or empty): a remembered
         *  folder that was deleted or whose card was removed, which the UI treats as a fresh start rather than as a broken dump. */
        val empty: Boolean = false,
        /** The .nup the game reads the stored romfs files from (a .nup read in place, NupInPlace), and their bytes; "" and 0 without one. */
        val nup: String = "",
        val nupBytes: Long = 0,
    )

    /** A layer under a romfs that completes it: a base game's romfs folder, or a .nup's stored files. [files]: path -> size. */
    private class Base(val path: String, val files: () -> Map<String, Long>)

    private fun folderBase(f: File?) = f?.takeIf { it.isDirectory }?.let { Base(it.path) { romfsFiles(it) } }

    private fun gb(b: Long) = String.format(java.util.Locale.ROOT, "%.2f", b / 1e9)

    private fun romfsFiles(root: File): MutableMap<String, Long> {
        val out = sortedMapOf<String, Long>()
        fun walk(dir: File, prefix: String, depth: Int) {
            for (e in dir.listFiles() ?: return) {
                if (e.isDirectory && depth < 32) walk(e, "$prefix${e.name}/", depth + 1)
                else if (e.isFile) out["$prefix${e.name}"] = e.length()
            }
        }
        walk(root, "", 0)
        return out
    }

    fun mainBuildId(main: File): String? = runCatching {
        RandomAccessFile(main, "r").use { f -> ByteArray(MAIN_HEADER).also { f.readFully(it) } }
    }.getOrNull()?.let(::mainBuildId)

    /** The bytes of main's NSO header that hold its build id. */
    const val MAIN_HEADER = 0x54

    /** The build id from the first [MAIN_HEADER] bytes of main (a .nup's main is read this way before it is unpacked). */
    fun mainBuildId(h: ByteArray): String? =
        if (h.size < MAIN_HEADER || String(h, 0, 4, Charsets.ISO_8859_1) != "NSO0") null
        else h.copyOfRange(0x40, MAIN_HEADER).joinToString("") { "%02x".format(it) }

    /** The bytes the program file [p] lacks (an FTP copy in text mode drops some), 0 when it is complete; null when it is no such file or cannot be read. */
    private fun nsoShort(p: File): Long? = runCatching {
        val h = java.nio.ByteBuffer.allocate(NSO_HEADER).order(java.nio.ByteOrder.LITTLE_ENDIAN)
        RandomAccessFile(p, "r").use { f ->
            f.readFully(h.array())
            fun u32(at: Int) = h.getInt(at).toLong() and 0xFFFFFFFFL
            if (String(h.array(), 0, 4, Charsets.ISO_8859_1) != "NSO0") return null
            // the three parts (code, constants, data): a compressed one takes its packed size
            val end = (0..2).maxOf { i ->
                val part = 0x10 + i * 0x10
                u32(part) + if (h.getInt(0x0C) shr i and 1 != 0) u32(0x60 + i * 4) else u32(part + 8)
            }
            (end - f.length()).coerceAtLeast(0)
        }
    }.getOrNull()

    /** The part of an NSO header [nsoShort] needs. */
    private const val NSO_HEADER = 0x70

    private fun hasEntries(p: File) = (p.list()?.isNotEmpty()) == true

    /**
     * [base]: completes a romfs that lacks files. [nup]: the package this dump is read from in place; its stored files are part of the
     * romfs itself, so every romfs check counts them, and the local folder may well be empty (a .nup with no compressed romfs file).
     */
    private fun checkCandidate(kind: String, version: String, dir: File, want: Supported, base: Base?, nup: Base? = null): Candidate {
        val exefs = File(dir, "exefs")
        val romfs = File(dir, "romfs")
        val checks = mutableListOf<Check>()
        var romfsBase = ""
        var nFiles = 0L
        var nBytes = 0L
        var missing = emptyList<String>()
        // the build this exefs is, when supported: its romfs is held to that build's size (an unknown build to the main one's)
        val got = if (File(exefs, "main").isFile) mainBuildId(File(exefs, "main")) else null
        val matched = want.builds.firstOrNull { it.mainBuildId == got }
        val build = matched ?: want.builds.firstOrNull()
        for (f in EXEFS_FILES) checks += Check(CheckKind.FILE, File(exefs, f).isFile, "exefs/$f")
        checks += Check(CheckKind.ROMFS_DIR, romfs.isDirectory)
        if (romfs.isDirectory) {
            val files = romfsFiles(romfs)
            val stored = nup?.files().orEmpty()
            for ((rel, size) in stored) files.putIfAbsent(rel, size)   // an unpacked file goes first, as in the game
            if (nup != null) romfsBase = nup.path
            val filled = hasEntries(romfs) || stored.isNotEmpty()
            checks += Check(CheckKind.ROMFS_NOT_EMPTY, filled)
            if (filled) checks += Check(CheckKind.ROMFS_GAME_DATA, hasEntries(ROMFS_MARKER.fold(romfs) { a, b -> File(a, b) }) ||
                stored.keys.any { it.startsWith(ROMFS_MARKER.joinToString("/", postfix = "/")) })
            nFiles = files.size.toLong(); nBytes = files.values.sum()
            if (build != null) {
                val complete = { f: Long, b: Long -> f >= build.romfsFiles && b >= build.romfsBytes }
                var ok = complete(nFiles, nBytes)
                if (!ok && base != null) {
                    for ((rel, size) in base.files()) files.putIfAbsent(rel, size)
                    val f = files.size.toLong(); val b = files.values.sum()
                    if (complete(f, b)) {
                        ok = true
                        romfsBase = base.path
                        nFiles = f; nBytes = b
                    }
                }
                if (ok && romfsBase.isNotEmpty()) checks += Check(CheckKind.ROMFS_COMPLETED_FROM, true, romfsBase)
                // only the totals of dump_hashes.json are known; what can be named is the player's own empty files (a copy that stopped)
                if (!ok) missing = files.filterValues { it == 0L }.keys.sorted()
                checks += Check(CheckKind.ROMFS_COMPLETE, ok,
                    if (ok) "" else "$nFiles / ${build.romfsFiles}, ${gb(nBytes)} / ${gb(build.romfsBytes)} GB")
            }
        }
        for (f in NSO_FILES) {
            val short = nsoShort(File(exefs, f))
            if (short != null && short > 0) checks += Check(CheckKind.TEXT_MODE, false, "exefs/$f ($short)")
        }
        if (want.builds.isNotEmpty() && File(exefs, "main").isFile) {
            val ok = matched != null
            checks += Check(CheckKind.VERSION, ok, want.versionsText)
            if (!ok && isOlder(got)) checks += Check(CheckKind.OLDER, false)
        }
        val exefsBytes = EXEFS_FILES.sumOf { File(exefs, it).length() }
        return Candidate(kind, version, dir.path, exefs.path, romfs.path, romfsBase, nFiles, nBytes, exefsBytes, matched?.id, missing, checks.all { it.ok }, checks)
    }

    private val versionOrder = Comparator<String> { a, b ->
        val x = a.toLongOrNull(); val y = b.toLongOrNull()
        when {
            x != null && y != null -> y.compareTo(x)
            x != null -> -1
            y != null -> 1
            else -> b.compareTo(a)
        }
    }

    /** Item names for the "missing or incomplete" list: only file and folder names, which need no translation. */
    private fun checkLabel(k: Check) = when (k.kind) {
        CheckKind.FILE -> k.arg
        CheckKind.ROMFS_DIR, CheckKind.ROMFS_NOT_EMPTY -> "romfs/"
        CheckKind.ROMFS_GAME_DATA -> "romfs/" + ROMFS_MARKER.joinToString("/") + "/"
        CheckKind.ROMFS_COMPLETE -> "romfs/ (${k.arg})"
        else -> k.arg
    }

    /** The add-on ids in an add-on folder (aoc/<16 hex digits>/romfs), upper case, sorted. */
    fun addOns(aocRoot: File): List<String> = aocRoot.listFiles()?.map { it.name }
        ?.filter { n -> n.length == 16 && n.all { it.isDigit() || it.lowercaseChar() in 'a'..'f' } && File(File(aocRoot, n), "romfs").isDirectory }
        ?.map { it.uppercase() }?.sorted().orEmpty()

    fun scan(path: String, want: Supported): Report {
        val root = File(path.trim())
        val exists = root.isDirectory
        fun bad(p: Problem) = Report(root.path, exists, listOf(p), emptyList(), null, "", emptyList(), p == Problem.NotFound)
        if (path.isBlank()) return bad(Problem.NoneChosen)
        if (!exists) return bad(Problem.NotFound)
        val base = File(root, "base")
        val updates = File(root, "updates")
        val direct = when {
            File(root, "exefs").isDirectory -> root
            File(root, "main").isFile && File(root, "main.npdm").isFile -> root.parentFile?.takeIf { File(it, "romfs").isDirectory }
            else -> null
        }
        if (!base.isDirectory && !updates.isDirectory && direct == null) return bad(Problem.NoLayout)

        // a .nup read in place into this folder: the package must still be there and be the same one
        val read = NupInPlace.readBack(root)
        val stored = read?.files
        val nupBase = if (read != null && stored != null) Base(read.path) { stored } else null

        val candidates = mutableListOf<Candidate>()
        if (direct != null) {
            val up = direct.parentFile?.takeIf { it.name.equals("updates", ignoreCase = true) }
            val nup = nupBase.takeIf { direct == root }
            candidates += checkCandidate("folder", "", direct, want,
                if (nup == null) folderBase(up?.parentFile?.let { File(File(it, "base"), "romfs") }) else null, nup)
        }
        if (updates.isDirectory) {
            val versions = updates.listFiles()?.filter { it.isDirectory }?.map { it.name }?.sortedWith(versionOrder).orEmpty()
            for (v in versions) candidates += checkCandidate("update", v, File(updates, v), want, folderBase(File(base, "romfs")))
        }
        if (base.isDirectory) candidates += checkCandidate("base", "", base, want, null)
        val chosen = candidates.firstOrNull { it.ok }

        val aocRoot = File(root, "aoc")
        val aoc = addOns(aocRoot)

        val problems = mutableListOf<Problem>()
        // without its package the folder holds only the compressed files: that, not their count, is what the player has to fix
        if (chosen == null && read != null && stored == null) problems += Problem.NupGone(read.path, read.changed)
        if (chosen == null && problems.isEmpty()) {
            fun failed(k: CheckKind) = candidates.any { c -> c.checks.any { it.kind == k && !it.ok } }
            fun bad(c: Candidate, k: CheckKind) = c.checks.any { it.kind == k && !it.ok }
            val incomplete = candidates.firstOrNull {
                bad(it, CheckKind.ROMFS_COMPLETE) && !bad(it, CheckKind.VERSION) && !bad(it, CheckKind.TEXT_MODE)
            }
            val version = want.builds.firstOrNull()?.versionText?.substringBefore(' ') ?: ""   // the main build is the one to update to
            // the size the candidate's own build needs (its version check passed, so its main is one of the supported builds)
            fun needOf(c: Candidate): Build? = want.builds.firstOrNull { it.id == c.build } ?: want.builds.firstOrNull()
            fun rel(c: Candidate) = c.path.removePrefix(root.path).trimStart('/').ifEmpty { root.name }
            val failedChecks = candidates.flatMap { c -> c.checks.filter { !it.ok && it.kind != CheckKind.VERSION && it.kind != CheckKind.OLDER }.map { k -> "${rel(c)}/${checkLabel(k)}" } }
            val p: Problem = when {
                incomplete != null && needOf(incomplete) != null -> needOf(incomplete)!!.let { n ->
                    Problem.Incomplete(incomplete.romfs, incomplete.romfsFiles, n.romfsFiles, gb(incomplete.romfsBytes), gb(n.romfsBytes), incomplete.romfsMissing)
                }
                failed(CheckKind.TEXT_MODE) -> Problem.TextMode(candidates.flatMap { c -> c.checks.filter { it.kind == CheckKind.TEXT_MODE }.map { "${rel(c)}/${it.arg}" } })
                want.builds.isNotEmpty() && failed(CheckKind.OLDER) -> Problem.Older(version)
                want.builds.isNotEmpty() && failed(CheckKind.VERSION) && candidates.none { it.kind == "update" } && direct == null -> Problem.BaseOnly(version)
                want.builds.isNotEmpty() && failed(CheckKind.VERSION) -> Problem.Different(want.versionsText)
                failed(CheckKind.ROMFS_DIR) || failed(CheckKind.ROMFS_NOT_EMPTY) || failed(CheckKind.ROMFS_GAME_DATA) || failed(CheckKind.ROMFS_COMPLETE) -> Problem.RomfsBad(failedChecks)
                else -> Problem.NothingUsable(failedChecks)
            }
            problems += p
        }
        val empty = !File(root, "main").isFile && listOf("exefs", "romfs", "base", "updates").none { hasEntries(File(root, it)) }
        val readsNup = chosen != null && nupBase != null && chosen.romfsBase == nupBase.path
        return Report(root.path, true, problems, candidates, chosen, if (aoc.isEmpty()) "" else aocRoot.path, aoc, empty,
            if (readsNup) nupBase!!.path else "", if (readsNup) stored!!.values.sum() else 0)
    }
}

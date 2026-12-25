// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp.build

import android.content.Context
import android.net.Uri
import android.os.ParcelFileDescriptor
import org.recompia.pkp.Paths
import org.recompia.pkp.R
import org.recompia.pkp.Storage
import org.recompia.pkp.ui.AppViewModel
import org.recompia.pkp.ui.DumpScanner
import org.recompia.pkp.ui.size
import java.io.File
import java.io.FileInputStream
import java.io.FileNotFoundException
import java.io.IOException

/**
 * A .nup game package unpacked into <dataRoot>/dump as exefs/, romfs/ and aoc/<id>/romfs/, the folder layout the scanner reads: what
 * the unpack writes and whether it can, with the player's message for every reason it cannot, and the stamp it leaves there. The plan
 * is worked out for the confirm card before the job starts and again by the job (BuildService), with the PC launcher's checks
 * (launcher/app/src/files/unpack.rs, nup.rs) before anything is written: the newest program whose main is a supported build, an
 * update that only holds what it changes only with its base game, then the free space.
 */
object NupUnpack {
    /**
     * The stamps in <dataRoot>/dump, one at a time (a copy or unpack removes the other's), each read by [stamp]:
     * - `.nup`, a .nup unpack: line 1 the package's id, `<uuid hex>:<file size>:<SHA-256 hex of its table of contents>:<main build
     *   id hex of the program unpacked>`; line 2 the .nup's uri (what Continue opens again; empty when it is damaged); line 3
     *   [PART] from the first file on, [DONE] once every file is written; line 4 the add-on ids it writes, comma separated.
     * - `.copy`, a folder copy: line 1 the folder's uri; line 2 [PART] or [DONE].
     * - `.addons`, an add-on-only .nup unpacked next to game files already there: as `.nup`, with `addons` in place of the main
     *   build id; there only while it is stopped part way (removed once every file is written), so the game's own stamp stays.
     * A stamp from an earlier build has no state line (`.nup`: one or two lines, `.copy`: one): it is finished when the dump holds
     * usable game files, else stopped; it is then written again with its state.
     */
    private const val STAMP = ".nup"
    private const val COPY_STAMP = ".copy"
    private const val ADDONS_STAMP = ".addons"
    private const val PART = "part"
    private const val DONE = "done"
    /** Free space kept beyond a .nup's unpacked size; for add-ons only (a few files next to the game's), [ADDON_SPARE]. */
    private const val SPARE = 1L shl 30
    private const val ADDON_SPARE = 64L shl 20

    /**
     * A stamp ([copy]: a folder copy's; [addOnly]: an add-on-only unpack's): [source] is what Continue opens again; [done] is false
     * while it is stopped part way; [addOns]: the add-on ids an unpack writes.
     */
    class Stamp(val copy: Boolean, val id: String, val source: Uri?, val done: Boolean, val addOns: List<String>) {
        val addOnly: Boolean get() = id.endsWith(":$ADDONS")
    }

    /**
     * [files]: every file the unpack writes; [total]: their size; [resume]: the dump holds a stopped unpack of this same package and
     * program; [need]: the free space it needs (the check here; for add-ons only without the spare, which is small); [addOnly]: the
     * package has add-ons only, unpacked next to the game files already set up; [same]: the game files there came from this same
     * package and program (unpacked again: a repair, or back from other game files).
     * [inPlace]: the .nup file the game reads the rest from ([stored] bytes, NupInPlace), null when it is unpacked whole; [frees]:
     * what the unpack removes from the dump (another layout's files, or stored copies the game then reads from the .nup file);
     * [keep]: files already there with their size are kept, not written again ([resume], or the same package read in place before).
     */
    class Plan(val nup: Nup, val id: String, val files: List<Pair<Nup.Entry, File>>, val total: Long, val need: Long, val resume: Boolean,
               val same: Boolean = false, val inPlace: File? = null, val stored: Long = 0, val frees: Long = 0, val keep: Boolean = resume) {
        val addOnly: Boolean get() = id.endsWith(":$ADDONS")
    }

    private const val ADDONS = "addons"

    /** The stopped add-on-only unpack, else the game's stamp (an unpack's or a copy's). */
    fun stamp(want: DumpScanner.Supported): Stamp? =
        read(File(Paths.dumpDir, ADDONS_STAMP), false, want)?.takeIf { !it.done } ?: read(File(Paths.dumpDir, STAMP), false, want)
            ?: read(File(Paths.dumpDir, COPY_STAMP), true, want)

    private fun read(f: File, copy: Boolean, want: DumpScanner.Supported): Stamp? {
        if (!f.isFile) return null
        val l = runCatching { f.readLines().map { it.trim() } }.getOrNull()?.takeIf { it.isNotEmpty() } ?: return null
        val at = if (copy) 1 else 2
        val done = when (l.getOrNull(at)) {
            DONE -> true
            PART -> false
            else -> (DumpScanner.scan(Paths.dumpDir.path, want).chosen != null).also { ok ->
                runCatching { f.writeText((List(at) { l.getOrElse(it) { "" } } + (if (ok) DONE else PART) + l.drop(at)).joinToString("\n") + "\n") }
            }
        }
        val src = l.getOrNull(if (copy) 0 else 1)?.takeIf { it.isNotEmpty() }?.let(Uri::parse)
        return Stamp(copy, l[0], src, done, if (copy) emptyList() else l.getOrNull(3).orEmpty().split(',').filter { it.isNotEmpty() })
    }

    /** A folder copy from [uri] starts ([done] false) or has every file. */
    fun copyStamp(uri: Uri, done: Boolean) = File(Paths.dumpDir, COPY_STAMP).writeText("$uri\n${if (done) DONE else PART}\n")

    /** A stopped copy of [uri] is there to continue: its finished files are kept. */
    fun copyResumes(uri: Uri, want: DumpScanner.Supported) = read(File(Paths.dumpDir, COPY_STAMP), true, want)?.let { !it.done && it.id == uri.toString() } == true

    /** The stamps a folder copy keeps: its own, and a stopped add-on-only unpack's (its add-ons are kept too). */
    fun copyKeeps() = listOf(File(Paths.dumpDir, COPY_STAMP), File(Paths.dumpDir, ADDONS_STAMP))

    /** The player's sentence for a package that cannot be read. */
    fun message(ctx: Context, e: Nup.Damaged): String = when (e) {
        is Nup.NotNup -> ctx.getString(R.string.ui_nup_err_not_nup)
        is Nup.Newer -> ctx.getString(R.string.ui_nup_err_newer)
        else -> ctx.getString(R.string.ui_nup_err_damaged)
    }

    /**
     * Opens [uri], works out the [Plan] and runs [use] with it while the package is open; a [PlayerError] when it cannot be unpacked.
     * [whole]: unpacked whole, never read in place.
     */
    fun <T> open(ctx: Context, uri: Uri, log: (String) -> Unit, whole: Boolean = false, use: (Plan) -> T): T {
        // a file path with storage access taken away since: that, not a moved file, is what the player has to fix
        if (uri.scheme == "file" && !Storage.hasAllFilesAccess()) throw PlayerError(ctx.getString(R.string.ui_nup_err_no_access))
        // moved or deleted since it was chosen (FileNotFoundException), or the read permission is gone (SecurityException)
        fun gone(e: Exception): Nothing {
            log("nup: $uri cannot be opened: $e")
            throw PlayerError(ctx.getString(R.string.ui_nup_err_gone))
        }
        val fd = try {
            if (uri.scheme == "file") ParcelFileDescriptor.open(File(uri.path.orEmpty()), ParcelFileDescriptor.MODE_READ_ONLY)
            else ctx.contentResolver.openFileDescriptor(uri, "r") ?: throw FileNotFoundException("no descriptor")
        } catch (e: FileNotFoundException) { gone(e) } catch (e: SecurityException) { gone(e) }
        return fd.use {
            // a file that is only in the cloud, or served as a stream, has no size and no positional reads
            if (it.statSize <= 0) {
                log("nup: $uri has no size (${it.statSize}): not a local file")
                throw PlayerError(ctx.getString(R.string.ui_nup_err_not_local))
            }
            FileInputStream(it.fileDescriptor).channel.use { ch -> use(plan(ctx, ch, uri, if (whole) null else it, log)) }
        }
    }

    /** [fd]: the open package, to find its path for reading it in place; null to unpack it whole. */
    private fun plan(ctx: Context, ch: java.nio.channels.FileChannel, uri: Uri, fd: ParcelFileDescriptor?, log: (String) -> Unit): Plan {
        val started = System.currentTimeMillis()
        log("nup: $uri, ${ch.size()} bytes")
        fun <T> read(f: () -> T): T = try { f() } catch (e: Nup.Damaged) { log("nup: ${e.message}"); throw PlayerError(message(ctx, e)) }
        val nup = read { Nup.read(ch) }
        log("nup: package ${nup.stamp}, table of contents read in ${System.currentTimeMillis() - started} ms")
        val want = AppViewModel.loadSupported(ctx)
        val ids = read { nup.programs.map { p -> p.exefs.firstOrNull { it.path == "main" }?.let { DumpScanner.mainBuildId(nup.head(it, DumpScanner.MAIN_HEADER)) } } }
        val chosen = nup.programs.indices.firstOrNull { i ->
            ids[i] != null && nup.programs[i].romfs.isNotEmpty() && (want.builds.isEmpty() || want.builds.any { it.mainBuildId == ids[i] })
        }
        nup.programs.forEachIndexed { i, p ->
            log("nup: ${if (p.update) "update ${p.version}" else "base game"}: exefs ${p.exefs.size} files, romfs ${p.romfs.size} files " +
                "(${p.romfs.sumOf { it.size }} bytes)${if (p.needsBase) " without its base" else ""}, main build ${ids[i] ?: "none"}: " +
                if (i == chosen) "used" else "not used")
        }
        val version = want.builds.firstOrNull()?.versionText?.substringBefore(' ').orEmpty()   // the main build is the one to update to
        // add-ons alone (DLC packed on its own): unpacked into the dump's aoc/ next to the game files already set up
        if (chosen == null && nup.programs.none { it.romfs.isNotEmpty() } && nup.addOns.isNotEmpty()) return addOnly(ctx, nup, uri, want, log)
        val program = nup.programs.getOrNull(chosen ?: -1) ?: throw PlayerError(when {
            nup.programs.none { it.romfs.isNotEmpty() } -> ctx.getString(R.string.ui_nup_err_no_game)
            ids.any { DumpScanner.isOlder(it) } -> ctx.getString(R.string.ui_nup_err_older, version)
            nup.programs.none { it.update } -> ctx.getString(R.string.ui_nup_err_base_only, version)
            else -> ctx.getString(R.string.ui_nup_err_version, want.versionsText)
        })
        // an update packed without its base game holds only the files it changes, unless its own romfs is the whole game (nup.rs romfs)
        if (program.needsBase && want.builds.none { program.romfs.size >= it.romfsFiles && program.romfs.sumOf { e -> e.size } >= it.romfsBytes })
            throw PlayerError(ctx.getString(R.string.ui_nup_err_needs_base))
        nup.addOns.forEach { (id, files) -> log("nup: add-on $id: ${files.size} files (${files.sumOf { it.size }} bytes)") }

        val dump = Paths.dumpDir
        val id = nup.stamp + ":" + ids[chosen!!]
        // a stopped whole unpack of this package (it left no record of reading in place) goes on whole: reading in place now would
        // throw away the stored files it already wrote
        val wholeLeft = read(File(dump, STAMP), false, want)?.let { !it.done && it.id == id } == true && !NupInPlace.recordFile(dump).exists()
        val inPlace = when {
            fd == null -> null.also { log("nup: unpacked whole, as asked") }
            wholeLeft -> null.also { log("nup: unpacked whole, as the stopped unpack was") }
            else -> NupInPlace.path(uri, fd, ch.size(), nup, program, log)
        }
        val files = program.exefs.map { it to File(dump, "exefs/${it.path}") } +
            NupInPlace.toUnpack(program, inPlace != null).map { it to File(dump, "romfs/${it.path}") } + addOnFiles(nup)
        val stored = if (inPlace != null) NupInPlace.storedBytes(program) else 0L
        if (inPlace != null) log("nup: in place: ${files.sumOf { it.first.size }} bytes unpacked, $stored bytes read from the .nup file")
        // the compressed files of this same package already unpacked to be read in place: verified when written, so they are kept
        // (picked again, or Unpack everything), never written again
        val keepDone = NupInPlace.recorded(dump, nup)
        if (keepDone) log("nup: this .nup file was read in place: its files already unpacked are kept")
        return place(ctx, nup, id, files, uri, want, log, inPlace, stored, keepDone)
    }

    /** The plan of [files] in the dump: whether it resumes, and whether the free space is enough for it. */
    private fun place(ctx: Context, nup: Nup, id: String, files: List<Pair<Nup.Entry, File>>, uri: Uri, want: DumpScanner.Supported, log: (String) -> Unit,
                      inPlace: File? = null, stored: Long = 0, keepDone: Boolean = false): Plan {
        val dump = Paths.dumpDir
        val total = files.sumOf { it.first.size }
        // a finished unpack picked again is written again (a repair), unless [keepDone]; another package, or another program of it (an
        // app update changed the supported builds), starts over
        val addOnly = id.endsWith(":$ADDONS")
        val prior = read(File(Paths.dumpDir, if (addOnly) ADDONS_STAMP else STAMP), false, want)
        val resume = prior?.let { !it.done && it.id == id } == true
        // what [begin] removes, and the files this unpack writes over (a file a resumed unpack keeps counts on both sides)
        val removed = Copier.prune(dump, keep(files.map { it.second }, nup, id, uri), dry = true)
        val there = removed + files.sumOf { it.second.length() }
        val free = Storage.freeBytes()
        log("nup: ${files.size} files, $total bytes; ${if (resume) "resuming" else "new unpack"}, $there bytes in the dump, $free bytes free")
        // the space it needs: what it writes and the spare, less what it frees or keeps
        val need = (total + (if (addOnly) 0 else SPARE) - there).coerceAtLeast(0)
        val check = need + if (addOnly) ADDON_SPARE else 0
        if (check > free) throw PlayerError(ctx.getString(R.string.ui_err_no_space, ctx.size(check), ctx.size(free)))
        return Plan(nup, id, files, total, need, resume, prior?.id == id, inPlace, stored, removed, resume || (keepDone && prior?.id == id))
    }

    private fun addOnFiles(nup: Nup) = nup.addOns.flatMap { (id, l) -> l.map { it to File(Paths.dumpDir, "aoc/$id/romfs/${it.path}") } }

    /**
     * An add-on-only package: it needs game files set up (pkp.ini names their exefs), and the add-ons in use in PKPal's dump/aoc or
     * nowhere, as the game reads one add-on folder: one elsewhere (in the player's own game folder) is never written to.
     */
    private fun addOnly(ctx: Context, nup: Nup, uri: Uri, want: DumpScanner.Supported, log: (String) -> Unit): Plan {
        if (BuildService.exefsForBuild() == null) throw PlayerError(ctx.getString(R.string.ui_nup_err_addons_only))
        val inUse = org.recompia.pkp.ui.Ini.load(Paths.pkpIni).get("fs", "aoc_dir").orEmpty().trim()
        if (inUse.isNotEmpty() && !AppViewModel.inDumpDir(inUse) && DumpScanner.addOns(File(inUse)).isNotEmpty()) {
            log("nup: add-ons only, but the add-ons in use are in $inUse")
            throw PlayerError(ctx.getString(R.string.ui_nup_err_addons_elsewhere, org.recompia.pkp.ui.shown(inUse)))
        }
        log("nup: add-ons only, unpacked next to the game files set up")
        return place(ctx, nup, nup.stamp + ":" + ADDONS, addOnFiles(nup), uri, want, log)
    }

    /**
     * Before the first file: the stamp names the package and the .nup (not done yet, so a stop shows Continue), and what the dump holds
     * that this unpack does not write is removed (another layout's base/ and updates/, another version's files). Every add-on the
     * package has none for is kept: it may be the only copy of the player's DLC. Read in place, that removes the copies of the stored
     * files an earlier whole unpack left (the game reads them from the .nup file); the record of reading in place is then written.
     */
    fun begin(plan: Plan, uri: Uri) {
        val dump = Paths.dumpDir.also { it.mkdirs() }
        write(plan, uri, PART)
        Copier.prune(dump, keep(plan.files.map { it.second }, plan.nup, plan.id, uri))
        // read in place, a .nup may leave no romfs file to unpack: the clearing then took the folder, which the game still needs
        if (plan.inPlace != null) Paths.romfsDir.mkdirs()
        if (!plan.addOnly) NupInPlace.record(dump, plan.nup, plan.inPlace)
    }

    /**
     * What [begin] keeps in the dump: the files it writes, the stamps, the record of reading in place ([begin] writes it again), every
     * add-on the package has none for, and the .nup itself when it was put in there; for add-ons only, everything but those add-ons' folders.
     */
    private fun keep(files: List<File>, nup: Nup, id: String, uri: Uri): List<File> {
        val dump = Paths.dumpDir
        val game = if (id.endsWith(":$ADDONS")) dump.listFiles().orEmpty().filter { !it.name.equals("aoc", ignoreCase = true) } else listOf(File(dump, STAMP), NupInPlace.recordFile(dump))
        return files + game + File(dump, ADDONS_STAMP) + listOfNotNull(Copier.fileOf(uri)) + Copier.addOnsBut(dump, nup.addOns.map { it.first })
    }

    /** Every file is written: the stamp says so (a stopped unpack is told from a finished one by this alone); an add-on-only unpack's goes. */
    fun finish(plan: Plan, uri: Uri) {
        if (plan.addOnly) File(Paths.dumpDir, ADDONS_STAMP).delete() else write(plan, uri, DONE)
    }

    /** The package is damaged: the stamp forgets it, so the stopped unpack offers another .nup instead of Continue. */
    fun damaged(plan: Plan) = write(plan, null, PART)

    private fun write(plan: Plan, uri: Uri?, state: String) = File(Paths.dumpDir, if (plan.addOnly) ADDONS_STAMP else STAMP)
        .writeText(listOf(plan.id, uri?.toString().orEmpty(), state, plan.nup.addOns.joinToString(",") { it.first }).joinToString("\n") + "\n")

    /** Deletes what a stopped add-on-only unpack wrote ([st]: its stamp): its add-on folders and the stamp; the game files stay. */
    fun deleteAddOnly(st: Stamp) {
        st.addOns.forEach { File(Paths.dumpDir, "aoc/$it").deleteRecursively() }
        File(Paths.dumpDir, ADDONS_STAMP).delete()
    }
}

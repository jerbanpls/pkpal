// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp.ui

import android.app.ActivityManager
import android.app.Application
import android.content.Context
import android.net.Uri
import android.util.Log
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONObject
import org.recompia.pkp.GameLauncher
import org.recompia.pkp.OldFolder
import org.recompia.pkp.Paths
import org.recompia.pkp.R
import org.recompia.pkp.SaveFolder
import org.recompia.pkp.Storage
import org.recompia.pkp.build.BuildService
import org.recompia.pkp.build.Copier
import org.recompia.pkp.build.JobKind
import org.recompia.pkp.build.LibraryCheck
import org.recompia.pkp.build.NupUnpack
import org.recompia.pkp.build.RunState
import org.recompia.pkp.build.ShaderCache
import org.recompia.pkp.overlay.OverlayPrefs
import java.io.File

/** Where the game stands, for Home's Play button. */
/** DUMP_CHANGED: the library was built from another game version than the chosen dump's (the dump was swapped since): it is built
 *  again for this dump before it runs, whoever made it. */
/** PAUSED: a build or shader translation stopped half way (paused, or the app was closed), or an optimized build waits for its
 *  play-test: Home leads with continuing it, not with the library that is still the old one. */
/** CHECKING: Home was just opened (also after every game) and the first look at the game files is not done. */
enum class GameStatus { CHECKING, NO_PERMISSION, DUMP_MISSING, NEEDS_BUILD, NEEDS_REBUILD, DUMP_CHANGED, SHADERS_MISSING, BUSY, PAUSED, READY, READY_FAKE }

/** The wizard's pages, in order. DRIVER is optional and only shown on Adreno GPUs ([GpuDriver.isAdreno]); SHADERS comes last
 *  and can be left for later (Home then shows "Shader cache missing"), so a missing cache never blocks the library or driver steps. */
enum class SetupStep { WELCOME, PERMISSION, DUMP, BUILD, DRIVER, SHADERS }

/** How the dump is used: read where it is, or copied into <dataRoot>/dump (a picker tree that has no plain path). */
enum class DumpMode { IN_PLACE, COPIED }

/** [dump]: the game files in use when they are read in place ([dumpInPlace]), else what PKPal's dump folder holds (a stopped
 *  copy or unpack too). [leftover]: with game files read in place, the older game files still in PKPal's dump folder (not its
 *  add-ons nor a .nup file). */
data class Sizes(
    val dump: Long = -1, val dumpInPlace: Boolean = true, val leftover: Long = 0, val build: Long = -1, val library: Long = -1,
    val shaders: Long = -1, val saves: Long = -1, val logs: Long = -1, val free: Long = -1,
    /** The .nup file a finished unpack came from, when it is still on the phone and can be deleted: its path and size. */
    val nupFile: Pair<String, Long>? = null,
)

/** A .nup the player chose, before it is unpacked: [checking] while it is read; then what it takes in <dataRoot>/dump and the free
 *  space, or [error], the player's message for why it cannot be used. [resume]: a stopped unpack of this package is continued.
 *  [inPlace]: the game reads [stored] bytes straight from the .nup file (NupInPlace), "" when it is unpacked whole; [whole]: the
 *  player asked for the whole of it (Unpack everything). */
data class NupOffer(val uri: Uri, val checking: Boolean = true, val total: Long = 0, val need: Long = 0, val free: Long = 0, val resume: Boolean = false,
    val error: String? = null,
    /** Add-ons only, unpacked next to the game files already set up; [addOns]: how many it holds. */
    val addOnly: Boolean = false, val addOns: Int = 0,
    /** The game files in <dataRoot>/dump came from this same package (NupUnpack.Plan.same). */
    val same: Boolean = false,
    val inPlace: String = "", val stored: Long = 0, val whole: Boolean = false, val frees: Long = 0)

data class UiState(
    val hasPermission: Boolean = false,
    val setupDone: Boolean = false,
    val step: SetupStep = SetupStep.WELCOME,
    val dumpPath: String = "",
    val dumpMode: DumpMode = DumpMode.IN_PLACE,
    val report: DumpScanner.Report? = null,
    val scanning: Boolean = false,
    /** A picked tree that cannot be read in place: it is copied (pending until the player confirms). */
    val pendingCopy: Uri? = null,
    /** A chosen .nup: checked, then unpacked once the player confirms. */
    val nupOffer: NupOffer? = null,
    /** The stamp of a .nup unpacked or a folder copied into <dataRoot>/dump, finished or stopped part way; null without one. */
    val unpack: NupUnpack.Stamp? = null,
    val status: GameStatus = GameStatus.CHECKING,
    val lastPlayed: Long = 0,
    val sizes: Sizes = Sizes(),
    /** The last game session (length, first frame, driver fallback, failed starts with a custom driver). */
    val session: GameSession.Outcome? = null,
    val supported: DumpScanner.Supported = DumpScanner.Supported(emptyList()),
    /** "Check the cache" (a shader cache without setup.json): running, and its last result as a sentence. */
    val shaderChecking: Boolean = false,
    val shaderCheck: String? = null,
    /** An old Recompia folder is there and ours is not: the player is asked before anything else happens ([OldFolderPage]). */
    val oldFolder: OldFolderState? = null,
    /** The phone's facts for the defaults (null until the first refresh with storage access). */
    val facts: PhoneDefaults.Facts? = null,
)

class AppViewModel(app: Application) : AndroidViewModel(app) {
    private val ctx: Context get() = getApplication()
    private val prefs = app.getSharedPreferences("ui", Context.MODE_PRIVATE)
    private val iniLock = Any()
    /** PKPal's dump folder is being deleted: no copy or unpack starts into it meanwhile. */
    @Volatile private var deleting = false
    private val _ui = MutableStateFlow(UiState())
    val ui: StateFlow<UiState> = _ui.asStateFlow()
    val job = BuildService.flow

    init {
        BuildService.restore(app)
        val supported = loadSupported(app)
        _ui.value = UiState(
            hasPermission = Storage.hasAllFilesAccess(),
            setupDone = prefs.getBoolean("setup_done", false),
            step = runCatching { SetupStep.valueOf(prefs.getString("step", null)!!) }.getOrDefault(SetupStep.WELCOME),
            dumpPath = prefs.getString("dump_path", "").orEmpty(),
            dumpMode = if (inDumpDir(prefs.getString("dump_path", "").orEmpty())) DumpMode.COPIED
                else runCatching { DumpMode.valueOf(prefs.getString("dump_mode", null)!!) }.getOrDefault(DumpMode.IN_PLACE),
            lastPlayed = prefs.getLong("last_played", 0),
            supported = supported,
        )
        refresh()
        viewModelScope.launch {
            var was = job.value.run
            job.collect { s ->
                if (was != s.run && !s.active) {
                    // a copy or unpack chose PKPal/dump; add-ons alone joined the game files already chosen
                    if (s.kind == JobKind.COPY_DUMP && s.run == RunState.DONE && s.step != "addons") useDump(Paths.dumpDir.path, DumpMode.COPIED)
                    refresh()
                } else if (was != s.run) update { it.copy(status = statusOf(it)) }   // a job Home started itself shows as busy
                was = s.run
            }
        }
    }

    private fun update(f: (UiState) -> UiState) { _ui.value = f(_ui.value) }

    private var closing: Job? = null   // the one wait for an ended game's process

    /** Re-reads permission, the dump, the game library and sizes. Called on resume (the player may have changed things outside). */
    fun refresh() {
        update { it.copy(hasPermission = Storage.hasAllFilesAccess()) }
        // right after a game: once more when it is gone (its session, the shaders it lacked and the free space can only be read then)
        if (closing?.isActive != true) closing = viewModelScope.launch {
            if (withContext(Dispatchers.IO) { GameSession.awaitClosed(ctx) }) { closing = null; refresh() }
        }
        viewModelScope.launch {
            if (_ui.value.oldFolder?.busy == true) return@launch   // answerOldFolder refreshes when it is done
            val asked = _ui.value.hasPermission && withContext(Dispatchers.IO) { finishOldMove(); OldFolder.pending(Paths.oldDataRoot, Paths.dataRoot) }
            if (asked) { update { it.copy(oldFolder = it.oldFolder ?: OldFolderState()) }; return@launch }
            update { it.copy(oldFolder = null) }
            val s = _ui.value
            if (s.hasPermission) withContext(Dispatchers.IO) { Storage.ensureLayout(); runCatching { ensurePhoneDefaults() } }
            val session = withContext(Dispatchers.IO) { runCatching { GameSession.last(ctx) }.getOrNull() }
            val unpack = if (s.hasPermission) withContext(Dispatchers.IO) { NupUnpack.stamp(s.supported) } else null
            update { it.copy(session = session, unpack = unpack) }
            val report = if (s.hasPermission && s.dumpPath.isNotEmpty()) {
                update { it.copy(scanning = it.report == null) }
                withContext(Dispatchers.IO) { scan(s.dumpPath) }
            } else null
            // a dump swapped in place (another game version, another layout, add-ons added) moves the chosen files: pkp.ini follows,
            // as useDump writes it, so the next build and the game read the files the status was worked out for
            report?.chosen?.let { c -> withContext(Dispatchers.IO) { writePlayPaths(c, report) } }
            update { it.copy(report = report, scanning = false) }
            update { it.copy(status = statusOf(_ui.value)) }
            if (_ui.value.status == GameStatus.READY) withContext(Dispatchers.IO) { topUpShaders() }
            refreshSizes()
        }
    }

    /** The player's answer to [OldFolderPage]: [act] on the old folder and ours. A failure is shown and the question stays. */
    fun answerOldFolder(act: (File, File) -> Unit) {
        if (_ui.value.oldFolder?.busy != false) return
        update { it.copy(oldFolder = OldFolderState(busy = true)) }
        viewModelScope.launch {
            val failed = withContext(Dispatchers.IO) {
                prefs.edit().putBoolean(OLD_MOVE, true).commit()   // only read when our folder exists: finishMove changes nothing after a copy
                runCatching { act(Paths.oldDataRoot, Paths.dataRoot) }.exceptionOrNull()
            }
            if (failed != null) Log.e(Paths.TAG, "old folder ${Paths.oldDataRoot}: $failed", failed)
            else Log.i(Paths.TAG, "old folder ${Paths.oldDataRoot}: answered, ${Paths.dataRoot} is ready")
            val ready = withContext(Dispatchers.IO) { Paths.dataRoot.exists() }
            update { it.copy(oldFolder = if (ready) null else OldFolderState(error = failed?.message ?: failed?.javaClass?.simpleName)) }
            refresh()
        }
    }

    /** After a move: the paths inside the folder, again when the app was closed (or failed) between the rename and them. */
    private fun finishOldMove() {
        if (!prefs.getBoolean(OLD_MOVE, false) || !Paths.dataRoot.isDirectory) return
        runCatching { OldFolder.finishMove(Paths.oldDataRoot, Paths.dataRoot) }
            .onSuccess { prefs.edit().remove(OLD_MOVE).apply() }
            .onFailure { Log.w(Paths.TAG, "old folder: the moved pkp.ini could not be rewritten, tried again at the next start: $it") }
    }

    /**
     * What a finished shader cache lacks, added by a short shader job (build_shaders.py on a finished cache) while the game is closed:
     * the shaders the game used that the cache has no translation for (PhoneDefaults [nvn] dump_missing), as the PC launcher does
     * before a start, so the next start draws them without a pause; and once, for a cache finished before the setup read the romfs
     * root's link data (no linkdata.done), that data's shaders (#964). Started once per dump state and once per app install: a run
     * that fails is not repeated until the game dumps again or the app is updated.
     */
    private fun topUpShaders() {
        if (GameSession.gameRunning(ctx)) return
        val stamp = File(Paths.shaderCacheDir, "missing/manifest.tsv").lastModified()
        val dumped = stamp != 0L && prefs.getLong("dumped_shaders", 0) != stamp
        val app = BuildService.appStamp(ctx)
        val link = !File(Paths.shaderCacheDir, "linkdata.done").exists() && prefs.getString("linkdata_tried", null) != app
        if (!dumped && !link) return
        // Android starts no such job for an app that is not in front (the player left while this was worked out): the next return does
        val me = ActivityManager.RunningAppProcessInfo().also(ActivityManager::getMyMemoryState)
        if (me.importance > ActivityManager.RunningAppProcessInfo.IMPORTANCE_FOREGROUND) return
        runCatching { startShaders(false) }
            .onSuccess { prefs.edit().putLong("dumped_shaders", stamp).putString("linkdata_tried", app).apply() }
            .onFailure { Log.w(Paths.TAG, "the short shader job did not start, tried again at the next return: $it") }
    }

    private fun statusOf(s: UiState): GameStatus {
        if (!s.hasPermission) return GameStatus.NO_PERMISSION
        if (job.value.active) return GameStatus.BUSY
        if (s.report?.chosen == null) return GameStatus.DUMP_MISSING
        if (paused(job.value)) return GameStatus.PAUSED
        val kind = BuildService.libraryKind(ctx)
        if (kind == "fake") return GameStatus.READY_FAKE
        if (!GameLauncher.hasGameLibrary(ctx)) return GameStatus.NEEDS_BUILD
        // a library an older app built from game 2.0.1a names a runtime this app does not carry; checked for every library, built or imported
        val named = LibraryCheck.runtime(Paths.gameLibrary(ctx))
        if (named != null && named != LibraryCheck.RUNTIME) {
            Log.i(Paths.TAG, "game library needs $named, which was for an older game version: set up again from ${s.report.chosen.path} " +
                "(library kind ${kind ?: "unknown"})")
            // a finished job's result (shaders ready, a build done) is for the old files: Set up again opens the build page, not it
            BuildService.clear(ctx)
            return GameStatus.DUMP_CHANGED
        }
        // only a library this app built carries a stamp; one imported or pushed with adb is taken as it is
        if (kind == "built" && BuildService.libraryStale(ctx)) return GameStatus.NEEDS_REBUILD
        if (!BuildService.shaderCachePresent()) return GameStatus.SHADERS_MISSING
        return GameStatus.READY
    }

    // a stopped shader job on a finished cache (Home's short top-up) leaves the game ready to play: only a setup counts as paused
    private fun paused(j: org.recompia.pkp.build.BuildState) = (j.kind == JobKind.BUILD || (j.kind == JobKind.SHADERS && !BuildService.shaderCachePresent())) &&
        (j.run == RunState.CANCELLED || j.run == RunState.INTERRUPTED || (j.run == RunState.DONE && j.session.isNotEmpty()))

    fun goTo(step: SetupStep) {
        prefs.edit().putString("step", step.name).apply()
        update { it.copy(step = step) }
    }

    fun finishSetup() {
        prefs.edit().putBoolean("setup_done", true).apply()
        update { it.copy(setupDone = true) }
        refresh()
    }

    /** The system picker returned a tree: read it in place when it has a plain path, else offer to copy it. */
    fun pickedTree(uri: Uri) {
        val file = Copier.pathOf(uri)
        if (file != null && _ui.value.hasPermission) useDump(file.path, DumpMode.IN_PLACE)
        else {
            // kept across restarts so Continue copying can read the same folder again (NupUnpack.Stamp.source)
            runCatching { ctx.contentResolver.takePersistableUriPermission(uri, android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION) }
            update { it.copy(pendingCopy = uri) }
        }
    }

    /**
     * A copy or unpack of [uri] starts: the read grants kept for earlier sources (a .nup or folder picked before) are given back, as
     * the system caps how many an app keeps. [uri]'s own stays, it is what Continue opens again, and so does a stopped job's.
     */
    private fun startDumpJob(uri: Uri, whole: Boolean = false) {
        if (deleting) return   // a Continue shown again by a refresh while its files are being deleted
        val keep = setOfNotNull(uri, _ui.value.unpack?.takeIf { !it.done }?.source)
        runCatching {
            ctx.contentResolver.persistedUriPermissions.filter { it.uri !in keep }
                .forEach { ctx.contentResolver.releasePersistableUriPermission(it.uri, android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION) }
        }
        BuildService.start(ctx, JobKind.COPY_DUMP, uri, whole = whole)
    }

    fun cancelCopy() = update { it.copy(pendingCopy = null) }

    /** A .nup chosen in the picker or under Found on this phone: read (its version, what it takes, the free space) for the confirm card.
     *  [whole]: unpacked whole even when the game could read it in place. */
    fun pickedNup(uri: Uri, whole: Boolean = false) {
        // kept across restarts so Continue unpacking can open the same file again (NupUnpack.Stamp.source)
        if (uri.scheme == "content") runCatching { ctx.contentResolver.takePersistableUriPermission(uri, android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION) }
        update { it.copy(nupOffer = NupOffer(uri, whole = whole)) }
        viewModelScope.launch {
            val offer = withContext(Dispatchers.IO) {
                try {
                    NupUnpack.open(ctx, uri, { Log.i(Paths.TAG, it) }, whole) {
                        NupOffer(uri, false, it.total, it.need, Storage.freeBytes(), it.resume, addOnly = it.addOnly, addOns = it.nup.addOns.size,
                            same = it.same, inPlace = it.inPlace?.path.orEmpty(), stored = it.stored, whole = whole, frees = it.frees)
                    }
                } catch (e: Throwable) {
                    // Throwable: running out of memory on a hostile package must end as a message on the card, not as a crash
                    if (e is org.recompia.pkp.build.PlayerError) NupOffer(uri, false, error = e.message, whole = whole)
                    else {
                        Log.e(Paths.TAG, "reading the .nup $uri failed", e)
                        NupOffer(uri, false, error = ctx.getString(R.string.ui_nup_err_read), whole = whole)
                    }
                }
            }
            update { if (it.nupOffer?.uri == uri) it.copy(nupOffer = offer) else it }
        }
    }

    fun cancelNup() = update { it.copy(nupOffer = null) }

    fun startNup(o: NupOffer) {
        update { it.copy(nupOffer = null) }
        startDumpJob(o.uri, o.whole)
    }

    /** The .nup file the game reads in place, unpacked whole (what is already unpacked is kept), so the .nup file can be deleted. */
    fun unpackNupWhole() {
        val nup = _ui.value.report?.nup?.takeIf { it.isNotEmpty() } ?: return
        pickedNup(Uri.fromFile(File(nup)), whole = true)
    }

    fun startCopy(uri: Uri) {
        update { it.copy(pendingCopy = null) }
        startDumpJob(uri)
    }

    /** Copies a dump that is readable in place into <dataRoot>/dump anyway (for a card that may be removed). */
    fun copyInPlaceDump() {
        val path = _ui.value.report?.path ?: return
        BuildService.start(ctx, JobKind.COPY_DUMP, Uri.fromFile(File(path)))
    }

    fun useDump(path: String, given: DumpMode) {
        // PKPal's own dump folder, or a folder inside it (listed under Found on this phone, or picked), is a copy whatever the
        // way it was chosen: it is not "used in place", the next copy or unpack says it replaces it, and Storage offers to delete it
        val mode = if (inDumpDir(path)) DumpMode.COPIED else given
        update { it.copy(dumpPath = path, dumpMode = mode, scanning = true, report = null) }
        viewModelScope.launch {
            val report = withContext(Dispatchers.IO) { scan(path) }
            val unpack = withContext(Dispatchers.IO) { report.chosen?.let { c -> writePlayPaths(c, report) }; NupUnpack.stamp(_ui.value.supported) }
            prefs.edit().putString("dump_path", path).putString("dump_mode", mode.name).apply()
            update { it.copy(report = report, scanning = false, unpack = unpack) }
            update { it.copy(status = statusOf(_ui.value)) }
            refreshSizes()
        }
    }

    /**
     * [DumpScanner.scan], and for usable game files with no aoc/ of their own the add-ons the game loads anyway: pkp.ini's aoc_dir
     * (kept by [writePlayPaths]), else PKPal's dump/aoc (an add-on .nup or an earlier unpack). So the add-ons are kept in use
     * when the game files change, and the screens name the add-ons the game really loads.
     */
    private fun scan(path: String): DumpScanner.Report {
        val r = DumpScanner.scan(path, _ui.value.supported)
        if (r.chosen == null || r.aoc.isNotEmpty()) return r
        val set = Ini.load(Paths.pkpIni).get("fs", "aoc_dir").orEmpty().trim().ifEmpty { null }?.let(::File)
        return listOfNotNull(set, File(Paths.dumpDir, "aoc")).firstNotNullOfOrNull { d ->
            DumpScanner.addOns(d).takeIf { it.isNotEmpty() }?.let { r.copy(aocDir = d.path, aoc = it) }
        } ?: r
    }

    /**
     * pkp.ini [fs] paths of the chosen dump, plus the phone's platform keys when they are missing (the same values as
     * a test setup that pushes them). Unknown keys and the player's own values are kept (Ini line editor).
     */
    private fun writePlayPaths(c: DumpScanner.Candidate, r: DumpScanner.Report) = synchronized(iniLock) {
        val ini = Ini.loadForEdit(Paths.pkpIni) ?: run {
            Log.w(Paths.TAG, "pkp.ini could not be read: the dump paths are not written")
            return@synchronized
        }
        val want = mutableMapOf("exefs" to c.exefs, "romfs" to c.romfs, "romfs_base" to c.romfsBase)
        // the dump's add-ons follow the dump: a value that is empty, names no folder or names an aoc/ folder (a dump's, as written
        // here: an older dump's, or this one's before it was moved) is set to this dump's; a folder of another name is the player's own
        val aoc = ini.get("fs", "aoc_dir").orEmpty().trim()
        if (r.aocDir.isNotEmpty() && (aoc.isEmpty() || !File(aoc).isDirectory || File(aoc).name == "aoc")) want["aoc_dir"] = r.aocDir
        val was = want.mapValues { (k, _) -> ini.get("fs", k).orEmpty() }
        if (was == want) return@synchronized
        Log.i(Paths.TAG, "dump paths: pkp.ini [fs] had $was, the chosen dump (build ${c.build}) has $want: written")
        want.forEach { (k, v) -> ini.set("fs", k, v) }
        ini.save(Paths.pkpIni)
        ensurePhoneDefaults()
    }

    /** [PhoneDefaults] on the two ini files. One at a time (refresh runs on resume, when a job ends and on Dismiss, and two could
     *  interleave a read with a save); an ini that exists but cannot be read is left as it is, never replaced with defaults. */
    private fun ensurePhoneDefaults() = synchronized(iniLock) {
        val facts = DeviceFacts.read(ctx)
        update { it.copy(facts = facts) }
        ensurePromptIcons()
        val ini = Ini.loadForEdit(Paths.pkpIni)
        val controls = Ini.loadForEdit(Paths.controlsIni)
        if (ini == null || controls == null) {
            Log.w(Paths.TAG, "pkp.ini or controls.ini could not be read: the phone defaults are not applied this time")
            return@synchronized
        }
        val changed = PhoneDefaults.apply(ini, controls, Paths.dataRoot.path, facts, OverlayPrefs.of(ctx).let {
            PhoneDefaults.TouchCamera(OverlayPrefs.cameraSensitivity(it), OverlayPrefs.cameraInvertX(it), OverlayPrefs.cameraInvertY(it))
        })
        ini.save(Paths.pkpIni)
        if (changed) controls.save(Paths.controlsIni)
    }

    /** The button prompt icon pack ([prompts] dir, set by PhoneDefaults) in <data root>/assets/prompts: copied when missing or of
     *  another size (an app update with a newer pack replaces it). Without it a PlayStation or Xbox pad shows the game's own glyphs. */
    private fun ensurePromptIcons() {
        runCatching {
            val dst = File(Paths.assetsDir, "prompts/prompt_icons.pak")
            ctx.assets.openFd("prompts/prompt_icons.pak").use { fd ->
                if (dst.length() != fd.length) {
                    dst.parentFile?.mkdirs()
                    fd.createInputStream().use { i -> dst.outputStream().use { i.copyTo(it) } }
                }
            }
        }
    }

    fun startBuild(fake: Boolean) = BuildService.start(ctx, JobKind.BUILD, fake = fake)
    fun startShaders(fake: Boolean, small: Boolean = false) = BuildService.start(ctx, JobKind.SHADERS, fake = fake, small = small)
    fun cancelJob() = BuildService.cancel(ctx)

    /** Crash-loop answers (Home): back to the system driver, or start counting again. */
    fun useSystemDriver() = viewModelScope.launch {
        withContext(Dispatchers.IO) { GpuDriver.useSystem(ctx); GameSession.resetFailures(ctx) }
        refresh()
    }
    fun resetDriverFailures() = viewModelScope.launch { withContext(Dispatchers.IO) { GameSession.resetFailures(ctx) }; refresh() }
    fun checkShaderCache() = viewModelScope.launch {
        update { it.copy(shaderChecking = true, shaderCheck = null) }
        val r = withContext(Dispatchers.IO) { ShaderCache.check() }
        val msg = when {
            r.ok -> ctx.getString(R.string.ui_shaders_check_ok, r.entries, r.rows)
            r.error != null -> ctx.getString(R.string.ui_shaders_check_unreadable, r.error)
            r.badSegment != null -> ctx.getString(R.string.ui_shaders_check_bad_segment, r.badSegment)
            r.orphans > 0 -> ctx.getString(R.string.ui_shaders_check_orphans, r.orphans)
            else -> ctx.getString(R.string.ui_shaders_check_short, r.rows, ShaderCache.BLOCKS_655360)
        }
        update { it.copy(shaderChecking = false, shaderCheck = msg) }
        refresh()
    }
    fun dismissJob() { BuildService.clear(ctx); refresh() }
    fun importLibrary(uri: Uri) = BuildService.start(ctx, JobKind.IMPORT_LIBRARY, uri)
    fun importShaders(uri: Uri) = BuildService.start(ctx, JobKind.IMPORT_SHADERS, uri)

    fun played() {
        val now = System.currentTimeMillis()
        prefs.edit().putLong("last_played", now).apply()
        update { it.copy(lastPlayed = now) }
    }

    fun refreshSizes() {
        viewModelScope.launch {
            val s = _ui.value
            val sizes = withContext(Dispatchers.IO) {
                val c = s.report?.chosen
                val inPlace = c != null && !inDumpDir(c.path)
                val dump = Paths.dumpDir
                Sizes(
                    // PKPal's own folder by what a delete frees (Copier.prune keeps a .nup file)
                    dump = if (inPlace) c!!.romfsBytes + c.exefsBytes else if (dump.exists()) runCatching { Copier.prune(dump, emptyList(), dry = true) }.getOrDefault(-1) else -1,
                    dumpInPlace = inPlace,
                    leftover = if (inPlace && dump.exists()) runCatching { Copier.prune(dump, Copier.addOnsBut(dump, emptyList()), dry = true) }.getOrDefault(0) else 0,
                    build = dirSize(Paths.buildDir),
                    library = Paths.gameLibrary(ctx).takeIf { it.isFile }?.length() ?: -1,
                    shaders = dirSize(Paths.shaderCacheDir),
                    saves = if (Paths.saveDir.isDirectory) SaveFolder.current().size() else -1,
                    logs = dirSize(Paths.logsDir),
                    free = runCatching { Storage.freeBytes() }.getOrDefault(-1),
                    nupFile = nupSource(s)?.let { it.path to it.length() },
                )
            }
            update { it.copy(sizes = sizes) }
        }
    }

    /** Deletes the build work area and the installed library (the dump, shaders and saves stay). */
    fun deleteBuild() = viewModelScope.launch {
        withContext(Dispatchers.IO) {
            Paths.buildDir.deleteRecursively(); Paths.buildDir.mkdirs()
            Paths.gameDir(ctx).deleteRecursively()
            BuildService.forgetLibrary(ctx)
        }
        // a finished build or library import is about the library just deleted: the Build page would still show its result
        // ("Game library imported.") or offer to continue a build whose files are gone
        if (job.value.kind == JobKind.BUILD || job.value.kind == JobKind.IMPORT_LIBRARY) BuildService.clear(ctx)
        refresh()
    }

    fun deleteShaders() = viewModelScope.launch {
        withContext(Dispatchers.IO) { Paths.shaderCacheDir.deleteRecursively(); Paths.shaderCacheDir.mkdirs() }
        refresh()
    }

    fun deleteSaves() {
        SaveJob.start(::refresh) { SaveFolder.current().delete(); null }
    }

    /** Deletes <dataRoot>/dump, add-ons too: a copied or unpacked dump, or what a stopped unpack left there. A dump read in place is
     *  not touched, nor a .nup file the player put in there (Copier.prune). */
    fun deleteCopiedDump() = viewModelScope.launch {
        if (job.value.active) return@launch
        update { it.copy(unpack = null) }
        deleting = true
        try {
            withContext(Dispatchers.IO) { runCatching { Copier.prune(Paths.dumpDir, emptyList()) }.onFailure { Log.w(Paths.TAG, "deleting the dump: $it") } }
        } finally { deleting = false }
        if (inDumpDir(_ui.value.dumpPath)) {
            prefs.edit().remove("dump_path").apply()
            update { it.copy(dumpPath = "", report = null) }
        }
        refresh()
    }

    /** The .nup file of the finished unpack in use, while it is still there and can be deleted (all-files access). */
    private fun nupSource(s: UiState): File? = s.unpack?.takeIf { it.done && !it.copy && Storage.hasAllFilesAccess() }?.source
        // never one the game reads in place (NupInPlace): it is still needed
        ?.let(Copier::fileOf)?.takeIf { it.isFile && !org.recompia.pkp.build.NupInPlace.recordFile(Paths.dumpDir).exists() }

    /** Deletes the .nup file of the finished unpack in use (the player asked, to free its space): the unpacked files stay. */
    fun deleteNupSource() = viewModelScope.launch {
        withContext(Dispatchers.IO) { nupSource(_ui.value)?.let { f -> if (!f.delete()) Log.w(Paths.TAG, "cannot delete $f") } }
        refreshSizes()
    }

    /**
     * Deletes the game files in <dataRoot>/dump that are not in use: what a stopped copy or unpack wrote so far, or older game files
     * left there after other game files were chosen. Add-ons are kept, but those a stopped unpack was writing; a .nup file too.
     */
    fun deleteDumpLeftovers() = viewModelScope.launch {
        if (job.value.active) return@launch
        val stopped = _ui.value.unpack?.takeIf { !it.done }
        // Continue goes away at once: it must not start while the files are being deleted
        update { it.copy(unpack = null) }
        deleting = true
        try {
            withContext(Dispatchers.IO) {
                runCatching {
                    if (stopped?.addOnly == true) NupUnpack.deleteAddOnly(stopped)
                    else Copier.prune(Paths.dumpDir, Copier.addOnsBut(Paths.dumpDir, stopped?.addOns.orEmpty()))
                }.onFailure { Log.w(Paths.TAG, "deleting the dump leftovers: $it") }
            }
        } finally { deleting = false }
        if (stopped?.addOnly != true && inDumpDir(_ui.value.dumpPath)) {
            prefs.edit().remove("dump_path").apply()
            update { it.copy(dumpPath = "", report = null) }
        }
        refresh()
    }

    companion object {
        private const val OLD_MOVE = "old_folder_move"

        /** [path] is PKPal's dump folder or inside it: what a copy or unpack replaces. */
        fun inDumpDir(path: String): Boolean = path.isNotEmpty() && File(path).path.lowercase().let { p ->
            val d = Paths.dumpDir.path.lowercase()
            p == d || p.startsWith("$d/")
        }

        fun dirSize(f: File): Long = if (!f.exists()) -1 else f.walkBottomUp().filter { it.isFile }.sumOf { it.length() }

        /** A repo file packed into the APK's assets at build time (app/build.gradle.kts uiAssets); "" when missing. */
        fun readText(ctx: Context, asset: String): String =
            runCatching { ctx.assets.open(asset).bufferedReader().use { it.readText() } }.getOrDefault("")

        /** dump_hashes.json: what this release supports. */
        fun loadSupported(ctx: Context): DumpScanner.Supported = runCatching {
            val arr = JSONObject(readText(ctx, "dump_hashes.json")).getJSONArray("builds")
            DumpScanner.Supported((0 until arr.length()).map { i ->
                val b = arr.getJSONObject(i)
                val r = b.getJSONObject("romfs")
                DumpScanner.Build(b.getString("id"), b.getString("main_build_id").lowercase(), b.getString("version"), r.getLong("files"), r.getLong("bytes"))
            })
        }.getOrDefault(DumpScanner.Supported(emptyList()))
    }
}

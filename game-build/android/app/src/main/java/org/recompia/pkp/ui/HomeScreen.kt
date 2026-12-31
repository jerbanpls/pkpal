// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp.ui

import android.content.Context
import androidx.compose.foundation.Image
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawing
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.layout.wrapContentWidth
import androidx.compose.foundation.layout.windowInsetsPadding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Build
import androidx.compose.material.icons.rounded.CheckCircle
import androidx.compose.material.icons.rounded.Description
import androidx.compose.material.icons.rounded.EmojiEvents
import androidx.compose.material.icons.rounded.FolderOpen
import androidx.compose.material.icons.rounded.Info
import androidx.compose.material.icons.rounded.Lock
import androidx.compose.material.icons.rounded.Person
import androidx.compose.material.icons.rounded.Memory
import androidx.compose.material.icons.rounded.Palette
import androidx.compose.material.icons.rounded.PlayArrow
import androidx.compose.material.icons.rounded.Save
import androidx.compose.material.icons.rounded.Settings
import androidx.compose.material.icons.rounded.SportsEsports
import androidx.compose.material.icons.rounded.Storage
import androidx.compose.material.icons.rounded.TouchApp
import androidx.compose.material.icons.rounded.Warning
import androidx.compose.material.icons.rounded.Refresh
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import androidx.navigation.NavHostController
import org.recompia.pkp.Profiles
import org.recompia.pkp.R
import org.recompia.pkp.Storage

/** Home: the game's state, a large Play button, controller status with the touch controls switch, and the way to everything else. */
@Composable
fun HomeScreen(vm: AppViewModel, nav: NavHostController) {
    val ui by vm.ui.collectAsStateWithLifecycle()
    val job by vm.job.collectAsStateWithLifecycle()
    val wide = isWide()
    val profiles = remember { loadProfiles() }   // read again each time Home comes back from Players
    ArtBackground(sharp = true) {
        val hero: @Composable ColumnScope.() -> Unit = { Hero(vm, ui, job, nav, profiles) }
        val more: @Composable ColumnScope.() -> Unit = {
            UpdateCard { nav.navigate(Routes.UPDATE) }
            HeapNotice(ui)
            ProfilesEntry(profiles) { nav.navigate(Routes.PROFILES) }
            ControllerCard()
            Menu(nav, ui)
        }
        if (wide) {
            Row(Modifier.fillMaxSize().windowInsetsPadding(WindowInsets.safeDrawing).padding(horizontal = 32.dp, vertical = 16.dp),
                horizontalArrangement = Arrangement.spacedBy(32.dp)) {
                Column(Modifier.weight(0.5f).fillMaxSize().verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(20.dp, Alignment.CenterVertically), content = hero)
                Column(Modifier.weight(0.5f).fillMaxSize().verticalScroll(rememberScrollState()).padding(vertical = 8.dp), verticalArrangement = Arrangement.spacedBy(16.dp), content = more)
            }
        } else {
            Column(
                Modifier.fillMaxSize().windowInsetsPadding(WindowInsets.safeDrawing).verticalScroll(rememberScrollState()).padding(16.dp),
                verticalArrangement = Arrangement.spacedBy(16.dp),
            ) {
                Spacer(Modifier.height(24.dp))
                hero()
                Spacer(Modifier.height(8.dp))
                more()
            }
        }
    }
}

@Composable
private fun Hero(vm: AppViewModel, ui: UiState, job: org.recompia.pkp.build.BuildState, nav: NavHostController, profiles: Profiles.Store) {
    val act = activity()
    val running = rememberGameRunning()   // no copy or unpack goes on under the open game
    val saves by SaveJob.state.collectAsStateWithLifecycle()   // Play waits for an import, or the game would write into what it replaces
    Image(painterResource(R.drawable.ui_logo), stringResource(R.string.ui_app_name), Modifier.fillMaxWidth().wrapContentWidth().widthIn(max = 280.dp).fillMaxWidth())
    val adreno = remember { GpuDriver.isAdreno() }
    var driverRead by remember { mutableStateOf(false) }
    val driver = androidx.compose.runtime.produceState<GpuDriver.Meta?>(null, ui.status, ui.session) {
        value = kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) { runCatching { GpuDriver.current() }.getOrNull() }
        driverRead = true
    }.value
    // a copy or unpack stopped part way: Continue it from here too (it leads when there are no game files yet)
    val stopped = ui.unpack?.takeIf { !it.done && !job.active }
    // game files chosen but not usable (moved, deleted, incomplete): the pill names why, as Game files does
    val problem = ui.report?.takeIf { ui.status == GameStatus.DUMP_MISSING && it.chosen == null && !it.empty }?.problems
        ?.firstOrNull { it != DumpScanner.Problem.NoneChosen }
    val (text, color, tint, icon) = when {
        stopped != null && ui.status == GameStatus.DUMP_MISSING ->
            Line(stringResource(if (stopped.copy) R.string.ui_copy_stopped_title else R.string.ui_nup_stopped_title), Rc.warn, Rc.tintWarn, Icons.Rounded.Warning)
        problem != null -> Line(problemView(problem).title, Rc.warn, Rc.tintWarn, Icons.Rounded.Warning)
        else -> statusLine(LocalContext.current, ui.status, job)
    }
    androidx.compose.foundation.layout.FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
        Pill(text, color, tint, icon)
        if (profiles.profiles.size > 1) {
            Pill(stringResource(R.string.ui_profiles_active_pill, profiles.activeProfile().name), Rc.accent, Rc.tintAccent, Icons.Rounded.Person)
        }
        // the game version of the chosen dump ("3.0.0"), from the same check the status comes from
        ui.report?.chosen?.let { c ->
            val v = ui.supported.builds.firstOrNull { it.id == c.build }?.versionText?.substringBefore(' ') ?: c.version
            if (v.isNotEmpty()) Pill(stringResource(R.string.ui_dump_version_pill, v), Rc.text2, Rc.surface2, Icons.Rounded.Storage)
        }
        // the driver the game will start with (chosen in Settings; "missing" only on Adreno, where the system driver shows black)
        if (driver != null) Pill(stringResource(R.string.ui_gpu_home, driverName(driver)), Rc.text2, Rc.surface2, Icons.Rounded.Memory)
        else if (adreno && driverRead) Pill(stringResource(R.string.ui_gpu_none_pill), Rc.warn, Rc.tintWarn, Icons.Rounded.Warning)
    }
    // Adreno without a custom driver: the stock driver shows a black picture in this game (Mesa Turnip is the supported path)
    if (adreno && driverRead && driver == null) {
        Banner(stringResource(R.string.ui_gpu_home_missing), Rc.warn, Rc.tintWarn, Icons.Rounded.Warning)
        RcButton(stringResource(R.string.ui_gpu_home_fix), { nav.navigate(Routes.SETTINGS) }, icon = Icons.Rounded.Memory)
    }
    // above Play and in one row: with both the message and Play in view on a phone held sideways
    if (ui.session?.crashed == true && !running)
        NavRow(Icons.Rounded.Warning, stringResource(R.string.ui_game_crashed), { nav.navigate(Routes.LOGS) }, detail = stringResource(R.string.ui_logs), background = Rc.tintWarn)
    when (ui.status) {
        GameStatus.CHECKING -> PlayButton(stringResource(R.string.ui_play), Icons.Rounded.PlayArrow, enabled = false) {}
        GameStatus.READY -> {
            if (saves.busy) SavesBusyNote()
            PlayButton(stringResource(R.string.ui_play), Icons.Rounded.PlayArrow, enabled = !saves.busy) { play(act, vm) }
        }
        GameStatus.READY_FAKE -> {
            PlayButton(stringResource(R.string.ui_play), Icons.Rounded.PlayArrow, enabled = false) {}
            Text(stringResource(R.string.ui_fake_cannot_play), style = MaterialTheme.typography.bodyMedium, color = Rc.warn)
            RcButton(stringResource(R.string.ui_build_page), { nav.navigate(Routes.BUILD) }, icon = Icons.Rounded.Build)
        }
        GameStatus.NEEDS_BUILD -> PlayButton(stringResource(R.string.ui_build_title), Icons.Rounded.Build) { nav.navigate(Routes.BUILD) }
        GameStatus.NEEDS_REBUILD, GameStatus.DUMP_CHANGED -> {
            PlayButton(stringResource(R.string.ui_rebuild_title), Icons.Rounded.Build) { nav.navigate(Routes.BUILD) }
            Text(stringResource(if (ui.status == GameStatus.DUMP_CHANGED) R.string.ui_rebuild_dump_body else R.string.ui_rebuild_body), style = MaterialTheme.typography.bodyMedium, color = Rc.text2)
        }
        GameStatus.DUMP_MISSING -> {
            val src = stopped?.source
            if (src != null) {
                PlayButton(stringResource(if (stopped.copy) R.string.ui_copy_continue else R.string.ui_nup_continue), Icons.Rounded.Refresh, enabled = !running) { vm.startCopy(src) }
                RcButton(stringResource(R.string.ui_dump_choose_files), { openSetup(vm, nav, SetupStep.DUMP) }, icon = Icons.Rounded.FolderOpen, kind = Kind.QUIET)
            } else PlayButton(stringResource(R.string.ui_dump_choose_files), Icons.Rounded.FolderOpen) { openSetup(vm, nav, SetupStep.DUMP) }
        }
        GameStatus.NO_PERMISSION -> PlayButton(stringResource(R.string.ui_perm_allow), Icons.Rounded.Lock) { Storage.requestAllFilesAccess(act) }
        GameStatus.SHADERS_MISSING -> {
            PlayButton(stringResource(R.string.ui_shaders_title), Icons.Rounded.Palette) { nav.navigate(Routes.BUILD) }
            Text(stringResource(R.string.ui_shaders_needed), style = MaterialTheme.typography.bodyMedium, color = Rc.text2)
            RcButton(stringResource(R.string.ui_play_anyway), { play(act, vm) }, icon = Icons.Rounded.PlayArrow, kind = Kind.QUIET, enabled = !saves.busy)
        }
        GameStatus.BUSY -> {
            Meter(job.percent, org.recompia.pkp.build.BuildService.stepLabel(LocalContext.current, job), "")
            PlayButton(stringResource(R.string.ui_view_progress), Icons.Rounded.Build) { nav.navigate(Routes.BUILD) }
        }
        GameStatus.PAUSED -> {
            PlayButton(stringResource(if (job.kind == org.recompia.pkp.build.JobKind.SHADERS) R.string.ui_shaders_continue else R.string.ui_build_continue),
                Icons.Rounded.Build) { nav.navigate(Routes.BUILD) }
            // the game as it is until the build finishes: the installed library and a usable cache, when there are both
            val ctx = LocalContext.current
            if (remember(job.run) { org.recompia.pkp.GameLauncher.hasGameLibrary(ctx) && org.recompia.pkp.build.BuildService.shaderCachePresent() })
                RcButton(stringResource(R.string.ui_play_anyway), { play(act, vm) }, icon = Icons.Rounded.PlayArrow, kind = Kind.QUIET, enabled = !saves.busy)
        }
    }
    // with game files in use, a stopped job (an add-on unpack, or new game files) is still one press away
    if (stopped?.source != null && ui.status != GameStatus.DUMP_MISSING && ui.status != GameStatus.BUSY)
        RcButton(stringResource(if (stopped.copy) R.string.ui_copy_continue else R.string.ui_nup_continue), { vm.startCopy(stopped.source) }, icon = Icons.Rounded.Refresh, kind = Kind.QUIET, enabled = !running)
    val ctx = LocalContext.current
    val session = ui.session
    if (ui.lastPlayed > 0) Text(
        if (session != null && session.lengthMs >= 60_000) stringResource(R.string.ui_last_played_for, ago(ui.lastPlayed), ctx.duration(session.lengthMs))
        else stringResource(R.string.ui_last_played, ago(ui.lastPlayed)),
        style = MaterialTheme.typography.bodyMedium, color = Rc.text3)
    // the runtime could not load the chosen driver and used the phone's own (runtime/src/os/os_android_vkdriver.cpp)
    if (session?.fallback != null && driver != null) {
        Banner(stringResource(R.string.ui_gpu_fell_back, session.fallback), Rc.warn, Rc.tintWarn, Icons.Rounded.Warning)
        RcButton(stringResource(R.string.ui_gpu_home_fix), { nav.navigate(Routes.SETTINGS) }, icon = Icons.Rounded.Memory)
    }
    // two starts in a row ended before the first frame with a custom driver: offer the way out before the next start
    var loopDismissed by remember { mutableStateOf(false) }
    if (session != null && session.driverActive && session.failedStarts >= 2 && driver != null && !loopDismissed) {
        androidx.compose.material3.AlertDialog(
            onDismissRequest = { loopDismissed = true },
            containerColor = Rc.solidRaised,
            title = { Text(stringResource(R.string.ui_gpu_loop_title), style = MaterialTheme.typography.headlineSmall) },
            text = { Text(stringResource(R.string.ui_gpu_loop_text, driverName(driver)), style = MaterialTheme.typography.bodyLarge, color = Rc.text2) },
            confirmButton = {
                Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    RcButton(stringResource(R.string.ui_gpu_use_system), { loopDismissed = true; vm.useSystemDriver() }, Modifier.fillMaxWidth().initialFocus(), kind = Kind.PRIMARY)
                    RcButton(stringResource(R.string.ui_try_again), { loopDismissed = true; vm.resetDriverFailures(); play(act, vm) }, Modifier.fillMaxWidth())
                    RcButton(stringResource(R.string.ui_gpu_install_other), { loopDismissed = true; vm.resetDriverFailures(); nav.navigate(Routes.SETTINGS) }, Modifier.fillMaxWidth())
                }
            },
        )
    }
}

private data class Line(val text: String, val color: androidx.compose.ui.graphics.Color, val tint: androidx.compose.ui.graphics.Color, val icon: androidx.compose.ui.graphics.vector.ImageVector)

private fun statusLine(ctx: Context, s: GameStatus, job: org.recompia.pkp.build.BuildState): Line = when (s) {
    GameStatus.CHECKING -> Line(ctx.getString(R.string.ui_dump_checking), Rc.info, Rc.tintInfo, Icons.Rounded.Info)
    GameStatus.READY -> Line(ctx.getString(R.string.ui_status_ready), Rc.accent, Rc.tintAccent, Icons.Rounded.CheckCircle)
    GameStatus.READY_FAKE -> Line(ctx.getString(R.string.ui_fake_badge), Rc.warn, Rc.tintWarn, Icons.Rounded.Warning)
    GameStatus.NEEDS_BUILD -> Line(ctx.getString(R.string.ui_status_needs_build), Rc.info, Rc.tintInfo, Icons.Rounded.Info)
    GameStatus.NEEDS_REBUILD -> Line(ctx.getString(R.string.ui_status_needs_rebuild), Rc.warn, Rc.tintWarn, Icons.Rounded.Warning)
    GameStatus.DUMP_CHANGED -> Line(ctx.getString(R.string.ui_status_dump_changed), Rc.warn, Rc.tintWarn, Icons.Rounded.Warning)
    GameStatus.DUMP_MISSING -> Line(ctx.getString(R.string.ui_status_dump_missing), Rc.warn, Rc.tintWarn, Icons.Rounded.Warning)
    GameStatus.NO_PERMISSION -> Line(ctx.getString(R.string.ui_perm_missing), Rc.warn, Rc.tintWarn, Icons.Rounded.Lock)
    GameStatus.SHADERS_MISSING -> Line(ctx.getString(R.string.ui_status_no_shaders), Rc.warn, Rc.tintWarn, Icons.Rounded.Palette)
    GameStatus.BUSY -> Line(ctx.getString(R.string.ui_status_busy, org.recompia.pkp.build.BuildService.stepLabel(ctx, job)), Rc.info, Rc.tintInfo, Icons.Rounded.Build)
    GameStatus.PAUSED -> Line(ctx.getString(when {
        job.session.isNotEmpty() && job.run == org.recompia.pkp.build.RunState.DONE -> R.string.ui_pgo_session_title
        job.kind == org.recompia.pkp.build.JobKind.SHADERS -> R.string.ui_shaders_paused
        else -> R.string.ui_build_paused
    }), Rc.warn, Rc.tintWarn, Icons.Rounded.Build)
}

@Composable
private fun PlayButton(text: String, icon: androidx.compose.ui.graphics.vector.ImageVector, enabled: Boolean = true, onClick: () -> Unit) {
    RcButton(text, onClick, Modifier.fillMaxWidth().widthIn(max = 480.dp).height(76.dp).initialFocus(text to enabled), icon = icon, kind = Kind.PRIMARY, big = true, enabled = enabled)
}

/** The controls in use, and the touch controls switch (OverlayPrefs, the same key as Settings): the whole card toggles it. */
@Composable
private fun ControllerCard() {
    val pads = rememberControllers()
    val ctx = LocalContext.current
    val overlay = remember { org.recompia.pkp.overlay.OverlayPrefs.of(ctx) }
    var touch by remember { mutableStateOf(org.recompia.pkp.overlay.OverlayPrefs.enabled(overlay)) }
    GlassCard(Modifier.fillMaxWidth(), strong = false, padding = 6.dp) {
        // the switch is the touch overlay; the connected pads are its status line (TalkBack reads "Touch controls" as the switch's label)
        SwitchRow(stringResource(R.string.ui_set_touch), touch,
            { touch = it; overlay.edit().putBoolean(org.recompia.pkp.overlay.OverlayPrefs.ENABLED, it).apply() },
            sub = if (pads.isEmpty()) stringResource(R.string.ui_no_controller) else pads.joinToString(", "),
            overline = stringResource(R.string.ui_controls_label),
            icon = if (pads.isEmpty()) Icons.Rounded.TouchApp else Icons.Rounded.SportsEsports)
    }
}

@Composable
fun optionText(o: SettingsModel.Option) = if (o.label != 0) stringResource(o.label) else o.text

/** A choice's options plus the current value as one more chip when the ini holds a value the list does not have ("62%"), so the
 *  current value is always highlighted. */
@Composable
fun choiceOptions(c: SettingsModel.Choice, current: String): List<Pair<String, String>> {
    val base = c.options.map { it.value to optionText(it) }
    if (current.isBlank() || base.any { it.first.equals(current, true) }) return base
    // a percent between the steps ([pkp] resolution worked out from older keys) takes its place in the order, so the stepper moves from it
    val n = current.toIntOrNull()
    if (c.id == SettingsModel.RESOLUTION && n != null) return (base + (current to "$current%")).sortedBy { it.first.toIntOrNull() ?: 0 }
    return base + (current to current)
}

@Composable
private fun Menu(nav: NavHostController, ui: UiState) {
    val ctx = LocalContext.current
    val achievements = remember { Achievements.on(ctx) }   // read again each time Home comes back from Settings or Players
    Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
        NavRow(Icons.Rounded.Settings, stringResource(R.string.ui_settings), { nav.navigate(Routes.SETTINGS) }, detail = stringResource(R.string.ui_settings_detail))
        if (achievements) NavRow(Icons.Rounded.EmojiEvents, stringResource(R.string.ui_mod_achievements), { nav.navigate(Routes.ACHIEVEMENTS) },
            detail = stringResource(R.string.ui_achievements_detail))
        NavRow(Icons.Rounded.Build, stringResource(R.string.ui_build_page), { nav.navigate(Routes.BUILD) }, detail = stringResource(R.string.ui_build_page_detail))
        NavRow(Icons.Rounded.Storage, stringResource(R.string.ui_storage), { nav.navigate(Routes.STORAGE) },
            detail = stringResource(R.string.ui_storage_free, ctx.size(ui.sizes.free)))
        NavRow(Icons.Rounded.Save, stringResource(R.string.ui_saves), { nav.navigate(Routes.SAVES) }, detail = stringResource(R.string.ui_saves_detail))
        NavRow(Icons.Rounded.Description, stringResource(R.string.ui_logs), { nav.navigate(Routes.LOGS) }, detail = stringResource(R.string.ui_logs_detail))
        NavRow(Icons.Rounded.FolderOpen, stringResource(R.string.ui_help_title), { nav.navigate(Routes.HELP) }, detail = stringResource(R.string.ui_help_detail))
        NavRow(Icons.Rounded.Info, stringResource(R.string.ui_about), { nav.navigate(Routes.ABOUT) }, detail = stringResource(R.string.ui_about_detail))
    }
}


/** The file-backed game heap ([memory] section_dir, 8 GB phones) needs free storage; below it the game starts with the zram heap. */
@Composable
private fun HeapNotice(ui: UiState) {
    val short = androidx.compose.runtime.remember(ui.sizes) { DeviceFacts.heapFileShort() }
    if (short) Banner(stringResource(R.string.ui_heap_file_short, PhoneDefaults.HEAP_FILE_FREE_BYTES shr 30), Rc.warn, Rc.tintWarn, Icons.Rounded.Warning)
    val f = ui.facts ?: return
    if (PhoneDefaults.untestedGpu(f)) Text(stringResource(R.string.ui_gpu_untested, f.gpu), style = MaterialTheme.typography.bodyMedium, color = Rc.warn)
    if (!PhoneDefaults.foldClass(f)) Text(stringResource(R.string.ui_defaults_cautious, stringResource(R.string.ui_set_performance)), style = MaterialTheme.typography.bodyMedium, color = Rc.text2)
}

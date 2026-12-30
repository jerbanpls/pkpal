// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp.ui

import android.net.Uri
import androidx.activity.compose.BackHandler
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.animation.AnimatedContent
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.slideInHorizontally
import androidx.compose.animation.slideOutHorizontally
import androidx.compose.animation.togetherWith
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawing
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.layout.wrapContentWidth
import androidx.compose.foundation.layout.windowInsetsPadding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Archive
import androidx.compose.material.icons.rounded.BatteryChargingFull
import androidx.compose.material.icons.rounded.CheckCircle
import androidx.compose.material.icons.rounded.CloudOff
import androidx.compose.material.icons.rounded.Delete
import androidx.compose.material.icons.rounded.Error
import androidx.compose.material.icons.rounded.FolderOpen
import androidx.compose.material.icons.rounded.Info
import androidx.compose.material.icons.rounded.Lock
import androidx.compose.material.icons.rounded.Refresh
import androidx.compose.material.icons.rounded.SportsEsports
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.clearAndSetSemantics
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.recompia.pkp.Paths
import org.recompia.pkp.build.BuildService
import org.recompia.pkp.R
import org.recompia.pkp.Storage
import org.recompia.pkp.build.JobKind
import org.recompia.pkp.build.Nup
import org.recompia.pkp.build.RunState
import java.io.File

/** The first-run wizard: welcome, storage access, game files, build. One glass panel that changes as you go (the launcher's setup page). */
@Composable
fun SetupScreen(vm: AppViewModel, onHelp: () -> Unit = {}, onDone: () -> Unit) {
    val ui by vm.ui.collectAsStateWithLifecycle()
    val step = ui.step
    val wide = isWide()
    val adreno = androidx.compose.runtime.remember { GpuDriver.isAdreno() }
    val steps = wizardSteps(adreno)
    BackHandler(enabled = step != SetupStep.WELCOME) { steps.getOrNull(steps.indexOf(step) - 1)?.let(vm::goTo) }
    // the next page; the shaders page is skipped when a usable cache is already there
    val advance = { from: SetupStep ->
        val next = steps.getOrNull(steps.indexOf(from) + 1)
        if (next == null || (next == SetupStep.SHADERS && org.recompia.pkp.build.BuildService.shaderCachePresent())) onDone() else vm.goTo(next)
    }
    ArtBackground(sharp = true) {
        val panel: @Composable ColumnScope.() -> Unit = {
            AnimatedContent(
                step,
                transitionSpec = {
                    val dir = if (targetState.ordinal > initialState.ordinal) 1 else -1
                    (slideInHorizontally(tween(320)) { it / 5 * dir } + fadeIn(tween(320))) togetherWith
                        (slideOutHorizontally(tween(240)) { -it / 5 * dir } + fadeOut(tween(200)))
                },
                label = "step",
            ) { s ->
                GlassCard(Modifier.fillMaxWidth()) {
                    when (s) {
                        SetupStep.WELCOME -> WelcomeStep(showButton = !wide, onNext = { vm.goTo(SetupStep.PERMISSION) })
                        SetupStep.PERMISSION -> PermissionStep(ui.hasPermission, onBack = { vm.goTo(SetupStep.WELCOME) }, onNext = { vm.goTo(SetupStep.DUMP) })
                        // a library already made for these files: the build page would only say so, so Continue goes past it
                        SetupStep.DUMP -> DumpStep(vm, ui, onBack = { vm.goTo(SetupStep.PERMISSION) }, onHelp = onHelp, onNext = {
                            if (ui.status == GameStatus.READY || ui.status == GameStatus.SHADERS_MISSING) advance(SetupStep.BUILD) else vm.goTo(SetupStep.BUILD)
                        })
                        SetupStep.BUILD -> BuildPanel(vm, inWizard = true, onFinish = { advance(SetupStep.BUILD) },
                            onChangeFiles = { vm.goTo(SetupStep.DUMP) })
                        SetupStep.DRIVER -> DriverStep(onBack = { vm.goTo(SetupStep.BUILD) }, onDone = { advance(SetupStep.DRIVER) })
                        SetupStep.SHADERS -> BuildPanel(vm, inWizard = true, onFinish = onDone, onChangeFiles = { vm.goTo(SetupStep.DUMP) }, shadersStep = true)
                    }
                }
            }
        }
        if (wide) {
            Row(Modifier.fillMaxSize().windowInsetsPadding(WindowInsets.safeDrawing).padding(32.dp), horizontalArrangement = Arrangement.spacedBy(40.dp)) {
                // scrolls on short screens (a 411 dp tall landscape phone cut the step list after step 3)
                androidx.compose.foundation.layout.BoxWithConstraints(Modifier.weight(0.4f).fillMaxHeight()) {
                    Column(Modifier.fillMaxWidth().verticalScroll(rememberScrollState()).heightIn(min = maxHeight), verticalArrangement = Arrangement.Center) {
                        Image(painterResource(R.drawable.ui_logo), stringResource(R.string.ui_app_name), Modifier.fillMaxWidth().wrapContentWidth().widthIn(max = 300.dp).fillMaxWidth())
                        Spacer(Modifier.height(16.dp))
                        Text(stringResource(R.string.ui_tagline), style = MaterialTheme.typography.titleLarge, color = Rc.text2)
                        Spacer(Modifier.height(32.dp))
                        StepList(step, steps)
                    }
                }
                // the welcome's primary action is pinned under the scrolling panel, so it is visible on short screens (cover screen
                // in landscape) without scrolling
                Column(Modifier.weight(0.6f).fillMaxSize(), verticalArrangement = Arrangement.spacedBy(16.dp, Alignment.CenterVertically)) {
                    Column(Modifier.weight(1f, fill = false).verticalScroll(rememberScrollState()), content = panel)
                    if (step == SetupStep.WELCOME) RcButton(stringResource(R.string.ui_get_started), { vm.goTo(SetupStep.PERMISSION) },
                        Modifier.fillMaxWidth().initialFocus(), kind = Kind.PRIMARY, big = true)
                }
            }
        } else {
            androidx.compose.foundation.layout.BoxWithConstraints(Modifier.fillMaxSize().windowInsetsPadding(WindowInsets.safeDrawing)) {
            Column(
                Modifier.fillMaxWidth().verticalScroll(rememberScrollState()).heightIn(min = maxHeight).padding(16.dp),
                horizontalAlignment = Alignment.CenterHorizontally,
                verticalArrangement = Arrangement.spacedBy(16.dp, Alignment.CenterVertically),
            ) {
                Spacer(Modifier.height(8.dp))
                Image(painterResource(R.drawable.ui_logo), stringResource(R.string.ui_app_name), Modifier.width(260.dp))
                StepDots(step, steps)
                panel()
            }
            }
        }
    }
}

/** The wizard's pages on this phone: the driver step exists only on Adreno phones. */
private fun wizardSteps(adreno: Boolean) = SetupStep.entries.filter { it != SetupStep.DRIVER || adreno }

private fun stepName(s: SetupStep) = when (s) {
    SetupStep.WELCOME -> R.string.ui_step_name_welcome
    SetupStep.PERMISSION -> R.string.ui_step_name_storage
    SetupStep.DUMP -> R.string.ui_step_name_files
    SetupStep.BUILD -> R.string.ui_step_name_build
    SetupStep.DRIVER -> R.string.ui_step_name_driver
    SetupStep.SHADERS -> R.string.ui_step_name_shaders
}

@Composable
private fun StepList(current: SetupStep, steps: List<SetupStep>) {
    val at = steps.indexOf(current)
    Column(verticalArrangement = Arrangement.spacedBy(14.dp)) {
        steps.map(::stepName).forEachIndexed { i, name ->
            val done = i < at
            val now = i == at
            Row(verticalAlignment = Alignment.CenterVertically) {
                Box(
                    Modifier.size(32.dp).clip(CircleShape).background(if (done) Rc.accent else if (now) Rc.tintAccent else Rc.surface2),
                    contentAlignment = Alignment.Center,
                ) {
                    if (done) Icon(Icons.Rounded.CheckCircle, null, tint = Rc.onAccent, modifier = Modifier.size(20.dp))
                    else Text("${i + 1}", style = MaterialTheme.typography.labelLarge, color = if (now) Rc.accent else Rc.text3)
                }
                Spacer(Modifier.width(14.dp))
                Text(stringResource(name), style = MaterialTheme.typography.titleMedium, color = if (now) Rc.text else Rc.text3)
            }
        }
    }
}

@Composable
private fun StepDots(current: SetupStep, steps: List<SetupStep>) {
    val at = steps.indexOf(current)
    val label = stringResource(R.string.ui_step_of, at + 1, steps.size, stringResource(stepName(current)))
    Row(Modifier.semantics { contentDescription = label }, horizontalArrangement = Arrangement.spacedBy(8.dp), verticalAlignment = Alignment.CenterVertically) {
        steps.indices.forEach { i ->
            Box(Modifier.height(8.dp).width(if (i == at) 28.dp else 8.dp).clip(CircleShape)
                .background(if (i <= at) Rc.accent else Rc.surface3))
        }
    }
}

@Composable
private fun Fact(icon: androidx.compose.ui.graphics.vector.ImageVector, text: String, color: Color = Rc.accent) {
    Row(horizontalArrangement = Arrangement.spacedBy(14.dp)) {
        Box(Modifier.size(36.dp).clip(CircleShape).background(Rc.surface2), contentAlignment = Alignment.Center) {
            Icon(icon, null, tint = color, modifier = Modifier.size(20.dp))
        }
        Text(text, style = MaterialTheme.typography.bodyLarge, color = Rc.text2, modifier = Modifier.padding(top = 6.dp))
    }
}

/**
 * Adreno only: the Mesa Turnip driver is the supported path there (the stock driver shows a black picture in this game), so the
 * step recommends it and skipping it asks first.
 */
@Composable
private fun DriverStep(onBack: () -> Unit, onDone: () -> Unit) {
    var active by remember { mutableStateOf(runCatching { GpuDriver.current() }.getOrNull() != null) }
    var askSkip by remember { mutableStateOf(false) }
    Heading(stringResource(R.string.ui_gpu_step_title))
    GpuDriverPanel(wizard = true, onChanged = { active = it != null })
    if (active) RcButton(stringResource(R.string.ui_continue), onDone, Modifier.fillMaxWidth().initialFocus(active), icon = Icons.Rounded.CheckCircle, kind = Kind.PRIMARY, big = true)
    else RcButton(stringResource(R.string.ui_gpu_skip), { askSkip = true }, kind = Kind.QUIET)
    RcButton(stringResource(R.string.ui_back), onBack, kind = Kind.QUIET)
    if (askSkip) Confirm(stringResource(R.string.ui_gpu_skip_title), stringResource(R.string.ui_gpu_skip_text), stringResource(R.string.ui_gpu_skip),
        onDone, { askSkip = false })
}

@Composable
private fun WelcomeStep(showButton: Boolean, onNext: () -> Unit) {
    Heading(stringResource(R.string.ui_welcome_title))
    Body(stringResource(R.string.ui_welcome_body))
    Fact(Icons.Rounded.FolderOpen, stringResource(R.string.ui_welcome_dump))
    Fact(Icons.Rounded.CloudOff, stringResource(R.string.ui_welcome_no_download))
    Fact(Icons.Rounded.BatteryChargingFull, stringResource(R.string.ui_welcome_time), Rc.warn)
    Text(stringResource(R.string.ui_supported), style = MaterialTheme.typography.bodySmall, color = Rc.text3)
    if (showButton) RcButton(stringResource(R.string.ui_get_started), onNext, Modifier.fillMaxWidth().initialFocus(), kind = Kind.PRIMARY, big = true)
}

@Composable
private fun PermissionStep(granted: Boolean, onBack: () -> Unit, onNext: () -> Unit) {
    val act = activity()
    Heading(stringResource(R.string.ui_perm_title))
    Body(stringResource(R.string.ui_perm_body, shown(Paths.dataRoot.path)))
    if (granted) Pill(stringResource(R.string.ui_perm_granted), Rc.accent, Rc.tintAccent, Icons.Rounded.CheckCircle)
    else Pill(stringResource(R.string.ui_perm_missing), Rc.warn, Rc.tintWarn, Icons.Rounded.Lock)
    if (granted) RcButton(stringResource(R.string.ui_continue), onNext, Modifier.fillMaxWidth().initialFocus(granted), kind = Kind.PRIMARY, big = true)
    else RcButton(stringResource(R.string.ui_perm_allow), { Storage.requestAllFilesAccess(act) }, Modifier.fillMaxWidth().initialFocus(granted), kind = Kind.PRIMARY, big = true)
    RcButton(stringResource(R.string.ui_back), onBack, kind = Kind.QUIET)
}

// ---- game files --------------------------------------------------------------------------------------------------------------

@Composable
private fun DumpStep(vm: AppViewModel, ui: UiState, onBack: () -> Unit, onNext: () -> Unit, onHelp: () -> Unit) {
    val job by vm.job.collectAsStateWithLifecycle()
    val picker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri: Uri? -> uri?.let(vm::pickedTree) }
    var changing by rememberSaveable { mutableStateOf(false) }
    // a .nup has no MIME type of its own: any file is offered, and its header is checked before the confirm card
    val pickNup = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri: Uri? -> uri?.let(vm::pickedNup) }
    var askDelete by rememberSaveable { mutableStateOf(false) }
    // a finished copy or unpack shows its result, not the chooser it was started from (which keeps a failed one's error in view);
    // kept across a rotation, which would otherwise take the finished job for a new one
    val lastRun = rememberSaveable { mutableStateOf(job.run) }
    // folders and .nup files on this phone, found in the background (no storage read while the screen draws)
    val found by androidx.compose.runtime.produceState(emptyList<Pair<File, Boolean>>(), ui.hasPermission, ui.supported) {
        value = if (ui.hasPermission) withContext(Dispatchers.IO) { findDumps(ui.supported) } else emptyList()
    }
    androidx.compose.runtime.LaunchedEffect(job.run) {
        if (lastRun.value != job.run && job.kind == JobKind.COPY_DUMP && job.run == RunState.DONE) changing = false
        lastRun.value = job.run
    }
    // a remembered folder with no game files left in it (deleted, or the card removed) is a fresh start
    val report = ui.report?.takeUnless { r -> r.chosen == null && r.empty }
    // a .nup unpack or folder copy that was cancelled, cut off or failed part way: its files are missing because it stopped, not
    // because the dump is bad; a good dump chosen elsewhere is still shown as chosen, with the stopped job offered there
    val stopped = ui.unpack?.takeIf { !it.done }
    if (rememberGameRunning() && !job.active) {   // it reads these files: none are chosen, copied over or deleted under it
        GameRunningNote()
        RcButton(stringResource(R.string.ui_back), onBack, kind = Kind.QUIET)
        return
    }
    when {
        job.kind == JobKind.COPY_DUMP && job.active -> JobProgress(vm, job, if (job.step == "unpack" || job.step == "addons") R.string.ui_unpack_title else R.string.ui_copy_title)
        ui.nupOffer != null -> NupOfferCard(vm, ui, ui.nupOffer, job.active) { pickNup.launch(arrayOf("*/*")) }
        ui.pendingCopy != null -> CopyOffer(vm, ui, ui.pendingCopy)
        ui.scanning -> {
            Heading(stringResource(R.string.ui_dump_checking))
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(14.dp)) {
                CircularProgressIndicator(Modifier.size(24.dp), color = Rc.accent, strokeWidth = 3.dp)
                Mono(ui.dumpPath)
            }
        }
        report?.chosen != null && !changing && (stopped == null || stopped.addOnly || !AppViewModel.inDumpDir(report.path)) ->
            DumpGood(vm, ui, report, job.active, onNext = onNext, onChange = { changing = true }, onDeleteStopped = { askDelete = true })
        else -> {
            // a stopped add-on unpack belongs to the game files in use (DumpGood): changing them is a plain choice
            val stopped = stopped?.takeUnless { it.addOnly && report?.chosen != null }
            Heading(stringResource(when {
                stopped != null -> if (stopped.copy) R.string.ui_copy_stopped_title else R.string.ui_nup_stopped_title
                report != null && report.chosen == null -> R.string.ui_dump_bad_title
                else -> R.string.ui_dump_title
            }))
            if (stopped != null) {
                if (stopped.source != null) Body(stringResource(if (stopped.copy) R.string.ui_copy_stopped_body else R.string.ui_nup_stopped_body))
                StoppedActions(vm, stopped, job.active, primary = true) { askDelete = true }
            } else if (report != null && report.chosen == null) {
                report.problems.forEach { ProblemCard(problemView(it)) }
                // the place the player has to put something back: a .nup file read in place is that file, else the folder
                Mono(report.problems.filterIsInstance<DumpScanner.Problem.NupGone>().firstOrNull()?.path ?: report.path)
                RcButton(stringResource(R.string.ui_dump_check_again), { vm.useDump(report.path, ui.dumpMode) }, icon = Icons.Rounded.Refresh)
            } else Body(stringResource(R.string.ui_dump_body))
            if (job.kind == JobKind.COPY_DUMP && job.error.isNotEmpty()) Banner(job.error, Rc.danger, Rc.tintDanger, Icons.Rounded.Error)
            // what is on this phone first; a stopped job's Continue leads (the choosers are second); a stopped unpack whose .nup file
            // was damaged (its stamp forgot it) leads with another .nup file
            // PKPal's own folder only while other game files are in use (it is never offered to fix itself)
            FoundDumps(found.filter { (f, _) -> f.path != ui.dumpPath || (report?.chosen == null && f.path != Paths.dumpDir.path) }) { f, nup ->
                if (nup) vm.pickedNup(Uri.fromFile(f)) else { changing = false; vm.useDump(f.path, DumpMode.IN_PLACE) }
            }
            val nupFirst = stopped != null && !stopped.copy && stopped.source == null
            val folderFirst = !nupFirst && stopped?.source == null
            val folder = @Composable {
                RcButton(stringResource(R.string.ui_dump_choose), { picker.launch(null) }, Modifier.fillMaxWidth().then(if (folderFirst) Modifier.initialFocus() else Modifier),
                    icon = Icons.Rounded.FolderOpen, kind = if (folderFirst) Kind.PRIMARY else Kind.SECONDARY, big = folderFirst)
            }
            if (!nupFirst) folder()
            RcButton(stringResource(R.string.ui_dump_choose_nup), { pickNup.launch(arrayOf("*/*")) }, Modifier.fillMaxWidth().then(if (nupFirst) Modifier.initialFocus() else Modifier),
                icon = Icons.Rounded.Archive, kind = if (nupFirst) Kind.PRIMARY else Kind.SECONDARY, big = nupFirst)
            if (nupFirst) folder()
            RcButton(stringResource(R.string.ui_help_title), onHelp, icon = Icons.Rounded.Info, kind = Kind.QUIET)
            if (changing) RcButton(stringResource(R.string.ui_cancel), { changing = false }, kind = Kind.QUIET)
            DumpDetails(report, ui.dumpMode == DumpMode.IN_PLACE)
            Text(stringResource(R.string.ui_dump_legal), style = MaterialTheme.typography.bodySmall, color = Rc.text3)
            // while changing, Cancel goes back to the game files in use; Back (to storage access) would leave them behind
            if (!changing) RcButton(stringResource(R.string.ui_back), onBack, kind = Kind.QUIET)
        }
    }
    if (askDelete) DeleteLeftoversConfirm(vm, ui) { askDelete = false }
}

/** A copy or unpack stopped part way: Continue (when its source is known) and Delete, the same on Game files, Home and Storage. */
@Composable
fun StoppedActions(vm: AppViewModel, st: org.recompia.pkp.build.NupUnpack.Stamp, busy: Boolean, primary: Boolean, onDelete: () -> Unit) {
    st.source?.let { src ->
        RcButton(stringResource(if (st.copy) R.string.ui_copy_continue else R.string.ui_nup_continue), { vm.startCopy(src) },
            if (primary) Modifier.fillMaxWidth().initialFocus() else Modifier, icon = Icons.Rounded.Refresh,
            kind = if (primary) Kind.PRIMARY else Kind.SECONDARY, big = primary, enabled = !busy)
    }
    RcButton(stringResource(if (st.copy) R.string.ui_copy_delete else R.string.ui_nup_delete), onDelete,
        if (primary) Modifier.fillMaxWidth() else Modifier, icon = Icons.Rounded.Delete, kind = if (primary) Kind.SECONDARY else Kind.QUIET, enabled = !busy)
}

/** The question before [AppViewModel.deleteDumpLeftovers]: what a stopped job wrote so far, or older game files. */
@Composable
fun DeleteLeftoversConfirm(vm: AppViewModel, ui: UiState, onDismiss: () -> Unit) {
    val st = ui.unpack?.takeIf { !it.done }
    val dir = shown(Paths.dumpDir.path)
    Confirm(
        stringResource(when { st == null -> R.string.ui_dump_leftover_delete; st.copy -> R.string.ui_copy_delete; else -> R.string.ui_nup_delete }),
        stringResource(when { st == null -> R.string.ui_dump_leftover_delete_text; st.copy -> R.string.ui_copy_delete_text; else -> R.string.ui_nup_delete_text }, dir),
        stringResource(R.string.ui_delete), { vm.deleteDumpLeftovers() }, onDismiss)
}

/** Folders on this phone that look like a dump, and .nup packages (a quick look in the usual places), so most players need no picker at all. */
@Composable
private fun FoundDumps(found: List<Pair<File, Boolean>>, onUse: (File, Boolean) -> Unit) {
    if (found.isEmpty()) return
    SectionTitle(stringResource(R.string.ui_dump_found))
    found.forEach { (f, nup) ->
        val name = if (f.path == Paths.dumpDir.path) stringResource(R.string.ui_dump_found_own) else f.name
        NavRow(if (nup) Icons.Rounded.Archive else Icons.Rounded.SportsEsports, name, { onUse(f, nup) }, detail = shown(f.path))
    }
}

// a folder with something in exefs/, base/ or updates/: the app recreates an empty dump/exefs, which must not be listed as found
private fun looksLikeDump(f: File) = listOf("exefs", "base", "updates").any { File(f, it).list()?.isNotEmpty() == true }

/** Each found folder or .nup (true). PKPal's own folder only when its game files are usable on their own ([want]). */
private fun findDumps(want: DumpScanner.Supported): List<Pair<File, Boolean>> {
    val root = File("/storage/emulated/0")
    val out = mutableListOf<File>()
    fun look(dir: File, depth: Int) {
        if (out.size >= 6) return
        for (c in dir.listFiles()?.filter { it.isDirectory && !it.name.startsWith(".") && it.name != "Android" }.orEmpty()) {
            if (looksLikeDump(c)) out += c else if (depth > 0) look(c, depth - 1)
        }
    }
    if (looksLikeDump(Paths.dumpDir) && DumpScanner.scan(Paths.dumpDir.path, want).chosen != null) out += Paths.dumpDir
    look(root, 2)
    // a .nup in Download or at the top of the storage, known by its header whatever its name
    for (dir in listOf(File(root, "Download"), root)) out += dir.listFiles()?.filter { it.isFile && Nup.isNup(it) }.orEmpty()
    return out.distinctBy { it.path }.map { it to it.isFile }
}

@Composable
private fun DumpGood(vm: AppViewModel, ui: UiState, report: DumpScanner.Report, busy: Boolean, onNext: () -> Unit, onChange: () -> Unit, onDeleteStopped: () -> Unit) {
    val ctx = LocalContext.current
    val c = report.chosen!!
    Heading(stringResource(R.string.ui_dump_ok_title))
    Row(horizontalArrangement = Arrangement.spacedBy(14.dp)) {
        Icon(Icons.Rounded.CheckCircle, null, tint = Rc.accent, modifier = Modifier.size(28.dp))
        Column {
            // the game version ("Version 3.0.0"), else what the files are ("Update 655360")
            val version = ui.supported.builds.firstOrNull { it.id == c.build }?.versionText?.substringBefore(' ')
            Text((version?.let { stringResource(R.string.ui_dump_version, it) } ?: candidateName(c)) + aocSuffix(report), style = MaterialTheme.typography.titleMedium, color = Rc.text)
            Mono(c.path)
        }
    }
    val size = c.exefsBytes + c.romfsBytes
    val free = ui.sizes.free
    val inPlace = ui.dumpMode == DumpMode.IN_PLACE
    val nup = report.nup.isNotEmpty()
    Banner(
        when {
            inPlace -> stringResource(R.string.ui_dump_in_place, ctx.size(size))
            nup -> stringResource(R.string.ui_dump_nup_in_place, shown(report.nup))
            ui.unpack?.let { !it.copy && !it.addOnly } == true -> stringResource(R.string.ui_dump_unpacked, shown(Paths.dumpDir.path))
            else -> stringResource(R.string.ui_dump_copied, shown(Paths.dumpDir.path))
        },
        Rc.info, Rc.tintInfo, Icons.Rounded.FolderOpen,
    )
    if (nup) Banner(stringResource(R.string.ui_dump_nup_keep), Rc.warn, Rc.tintWarn, Icons.Rounded.Info)
    Text(if (nup) stringResource(R.string.ui_dump_sizes_nup, ctx.size(size - report.nupBytes), ctx.size(report.nupBytes), ctx.size(free))
        else stringResource(R.string.ui_dump_sizes, ctx.size(size), ctx.size(free)), style = MaterialTheme.typography.bodyMedium, color = Rc.text2)
    RcButton(stringResource(R.string.ui_continue), onNext, Modifier.fillMaxWidth().initialFocus(), kind = Kind.PRIMARY, big = true)
    FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
        RcButton(stringResource(R.string.ui_change), onChange, icon = Icons.Rounded.FolderOpen)
        if (inPlace && !c.path.startsWith(Paths.dataRoot.path)) RcButton(stringResource(R.string.ui_dump_copy_instead), vm::copyInPlaceDump, kind = Kind.QUIET, enabled = !busy)
        if (nup) RcButton(stringResource(R.string.ui_dump_nup_unpack_all), vm::unpackNupWhole, kind = Kind.QUIET, enabled = !busy)
    }
    if (nup) Text(stringResource(R.string.ui_dump_nup_unpack_all_hint, ctx.size(report.nupBytes)), style = MaterialTheme.typography.bodySmall, color = Rc.text3)
    // game files read in place, while PKPal's folder still holds others: a copy or unpack stopped part way (continued or deleted
    // here), or older game files (after a switch to these) that take space until deleted
    val stopped = ui.unpack?.takeIf { !it.done }
    if (!AppViewModel.inDumpDir(c.path) || stopped?.addOnly == true) {
        if (stopped != null) {
            Banner(stringResource(if (stopped.copy) R.string.ui_copy_stopped_left else R.string.ui_nup_stopped_left, shown(Paths.dumpDir.path)), Rc.warn, Rc.tintWarn, Icons.Rounded.Info)
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) { StoppedActions(vm, stopped, busy, primary = false, onDelete = onDeleteStopped) }
        } else if (ui.sizes.leftover > 0) {
            Banner(stringResource(R.string.ui_dump_leftover, shown(Paths.dumpDir.path), ctx.size(ui.sizes.leftover)), Rc.warn, Rc.tintWarn, Icons.Rounded.Info)
            RcButton(stringResource(R.string.ui_dump_leftover_delete), onDeleteStopped, icon = Icons.Rounded.Delete, kind = Kind.QUIET, enabled = !busy)
        }
    }
    // a finished unpack in use: its .nup file is no longer needed, and deleting it frees as much again
    val src = ui.sizes.nupFile
    var askNup by rememberSaveable { mutableStateOf(false) }
    if (src != null && AppViewModel.inDumpDir(c.path)) {
        RcButton(stringResource(R.string.ui_nup_delete_source, ctx.size(src.second)), { askNup = true }, icon = Icons.Rounded.Delete, kind = Kind.QUIET, enabled = !busy)
        if (askNup) Confirm(stringResource(R.string.ui_nup_delete_source_title), stringResource(R.string.ui_nup_delete_source_text, shown(src.first)),
            stringResource(R.string.ui_delete), { vm.deleteNupSource() }, { askNup = false })
    }
    DumpDetails(report, inPlace)
}

/** The free space an unpack needs ([need], the check's own) next to what is free; never "needs 0 B". */
@Composable
private fun spaceNeeded(need: Long, free: Long): String {
    val ctx = LocalContext.current
    return if (need <= 0) stringResource(R.string.ui_nup_offer_space_none, ctx.size(free)) else stringResource(R.string.ui_nup_offer_space, ctx.size(need), ctx.size(free))
}

/** The game files in <dataRoot>/dump (or a folder inside it) are the ones in use, so a new copy or unpack there replaces them. */
private fun replacesDump(ui: UiState) = AppViewModel.inDumpDir(ui.dumpPath) && ui.report?.chosen != null

@Composable
private fun NupOfferCard(vm: AppViewModel, ui: UiState, o: NupOffer, busy: Boolean, pickNup: () -> Unit) {
    val ctx = LocalContext.current
    Heading(stringResource(if (o.error != null) R.string.ui_nup_offer_bad_title else R.string.ui_nup_offer_title))
    when {
        o.checking -> Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(14.dp)) {
            CircularProgressIndicator(Modifier.size(24.dp), color = Rc.accent, strokeWidth = 3.dp)
            Body(stringResource(R.string.ui_nup_offer_checking))
        }
        o.error != null -> {
            Banner(o.error, Rc.danger, Rc.tintDanger, Icons.Rounded.Error)
            RcButton(stringResource(R.string.ui_nup_choose_other), pickNup, Modifier.fillMaxWidth().initialFocus(), icon = Icons.Rounded.Archive, kind = Kind.PRIMARY, big = true)
        }
        else -> {
            // the space figures are the check's own: what it writes and a spare, less what it replaces or keeps
            if (o.inPlace.isNotEmpty()) {
                Body(stringResource(R.string.ui_nup_offer_body_in_place, shown(Paths.dumpDir.path), ctx.size(o.total), ctx.size(o.stored)))
                Body(spaceNeeded(o.need, o.free))
                if (o.frees > 0) Body(stringResource(R.string.ui_nup_offer_frees, ctx.size(o.frees)))
                Banner(stringResource(R.string.ui_dump_nup_keep), Rc.warn, Rc.tintWarn, Icons.Rounded.Info)
            } else if (o.addOnly) Body(stringResource(R.string.ui_nup_offer_addons_body, shown(Paths.dumpDir.path), ctx.size(o.total), ctx.size(o.free)))
            else {
                Body(stringResource(R.string.ui_nup_offer_body, shown(Paths.dumpDir.path), ctx.size(o.total)))
                Body(spaceNeeded(o.need, o.free))
            }
            Body(when (o.addOns) {
                0 -> stringResource(R.string.ui_nup_offer_no_addons)
                1 -> stringResource(R.string.ui_nup_offer_one_addon)
                else -> stringResource(R.string.ui_nup_offer_addons, o.addOns)
            })
            if (o.resume) Body(stringResource(R.string.ui_nup_offer_resume))
            else if (o.same && !o.addOnly) Body(stringResource(R.string.ui_nup_offer_same, shown(Paths.dumpDir.path)))
            else if (replacesDump(ui) && !o.addOnly) Banner(stringResource(R.string.ui_offer_replaces, shown(Paths.dumpDir.path)), Rc.warn, Rc.tintWarn, Icons.Rounded.Info)
            RcButton(stringResource(R.string.ui_nup_offer_start), { vm.startNup(o) }, Modifier.fillMaxWidth().initialFocus(),
                icon = Icons.Rounded.Archive, kind = Kind.PRIMARY, big = true, enabled = !busy)
        }
    }
    RcButton(stringResource(if (o.error != null) R.string.ui_back else R.string.ui_cancel), vm::cancelNup, kind = Kind.QUIET)
}

@Composable
private fun CopyOffer(vm: AppViewModel, ui: UiState, uri: Uri) {
    val ctx = LocalContext.current
    Heading(stringResource(R.string.ui_copy_offer_title))
    // about the size of the game files this release needs (the add-ons come on top)
    Body(stringResource(R.string.ui_copy_offer_body, shown(Paths.dumpDir.path), ctx.size(ui.sizes.free), ctx.size(ui.supported.builds.firstOrNull()?.romfsBytes ?: -1)))
    if (replacesDump(ui)) Banner(stringResource(R.string.ui_offer_replaces, shown(Paths.dumpDir.path)), Rc.warn, Rc.tintWarn, Icons.Rounded.Info)
    RcButton(stringResource(R.string.ui_copy_start), { vm.startCopy(uri) }, Modifier.fillMaxWidth().initialFocus(), kind = Kind.PRIMARY, big = true,
        enabled = !vm.job.collectAsStateWithLifecycle().value.active)
    RcButton(stringResource(R.string.ui_cancel), vm::cancelCopy, kind = Kind.QUIET)
}

@Composable
private fun DumpDetails(report: DumpScanner.Report?, inPlace: Boolean) {
    var open by rememberSaveable { mutableStateOf(false) }
    RcButton(stringResource(if (open) R.string.ui_hide_details else R.string.ui_show_details), { open = !open }, kind = Kind.QUIET)
    if (!open) return
    Column(Modifier.fillMaxWidth().clip(androidx.compose.foundation.shape.RoundedCornerShape(Rc.radiusSm)).background(Rc.sunken).padding(16.dp),
        verticalArrangement = Arrangement.spacedBy(10.dp)) {
        report?.problems?.map { problemView(it) }?.forEach { v ->
            if (v.items.isNotEmpty()) {
                Text(stringResource(R.string.ui_dump_missing_title), style = MaterialTheme.typography.titleSmall, color = Rc.text)
                v.items.take(12).forEach { Mono("\u2022 $it") }
                if (v.items.size > 12) Mono(stringResource(R.string.ui_more_items, v.items.size - 12))
            }
            if (v.detail.isNotEmpty()) Text(v.detail, style = MaterialTheme.typography.bodySmall, color = Rc.text2)
        }
        report?.candidates?.forEach { c ->
            val used = report.chosen?.path == c.path
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text(candidateName(c), style = MaterialTheme.typography.titleSmall, color = Rc.text, modifier = Modifier.weight(1f))
                when {
                    used -> Pill(stringResource(R.string.ui_dump_will_use), Rc.accent, Rc.tintAccent)
                    c.ok -> Pill(stringResource(R.string.ui_dump_valid_older), Rc.text2, Rc.surface2)
                    report.chosen != null -> Pill(stringResource(R.string.ui_dump_not_needed), Rc.text2, Rc.surface2)
                    else -> Pill(stringResource(R.string.ui_dump_incomplete), Rc.danger, Rc.tintDanger)
                }
            }
            Mono(c.path)
            if (report.chosen == null || used) c.checks.forEach { k ->
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    Icon(if (k.ok) Icons.Rounded.CheckCircle else Icons.Rounded.Error, null, tint = if (k.ok) Rc.accent else Rc.danger, modifier = Modifier.size(16.dp))
                    Text(checkText(k), style = MaterialTheme.typography.bodySmall, color = Rc.text2)
                }
            }
        }
        Text(LAYOUT, style = MaterialTheme.typography.bodySmall.copy(fontFamily = androidx.compose.ui.text.font.FontFamily.Monospace), color = Rc.text3,
            softWrap = false, modifier = Modifier.horizontalScroll(rememberScrollState()))
        Text(stringResource(R.string.ui_dump_detail_decrypted), style = MaterialTheme.typography.bodySmall, color = Rc.text2)
        if (inPlace) Text(stringResource(R.string.ui_dump_detail_readonly), style = MaterialTheme.typography.bodySmall, color = Rc.text2)
    }
}

private const val LAYOUT = """Game/
  base/
    exefs/    main, sdk, subsdk0, rtld, main.npdm
    romfs/
  updates/<version>/
    exefs/
    romfs/
  aoc/<add-on id>/romfs/    optional"""

@Composable
fun candidateName(c: DumpScanner.Candidate): String = when (c.kind) {
    "base" -> stringResource(R.string.ui_dump_base)
    "update" -> stringResource(R.string.ui_dump_update, c.version)
    else -> stringResource(R.string.ui_dump_folder)
}

@Composable
private fun aocSuffix(r: DumpScanner.Report): String = when (r.aoc.size) {
    0 -> ""
    1 -> ", " + stringResource(R.string.ui_dump_one_addon)
    else -> ", " + stringResource(R.string.ui_dump_addons, r.aoc.size)
}

@Composable
private fun checkText(k: DumpScanner.Check): String = when (k.kind) {
    DumpScanner.CheckKind.FILE -> k.arg
    DumpScanner.CheckKind.ROMFS_DIR -> "romfs/"
    DumpScanner.CheckKind.ROMFS_NOT_EMPTY -> stringResource(R.string.ui_check_romfs_not_empty)
    DumpScanner.CheckKind.ROMFS_GAME_DATA -> stringResource(R.string.ui_check_romfs_game_data)
    DumpScanner.CheckKind.ROMFS_COMPLETE -> stringResource(R.string.ui_check_romfs_complete) + if (k.arg.isNotEmpty()) " (${k.arg})" else ""
    DumpScanner.CheckKind.ROMFS_COMPLETED_FROM -> stringResource(R.string.ui_check_romfs_from, shown(k.arg))
    DumpScanner.CheckKind.TEXT_MODE -> stringResource(R.string.ui_check_text_mode, k.arg)
    DumpScanner.CheckKind.VERSION -> stringResource(R.string.ui_check_version, k.arg)
    DumpScanner.CheckKind.OLDER -> stringResource(R.string.ui_check_older)
}

/** A dump problem as the player reads it: one short line, one short line per fix, the named items and the long text behind Show details. */
data class ProblemView(val title: String, val fixes: List<String>, val items: List<String>, val detail: String)

@Composable
private fun ProblemCard(v: ProblemView) {
    Banner(v.title, Rc.danger, Rc.tintDanger, Icons.Rounded.Error)
    if (v.fixes.isNotEmpty()) {
        Text(stringResource(R.string.ui_dump_fix_title), style = MaterialTheme.typography.titleSmall, color = Rc.text)
        v.fixes.forEach { f ->
            Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                Text("\u2022", style = MaterialTheme.typography.bodyMedium, color = Rc.accent, modifier = Modifier.clearAndSetSemantics { })
                Text(f, style = MaterialTheme.typography.bodyMedium, color = Rc.text2)
            }
        }
    }
}

@Composable
fun problemView(p: DumpScanner.Problem): ProblemView = when (p) {
    DumpScanner.Problem.NoneChosen -> ProblemView(stringResource(R.string.ui_dump_err_none), emptyList(), emptyList(), "")
    DumpScanner.Problem.NotFound -> ProblemView(stringResource(R.string.ui_dump_err_not_found), listOf(stringResource(R.string.ui_dump_fix_pick_again)), emptyList(), "")
    DumpScanner.Problem.NoLayout -> ProblemView(stringResource(R.string.ui_dump_err_no_layout_short), listOf(stringResource(R.string.ui_dump_fix_layout)), emptyList(), stringResource(R.string.ui_dump_err_no_layout))
    is DumpScanner.Problem.Incomplete -> {
        val missing = p.needFiles - p.files   // p.missing lists only the player's own empty files, not the count
        ProblemView(
            if (missing > 0) stringResource(R.string.ui_dump_err_files_missing, missing, p.needFiles) else stringResource(R.string.ui_dump_err_bytes_short, p.gb, p.needGb),
            listOf(stringResource(R.string.ui_dump_fix_copy_missing), stringResource(R.string.ui_dump_fix_base_next), stringResource(R.string.ui_dump_fix_merged)),
            p.missing.map { "romfs/$it" },
            stringResource(R.string.ui_dump_err_incomplete, shown(p.romfs), p.files, p.needFiles, p.gb, p.needGb),
        )
    }
    is DumpScanner.Problem.TextMode -> ProblemView(stringResource(R.string.ui_dump_err_text_mode_short), listOf(stringResource(R.string.ui_dump_fix_binary)), p.files, stringResource(R.string.ui_dump_err_text_mode))
    is DumpScanner.Problem.Older -> ProblemView(stringResource(R.string.ui_dump_err_older_short), listOf(stringResource(R.string.ui_dump_fix_update, p.version)), emptyList(), "")
    is DumpScanner.Problem.BaseOnly -> ProblemView(stringResource(R.string.ui_dump_err_base_only_short), listOf(stringResource(R.string.ui_dump_fix_update, p.version)), emptyList(), "")
    is DumpScanner.Problem.Different -> ProblemView(stringResource(R.string.ui_dump_err_different_short), listOf(stringResource(R.string.ui_dump_fix_needs, p.versionText)), emptyList(), "")
    is DumpScanner.Problem.RomfsBad -> ProblemView(stringResource(R.string.ui_dump_err_romfs_short), listOf(stringResource(R.string.ui_dump_fix_dump_again), stringResource(R.string.ui_dump_fix_binary)), p.missing, "")
    is DumpScanner.Problem.NupGone -> ProblemView(
        stringResource(if (p.changed) R.string.ui_dump_err_nup_changed else R.string.ui_dump_err_nup_gone),
        listOf(stringResource(R.string.ui_dump_fix_nup_back), stringResource(R.string.ui_dump_fix_nup_choose)),
        emptyList(),   // its path is shown under the card
        stringResource(R.string.ui_dump_err_nup_detail),
    )
    is DumpScanner.Problem.NothingUsable -> ProblemView(stringResource(R.string.ui_dump_err_nothing_short), listOf(stringResource(R.string.ui_dump_fix_layout)), p.missing, stringResource(R.string.ui_dump_err_nothing))
}

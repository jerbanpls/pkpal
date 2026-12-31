// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp.ui

import android.content.Context
import android.net.Uri
import android.provider.DocumentsContract
import android.util.Log
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Delete
import androidx.compose.material.icons.rounded.Download
import androidx.compose.material.icons.rounded.Error
import androidx.compose.material.icons.rounded.FolderOpen
import androidx.compose.material.icons.rounded.Upload
import androidx.compose.material.icons.rounded.Warning
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.recompia.pkp.Paths
import org.recompia.pkp.Profiles
import org.recompia.pkp.R
import org.recompia.pkp.SaveFolder
import org.recompia.pkp.SaveImport
import org.recompia.pkp.build.Copier
import org.recompia.pkp.build.FileNode
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.zip.ZipEntry
import java.util.zip.ZipInputStream
import java.util.zip.ZipOutputStream

/** A yes/no question; the safe answer has the focus. */
@Composable
fun Confirm(title: String, text: String, yes: String, onYes: () -> Unit, onDismiss: () -> Unit) {
    AlertDialog(
        onDismissRequest = onDismiss,
        containerColor = Rc.solidRaised,
        title = { Text(title, style = MaterialTheme.typography.headlineSmall) },
        text = { Text(text, style = MaterialTheme.typography.bodyLarge, color = Rc.text2) },
        confirmButton = { RcButton(yes, { onDismiss(); onYes() }, kind = Kind.DANGER) },
        dismissButton = { RcButton(stringResource(R.string.ui_cancel), onDismiss, Modifier.initialFocus()) },
    )
}

@Composable
private fun SizeRow(label: String, size: String, detail: String? = null, action: (@Composable () -> Unit)? = null) {
    Column(Modifier.fillMaxWidth().padding(horizontal = 12.dp, vertical = 8.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
        Row {
            Text(label, style = MaterialTheme.typography.titleMedium, color = Rc.text, modifier = Modifier.weight(1f))
            Text(size, style = MaterialTheme.typography.titleMedium, color = Rc.text2)
        }
        if (detail != null) Text(detail, style = MaterialTheme.typography.bodySmall, color = Rc.text3)
        action?.invoke()
    }
}

@Composable
fun StorageScreen(vm: AppViewModel, onBack: () -> Unit) {
    val ui by vm.ui.collectAsStateWithLifecycle()
    val ctx = LocalContext.current
    val job by vm.job.collectAsStateWithLifecycle()
    val s = ui.sizes
    var ask by androidx.compose.runtime.saveable.rememberSaveable { mutableStateOf<String?>(null) }
    val running = rememberGameRunning()
    val saves by SaveJob.state.collectAsStateWithLifecycle()
    val locked = running || job.active || saves.busy   // the open game or a job reads and writes these
    LaunchedEffect(Unit) { vm.refreshSizes() }
    Page(stringResource(R.string.ui_storage), onBack, side = {
        if (running) GameRunningNote()
        GlassCard(Modifier.fillMaxWidth(), padding = 12.dp) {
            SectionTitle(stringResource(R.string.ui_storage_where))
            SizeRow(stringResource(R.string.ui_storage_free_label), ctx.size(s.free), shown(Paths.dataRoot.path))
            // a copy or unpack stopped part way is continued or deleted here too; with game files read in place, what PKPal's
            // folder still holds is its own row
            val stopped = ui.unpack?.takeIf { !it.done }
            SizeRow(stringResource(R.string.ui_storage_dump), ctx.size(s.dump),
                when {
                    s.dumpInPlace -> stringResource(R.string.ui_storage_dump_in_place, shown(ui.report?.chosen?.path ?: "-"))
                    !ui.report?.nup.isNullOrEmpty() -> stringResource(R.string.ui_storage_dump_nup, shown(Paths.dumpDir.path), shown(ui.report!!.nup))
                    else -> shown(Paths.dumpDir.path)
                }) {
                if (!s.dumpInPlace) {
                    if (stopped != null) Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) { StoppedActions(vm, stopped, locked, primary = false) { ask = "leftover" } }
                    else if (s.dump > 0) RcButton(stringResource(R.string.ui_storage_delete_dump), { ask = "dump" }, icon = Icons.Rounded.Delete, enabled = !locked)
                }
            }
            if (s.dumpInPlace && (stopped != null || s.leftover > 0)) {
                SizeRow(stringResource(when { stopped == null -> R.string.ui_storage_dump_leftover; stopped.copy -> R.string.ui_copy_stopped_title; else -> R.string.ui_nup_stopped_title }),
                    ctx.size(s.leftover), shown(Paths.dumpDir.path)) {
                    if (stopped != null) Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) { StoppedActions(vm, stopped, locked, primary = false) { ask = "leftover" } }
                    else RcButton(stringResource(R.string.ui_dump_leftover_delete), { ask = "leftover" }, icon = Icons.Rounded.Delete, enabled = !locked)
                }
            }
        }
    }) {
        GlassCard(Modifier.fillMaxWidth(), padding = 12.dp) {
            SectionTitle(stringResource(R.string.ui_storage_own))
            SizeRow(stringResource(R.string.ui_storage_build), ctx.size(maxOf(s.build, 0) + maxOf(s.library, 0)), stringResource(R.string.ui_storage_build_detail)) {
                RcButton(stringResource(R.string.ui_storage_delete_build), { ask = "build" }, icon = Icons.Rounded.Delete, enabled = !locked && (s.build > 0 || s.library > 0))
            }
            SizeRow(stringResource(R.string.ui_storage_shaders), ctx.size(s.shaders), stringResource(R.string.ui_storage_shaders_detail)) {
                RcButton(stringResource(R.string.ui_storage_delete_shaders), { ask = "shaders" }, icon = Icons.Rounded.Delete, enabled = !locked && s.shaders > 0)
            }
            SizeRow(stringResource(R.string.ui_storage_logs), ctx.size(s.logs))
            SizeRow(stringResource(R.string.ui_saves), ctx.size(s.saves), stringResource(R.string.ui_storage_saves_detail)) {
                RcButton(stringResource(R.string.ui_storage_delete_saves), { ask = "saves" }, icon = Icons.Rounded.Warning, kind = Kind.QUIET, enabled = !locked && s.saves > 0)
            }
        }
    }
    when (ask.takeUnless { locked }) {
        "build" -> Confirm(stringResource(R.string.ui_storage_delete_build), stringResource(R.string.ui_confirm_build), stringResource(R.string.ui_delete),
            { vm.deleteBuild() }, { ask = null })
        "shaders" -> Confirm(stringResource(R.string.ui_storage_delete_shaders), stringResource(R.string.ui_confirm_shaders), stringResource(R.string.ui_delete),
            { vm.deleteShaders() }, { ask = null })
        "leftover" -> DeleteLeftoversConfirm(vm, ui) { ask = null }
        "dump" -> Confirm(stringResource(R.string.ui_storage_delete_dump), stringResource(R.string.ui_confirm_dump), stringResource(R.string.ui_delete),
            { vm.deleteCopiedDump() }, { ask = null })
        // saves: two separate questions, the second one names what is lost
        "saves" -> Confirm(stringResource(R.string.ui_storage_delete_saves), stringResource(R.string.ui_confirm_saves_1), stringResource(R.string.ui_continue),
            { ask = "saves2" }, { if (ask == "saves") ask = null })
        "saves2" -> Confirm(stringResource(R.string.ui_confirm_saves_2_title), stringResource(R.string.ui_confirm_saves_2), stringResource(R.string.ui_confirm_saves_2_yes),
            { vm.deleteSaves() }, { ask = null })
    }
}

// ---- saves ------------------------------------------------------------------------------------------------------------------

@Composable
fun SavesScreen(vm: AppViewModel, onBack: () -> Unit) {
    val app = LocalContext.current.applicationContext   // the work outlives the page
    val ui by vm.ui.collectAsStateWithLifecycle()
    val saves by SaveJob.state.collectAsStateWithLifecycle()
    DisposableEffect(Unit) { onDispose { SaveJob.forget() } }   // a result was seen; one still to come waits for the next visit
    var pendingImport by remember { mutableStateOf<Pair<Uri, Boolean>?>(null) }   // the picked zip or folder (true)
    val stamp = remember { SimpleDateFormat("yyyyMMdd-HHmm", Locale.ROOT).format(Date()) }
    val export = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/zip")) { uri ->
        uri ?: return@rememberLauncherForActivityResult
        SaveJob.start(vm::refreshSizes) { app.getString(R.string.ui_saves_exported, exportSaves(app, uri)) }
    }
    val import = rememberLauncherForActivityResult(OpenDocumentInData()) { pendingImport = it?.let { u -> u to false } }
    val importFolder = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { pendingImport = it?.let { u -> u to true } }
    val running = rememberGameRunning()
    val locked = running || saves.busy
    LaunchedEffect(Unit) { vm.refreshSizes() }
    Page(stringResource(R.string.ui_saves), onBack) {
        if (running) GameRunningNote()
        GlassCard(Modifier.fillMaxWidth()) {
            Text(stringResource(R.string.ui_saves_body), style = MaterialTheme.typography.bodyLarge, color = Rc.text2)
            Mono(Paths.saveDir.path + "  " + app.size(ui.sizes.saves))
            RcButton(stringResource(R.string.ui_saves_export), { export.launch("pkpal-saves-$stamp.zip") }, Modifier.fillMaxWidth().initialFocus(),
                icon = Icons.Rounded.Upload, kind = Kind.PRIMARY, big = true, enabled = !locked && ui.sizes.saves > 0)
            RcButton(stringResource(R.string.ui_saves_import), { import.launch(arrayOf("application/zip", "application/x-zip-compressed", "application/octet-stream")) },
                Modifier.fillMaxWidth(), icon = Icons.Rounded.Download, big = true, enabled = !locked)
            RcButton(stringResource(R.string.ui_saves_import_folder), { importFolder.launch(DATA_ROOT_DOC) }, Modifier.fillMaxWidth(),
                icon = Icons.Rounded.FolderOpen, big = true, enabled = !locked)
            Text(stringResource(R.string.ui_saves_import_facts), style = MaterialTheme.typography.bodySmall, color = Rc.text3)
            if (saves.busy) SavesBusyNote()
            saves.result?.let { (ok, msg) -> Banner(msg, if (ok) Rc.accent else Rc.danger, if (ok) Rc.tintAccent else Rc.tintDanger, if (ok) Icons.Rounded.Download else Icons.Rounded.Error) }
        }
    }
    pendingImport?.takeUnless { locked }?.let { (uri, folder) ->
        Confirm(stringResource(R.string.ui_saves_import), stringResource(R.string.ui_saves_import_facts), stringResource(R.string.ui_saves_import_yes), {
            SaveJob.start(vm::refreshSizes) { app.getString(R.string.ui_saves_imported, importSaves(app, uri, folder)) }
        }, { pendingImport = null })
    }
}

/** Zips the saves; returns the number of files. */
private fun exportSaves(ctx: Context, uri: Uri): Int {
    val saves = SaveFolder.current()
    if (saves.unfinished()) {
        runCatching { DocumentsContract.deleteDocument(ctx.contentResolver, uri) }   // the picker has made an empty file
        error(ctx.getString(R.string.ui_saves_unfinished))
    }
    val root = saves.dir
    var n = 0
    (ctx.contentResolver.openOutputStream(uri, "wt") ?: error("cannot write $uri")).use { os ->
        ZipOutputStream(os.buffered()).use { zip ->
            saves.entries().asSequence().flatMap { File(root, it).walkTopDown() }.filter { it.isFile }.forEach { f ->
                zip.putNextEntry(ZipEntry("save/" + f.relativeTo(root).invariantSeparatorsPath).apply { time = f.lastModified() })
                f.inputStream().use { it.copyTo(zip) }
                zip.closeEntry()
                n++
            }
        }
    }
    return n
}

/**
 * Puts a save zip or save folder ([folder]: a picker tree; from this app or a PC) in place: [SaveImport] lays it out for the active
 * player next to the save folder. Then the current save moves to save-backup-<time> beside it, so nothing is lost. The source
 * is only read; zip entries that would land outside the folder are refused. Returns the backup folder.
 */
private fun importSaves(ctx: Context, uri: Uri, folder: Boolean): String {
    val saves = SaveFolder.current()
    val beside = saves.dir.absoluteFile.parentFile ?: error("no folder beside ${saves.dir}")
    val tmp = File(beside, "save-import.tmp").apply { deleteRecursively(); mkdirs() }
    try {
        val picked = if (folder) Copier.nodeOf(ctx, uri) ?: error(ctx.getString(R.string.ui_saves_bad_folder))
            else FileNode(File(tmp, "zip").also { unzip(ctx, uri, it) })
        val content = File(tmp, "save")
        try {
            SaveImport.stage(picked, saves, Profiles.accountKeyOf(Profiles.load().activeProfile().uid), content) { Log.i(Paths.TAG, it) }
        } catch (e: SaveImport.Refused) {
            Log.w(Paths.TAG, "import refused: ${e.message}")
            error(when (e.why) {
                SaveImport.Refusal.NONE -> ctx.getString(if (folder) R.string.ui_saves_bad_folder else R.string.ui_saves_bad_zip)
                SaveImport.Refusal.SEVERAL -> ctx.getString(R.string.ui_saves_several)
                SaveImport.Refusal.WORLD -> ctx.getString(R.string.ui_saves_world)
                SaveImport.Refusal.UNFINISHED -> ctx.getString(R.string.ui_saves_unfinished)
                SaveImport.Refusal.CHANGED -> ctx.getString(R.string.ui_saves_changed)
                SaveImport.Refusal.DAMAGED -> ctx.getString(R.string.ui_saves_damaged, e.file)
            })
        }
        if (GameSession.gameRunning(ctx)) error(ctx.getString(R.string.ui_storage_running))   // opened since the import began
        val backup = File(beside, "save-backup-" + SimpleDateFormat("yyyyMMdd-HHmmss", Locale.ROOT).format(Date()))
        saves.replace(content, backup)
        return backup.path
    } finally { tmp.deleteRecursively() }
}

private fun unzip(ctx: Context, uri: Uri, dst: File) {
    (ctx.contentResolver.openInputStream(uri) ?: error("cannot read $uri")).use { input ->
        ZipInputStream(input.buffered()).use { zip ->
            while (true) {
                val e = zip.nextEntry ?: break
                val out = File(dst, e.name)
                if (!out.canonicalPath.startsWith(dst.canonicalPath + File.separator)) error(ctx.getString(R.string.ui_saves_bad_zip))
                if (e.isDirectory) out.mkdirs() else { out.parentFile?.mkdirs(); out.outputStream().use { zip.copyTo(it) } }
            }
        }
    }
}

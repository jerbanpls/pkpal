// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp.ui

import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Error
import androidx.compose.material.icons.rounded.FolderOpen
import androidx.compose.material.icons.rounded.RestartAlt
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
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
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.recompia.pkp.R
import org.recompia.pkp.ui.SettingsModel.Option

private val MODE = SettingsModel.Choice("frame_generation", SettingsModel.File.CONTROLS, "upscale", "frame_generation", R.string.ui_fg_group, "off",
    listOf(Option("off", R.string.ui_set_upscale_off), Option("2x", text = "2x"), Option("3x", text = "3x")))
private val VERSION = SettingsModel.Choice("frame_generation_model", SettingsModel.File.CONTROLS, "upscale", "frame_generation_model", R.string.ui_fg_version, "auto",
    listOf(Option("auto", R.string.ui_fg_auto), Option("lsfg4", text = "LSFG 4.0"), Option("lsfg3", text = "LSFG 3.1")))
private val MOTION = SettingsModel.Choice("frame_generation_flow", SettingsModel.File.CONTROLS, "upscale", "frame_generation_flow", R.string.ui_fg_motion, "50",
    listOf("25", "35", "50", "75", "100").map { Option(it, text = "$it%") })

/**
 * Settings > Frame generation: the player's own Lossless.dll ([LosslessDll]) and, once one is chosen, how it is used. The version row
 * offers only what the file holds. Everything applies at the next game start.
 */
@Composable
fun FrameGenCard() {
    val ctx = LocalContext.current
    val scope = rememberCoroutineScope()
    var has by remember { mutableStateOf<LosslessDll.Contents?>(null) }
    var err by remember { mutableStateOf<Throwable?>(null) }
    var busy by remember { mutableStateOf(true) }
    var values by remember { mutableStateOf(emptyMap<String, String>()) }
    fun run(work: () -> LosslessDll.Contents?) {
        busy = true
        scope.launch {
            val r = withContext(Dispatchers.IO) { runCatching(work) }
            val read = withContext(Dispatchers.IO) { runCatching { SettingsModel.read(ctx, listOf(SettingsModel.Group(R.string.ui_fg_group, listOf(MODE, VERSION, MOTION)))) } }
            r.onSuccess { has = it; err = null }.onFailure { err = it }
            values = read.getOrDefault(emptyMap())
            busy = false
        }
    }
    LaunchedEffect(Unit) { run { LosslessDll.current(ctx) } }
    val pick = rememberLauncherForActivityResult(OpenDocumentInData()) { uri -> if (uri != null) run { LosslessDll.install(ctx, uri) } }
    val pad = Modifier.padding(horizontal = 12.dp)
    GlassCard(Modifier.fillMaxWidth(), padding = 12.dp) {
        SectionTitle(stringResource(R.string.ui_fg_group))
        Text(stringResource(R.string.ui_fg_what), style = MaterialTheme.typography.bodyMedium, color = Rc.text2, modifier = pad)
        when (val e = err) {
            null -> Unit
            is LosslessDll.NoSet -> Banner(stringResource(R.string.ui_fg_err_no_set, e.missing), Rc.danger, Rc.tintDanger, Icons.Rounded.Error)
            is LosslessDll.Damaged -> Banner(stringResource(R.string.ui_fg_err_not_dll), Rc.danger, Rc.tintDanger, Icons.Rounded.Error)
            else -> Banner(stringResource(R.string.ui_gpu_err_unreadable), Rc.danger, Rc.tintDanger, Icons.Rounded.Error)
        }
        has?.let { c ->
            Text(stringResource(R.string.ui_fg_has, c.names.joinToString(", ")), style = MaterialTheme.typography.titleMedium, color = Rc.text, modifier = pad)
            for (row in listOf(MODE, VERSION, MOTION)) {
                val options = row.options.filter { (it.value != "lsfg4" || c.hasV40) && (it.value != "lsfg3" || c.hasV31) }
                val shown = options.map { it.value to if (it.label != 0) stringResource(it.label) else it.text }
                ChoiceRow(stringResource(row.label), shown, values[row.id] ?: row.def, { writeSetting(ctx, row, it); values = values + (row.id to it) })
            }
            Text(stringResource(R.string.ui_fg_note), style = MaterialTheme.typography.bodySmall, color = Rc.text3, modifier = pad)
        }
        RcButton(stringResource(R.string.ui_fg_choose), { pick.launch(arrayOf("*/*")) }, Modifier.fillMaxWidth().then(pad), icon = Icons.Rounded.FolderOpen,
            kind = if (has == null) Kind.PRIMARY else Kind.SECONDARY, enabled = !busy)
        if (has != null) RcButton(stringResource(R.string.ui_fg_remove), { run { LosslessDll.remove(ctx); null } }, pad, icon = Icons.Rounded.RestartAlt, enabled = !busy)
    }
}

// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp.ui

import android.content.Context
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.RestartAlt
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Slider
import androidx.compose.material3.SliderDefaults
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.ui.unit.dp
import org.recompia.pkp.BuildConfig
import org.recompia.pkp.LinkPlay
import org.recompia.pkp.Paths
import org.recompia.pkp.Profiles
import org.recompia.pkp.R
import org.recompia.pkp.overlay.OverlayPrefs
import java.util.concurrent.Executors
import kotlin.math.roundToInt

private val writer = Executors.newSingleThreadExecutor()

/** Writes one [pkp] key off the main thread, in order, routed to the active player's player.ini when player-scoped. */
private fun writePkp(ctx: Context, key: String, value: String) {
    val appCtx = ctx.applicationContext
    writer.execute { runCatching { Profiles.playerSettings(appCtx).writeKey(Paths.dataRoot, "pkp", "pkp", key, value) } }
}

/** Writes one ini key off the main thread, in order (the Ini line editor keeps every other line of the file); [after] runs there once it is written. */
fun writeSetting(ctx: Context, row: SettingsModel.Row, value: String, after: () -> Unit = {}) {
    val appCtx = ctx.applicationContext
    writer.execute { runCatching { SettingsModel.write(appCtx, row, value) }; after() }
}

@Composable
fun SettingsScreen(onBack: () -> Unit, onUpdate: () -> Unit) {
    val ctx = LocalContext.current
    val configuration = LocalConfiguration.current
    val groups = remember(ctx, configuration) { SettingsModel.groups(ctx) }
    var values by remember(groups) { mutableStateOf(runCatching { SettingsModel.read(ctx, groups) }.getOrDefault(emptyMap())) }
    val set = { row: SettingsModel.Row, v: String ->
        values = values + (row.id to v)
        // the performance mode changes other rows too (resolution, HDR): show what the files say
        if (row.id == SettingsModel.PERFORMANCE) writeSetting(ctx, row, v) { runCatching { SettingsModel.read(ctx, groups) }.onSuccess { values = it } }
        else writeSetting(ctx, row, v)
    }
    val readable = values.isNotEmpty()
    Page(
        stringResource(R.string.ui_settings), onBack,
        side = {
            if (!readable) Banner(stringResource(R.string.ui_set_unreadable), Rc.warn, Rc.tintWarn, Icons.Rounded.RestartAlt)
            groups.take(2).forEach { GroupCard(it, values, set) }
            ScreenCard()
            TouchCard()
            CameraCard()
            LinkPlayCard()
            CloudIslandsCard()   // a home Cloud Islands server shared with Switch consoles (pkp2nx-cloud-server)
            GpuDriverCard()
            FrameGenCard()
            ColoursCard()
            UpdateSettingsCard(onUpdate)
        },
    ) {
        groups.drop(2).forEach { GroupCard(it, values, set) }
    }
}

@Composable
private fun GroupCard(g: SettingsModel.Group, values: Map<String, String>, set: (SettingsModel.Row, String) -> Unit) {
    GlassCard(Modifier.fillMaxWidth(), padding = 12.dp) {
        SectionTitle(stringResource(g.title))
        if (g.note != 0) Text(stringResource(g.note), style = MaterialTheme.typography.bodySmall, color = Rc.text3, modifier = Modifier.padding(horizontal = 12.dp))
        Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
            for (r in g.rows) {
                val parent = when (r) { is SettingsModel.Toggle -> r.parent; is SettingsModel.Choice -> r.parent }
                if (parent != null && values[parent] != "1") continue
                val indent = if (parent != null) Modifier.padding(start = 20.dp) else Modifier
                when (r) {
                    is SettingsModel.Toggle -> {
                        SwitchRow(if (r.label != 0) stringResource(r.label) else r.text, values[r.id] == "1", { set(r, if (it) "1" else "0") }, indent, enabled = values.isNotEmpty())
                        if (r.note != 0 && values[r.id] == "1") Text(stringResource(r.note), style = MaterialTheme.typography.bodySmall, color = Rc.text3, modifier = indent.padding(horizontal = 12.dp))
                    }
                    is SettingsModel.Choice -> {
                        val label = if (r.label != 0) stringResource(r.label) else r.text
                        val selected = values[r.id] ?: r.def
                        if (r.slider) {
                            ChoiceSlider(label, r, selected, values.isNotEmpty(), { set(r, it) }, indent)
                        } else {
                            ChoiceRow(label, choiceOptions(r, selected), selected, { set(r, it) }, indent)
                        }
                        if (r.note != 0) Text(stringResource(r.note), style = MaterialTheme.typography.bodySmall, color = Rc.text3, modifier = indent.padding(horizontal = 12.dp))
                    }
                }
            }
        }
    }
}

@Composable
private fun ChoiceSlider(label: String, row: SettingsModel.Choice, selected: String, enabled: Boolean,
                         onSelect: (String) -> Unit, modifier: Modifier) {
    val initial = row.options.indexOfFirst { it.value == selected }.takeIf { it >= 0 }
        ?: row.options.indices.minBy { index ->
            kotlin.math.abs(row.options[index].value.toDouble() - (selected.toDoubleOrNull() ?: 0.0))
        }
    var index by remember(selected) { mutableIntStateOf(initial) }
    Column(modifier.fillMaxWidth().padding(horizontal = 12.dp, vertical = 4.dp)) {
        Text("$label: ${optionText(row.options[index])}", style = MaterialTheme.typography.titleMedium, color = Rc.text)
        Slider(
            index.toFloat(), { index = it.roundToInt() }, valueRange = 0f..row.options.lastIndex.toFloat(),
            steps = row.options.size - 2, enabled = enabled,
            onValueChangeFinished = { onSelect(row.options[index].value) },
            colors = SliderDefaults.colors(thumbColor = Rc.accent, activeTrackColor = Rc.accent, inactiveTrackColor = Rc.surface3),
            modifier = Modifier.fillMaxWidth().focusRing().semantics { contentDescription = label },
        )
    }
}

/** Settings > Portrait screen (#1294): the game held upright, its 16:9 picture across the width (GameActivity, the runtime's aspect). */
@Composable
private fun ScreenCard() {
    val ctx = LocalContext.current
    val p = remember { OverlayPrefs.of(ctx) }
    var portrait by remember { mutableStateOf(OverlayPrefs.portrait(p)) }
    GlassCard(Modifier.fillMaxWidth(), padding = 12.dp) {
        SectionTitle(stringResource(R.string.ui_set_screen_group))
        SwitchRow(stringResource(R.string.ui_set_portrait), portrait, { portrait = it; p.edit().putBoolean(OverlayPrefs.PORTRAIT, it).apply() })
        Text(stringResource(R.string.ui_set_portrait_note), style = MaterialTheme.typography.bodySmall, color = Rc.warn, modifier = Modifier.padding(horizontal = 12.dp))
    }
}

/**
 * The touch overlay's options (OverlayPrefs). The game runs in its own process and re-reads this file (MODE_MULTI_PROCESS)
 * each time it resumes, so changes apply when the player returns to the game.
 */
@Composable
private fun TouchCard() {
    val ctx = LocalContext.current
    val p = remember { OverlayPrefs.of(ctx) }
    var enabled by remember { mutableStateOf(OverlayPrefs.enabled(p)) }
    var opacity by remember { mutableIntStateOf(OverlayPrefs.opacity(p)) }
    var scale by remember { mutableIntStateOf(OverlayPrefs.scale(p)) }
    var autohide by remember { mutableStateOf(OverlayPrefs.autohide(p)) }
    var reset by remember { mutableStateOf(false) }
    // unset: auto (the Android default); a value the game does not know reads off there (with a warning), so it shows Off here too
    val effectivePkp = remember(ctx) { runCatching { Profiles.playerSettings(ctx).effectivePkp(Paths.dataRoot) }.getOrElse { Ini.load(Paths.pkpIni) } }
    var mode by remember { mutableStateOf(effectivePkp.get("pkp", "touch_mode")?.trim()?.let { if (it in TOUCH_MODES) it else "off" } ?: "auto") }
    // the game's own Settings row (Prompt Size) writes the same key live: the ini is read each time this card is composed
    var promptSize by remember { mutableIntStateOf(effectivePkp.get("pkp", "touch_prompt_size")?.trim()?.toIntOrNull()?.coerceIn(100, 200) ?: 150) }
    // the ini's value when present (the game's own Settings row writes it live), else the app's switch
    var haptics by remember { mutableStateOf(effectivePkp.get("pkp", "touch_haptics")?.let { SettingsModel.truthy(it) } ?: OverlayPrefs.haptics(p)) }
    var buttonNames by remember { mutableStateOf(effectivePkp.get("pkp", "touch_button_names")?.let { SettingsModel.truthy(it) } ?: true) }
    val running = remember { GameSession.gameRunning(ctx) }   // the game reads this card's pkp.ini keys at its start
    GlassCard(Modifier.fillMaxWidth(), padding = 12.dp) {
        SectionTitle(stringResource(R.string.ui_set_touch_group))
        ChoiceRow(stringResource(R.string.ui_set_touch_mode), listOf("auto" to stringResource(R.string.ui_set_touch_mode_auto),
            "hybrid" to stringResource(R.string.ui_set_touch_mode_hybrid), "full" to stringResource(R.string.ui_set_touch_mode_full),
            "off" to stringResource(R.string.ui_set_touch_mode_off)), mode, { mode = it; writePkp(ctx, "touch_mode", it) })
        Text(stringResource(R.string.ui_set_touch_mode_note), style = MaterialTheme.typography.bodySmall, color = Rc.text3, modifier = Modifier.padding(horizontal = 12.dp))
        // the experimental mode is marked in the warning tint, whichever choice is on
        Text(stringResource(R.string.ui_set_touch_mode_full_note), style = MaterialTheme.typography.bodySmall, color = Rc.warn, modifier = Modifier.padding(horizontal = 12.dp))
        SwitchRow(stringResource(R.string.ui_set_button_names), buttonNames, { buttonNames = it; writePkp(ctx, "touch_button_names", if (it) "1" else "0") })
        SliderRow(stringResource(R.string.ui_set_prompt_size), promptSize, 100, 200, true, { writePkp(ctx, "touch_prompt_size", promptSize.toString()) }, step = 10) { promptSize = (it + 5) / 10 * 10 }   // the slider's float floors to 139: the nearest step
        Text(stringResource(R.string.ui_set_prompt_size_note), style = MaterialTheme.typography.bodySmall, color = Rc.text3, modifier = Modifier.padding(horizontal = 12.dp))
        if (running) Text(stringResource(R.string.ui_set_touch_running), style = MaterialTheme.typography.bodySmall, color = Rc.text3, modifier = Modifier.padding(horizontal = 12.dp))
        SwitchRow(stringResource(R.string.ui_set_touch), enabled, { enabled = it; p.edit().putBoolean(OverlayPrefs.ENABLED, it).apply() })
        SliderRow(stringResource(R.string.ui_set_opacity), opacity, 0, 100, enabled) { opacity = it; p.edit().putInt(OverlayPrefs.OPACITY, it).apply() }
        SliderRow(stringResource(R.string.ui_set_size), scale, 50, 150, enabled) { scale = it; p.edit().putInt(OverlayPrefs.SCALE, it).apply() }
        // not tied to the Touch controls switch: full touch vibrates with the on-screen pad off
        SwitchRow(stringResource(R.string.ui_set_haptics), haptics, {
            haptics = it; p.edit().putBoolean(OverlayPrefs.HAPTICS, it).apply(); writePkp(ctx, "touch_haptics", if (it) "1" else "0")
        })
        // nor is this one: it also hides the menu button, which shows with the on-screen pad off too
        SwitchRow(stringResource(R.string.ui_set_autohide), autohide, { autohide = it; p.edit().putBoolean(OverlayPrefs.AUTOHIDE, it).apply() })
        Text(stringResource(R.string.ui_set_autohide_note), style = MaterialTheme.typography.bodySmall, color = Rc.text3, modifier = Modifier.padding(horizontal = 12.dp))
        RcButton(stringResource(if (reset) R.string.ui_set_layout_reset_done else R.string.ui_set_layout_reset), {
            OverlayPrefs.layouts(ctx).edit().clear().apply() // the edited layouts live in their own file
            writePkp(ctx, "touch_layout", "")   // and full touch's buttons in pkp.ini, where the game's own editor saves them
            reset = true
        }, Modifier.padding(horizontal = 12.dp), icon = Icons.Rounded.RestartAlt, enabled = !reset)
        Text(stringResource(R.string.ui_set_layout_note), style = MaterialTheme.typography.bodySmall, color = Rc.text3, modifier = Modifier.padding(horizontal = 12.dp))
    }
}

/** The launcher's look (Palettes): Automatic follows the time of day, or one of the PC launcher's three themes; and the app icon. */
@Composable
private fun ColoursCard() {
    val ctx = LocalContext.current
    var choice by remember { mutableStateOf(Palettes.choice(ctx)) }
    GlassCard(Modifier.fillMaxWidth(), padding = 12.dp) {
        SectionTitle(stringResource(R.string.ui_set_colours_group))
        // theme names are proper names: English in every language, as on the PC
        ChoiceRow(stringResource(R.string.ui_set_colours), listOf(Palettes.AUTO to stringResource(R.string.ui_set_automatic),
            "sunrise" to "Sunrise", "meadow" to "Meadow", "dusk" to "Dusk"), choice, { choice = it; Palettes.setChoice(ctx, it) })
        Text(stringResource(R.string.ui_set_colours_note), style = MaterialTheme.typography.bodySmall, color = Rc.text3, modifier = Modifier.padding(horizontal = 12.dp))
        AppIconRow()
    }
}

private val TOUCH_MODES = setOf("auto", "hybrid", "full", "off")

/** Turning the camera by dragging a finger on free screen space (CameraDrag). */
@Composable
private fun CameraCard() {
    val ctx = LocalContext.current
    // the ini's values when present (the game's own Settings rows write them live), else the overlay prefs'
    val p = remember { OverlayPrefs.of(ctx).also(OverlayPrefs::syncFromIni) }
    var drag by remember { mutableStateOf(OverlayPrefs.cameraDrag(p)) }
    var speed by remember { mutableIntStateOf(OverlayPrefs.cameraSensitivity(p)) }
    var invert by remember { mutableStateOf(OverlayPrefs.cameraInvertY(p)) }
    var invertX by remember { mutableStateOf(OverlayPrefs.cameraInvertX(p)) }
    GlassCard(Modifier.fillMaxWidth(), padding = 12.dp) {
        SectionTitle(stringResource(R.string.ui_set_camera_group))
        SwitchRow(stringResource(R.string.ui_set_camera_drag), drag, { drag = it; p.edit().putBoolean(OverlayPrefs.CAMERA_DRAG, it).apply() })
        SliderRow(stringResource(R.string.ui_set_camera_speed), speed, 10, OverlayPrefs.CAMERA_SENSITIVITY_MAX, true, { writePkp(ctx, "touch_camera_speed", speed.toString()) }) { speed = it; p.edit().putInt(OverlayPrefs.CAMERA_SENSITIVITY, it).apply() }
        SwitchRow(stringResource(R.string.ui_set_camera_invert_x), invertX, { invertX = it; p.edit().putBoolean(OverlayPrefs.CAMERA_INVERT_X, it).apply(); writePkp(ctx, "touch_camera_invert_x", if (it) "1" else "0") })
        SwitchRow(stringResource(R.string.ui_set_camera_invert), invert, { invert = it; p.edit().putBoolean(OverlayPrefs.CAMERA_INVERT_Y, it).apply(); writePkp(ctx, "touch_camera_invert_y", if (it) "1" else "0") })
        Text(stringResource(R.string.ui_set_overlay_applies), style = MaterialTheme.typography.bodySmall, color = Rc.text3, modifier = Modifier.padding(horizontal = 12.dp))
    }
}

/**
 * Link Play ([net] in pkp.ini, read at the game's next start), the launcher's Link Play page in short: Off, Home network (the default:
 * hosts and visitors find each other, nothing to type) or Internet, with the address of a relay or a host. Internet is not saved while the
 * address is empty or wrong. The rules are LinkPlay's.
 */
@Composable
private fun LinkPlayCard() {
    val ctx = LocalContext.current
    val now = remember { LinkPlay.read(Ini.load(Paths.pkpIni)) }
    var choice by remember { mutableStateOf(now.choice) }
    var address by remember { mutableStateOf(now.server.takeIf { LinkPlay.portOf(it) != null }.orEmpty()) }
    var build by remember(ctx) {
        val pkp = runCatching { Profiles.playerSettings(ctx).effectivePkp(Paths.dataRoot) }.getOrElse { Ini.load(Paths.pkpIni) }
        mutableStateOf(SettingsModel.truthy(pkp.get("pkp", "link_interact_everywhere")))
    }
    val save = {
        val c = choice; val a = address
        writer.execute { runCatching {
            val f = Ini.load(Paths.pkpIni)
            if (LinkPlay.write(f, c, a)) f.save(Paths.pkpIni)
        } }
    }
    GlassCard(Modifier.fillMaxWidth(), padding = 12.dp) {
        SectionTitle(stringResource(R.string.ui_set_linkplay_group))
        ChoiceRow(stringResource(R.string.ui_set_linkplay), listOf(LinkPlay.Choice.OFF.name to stringResource(R.string.ui_off),
            LinkPlay.Choice.HOME.name to stringResource(R.string.ui_set_linkplay_home), LinkPlay.Choice.INTERNET.name to stringResource(R.string.ui_set_linkplay_internet)),
            choice.name, { choice = LinkPlay.Choice.valueOf(it); save() })
        if (choice == LinkPlay.Choice.INTERNET) {
            OutlinedTextField(address, { address = it; save() },
                label = { Text(stringResource(R.string.ui_set_linkplay_relay)) },
                singleLine = true, isError = LinkPlay.portOf(address) == null,
                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Uri),
                modifier = Modifier.fillMaxWidth().padding(horizontal = 12.dp))
        }
        if (choice != LinkPlay.Choice.OFF) {
            Text(stringResource(if (choice == LinkPlay.Choice.HOME) R.string.ui_set_linkplay_home_note else R.string.ui_set_linkplay_internet_note),
                style = MaterialTheme.typography.bodySmall, color = Rc.text3, modifier = Modifier.padding(horizontal = 12.dp))
            SwitchRow(stringResource(R.string.ui_set_linkplay_build), build,
                { build = it; writePkp(ctx, "link_interact_everywhere", if (it) "true" else "false") })
            Text(stringResource(R.string.ui_set_linkplay_build_note), style = MaterialTheme.typography.bodySmall, color = Rc.text3, modifier = Modifier.padding(horizontal = 12.dp))
        }
        Text(stringResource(R.string.ui_set_linkplay_applies), style = MaterialTheme.typography.bodySmall, color = Rc.text3, modifier = Modifier.padding(horizontal = 12.dp))
    }
}

/**
 * Cloud Islands on a home server ([net] cloud_server, cloud_ca, cloud_storage_port in pkp.ini, read at the game's next start;
 * runtime/src/services/network_cloud.cpp). The same server the Switch consoles use (pkp2nx-cloud-server, Raikaru's server family):
 * the game's online names resolve to its address, nothing else is reached. The phone has no TLS for the island file, so it goes to the
 * server's plain storage port (8080 in that server's defaults). The server's CA certificate is the file cloud_ca.der in the app's
 * folder (the same ca.der the consoles get). Only an IPv4 address without a port is taken (LinkPlay.portOf).
 */
@Composable
private fun CloudIslandsCard() {
    val ini = remember { Ini.load(Paths.pkpIni) }
    var server by remember { mutableStateOf(ini.get("net", "cloud_server")?.trim().orEmpty()) }
    var port by remember { mutableStateOf(ini.get("net", "cloud_storage_port")?.trim()?.takeIf { it.isNotEmpty() && it != "0" } ?: "8080") }
    val ca = remember { java.io.File(Paths.dataRoot, "cloud_ca.der") }
    val caFound = remember { runCatching { ca.isFile && ca.length() in 64..65536 }.getOrDefault(false) }
    val serverOk = LinkPlay.portOf(server) == 0   // an address, and no port
    val portOk = port.toIntOrNull()?.let { it in 1..65535 } == true
    val save = {
        val s = server.trim(); val pt = port.trim()
        writer.execute { runCatching {
            val f = Ini.load(Paths.pkpIni)
            if (s.isEmpty()) {
                f.set("net", "cloud_server", "")
            } else if (LinkPlay.portOf(s) == 0 && pt.toIntOrNull()?.let { it in 1..65535 } == true) {
                f.set("net", "cloud_server", s)
                f.set("net", "cloud_storage_port", pt)
                f.set("net", "cloud_ca", ca.path)   // also before the file is there: the game looks at each start and logs a missing one
            } else return@runCatching
            f.save(Paths.pkpIni)
        } }
    }
    // an earlier version left cloud_ca empty when the address was typed before the file was copied
    LaunchedEffect(Unit) { if (serverOk && ini.get("net", "cloud_ca").isNullOrBlank()) save() }
    GlassCard(Modifier.fillMaxWidth(), padding = 12.dp) {
        SectionTitle(stringResource(R.string.ui_set_cloud_group))
        OutlinedTextField(server, { server = it; save() },
            label = { Text(stringResource(R.string.ui_set_cloud_server)) },
            singleLine = true, isError = server.isNotBlank() && !serverOk,
            keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Uri),
            modifier = Modifier.fillMaxWidth().padding(horizontal = 12.dp))
        OutlinedTextField(port, { port = it.filter(Char::isDigit).take(5); save() },
            label = { Text(stringResource(R.string.ui_set_cloud_port)) },
            singleLine = true, isError = !portOk,
            keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
            modifier = Modifier.fillMaxWidth().padding(horizontal = 12.dp))
        if (server.isNotBlank()) Text(stringResource(if (caFound) R.string.ui_set_cloud_ca_found else R.string.ui_set_cloud_ca_missing),
            style = MaterialTheme.typography.bodySmall, color = if (caFound) Rc.text3 else Rc.accent, modifier = Modifier.padding(horizontal = 12.dp))
        Text(stringResource(R.string.ui_set_cloud_note), style = MaterialTheme.typography.bodySmall, color = Rc.text3, modifier = Modifier.padding(horizontal = 12.dp))
    }
}

@Composable
private fun SliderRow(label: String, value: Int, min: Int, max: Int, enabled: Boolean, onDone: () -> Unit = {}, step: Int = 5, onChange: (Int) -> Unit) {
    Column(Modifier.fillMaxWidth().padding(horizontal = 12.dp, vertical = 4.dp)) {
        Text("$label: $value%", style = MaterialTheme.typography.titleMedium, color = if (enabled) Rc.text else Rc.text3)
        Slider(
            value.toFloat(), { onChange(it.toInt()) }, valueRange = min.toFloat()..max.toFloat(), steps = (max - min) / step - 1, enabled = enabled, onValueChangeFinished = onDone,
            colors = SliderDefaults.colors(thumbColor = Rc.accent, activeTrackColor = Rc.accent, inactiveTrackColor = Rc.surface3),
            modifier = Modifier.fillMaxWidth().focusRing().semantics { contentDescription = label },
        )
    }
}

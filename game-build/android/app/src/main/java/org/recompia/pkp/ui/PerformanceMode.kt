// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp.ui

import org.recompia.pkp.Profiles
import org.recompia.pkp.ui.SettingsModel.File.CONTROLS
import org.recompia.pkp.ui.SettingsModel.File.PKP
import java.io.File

/**
 * Settings > Performance mode: one switch for the set of picture keys that helps a slow graphics chip most (runtime/docs/CONFIG.md [gfx]).
 * It is no key of its own: the switch shows on while the files hold the set's two marks, so a value changed by hand is never hidden.
 * Turning it on keeps what the player had in [Kept]; turning it off puts that back, or the runtime's default for a key that was missing.
 * The player may still change the resolution or HDR while it is on.
 */
object PerformanceMode {
    /** One key of the set: its value while the mode is on, and the runtime's default for a file without it. */
    data class Key(val file: SettingsModel.File, val section: String, val key: String, val on: String, val default: String) {
        val id get() = "$section.$key"
    }

    val KEYS = listOf(
        Key(PKP, "gfx", "coarse_shading", "true", "false"),
        Key(PKP, "gfx", "shadow_casters", "none", "all"),
        Key(PKP, "gfx", "target_floor", "35", "50"),
        Key(PKP, "gfx", "small_targets", "false", "true"),
        Key(PKP, "pkp", "resolution", "35", "50"),
        Key(CONTROLS, "hdr", "mode", "off", "auto"),
    )

    /** The values from before the mode, by [Key.id] (the app: SharedPreferences). */
    interface Kept {
        fun get(id: String): String?
        fun put(values: Map<String, String>)
        fun clear()
    }

    fun isOn(pkp: Ini) = SettingsModel.truthy(pkp.get("gfx", "coarse_shading")) && pkp.get("gfx", "shadow_casters")?.trim() == "none"

    /** Writes the set, or the values from before it. Asking for the state it is in does nothing: the kept values stay the player's. */
    fun set(ps: Profiles.PlayerSettings, dir: File, kept: Kept, on: Boolean) {
        val inis = mapOf(PKP to ps.effectivePkp(dir), CONTROLS to ps.effectiveControls(dir))
        if (on == isOn(inis.getValue(PKP))) return
        if (on) kept.put(KEYS.associate { k -> k.id to (inis.getValue(k.file).get(k.section, k.key)?.trim()?.ifEmpty { null } ?: k.default) })
        for (k in KEYS) ps.writeKey(dir, if (k.file == PKP) "pkp" else "controls", k.section, k.key, if (on) k.on else kept.get(k.id) ?: k.default)
        if (!on) kept.clear()
    }
}

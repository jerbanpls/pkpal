// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp.ui

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import org.recompia.pkp.Profiles
import java.io.File

class PerformanceModeTest {
    @get:Rule
    val tmp = TemporaryFolder()

    private val settings = Profiles.PlayerSettings("", "")
    private val kept = object : PerformanceMode.Kept {
        val values = HashMap<String, String>()
        override fun get(id: String) = values[id]
        override fun put(values: Map<String, String>) { this.values.putAll(values) }
        override fun clear() = values.clear()
    }

    private fun pkp() = Ini.load(File(tmp.root, "pkp.ini"))
    private fun controls() = Ini.load(File(tmp.root, "controls.ini"))
    private fun set(on: Boolean) = PerformanceMode.set(settings, tmp.root, kept, on)
    private fun files(pkp: String, controls: String) {
        File(tmp.root, "pkp.ini").writeText(pkp)
        File(tmp.root, "controls.ini").writeText(controls)
    }

    @Test
    fun onWritesTheMeasuredSetAndKeepsEverythingElse() {
        files("; mine\n[pkp]\nresolution = 50\ncheats = 1\n[gfx]\nshadow_map_scale = 0.25\n", "[hdr]\nmode = auto\npeak_nits = 900\n")
        assertFalse(PerformanceMode.isOn(pkp()))
        set(true)
        val p = pkp()
        assertTrue(PerformanceMode.isOn(p))
        assertEquals(listOf("true", "none", "35", "false", "0.25"),
            listOf("coarse_shading", "shadow_casters", "target_floor", "small_targets", "shadow_map_scale").map { p.get("gfx", it) })
        assertEquals("35", p.get("pkp", "resolution"))
        assertEquals("1", p.get("pkp", "cheats"))
        assertTrue(p.text().startsWith("; mine\n"))
        assertEquals("off", controls().get("hdr", "mode"))
        assertEquals("900", controls().get("hdr", "peak_nits"))
    }

    @Test
    fun offPutsThePlayersValuesBack() {
        files("[pkp]\nresolution = 65\n[gfx]\ntarget_floor = 40\n", "[hdr]\nmode = native\n")
        set(true)
        set(true)                                     // a second "on" must not keep the mode's own values as the player's
        settings.writeKey(tmp.root, "pkp", "pkp", "resolution", "25")
        set(false)
        assertFalse(PerformanceMode.isOn(pkp()))
        assertEquals("65", pkp().get("pkp", "resolution"))
        assertEquals("40", pkp().get("gfx", "target_floor"))
        assertEquals("false", pkp().get("gfx", "coarse_shading"))
        assertEquals("all", pkp().get("gfx", "shadow_casters"))
        assertEquals("true", pkp().get("gfx", "small_targets"))
        assertEquals("native", controls().get("hdr", "mode"))
        assertTrue(kept.values.isEmpty())
    }

    @Test
    fun offWithNothingKeptGivesTheDefaults() {        // the set typed in by hand, or the app's data cleared
        files("[gfx]\ncoarse_shading = 1\nshadow_casters = none\n[pkp]\nresolution = 35\n", "")
        assertTrue(PerformanceMode.isOn(pkp()))
        set(false)
        for (k in PerformanceMode.KEYS) {
            val ini = if (k.file == SettingsModel.File.PKP) pkp() else controls()
            assertEquals(k.id, k.default, ini.get(k.section, k.key))
        }
    }

    @Test
    fun offWhenOffLeavesTheFilesAlone() {
        files("[pkp]\nresolution = 50\n", "[hdr]\nmode = on\n")
        set(false)
        assertEquals("[pkp]\nresolution = 50\n", pkp().text())
        assertEquals("[hdr]\nmode = on\n", controls().text())
    }
}

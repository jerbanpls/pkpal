// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp.ui

import android.content.pm.PackageManager.COMPONENT_ENABLED_STATE_DEFAULT
import android.content.pm.PackageManager.COMPONENT_ENABLED_STATE_DISABLED
import android.content.pm.PackageManager.COMPONENT_ENABLED_STATE_ENABLED
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.w3c.dom.Element
import java.io.File
import javax.xml.parsers.DocumentBuilderFactory

class AppIconTest {
    @Test
    fun nothingChosenShowsTheLeaf() = assertEquals(AppIcon.LEAF, AppIcon.shown { COMPONENT_ENABLED_STATE_DEFAULT })

    @Test
    fun aChoiceIsReadBackAndNeverLeavesTheAppWithoutAnEntry() {
        for (from in AppIcon.entries) for (to in AppIcon.entries) {
            val state = AppIcon.settings(from).toMap().toMutableMap()
            for ((icon, value) in AppIcon.settings(to)) {   // one at a time, as before Android 13
                state[icon] = value
                assertTrue("$from to $to", state.containsValue(COMPONENT_ENABLED_STATE_ENABLED))
            }
            assertEquals(to, AppIcon.shown(state::getValue))
        }
    }

    @Test
    fun noneOrTwoIsNoChoice() {
        assertNull(AppIcon.shown { COMPONENT_ENABLED_STATE_DISABLED })   // the chosen icon is gone from this version
        assertNull(AppIcon.shown { if (it == AppIcon.FLOWER) COMPONENT_ENABLED_STATE_ENABLED else COMPONENT_ENABLED_STATE_DEFAULT })
    }

    /** The manifest has one launcher alias per icon, and enables only the leaf. */
    @Test
    fun manifestMatches() {
        val doc = DocumentBuilderFactory.newInstance().newDocumentBuilder().parse(File("src/main/AndroidManifest.xml"))
        val aliases = doc.getElementsByTagName("activity-alias").let { l -> (0 until l.length).map { l.item(it) as Element } }
        assertEquals(AppIcon.entries.map { it.alias }, aliases.map { "org.recompia.pkp" + it.getAttribute("android:name") })
        assertEquals(listOf(AppIcon.LEAF.alias), aliases.filter { it.getAttribute("android:enabled") != "false" }.map { "org.recompia.pkp" + it.getAttribute("android:name") })
        for (a in aliases) {
            assertEquals(".ui.MainActivity", a.getAttribute("android:targetActivity"))
            assertEquals("android.intent.category.LAUNCHER", (a.getElementsByTagName("category").item(0) as Element).getAttribute("android:name"))
        }
        assertEquals(aliases.size, doc.getElementsByTagName("category").length)
    }
}

// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp.ui

import android.content.Context
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.size
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.CheckCircle
import androidx.compose.material.icons.rounded.Lock
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import org.json.JSONArray
import org.recompia.pkp.Paths
import org.recompia.pkp.Profiles
import org.recompia.pkp.R
import java.io.File
import java.text.DateFormat
import java.util.Date

/**
 * The achievements of the active player's save, read only. The
 * list is the game's own table, packed into the app's assets; what was earned is in `save/achievements.ini`, which the game writes:
 * `[achievements] <account folder name>.<id>` = the time in seconds since 1970 (runtime/games/pkp/ui/pkp_achievements.cpp).
 */
object Achievements {
    /** [earnedAt] in milliseconds since 1970; null while it is not earned. */
    data class Entry(val title: String, val goal: String, val earnedAt: Long?)

    private const val TABLE = "pkp_achievements_table.h"
    private const val FILE = "achievements.ini"
    private const val SECTION = "achievements"
    /** A row is one line; what follows its first comma is a JSON array without the brackets: "id", "title", "goal", target. */
    private val ROW = Regex("""(?m)^ACHIEVEMENT\(\w+,(.*)\)\s*$""")

    /** The Achievements switch of the active player (Settings, Gameplay). */
    fun on(ctx: Context): Boolean = SettingsModel.read(ctx, SettingsModel.groups(ctx))["achievements"] == "1"

    fun load(ctx: Context): List<Entry> {
        val ini = Ini.load(File(Paths.saveDir, FILE))
        val account = Profiles.accountKeyOf(loadProfiles().activeProfile().uid)
        return ROW.findAll(AppViewModel.readText(ctx, TABLE)).map { m ->
            val row = JSONArray("[${m.groupValues[1]}]")
            val seconds = ini.get(SECTION, "$account.${row.getString(0)}")?.trim()?.toLongOrNull()?.takeIf { it > 0 }
            Entry(row.getString(1), row.getString(2), seconds?.times(1000))
        }.toList()
    }
}

@Composable
fun AchievementsScreen(onBack: () -> Unit) {
    val ctx = LocalContext.current
    val list = remember { Achievements.load(ctx) }
    val earned = list.count { it.earnedAt != null }
    Page(stringResource(R.string.ui_mod_achievements), onBack) {
        GlassCard(Modifier.fillMaxWidth().readable()) {
            Text(stringResource(R.string.ui_achievements_count, earned, list.size), style = MaterialTheme.typography.titleMedium, color = Rc.text)
            if (earned == 0) Text(stringResource(R.string.ui_achievements_none), style = MaterialTheme.typography.bodyLarge, color = Rc.text2)
            Text(stringResource(R.string.ui_achievements_kept), style = MaterialTheme.typography.bodyMedium, color = Rc.text2)
        }
        list.forEach { AchievementCard(it) }
    }
}

@Composable
private fun AchievementCard(e: Achievements.Entry) {
    val done = e.earnedAt != null
    GlassCard(Modifier.fillMaxWidth().readable(), strong = false, padding = 18.dp) {
        Row(horizontalArrangement = Arrangement.spacedBy(14.dp), verticalAlignment = Alignment.CenterVertically) {
            Icon(if (done) Icons.Rounded.CheckCircle else Icons.Rounded.Lock, null, tint = if (done) Rc.accent else Rc.text3, modifier = Modifier.size(24.dp))
            Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
                Text(e.title, style = MaterialTheme.typography.titleMedium, color = if (done) Rc.text else Rc.text2)
                Text(e.goal, style = MaterialTheme.typography.bodyMedium, color = Rc.text2)
                if (e.earnedAt != null) Text(stringResource(R.string.ui_achievements_earned, DateFormat.getDateInstance().format(Date(e.earnedAt))),
                    style = MaterialTheme.typography.bodySmall, color = Rc.text3)
            }
        }
    }
}

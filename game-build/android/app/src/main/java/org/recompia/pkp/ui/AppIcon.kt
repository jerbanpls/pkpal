// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp.ui

import android.content.ComponentName
import android.content.Context
import android.content.pm.PackageManager
import android.os.Build
import androidx.annotation.DrawableRes
import androidx.annotation.StringRes
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.requiredSize
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.unit.dp
import org.recompia.pkp.R

/**
 * The app's icon on the home screen: one activity alias of the manifest per icon, of which exactly one is enabled. Android keeps that
 * state over updates, so it is the stored choice; nothing else saves it. LEAF is the alias every version has had: an update keeps the
 * home screen's icon, and the manifest enables it when nothing was chosen.
 */
enum class AppIcon(val alias: String, @param:StringRes val label: Int, @param:DrawableRes val foreground: Int) {
    LEAF("org.recompia.pkp.MainActivity", R.string.ui_set_icon_leaf, R.drawable.ui_ic_launcher_fg_leaf),
    FLOWER("org.recompia.pkp.IconFlower", R.string.ui_set_icon_flower, R.drawable.ui_ic_launcher_fg_flower),
    BOUQUET("org.recompia.pkp.IconBouquet", R.string.ui_set_icon_bouquet, R.drawable.ui_ic_launcher_fg_bouquet),
    PAL("org.recompia.pkp.IconPal", R.string.ui_app_name, R.drawable.ui_ic_launcher_fg_pal);

    companion object {
        /** The icon on show, from each alias's enabled setting (a PackageManager.COMPONENT_ENABLED_STATE_*); null when it is not exactly one. */
        internal fun shown(state: (AppIcon) -> Int): AppIcon? = entries.filter {
            when (state(it)) {
                PackageManager.COMPONENT_ENABLED_STATE_ENABLED -> true
                PackageManager.COMPONENT_ENABLED_STATE_DEFAULT -> it == LEAF   // as the manifest has it
                else -> false
            }
        }.singleOrNull()

        /** Each alias with its new setting. The chosen one is first, so the app is never without an entry. */
        internal fun settings(chosen: AppIcon): List<Pair<AppIcon, Int>> = entries.sortedBy { it != chosen }.map {
            it to if (it == chosen) PackageManager.COMPONENT_ENABLED_STATE_ENABLED else PackageManager.COMPONENT_ENABLED_STATE_DISABLED
        }

        private fun AppIcon.component(ctx: Context) = ComponentName(ctx.packageName, alias)

        private fun read(ctx: Context) = shown { ctx.packageManager.getComponentEnabledSetting(it.component(ctx)) }

        fun current(ctx: Context): AppIcon = runCatching { read(ctx) }.getOrNull() ?: LEAF

        fun choose(ctx: Context, icon: AppIcon) {
            val pm = ctx.packageManager
            if (Build.VERSION.SDK_INT >= 33) {   // all in one step
                pm.setComponentEnabledSettings(settings(icon).map { (i, state) ->
                    PackageManager.ComponentEnabledSetting(i.component(ctx), state, PackageManager.DONT_KILL_APP) })
            } else {
                for ((i, state) in settings(icon)) pm.setComponentEnabledSetting(i.component(ctx), state, PackageManager.DONT_KILL_APP)
            }
        }

        /** After an update: back to the leaf when no icon is left (the chosen one is gone from this version) or more than one is. */
        fun repair(ctx: Context) { runCatching { if (read(ctx) == null) choose(ctx, LEAF) } }
    }
}

/** Settings > Look: the icons as pictures, cut like a home screen's. */
@Composable
fun AppIconRow() {
    val ctx = LocalContext.current
    var chosen by remember { mutableStateOf(AppIcon.current(ctx)) }
    Column(Modifier.fillMaxWidth().padding(horizontal = 12.dp, vertical = 8.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) {
        Text(stringResource(R.string.ui_set_icon), style = MaterialTheme.typography.titleMedium, color = Rc.text)
        FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            for (icon in AppIcon.entries) {
                val on = icon == chosen
                val shape = RoundedCornerShape(Rc.radiusMd)
                Column(
                    Modifier.clip(shape).background(if (on) Rc.accent else Rc.surface2).focusRing(shape)
                        .selectable(on, role = Role.RadioButton) {
                            if (!on) { runCatching { AppIcon.choose(ctx, icon) }; chosen = AppIcon.current(ctx) }
                        }
                        .padding(10.dp),
                    horizontalAlignment = Alignment.CenterHorizontally,
                    verticalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    Box(Modifier.size(64.dp).clip(RoundedCornerShape(18.dp)), contentAlignment = Alignment.Center) {
                        // an adaptive icon's layers are 108 units wide, of which 72 show
                        Image(painterResource(R.drawable.ui_ic_launcher_bg), null, Modifier.requiredSize(96.dp))
                        Image(painterResource(icon.foreground), null, Modifier.requiredSize(96.dp))
                    }
                    Text(stringResource(icon.label), style = MaterialTheme.typography.labelLarge, color = if (on) Rc.onAccent else Rc.text)
                }
            }
        }
        Text(stringResource(R.string.ui_set_icon_note), style = MaterialTheme.typography.bodySmall, color = Rc.text3)
    }
}

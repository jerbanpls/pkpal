// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp.ui

import android.os.PowerManager
import java.io.File

/**
 * Why the phone runs slower than it can. No single source is good on every phone: makers set the levels of Android's thermal status where
 * they like (severe can start at 40 degrees on the outside), and some phones lower their clocks and leave the status at none. So the status
 * is read together with the speed the phone still allows its processor (cpufreq, readable for every app), and Battery Saver, which lowers the
 * same clocks, is told apart from heat. The battery's temperature decides nothing: the battery stays cool while the processor is hot.
 */
enum class Slowdown {
    NONE,
    WARM,          // may slow down soon
    HOT,           // slowed down by heat
    POWER_SAVE,    // slowed down by Battery Saver
    LIMITED;       // slowed down, and the phone does not say why

    companion object {
        /** Below this share of full speed the processor counts as held back: many phones keep a little off the top at all times. */
        const val HELD_BACK_PERCENT = 70
        /** The thermal headroom's 1.0 is the level severe starts at. */
        private const val NEARLY_SEVERE = 0.85f

        /** [cpuPercent]: [cpuLimit], null where it cannot be read. [headroom]: PowerManager.getThermalHeadroom, NaN where the phone has none. */
        fun of(status: Int, cpuPercent: Int?, headroom: Float, powerSave: Boolean): Slowdown {
            val held = cpuPercent != null && cpuPercent < HELD_BACK_PERCENT
            return when {
                status >= PowerManager.THERMAL_STATUS_SEVERE -> if (held || cpuPercent == null) HOT else WARM
                status == PowerManager.THERMAL_STATUS_MODERATE -> if (held && !powerSave) HOT else WARM
                !held -> NONE
                powerSave -> POWER_SAVE
                status == PowerManager.THERMAL_STATUS_LIGHT || headroom >= NEARLY_SEVERE -> HOT
                else -> LIMITED
            }
        }

        /** The speed the phone allows its processor now, in percent of what the hardware can do, over all cores; null: not readable. */
        fun cpuLimit(root: File = File("/sys/devices/system/cpu/cpufreq")): Int? {
            var now = 0L
            var full = 0L
            for (p in root.listFiles { f -> f.name.startsWith("policy") }.orEmpty()) {
                val hw = number(File(p, "cpuinfo_max_freq")) ?: continue
                val cap = number(File(p, "scaling_max_freq")) ?: continue
                val cores = text(File(p, "related_cpus"))?.split(' ')?.count { it.isNotBlank() }?.coerceAtLeast(1) ?: 1
                now += minOf(cap, hw) * cores
                full += hw * cores
            }
            return if (full > 0) (now * 100 / full).toInt() else null
        }

        private fun text(f: File) = runCatching { f.readText().trim() }.getOrNull()
        private fun number(f: File) = text(f)?.toLongOrNull()?.takeIf { it > 0 }
    }
}

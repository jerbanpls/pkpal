// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp.ui

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test
import java.io.File
import java.nio.file.Files

class SlowdownTest {
    private val none = Float.NaN

    @Test fun severeCountsAsSlowOnlyWhileTheProcessorIsHeldBack() {
        assertEquals(Slowdown.HOT, Slowdown.of(3, 47, none, false))
        assertEquals(Slowdown.HOT, Slowdown.of(3, null, none, false))    // the speed cannot be read: the phone's word counts
        assertEquals(Slowdown.WARM, Slowdown.of(3, 100, none, false))
        assertEquals(Slowdown.HOT, Slowdown.of(4, 40, none, true))
    }

    @Test fun moderateIsWarmUntilTheClocksGoDown() {
        assertEquals(Slowdown.WARM, Slowdown.of(2, 95, none, false))
        assertEquals(Slowdown.WARM, Slowdown.of(2, null, none, false))
        assertEquals(Slowdown.HOT, Slowdown.of(2, 60, none, false))
    }

    @Test fun aPhoneThatReportsNoHeatIsStillSeen() {
        assertEquals(Slowdown.HOT, Slowdown.of(0, 50, 0.95f, false))
        assertEquals(Slowdown.LIMITED, Slowdown.of(0, 50, none, false))
        assertEquals(Slowdown.LIMITED, Slowdown.of(0, 50, 0.4f, false))
    }

    @Test fun batterySaverIsNotHeat() = assertEquals(Slowdown.POWER_SAVE, Slowdown.of(0, 50, none, true))

    @Test fun aLittleOffTheTopIsNormal() {
        assertEquals(Slowdown.NONE, Slowdown.of(0, 85, none, false))
        assertEquals(Slowdown.NONE, Slowdown.of(1, 100, 0.9f, false))
        assertEquals(Slowdown.NONE, Slowdown.of(0, null, none, true))
    }

    @Test fun theLimitIsOverAllCores() {
        val root = Files.createTempDirectory("cpufreq").toFile()
        try {
            fun policy(name: String, cpus: String, cap: String, hw: String) = File(root, name).apply { mkdirs() }.let {
                File(it, "related_cpus").writeText("$cpus\n"); File(it, "scaling_max_freq").writeText("$cap\n"); File(it, "cpuinfo_max_freq").writeText("$hw\n")
            }
            assertNull(Slowdown.cpuLimit(root))
            policy("policy0", "0 1 2", "1000", "2000")
            policy("policy3", "3", "4000", "4000")
            assertEquals(70, Slowdown.cpuLimit(root))      // (3 * 1000 + 4000) of (3 * 2000 + 4000)
            File(root, "policy3/scaling_max_freq").writeText("9000\n")
            assertEquals(70, Slowdown.cpuLimit(root))      // never above what the hardware can do
        } finally { root.deleteRecursively() }
        assertNull(Slowdown.cpuLimit(root))
    }
}

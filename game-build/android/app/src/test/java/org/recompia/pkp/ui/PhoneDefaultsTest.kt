// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp.ui

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class PhoneDefaultsTest {
    private val gib = 1L shl 30
    private fun mali(ram: Long, swap: Long) = PhoneDefaults.Facts((ram + swap) * gib, "Mali-G715", false, false, "/cache", 2244, 1008, ram * gib)
    private fun cap(f: PhoneDefaults.Facts, ini: Ini = Ini.parse("")): String? {
        PhoneDefaults.apply(ini, Ini.parse(""), "/sdcard/PKPal", f)
        return ini.get("gfx", "texture_cap")
    }

    @Test fun rule() = PhoneDefaults.selfCheck()

    @Test fun largeSwapDoesNotHideATwelveGigabytePhone() {
        assertEquals("2", cap(mali(11, 6)))
        assertEquals("2", cap(mali(11, 12)))
    }

    @Test fun otherPhonesStay() {
        assertNull(cap(mali(15, 8)))
        assertTrue(PhoneDefaults.maliSavers(mali(15, 4)))   // as before
        assertFalse(PhoneDefaults.maliSavers(mali(11, 12).copy(gpu = "Adreno (TM) 750")))
    }

    @Test fun ownValueStays() = assertEquals("0", cap(mali(11, 12), Ini.parse("[gfx]\ntexture_cap = 0\n")))
}

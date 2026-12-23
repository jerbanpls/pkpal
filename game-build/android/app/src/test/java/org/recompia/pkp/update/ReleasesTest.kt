// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp.update

import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class ReleasesTest {
    private fun release(tag: String, pre: Boolean = "-pre" in tag, draft: Boolean = false, prefix: String = "PKPal", sums: Boolean = true): JSONObject {
        fun asset(name: String) = JSONObject().put("name", name).put("browser_download_url", "https://example.invalid/$name").put("size", 1)
        val assets = JSONArray().put(asset("$prefix-${tag.removePrefix("v")}-android-arm64.apk"))
        if (sums) assets.put(asset("SHA256SUMS.txt"))
        return JSONObject().put("tag_name", tag).put("prerelease", pre).put("draft", draft).put("assets", assets)
    }

    private fun pick(have: String, vararg r: JSONObject) = Releases.pick(JSONArray(r.toList()), have)?.version

    @Test
    fun versionsSortAsTheyAreReleased() {
        val order = listOf("0.9.9", "1.0.0-pre1", "1.0.0-pre2", "1.0.0-pre10", "1.0.0", "1.0.1-pre1", "1.0.1", "1.1.0").map { Releases.version(it)!! }
        for (i in order.indices) for (j in order.indices) assertEquals(i > j, Releases.newer(order[i], order[j]))
        assertEquals(Releases.version("v1.2.3"), Releases.version("1.2.3.0"))
        for (bad in listOf("", "1.0", "1.0.0-pre0", "1.0.0-pre", "1.0.0-pre100", "1.0.0-beta1", "coop-v2", "1.0.x", "sources")) assertNull(bad, Releases.version(bad))
    }

    @Test
    fun aTestVersionIsOfferedOnlyToATestVersion() {
        val list = arrayOf(release("v1.0.0-pre1"), release("v1.0.0-pre2"))
        assertEquals("1.0.0-pre2", pick("1.0.0-pre1", *list))
        assertNull(pick("0.9.0", *list))
        assertEquals("1.0.0", pick("1.0.0-pre2", *list, release("v1.0.0")))
        assertNull(pick("0.9.0", release("v1.0.0", pre = true)))
        assertNull(pick("1.0.0", *list))
    }

    @Test
    fun onlyACompleteReleaseIsOffered() {
        assertNull(pick("1.0.0", release("v1.0.1", draft = true)))
        assertNull(pick("1.0.0", release("v1.0.1", sums = false)))
        assertNull(pick("1.0.0", release("v1.0.1", prefix = "Recompia")))
        assertEquals("1.0.1", pick("1.0.0", release("v1.0.1")))
    }

    @Test
    fun aChecksumIsReadByItsFileName() {
        val h = "a".repeat(64)
        assertEquals(h, Releases.sumFor("${"b".repeat(64)} *PKPal-1.0.0-linux-x86_64.tar.gz\n$h *PKPal-1.0.0-android-arm64.apk\n", "PKPal-1.0.0-android-arm64.apk"))
        assertNull(Releases.sumFor("$h *other", "PKPal-1.0.0-android-arm64.apk"))
        assertTrue(Releases.isTest(Releases.version("1.0.0-pre1")!!))
    }
}

// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import org.recompia.pkp.ui.Ini
import java.io.File
import java.io.IOException

class OldFolderTest {
    @get:Rule
    val tmp = TemporaryFolder()

    private lateinit var old: File
    private lateinit var new: File
    private val uid = "0123456789abcdef0123456789abcdef"

    private fun put(root: File, path: String, text: String) = File(root, path).apply { parentFile!!.mkdirs(); writeText(text) }
    private fun tree(root: File) = root.walkTopDown().filter { it.isFile }.associate { it.relativeTo(root).path to it.readText() }

    @Before
    fun setUp() {
        old = File(tmp.root, "Recompia")
        new = File(tmp.root, "PKPal")
        put(old, "save/account/aa/slot.bin", "world")
        put(old, "save/account/aa.meta", "m")
        put(old, "profiles.json", """{"version":2,"active":"default","order":["default"]}""")
        put(old, "profiles/default/profile.json", """{"id":"default","name":"A"}""")
        put(old, "shader_cache/spirv/x.spv", "spv")
        put(old, "dump/.nup_in_place", "${old.path}/dump/game.nup\nstamp\n")
        put(old, "pkp.ini", "[account]\nuid = $uid\nnickname = Leaf\n\n[fs]\nexefs = ${old.path}/dump/exefs ; mine\nromfs = /sdcard/Recompia/dump/romfs\n" +
            "romfs_base = /storage/emulated/0/Download/game.nup\nsave_dir = save\n\n[log]\npath = \"/storage/emulated/0/Recompia/logs/pkp.log\"\n\n" +
            "[gfx]\nvulkan_driver_dir = /data/user/0/org.recompia.pkp/files/gpu_driver\n\n[memory]\nsection_dir = /data/data/org.recompia.pkp/cache\n")
    }

    @Test
    fun askedOnlyWhileOursIsMissing() {
        assertTrue(OldFolder.pending(old, new))
        OldFolder.startFresh(new)
        assertFalse(OldFolder.pending(old, new))
        assertFalse(OldFolder.pending(File(tmp.root, "none"), File(tmp.root, "none2")))
    }

    @Test
    fun startFreshLeavesTheOldFolder() {
        val before = tree(old)
        OldFolder.startFresh(new)
        assertEquals(before, tree(old))
        assertEquals(emptyMap<String, String>(), tree(new))
    }

    @Test
    fun copyTakesTheSaveAndLeavesTheOldFolderWhole() {
        val before = tree(old)
        OldFolder.copySave(old, new)
        assertEquals(before, tree(old))
        val now = tree(new)
        for (k in listOf("save/account/aa/slot.bin", "save/account/aa.meta", "profiles.json", "profiles/default/profile.json")) assertEquals(before[k], now[k])
        assertEquals(5, now.size)   // and pkp.ini; no shader cache, no game files
        val ini = Ini.load(File(new, "pkp.ini"))
        assertEquals(uid, ini.get("account", "uid"))
        assertEquals("Leaf", ini.get("account", "nickname"))
        assertFalse(ini.text().contains("ecompia"))
        assertEquals(listOf("PKPal", "Recompia"), tmp.root.list()!!.sorted())
    }

    @Test
    fun copyFollowsAnotherSaveFolder() {
        val away = File(tmp.root, "my save")
        put(away, "device.meta", "d")
        File(old, "pkp.ini").writeText("[fs]\nsave_dir = ${away.path}\n")
        OldFolder.copySave(old, new)
        assertEquals("d", File(new, "save/device.meta").readText())
        assertEquals("d", File(away, "device.meta").readText())
    }

    @Test
    fun copyWithNothingToCopyStillAnswers() {
        val bare = File(tmp.root, "bare").apply { mkdirs() }
        OldFolder.copySave(bare, new)
        assertTrue(new.isDirectory)
    }

    @Test
    fun aStoppedCopyIsAskedAgain() {
        put(File(tmp.root, "PKPal-copy.tmp"), "save/half", "x")   // the app was closed while it copied
        assertTrue(OldFolder.pending(old, new))
        OldFolder.copySave(old, new)
        assertFalse(File(new, "save/half").exists())
        assertFalse(File(tmp.root, "PKPal-copy.tmp").exists())
    }

    @Test
    fun moveRenamesAndRewritesThePaths() {
        OldFolder.move(old, new)
        assertFalse(old.exists())
        assertEquals("world", File(new, "save/account/aa/slot.bin").readText())
        assertEquals("spv", File(new, "shader_cache/spirv/x.spv").readText())
        val text = File(new, "pkp.ini").readText()
        assertTrue(text, text.contains("exefs = ${new.path}/dump/exefs ; mine\n"))
        val ini = Ini.parse(text)
        assertEquals("${new.path}/dump/romfs", ini.get("fs", "romfs"))
        assertEquals("/storage/emulated/0/Download/game.nup", ini.get("fs", "romfs_base"))
        assertEquals("save", ini.get("fs", "save_dir"))
        assertEquals("${new.path}/logs/pkp.log", ini.get("log", "path"))
        assertNull(ini.get("gfx", "vulkan_driver_dir"))
        assertNull(ini.get("memory", "section_dir"))
        assertEquals(uid, ini.get("account", "uid"))
        assertEquals("${new.path}/dump/game.nup\nstamp\n", File(new, "dump/.nup_in_place").readText())
    }

    @Test
    fun finishMoveRunsAgainAfterAnInterruption() {
        assertTrue(old.renameTo(new))   // closed right after the rename
        OldFolder.finishMove(old, new)
        val once = tree(new)
        OldFolder.finishMove(old, new)
        assertEquals(once, tree(new))
        assertFalse(once.values.any { it.contains("/Recompia") })
    }

    @Test
    fun moveNeverReplacesOurs() {
        put(new, "save/mine", "keep")
        val before = tree(old)
        assertThrows(IOException::class.java) { OldFolder.move(old, new) }
        assertEquals(before, tree(old))
        assertEquals("keep", File(new, "save/mine").readText())
    }

    @Test
    fun onlyTheFolderItselfIsMoved() {
        val o = File("/storage/emulated/0/Recompia"); val n = File("/storage/emulated/0/PKPal")
        assertEquals("/storage/emulated/0/PKPal/dump", OldFolder.moved("/sdcard/Recompia/dump", o, n))
        assertEquals("/storage/emulated/0/PKPal", OldFolder.moved("/storage/emulated/0/recompia", o, n))
        for (same in listOf("/sdcard/Recompia2/dump", "/sdcard/Games/Recompia/dump", "Recompia/dump", "save", ""))
            assertEquals(same, OldFolder.moved(same, o, n))
    }
}

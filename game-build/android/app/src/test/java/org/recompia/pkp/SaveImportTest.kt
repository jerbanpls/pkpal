// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp

import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import org.recompia.pkp.build.FileNode

class SaveImportTest {
    @get:Rule
    val tmp = TemporaryFolder()

    private val mine = Profiles.accountKeyOf("")
    private val second = "d71e478635657ed8bfa86461f045d323"
    private val stranger = "e706fca3edda45f5b01226bdf11ffc4e"

    private fun save(root: File, key: String, text: String): File {
        for (part in listOf("B00", "E00", "G00", "S00")) File(root, "account/$key/$part/$part.BIN").apply { parentFile!!.mkdirs(); writeText("$text $part") }
        File(root, "account/$key.meta").writeText("meta of $text")
        return File(root, "account/$key")
    }

    private fun phone(): File = tmp.newFolder().also {
        save(it, mine, "old"); save(it, second, "second")
        File(it, "account/$mine.commit").writeText("half")
        File(it, "coop-uid.txt").writeText("id")
        File(it, "device").mkdirs(); File(it, "device/d").writeText("old"); File(it, "device.meta").writeText("old")
    }

    private fun stage(picked: File, current: File = phone()): File = File(tmp.newFolder(), "out").also { SaveImport.stage(FileNode(picked), SaveFolder(current, true), mine, it) }
    private fun File.text(path: String) = File(this, path).readText()

    @Test
    fun anotherPlayersSaveGoesToTheActivePlayerAndTheOthersStay() {
        val pc = tmp.newFolder()
        val folder = save(File(pc, "save"), stranger, "brought")
        // the zip's top, its save folder, the account folder and the player's folder itself
        for (picked in listOf(pc, File(pc, "save"), File(pc, "save/account"), folder)) {
            val out = stage(picked)
            assertEquals("$picked", "brought G00", out.text("account/$mine/G00/G00.BIN"))
            assertEquals("brought B00", out.text("account/$mine/B00/B00.BIN"))
            assertEquals("brought E00", out.text("account/$mine/E00/E00.BIN"))
            assertEquals("meta of old", out.text("account/$mine.meta"))
            assertEquals("second G00", out.text("account/$second/G00/G00.BIN"))
            assertEquals("meta of second", out.text("account/$second.meta"))
            assertEquals("id", out.text("coop-uid.txt"))
            assertEquals("old", out.text("device/d"))
            assertFalse(File(out, "account/$mine.commit").exists() || File(out, "account/$stranger").exists())
        }
    }

    @Test
    fun onAnEmptyPhoneTheMetaTheGameNeedsIsWritten() {
        val pc = tmp.newFolder()
        save(pc, stranger, "brought")
        File(pc, "device").mkdirs(); File(pc, "device/d").writeText("new"); File(pc, "device.meta").writeText("new")
        val out = stage(pc, File(tmp.root, "not there"))
        assertEquals("brought S00", out.text("account/$mine/S00/S00.BIN"))
        assertEquals("size=67108864\njournal=67108864\nowner=400a3a01ee4c000\nattr=00c0e41ea0a30004${mine}000000000000000001${"00".repeat(31)}\n",
            out.text("account/$mine.meta"))
        assertEquals("new", out.text("device/d"))
    }

    @Test
    fun aWholeSaveFolderWithTheActivePlayersIsTakenAsItIs() {
        val zip = tmp.newFolder()
        save(File(zip, "save"), mine, "mine"); save(File(zip, "save"), stranger, "other")
        val out = stage(zip)
        assertEquals("mine G00", out.text("account/$mine/G00/G00.BIN"))
        assertEquals("meta of other", out.text("account/$stranger.meta"))
        assertFalse(File(out, "account/$second").exists())
        assertTrue(File(stage(File(zip, "save/account")), "account/$mine/G00").isDirectory)
    }

    @Test
    fun whatCannotBeTakenIsRefusedBeforeAnythingIsWritten() {
        val several = tmp.newFolder()
        save(several, second, "a"); save(several, stranger, "b")
        val out = File(tmp.root, "refused")
        fun why(f: File) = assertThrows(SaveImport.Refused::class.java) { SaveImport.stage(FileNode(f), SaveFolder(phone(), true), mine, out) }.why
        assertEquals(SaveImport.Refusal.SEVERAL, why(several))
        assertEquals(SaveImport.Refusal.NONE, why(tmp.newFolder()))
        assertFalse(out.exists())
    }

    @Test
    fun inAFolderThePlayerChoseOnlyTheSavesAreTouched() {
        val own = phone().also { File(it, "holiday.jpg").writeText("mine"); File(it, "account/notes.txt").writeText("mine") }
        val saves = SaveFolder(own, false)
        val pc = tmp.newFolder().also { save(it, stranger, "brought") }
        val out = File(tmp.newFolder(), "out").also { SaveImport.stage(FileNode(pc), saves, mine, it) }
        assertFalse(File(out, "holiday.jpg").exists())
        val backup = File(tmp.newFolder(), "backup")
        saves.replace(out, backup)
        assertEquals("brought G00", own.text("account/$mine/G00/G00.BIN"))
        assertEquals("second G00", own.text("account/$second/G00/G00.BIN"))
        assertEquals("old G00", backup.text("account/$mine/G00/G00.BIN"))
        assertFalse(File(own, "account/$mine.commit").exists())
        saves.delete()
        assertEquals(listOf("account", "coop-uid.txt", "holiday.jpg"), own.list()!!.sorted())
        assertEquals(listOf("notes.txt"), File(own, "account").list()!!.toList())
    }
}

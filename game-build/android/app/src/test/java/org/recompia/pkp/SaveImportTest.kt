// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp

import java.io.ByteArrayOutputStream
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.concurrent.atomic.AtomicLong
import java.util.zip.DeflaterOutputStream
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import org.recompia.pkp.build.FileNode
import org.recompia.pkp.build.Node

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
    fun aWholeSaveFolderReplacesItsPlayersAndThePhonesOthersStay() {
        val zip = tmp.newFolder()
        // "new" and "old" are as long as each other: the size must not decide which one stays
        save(File(zip, "save"), mine, "new"); save(File(zip, "save"), stranger, "other")
        File(zip, "save/device").mkdirs(); File(zip, "save/device/d").writeText("new"); File(zip, "save/coop-uid.txt").writeText("ID")
        val out = stage(zip)
        assertEquals("new G00", out.text("account/$mine/G00/G00.BIN"))
        assertEquals("meta of new", out.text("account/$mine.meta"))
        assertEquals("meta of other", out.text("account/$stranger.meta"))
        assertEquals("second G00", out.text("account/$second/G00/G00.BIN"))
        assertEquals("meta of second", out.text("account/$second.meta"))
        assertEquals("new", out.text("device/d"))
        assertFalse(File(out, "device.meta").exists() || File(out, "account/$mine.commit").exists())
        assertEquals("ID", out.text("coop-uid.txt"))
        // the account folder alone, without one player's .meta: the rest of the phone's folder stays
        File(zip, "save/account/$stranger.meta").delete(); File(zip, "save/account/$mine.meta").delete()
        val only = stage(File(zip, "save/account"))
        assertEquals("new G00", only.text("account/$mine/G00/G00.BIN"))
        assertEquals("meta of old", only.text("account/$mine.meta"))
        assertEquals(SaveImport.metaText(stranger), only.text("account/$stranger.meta"))
        assertEquals("old", only.text("device/d"))
        assertEquals("id", only.text("coop-uid.txt"))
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

    private fun refused(picked: Node): SaveImport.Refused = assertThrows(SaveImport.Refused::class.java) {
        SaveImport.stage(picked, SaveFolder(phone(), true), mine, File(tmp.newFolder(), "out"))
    }

    /** A CMNDAT.BIN as the game lays it out, of this version. */
    private fun common(version: Int): ByteArray {
        val packed = ByteArrayOutputStream().also { o -> DeflaterOutputStream(o).use { it.write(ByteArray(200_000) { i -> (i * i / 7).toByte() }) } }.toByteArray()
        val head = ByteBuffer.allocate(0x130).order(ByteOrder.LITTLE_ENDIAN).putInt(0, 0x31227687).putInt(4, version).putInt(0x10, 0x130 + packed.size)
        return head.array() + packed + ByteArray(40)
    }

    @Test
    fun onlyADamagedSaveIsRefusedNeverANewerOne() {
        val pc = tmp.newFolder()
        val folder = save(pc, stranger, "brought")
        fun give(path: String, data: ByteArray) = File(folder, path).writeBytes(data)
        fun damaged(path: String) = refused(FileNode(pc)).let { assertEquals(SaveImport.Refusal.DAMAGED to path, it.why to it.file) }
        val good = common(0x2000258)
        val torn = good.copyOf().also { it.fill(0, 0x140, 0x180) }
        for (bad in listOf(good.copyOf(good.size / 2), ByteArray(5000), ByteArray(0), torn)) {
            give("G00/CMNDAT.BIN", bad)
            damaged("G00/CMNDAT.BIN")
        }
        give("G00/CMNDAT.BIN", good)
        give("G00/STGDAT01.BIN", good.copyOf(good.size / 2))
        damaged("G00/STGDAT01.BIN")
        give("G00/STGDAT01.BIN", good)
        give("S00/SYDAT.BIN", ByteArray(0x70))
        damaged("S00/SYDAT.BIN")
        give("S00/SYDAT.BIN", ByteArray(0x71))
        // a newer game's version, and a damaged file whose other copy is whole
        give("G00/CMNDAT.BIN", common(0x2000999))
        assertTrue(File(stage(pc), "account/$mine/G00/CMNDAT.BIN").isFile)
        give("G00/CMNDAT.BIN", ByteArray(5000))
        give("B00/CMNDAT.BIN", good)
        assertTrue(File(stage(pc), "account/$mine/B00/CMNDAT.BIN").isFile)
    }

    @Test
    fun aCoOpWorldIsNoSoloSave() {
        for (own in listOf("server.toml", "world-server/players.txt")) {
            val world = tmp.newFolder()
            val folder = save(world, stranger, "shared")
            File(world, own).apply { parentFile!!.mkdirs(); writeText("x") }
            for (picked in listOf(world, File(world, "account"), folder)) assertEquals("$picked", SaveImport.Refusal.WORLD, refused(FileNode(picked)).why)
        }
    }

    @Test
    fun aSaveWhoseGameWasCutOffIsNeitherTakenNorExported() {
        val pc = tmp.newFolder()
        val folder = save(pc, stranger, "half")
        assertFalse(SaveFolder(pc, true).unfinished())
        File(pc, "account/$stranger.commit").writeText("marker")
        assertTrue(SaveFolder(pc, true).unfinished())
        for (picked in listOf(pc, File(pc, "account"), folder)) assertEquals("$picked", SaveImport.Refusal.UNFINISHED, refused(FileNode(picked)).why)
    }

    /** A folder in which another program writes: every look at a file finds a later time. */
    private class Busy(private val n: FileNode, private val looks: AtomicLong = AtomicLong()) : Node by n {
        override val modified: Long get() = looks.incrementAndGet()
        override fun children(): List<Node> = n.children().map { Busy(it, looks) }
        override fun child(name: String): Node? = (n.child(name) as FileNode?)?.let { Busy(it, looks) }
    }

    @Test
    fun aSaveThatIsWrittenMeanwhileIsNotTaken() {
        val pc = tmp.newFolder().also { save(it, stranger, "brought") }
        assertEquals(SaveImport.Refusal.CHANGED, refused(Busy(FileNode(pc))).why)
    }
}

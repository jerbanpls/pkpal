// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp

import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import org.recompia.pkp.ui.Ini
import java.io.File

class ProfilesTest {
    @get:Rule
    val tmp = TemporaryFolder()

    private fun repoSchemas(): Profiles.PlayerSettings {
        // Test working directory is game-build/android/app
        val candidates = listOf(
            File("../../../runtime/docs"),
            File("../../runtime/docs"),
            File("runtime/docs"),
        )
        val docs = candidates.firstOrNull { File(it, "pkp_ini_schema.json").isFile }
            ?: error("Could not locate runtime/docs from ${File(".").absolutePath}")
        return Profiles.PlayerSettings(
            pkpSchemaJson = File(docs, "pkp_ini_schema.json").readText(),
            controlsSchemaJson = File(docs, "controls_schema.json").readText(),
        )
    }

    @Test
    fun accountKeyOfMatchesPcRuntime() {
        // Built-in default user (empty uid or invalid hex)
        assertEquals("010000000000000070636552484e4341", Profiles.accountKeyOf(""))
        assertEquals("010000000000000070636552484e4341", Profiles.accountKeyOf("not-hex"))
        // Real PC profile uid ("洋芋")
        assertEquals("d71e478635657ed8bfa86461f045d323", Profiles.accountKeyOf("d87e653586471ed723d345f06164a8bf"))
        assertEquals("d71e478635657ed8bfa86461f045d323", Profiles.accountKeyOf("D87E653586471ED723D345F06164A8BF"))
    }

    @Test
    fun iniRemoveFilteredJoined() {
        val ini = Ini.parse("[a]\nx = 1\ny = 2\nx = 3\n\n[b]\nz = 4\n")
        assertTrue(ini.remove("a", "x"))
        assertFalse(ini.remove("a", "x"))
        assertNull(ini.get("a", "x"))
        assertEquals("2", ini.get("a", "y"))

        val onlyB = ini.filtered { s, k -> s == "b" && k != null }
        assertNull(onlyB.get("a", "y"))
        assertEquals("4", onlyB.get("b", "z"))
        assertFalse(onlyB.text().contains("[a]"))

        val onlyA = ini.filtered { s, k -> s == "a" && k != null }
        val joined = onlyA.joined(onlyB)
        assertEquals("2", joined.get("a", "y"))
        assertEquals("4", joined.get("b", "z"))
    }

    @Test
    fun nicknameTruncatesUtf8Cleanly() {
        // 11 Chinese chars = 33 UTF-8 bytes -> must truncate to 10 chars (30 bytes), never split a codepoint
        val eleven = "洋芋大宝超级无敌可爱呀"
        val nick = Profiles.nicknameOf(eleven)
        assertTrue(nick.toByteArray(Charsets.UTF_8).size <= Profiles.MAX_NICK_BYTES)
        assertEquals("洋芋大宝超级无敌可爱", nick)
        assertEquals(Profiles.DEFAULT_NICKNAME, Profiles.nicknameOf(""))
    }

    @Test
    fun renamingKeepsANicknameThePlayerSet() {
        val dir = tmp.newFolder("nickname")
        val ps = repoSchemas()
        val players = listOf("default" to "Own", "p00000001" to Profiles.nicknameOf("B"))
            .map { (id, nick) -> Profiles.Profile(id, if (id == "default") "A" else "B", "", nick) }
        Profiles.save(dir, Profiles.Store("default", players))
        Profiles.rename(dir, ps, "default", "C")
        val after = Profiles.rename(dir, ps, "p00000001", "D").profiles.associate { it.id to it.nickname }
        assertEquals("Own", after["default"])
        assertEquals("D", after["p00000001"])
    }

    @Test
    fun newPlayerStartsWithThePhonesMenuSetting() {
        val dir = tmp.newFolder("seed")
        File(dir, "pkp.ini").writeText("[pkp]\nmenu_in_game = 0\njump = 1\n")
        repoSchemas().seedNewPlayer(dir, fromId = "default", toId = "p00000001")
        val ini = Ini.load(File(dir, Profiles.rel("p00000001", Profiles.PLAYER_INI)))
        assertEquals("0", ini.get("pkp", "menu_in_game"))
        assertNull(ini.get("pkp", "jump"))   // the extras stay at their defaults
    }

    @Test
    fun v1MigratesToV2AndPreservesOrderAndCoopUid() {
        val dir = tmp.newFolder("v1")
        val coopUid = "aebf5875f6b10fd88abce199665dc1bb"
        File(dir, "save").mkdirs()
        File(dir, "save/${Profiles.COOP_UID_FILE}").writeText("$coopUid\r\n")
        File(dir, Profiles.FILE).writeText(
            """
            {
              "active": "../evil",
              "profiles": [
                {"id": "default", "name": "大宝", "uid": "", "nickname": "大宝", "net_uid": ""},
                {"id": "../evil", "name": "洋芋", "uid": "d87e653586471ed723d345f06164a8bf", "nickname": "洋芋", "net_uid": ""}
              ]
            }
            """.trimIndent()
        )
        val store = Profiles.load(dir)
        assertEquals(2, store.profiles.size)
        assertEquals("default", store.profiles[0].id)
        assertEquals(coopUid, store.profiles[0].netUid)
        val second = store.profiles[1]
        assertTrue(Profiles.safeId(second.id))
        assertTrue(second.id.startsWith("p") && second.id.length == 9)
        assertEquals(second.id, store.active)
        assertNotEquals(coopUid, second.netUid)
        assertEquals(32, second.netUid.length)

        val index = JSONObject(File(dir, Profiles.FILE).readText())
        assertEquals(2, index.getInt("version"))
        assertEquals(2, index.getJSONArray("profiles").length())
        assertEquals(store, Profiles.load(dir))

        // Removing one record file leaves the remaining profile readable (not damaged)
        assertTrue(Profiles.recordPath(dir, second.id).delete())
        val afterMissing = Profiles.load(dir)
        assertEquals(1, afterMissing.profiles.size)
        assertFalse(Profiles.isDamaged(dir))
    }

    @Test
    fun playerWhoseRecordDoesNotReadKeepsItsPlace() {
        val dir = tmp.newFolder("unreadable-record")
        val players = listOf("default" to "A", "p00000001" to "B").map { (id, name) -> Profiles.Profile(id, name, "", name) }
        Profiles.save(dir, Profiles.Store("default", players))
        val record = Profiles.recordPath(dir, "p00000001")
        val good = record.readText()
        record.writeText("{")
        Profiles.save(dir, Profiles.load(dir))   // any change on the Players page
        record.writeText(good)
        assertEquals(listOf("A", "B"), Profiles.load(dir).profiles.map { it.name })
    }

    @Test
    fun damagedProfilesJsonIsNotOverwrittenOnReadAndBackedUpOnSave() {
        val dir = tmp.newFolder("damaged")
        val raw = "{\"active\":\"default\",\"profiles\":["
        File(dir, Profiles.FILE).writeText(raw)
        assertTrue(Profiles.isDamaged(dir))
        val loaded = Profiles.load(dir)
        assertEquals(1, loaded.profiles.size)
        assertEquals(raw, File(dir, Profiles.FILE).readText())
        assertFalse(File(dir, Profiles.DIR).exists())

        // Saving backs up the damaged file first
        Profiles.save(dir, loaded)
        val backups = dir.listFiles { _, name -> name.startsWith("${Profiles.FILE}.damaged-") }.orEmpty()
        assertEquals(1, backups.size)
        assertEquals(raw, backups[0].readText())
        assertFalse(Profiles.isDamaged(dir))
    }

    @Test
    fun launcherFieldInRecordSurvivesSave() {
        val dir = tmp.newFolder("launcher-field")
        val ps = repoSchemas()
        val (store, added) = Profiles.add(dir, ps, "洋芋")
        val recFile = Profiles.recordPath(dir, added.id)
        val obj = JSONObject(recFile.readText())
        obj.put("launcher", JSONObject().put("online_name", "YangYu").put("theme", "pack/blue"))
        recFile.writeText(obj.toString(2))

        Profiles.rename(dir, ps, added.id, "小洋芋")
        val after = JSONObject(recFile.readText())
        assertEquals("小洋芋", after.getString("name"))
        assertEquals("YangYu", after.getJSONObject("launcher").getString("online_name"))
        assertEquals("pack/blue", after.getJSONObject("launcher").getString("theme"))
        assertEquals(store.profiles.size, Profiles.load(dir).profiles.size)
    }

    @Test
    fun addSelectRenameRemoveAndApplyActive() {
        val dir = tmp.newFolder("ops")
        val ps = repoSchemas()
        File(dir, "pkp.ini").writeText("[account]\nnickname = Player大宝\n[pkp]\ncamera_aim = 1\nresolution = 75\n")
        File(dir, "controls.ini").writeText("[display]\nfps_limit = 60\n[bindings.pad]\njump = A\n")

        // Without profiles.json, applyActive removes stale [play] player_* keys
        val stale = Ini.load(File(dir, "pkp.ini"))
        stale.set("play", "player_controls", "profiles/default/controls.ini")
        stale.set("play", "player_ini", "profiles/default/player.ini")
        stale.save(File(dir, "pkp.ini"))
        Profiles.applyActive(dir, ps)
        assertNull(Ini.load(File(dir, "pkp.ini")).get("play", "player_controls"))
        assertNull(Ini.load(File(dir, "pkp.ini")).get("play", "player_ini"))

        // Add second player -> default takes over shared player settings, new player gets empty player.ini + copied controls
        val (s1, p2) = Profiles.add(dir, ps, "洋芋")
        assertEquals(2, s1.profiles.size)
        assertEquals(Profiles.DEFAULT_ID, s1.active)
        assertEquals("1", Ini.load(File(dir, Profiles.rel(Profiles.DEFAULT_ID, Profiles.PLAYER_INI))).get("pkp", "camera_aim"))
        assertNull(Ini.load(File(dir, Profiles.rel(p2.id, Profiles.PLAYER_INI))).get("pkp", "camera_aim"))
        assertEquals("A", Ini.load(File(dir, Profiles.rel(p2.id, Profiles.CONTROLS))).get("bindings.pad", "jump"))
        assertNull(Ini.load(File(dir, Profiles.rel(p2.id, Profiles.CONTROLS))).get("display", "fps_limit"))

        // Select p2 -> pkp.ini points to p2's uid, nickname, net_uid and player files
        Profiles.select(dir, ps, p2.id)
        val pkp = Ini.load(File(dir, "pkp.ini"))
        assertEquals(p2.uid, pkp.get("account", "uid"))
        assertEquals("洋芋", pkp.get("account", "nickname"))
        assertEquals(p2.netUid, pkp.get("net", "uid"))
        assertEquals(Profiles.rel(p2.id, Profiles.CONTROLS), pkp.get("play", "player_controls"))
        assertEquals(Profiles.rel(p2.id, Profiles.PLAYER_INI), pkp.get("play", "player_ini"))

        // Layered reads/writes: player-scoped writes go to p2's player.ini, PC-scoped writes go to shared pkp.ini
        assertNull(ps.effectivePkp(dir).get("pkp", "camera_aim"))
        ps.writeKey(dir, "pkp", "pkp", "camera_aim", "0")
        ps.writeKey(dir, "pkp", "pkp", "resolution", "90")
        assertEquals("0", Ini.load(File(dir, Profiles.rel(p2.id, Profiles.PLAYER_INI))).get("pkp", "camera_aim"))
        assertEquals("1", Ini.load(File(dir, Profiles.rel(Profiles.DEFAULT_ID, Profiles.PLAYER_INI))).get("pkp", "camera_aim"))
        assertEquals("90", Ini.load(File(dir, "pkp.ini")).get("pkp", "resolution"))
        assertNull(Ini.load(File(dir, Profiles.rel(p2.id, Profiles.PLAYER_INI))).get("pkp", "resolution"))

        // Create a dummy save for p2, then remove p2 -> active switches back to default, save & profile folder remain untouched
        val saveDir = Profiles.saveDirOf(dir, p2)
        saveDir.mkdirs()
        File(saveDir, "slot0.bin").writeBytes(ByteArray(128))
        assertEquals(128L, Profiles.saveSizeOf(dir, p2))

        val afterRemove = Profiles.remove(dir, ps, p2.id)
        assertEquals(1, afterRemove.profiles.size)
        assertEquals(Profiles.DEFAULT_ID, afterRemove.active)
        assertTrue(File(saveDir, "slot0.bin").isFile)
        assertTrue(Profiles.folder(dir, p2.id).isDirectory)
        assertEquals(Profiles.rel(Profiles.DEFAULT_ID, Profiles.PLAYER_INI), Ini.load(File(dir, "pkp.ini")).get("play", "player_ini"))
    }

    @Test
    fun duplicateNameAndDefaultRemovalAreRejected() {
        val dir = tmp.newFolder("errors")
        val ps = repoSchemas()
        Profiles.add(dir, ps, "Alice")
        try {
            Profiles.add(dir, ps, "alice")
            throw AssertionError("Expected duplicate error")
        } catch (e: Profiles.ProfileException) {
            assertEquals(Profiles.ErrorCode.DUPLICATE_NAME, e.code)
        }
        try {
            Profiles.remove(dir, ps, Profiles.DEFAULT_ID)
            throw AssertionError("Expected cannot remove default error")
        } catch (e: Profiles.ProfileException) {
            assertEquals(Profiles.ErrorCode.CANNOT_REMOVE_DEFAULT, e.code)
        }
    }
}

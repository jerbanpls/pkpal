// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp

import android.content.Context
import org.json.JSONArray
import org.json.JSONObject
import org.recompia.pkp.ui.AppViewModel
import org.recompia.pkp.ui.Ini
import org.recompia.pkp.ui.PhoneDefaults
import java.io.File
import java.nio.file.Files
import java.nio.file.StandardCopyOption
import java.security.SecureRandom
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/**
 * Multi-player profiles and per-player settings layout, kept 100% compatible with the PC launcher
 * (`launcher/app/src/players/store.rs`, `list.rs`, `scope.rs`):
 *
 *   `<dataRoot>/profiles.json`                { version: 2, active, order: [ids], profiles: [...] }
 *   `<dataRoot>/profiles/<id>/profile.json`   { id, name, uid, nickname, net_uid, launcher?: {...} }
 *   `<dataRoot>/profiles/<id>/controls.ini`   active player's controls (`[play] player_controls`)
 *   `<dataRoot>/profiles/<id>/player.ini`     active player's `[pkp]` player keys (`[play] player_ini`)
 *
 * Without `profiles.json`, nothing here is written and shared `pkp.ini` / `controls.ini` remain untouched.
 * Removing a profile never deletes its folder or its save directory (`save/account/<accountKey>`).
 */
object Profiles {
    const val FILE = "profiles.json"
    const val DIR = "profiles"
    const val RECORD = "profile.json"
    const val CONTROLS = "controls.ini"
    const val PLAYER_INI = "player.ini"
    const val DEFAULT_ID = "default"
    const val DEFAULT_NICKNAME = "Player"
    const val MAX_NAME = 24
    const val MAX_NICK_BYTES = 32
    const val VERSION = 2
    const val BUILT_IN_UID = "000000000000000141434e4852656370"
    const val COOP_UID_FILE = "coop-uid.txt"

    private const val PKP_INI = "pkp.ini"
    private const val CONTROLS_INI = "controls.ini"
    private const val GAME_SECTION = "pkp"

    private val rng = SecureRandom()

    @Volatile
    private var cachedSettings: PlayerSettings? = null

    enum class ErrorCode {
        EMPTY_NAME,
        NAME_TOO_LONG,
        CONTROL_CHARS,
        DUPLICATE_NAME,
        NOT_FOUND,
        CANNOT_REMOVE_DEFAULT,
        DAMAGED_BACKUP_FAILED,
    }

    class ProfileException(val code: ErrorCode, message: String) : Exception(message)

    data class Profile(
        val id: String,
        val name: String,
        val uid: String,
        val nickname: String,
        val netUid: String = "",
    )

    data class Store(
        val active: String,
        val profiles: List<Profile>,
    ) {
        fun get(id: String): Profile? = profiles.firstOrNull { it.id == id }
        fun activeProfile(): Profile = get(active) ?: profiles.first()
    }

    private data class Record(
        val profile: Profile,
        val launcher: JSONObject?,
    )

    private sealed interface Found {
        data object Missing : Found
        data object Damaged : Found
        data class V1(val store: Store) : Found
        data class V2(val active: String, val order: List<String>, val records: List<Record>) : Found
    }

    // ---- PlayerSettings (per-player layered ini routing) ------------------------------------------------------------------------

    enum class Scope {
        PC,
        PLAYER,
        FILE;

        companion object {
            fun of(word: String?): Scope? = when (word?.lowercase(Locale.ROOT)) {
                "pc" -> PC
                "player" -> PLAYER
                "file" -> FILE
                else -> null
            }
        }
    }

    data class LayeredFiles(
        val controls: File?,
        val ini: File?,
    )

    class PlayerSettings(pkpSchemaJson: String, controlsSchemaJson: String) {
        private val pkpKeyScopes: Map<Pair<String, String>, Scope> = parseKeyScopes(pkpSchemaJson)
        private val controlsKeyScopes: Map<Pair<String, String>, Scope> = parseKeyScopes(controlsSchemaJson)
        private val controlsSectionScopes: Map<String, Scope> = parseSectionScopes(controlsSchemaJson)

        fun pkpScope(section: String, key: String): Scope {
            val s = section.lowercase(Locale.ROOT)
            if (s != GAME_SECTION) return Scope.PC
            return pkpKeyScopes[s to key.lowercase(Locale.ROOT)] ?: Scope.PC
        }

        fun controlsScope(section: String, key: String?): Scope {
            val s = section.lowercase(Locale.ROOT)
            if (key != null) {
                controlsKeyScopes[s to key.lowercase(Locale.ROOT)]?.let { return it }
            }
            controlsSectionScopes[s]?.let { return it }
            if (s.startsWith("bindings.")) {
                controlsSectionScopes["bindings.*"]?.let { return it }
            }
            return Scope.PC
        }

        fun controlsPlayerPart(ini: Ini): Ini = ini.filtered { s, k ->
            if (s.isEmpty()) false
            else {
                val sc = controlsScope(s, k)
                sc == Scope.PLAYER || sc == Scope.FILE
            }
        }

        fun controlsSharedPart(ini: Ini): Ini = ini.filtered { s, k ->
            if (s.isEmpty()) true
            else controlsScope(s, k) != Scope.PLAYER
        }

        fun pkpPlayerPart(ini: Ini): Ini = ini.filtered { s, k ->
            k != null && pkpScope(s, k) == Scope.PLAYER
        }

        fun pkpSharedPart(ini: Ini): Ini = ini.filtered { s, k ->
            k == null || pkpScope(s, k) != Scope.PLAYER
        }

        /** Reads `[play] player_controls` and `[play] player_ini` from `<dir>/pkp.ini`. */
        fun files(dir: File): LayeredFiles {
            val pkp = Ini.load(File(dir, PKP_INI))
            val sharedControls = canonical(File(dir, CONTROLS_INI))
            val controls = pkp.get("play", "player_controls")?.trim()?.takeIf { it.isNotEmpty() }
                ?.let { resolvePath(dir, it) }
                ?.takeUnless { canonical(it) == sharedControls }
            val ini = pkp.get("play", "player_ini")?.trim()?.takeIf { it.isNotEmpty() }
                ?.let { resolvePath(dir, it) }
            return LayeredFiles(controls = controls, ini = ini)
        }

        /** Effective pkp.ini view: when `player_ini` is named, player-scoped `[pkp]` keys come solely from `player_ini`. */
        fun effectivePkp(dir: File): Ini {
            val shared = Ini.load(File(dir, PKP_INI))
            val playerPath = files(dir).ini ?: return shared
            val player = if (playerPath.isFile) Ini.load(playerPath) else Ini.empty()
            return pkpSharedPart(shared).joined(pkpPlayerPart(player))
        }

        /** Effective controls.ini view: when `player_controls` exists, player-scoped sections overlay shared controls.ini. */
        fun effectiveControls(dir: File): Ini {
            val shared = Ini.load(File(dir, CONTROLS_INI))
            val playerPath = files(dir).controls ?: return shared
            if (!playerPath.isFile) return shared
            val player = Ini.load(playerPath)
            return controlsSharedPart(shared).joined(controlsPlayerPart(player))
        }

        /** Returns the player's file path when `(file, section, key)` belongs to the active player, or null for the shared file. */
        fun route(files: LayeredFiles, file: String, section: String, key: String): File? = when (file) {
            "pkp" -> if (pkpScope(section, key) == Scope.PLAYER) files.ini else null
            "controls" -> if (controlsScope(section, key) == Scope.PLAYER) files.controls else null
            else -> null
        }

        fun hasPlayerIni(dir: File, id: String): Boolean = File(dir, rel(id, PLAYER_INI)).isFile

        /** Copies existing shared player settings into `profiles/<id>/` without modifying shared files. Never overwrites existing files. */
        fun migrateFirstPlayer(dir: File, id: String) {
            val playerIni = File(dir, rel(id, PLAYER_INI))
            if (!playerIni.exists()) {
                val pkpFile = File(dir, PKP_INI)
                val copied = if (pkpFile.isFile) pkpPlayerPart(Ini.load(pkpFile)) else Ini.empty()
                copied.save(playerIni)
            }
            val playerControls = File(dir, rel(id, CONTROLS))
            if (!playerControls.exists()) {
                val sharedControls = File(dir, CONTROLS_INI)
                if (sharedControls.isFile) {
                    controlsPlayerPart(Ini.load(sharedControls)).save(playerControls)
                }
            }
        }

        /** Seeds a new player `toId`: a `player.ini` with only what this phone needs (so gameplay extras start at defaults) and `fromId`'s controls (or shared controls.ini). */
        fun seedNewPlayer(dir: File, fromId: String, toId: String) {
            val playerIni = File(dir, rel(toId, PLAYER_INI))
            if (!playerIni.exists()) {
                val shared = Ini.load(File(dir, PKP_INI))
                val ini = Ini.empty()
                for ((s, k) in PhoneDefaults.PLAYER_KEYS) shared.get(s, k)?.let { ini.set(s, k, it) }
                ini.save(playerIni)
            }
            val destControls = File(dir, rel(toId, CONTROLS))
            if (destControls.exists()) return
            val fromControls = File(dir, rel(fromId, CONTROLS))
            val sharedControls = File(dir, CONTROLS_INI)
            val src = when {
                fromControls.isFile -> Ini.load(fromControls)
                sharedControls.isFile -> Ini.load(sharedControls)
                else -> null
            }
            if (src != null) controlsPlayerPart(src).save(destControls)
        }

        /** Applies `(section, key, value)` edits to a player file, creating it from shared player part (controls) or empty (pkp) when missing. */
        fun applyTo(dir: File, file: String, path: File, edits: List<Triple<String, String, String>>) {
            val ini = when (file) {
                "controls" -> when {
                    path.isFile -> Ini.load(path)
                    File(dir, CONTROLS_INI).isFile -> controlsPlayerPart(Ini.load(File(dir, CONTROLS_INI)))
                    else -> Ini.empty()
                }
                else -> if (path.isFile) Ini.load(path) else Ini.empty()
            }
            for ((s, k, v) in edits) ini.set(s, k, v)
            ini.save(path)
        }

        /** Routes a single write to either the active player's file or the shared `pkp.ini` / `controls.ini`. */
        fun writeKey(dir: File, file: String, section: String, key: String, value: String) {
            val target = route(files(dir), file, section, key)
            if (target != null) {
                applyTo(dir, file, target, listOf(Triple(section, key, value)))
            } else {
                val shared = File(dir, if (file == "pkp") PKP_INI else CONTROLS_INI)
                val ini = Ini.load(shared)
                ini.set(section, key, value)
                ini.save(shared)
            }
        }

        companion object {
            private fun parseKeyScopes(json: String): Map<Pair<String, String>, Scope> {
                if (json.isBlank()) return emptyMap()
                val out = HashMap<Pair<String, String>, Scope>()
                val sections = JSONObject(json).optJSONArray("sections") ?: return out
                for (i in 0 until sections.length()) {
                    val s = sections.optJSONObject(i) ?: continue
                    val secName = s.optString("name").lowercase(Locale.ROOT)
                    val keys = s.optJSONArray("keys") ?: continue
                    for (j in 0 until keys.length()) {
                        val k = keys.optJSONObject(j) ?: continue
                        val keyName = k.optString("key").lowercase(Locale.ROOT)
                        val sc = Scope.of(k.optString("scope")) ?: continue
                        out[secName to keyName] = sc
                    }
                }
                return out
            }

            private fun parseSectionScopes(json: String): Map<String, Scope> {
                if (json.isBlank()) return emptyMap()
                val out = HashMap<String, Scope>()
                val map = JSONObject(json).optJSONObject("section_scopes") ?: return out
                val it = map.keys()
                while (it.hasNext()) {
                    val sec = it.next()
                    val sc = Scope.of(map.optString(sec)) ?: continue
                    out[sec.lowercase(Locale.ROOT)] = sc
                }
                return out
            }

            private fun resolvePath(dir: File, raw: String): File {
                val f = File(raw)
                return if (f.isAbsolute) f else File(dir, raw)
            }

            private fun canonical(f: File): File = runCatching { f.canonicalFile }.getOrElse { f.absoluteFile }
        }
    }

    fun playerSettings(ctx: Context): PlayerSettings {
        cachedSettings?.let { return it }
        synchronized(this) {
            cachedSettings?.let { return it }
            val created = PlayerSettings(
                pkpSchemaJson = AppViewModel.readText(ctx, "pkp_ini_schema.json"),
                controlsSchemaJson = AppViewModel.readText(ctx, "controls_schema.json"),
            )
            cachedSettings = created
            return created
        }
    }

    // ---- IDs, names, paths, account key -----------------------------------------------------------------------------------------

    fun rel(id: String, file: String): String = "$DIR/$id/$file"

    fun folder(dir: File, id: String): File = File(File(dir, DIR), id)

    fun recordPath(dir: File, id: String): File = File(folder(dir, id), RECORD)

    fun safeId(id: String): Boolean =
        id.length in 1..64 && id.all { it in 'a'..'z' || it in 'A'..'Z' || it in '0'..'9' || it == '-' || it == '_' }

    private fun isHex32(s: String): Boolean =
        s.length == 32 && s.all { it in '0'..'9' || it in 'a'..'f' || it in 'A'..'F' }

    private fun asciiEqIgnoreCase(a: String, b: String): Boolean {
        if (a.length != b.length) return false
        for (i in a.indices) {
            val c1 = a[i]
            val c2 = b[i]
            if (c1 == c2) continue
            val l1 = if (c1 in 'A'..'Z') (c1.code + 32).toChar() else c1
            val l2 = if (c2 in 'A'..'Z') (c2.code + 32).toChar() else c2
            if (l1 != l2) return false
        }
        return true
    }

    /**
     * Converts `[account] uid` (32-hex big-endian hi64 + lo64, or blank for built-in user) to the
     * save folder key `save/account/<accountKey>`: each 8-byte half reversed to little-endian hex.
     */
    fun accountKeyOf(uidHex: String): String {
        val hex = uidHex.trim().takeIf { isHex32(it) } ?: BUILT_IN_UID
        val sb = StringBuilder(32)
        for (half in 0..1) {
            val base = half * 16
            for (byteIdx in 7 downTo 0) {
                val pos = base + byteIdx * 2
                sb.append(hex[pos].lowercaseChar())
                sb.append(hex[pos + 1].lowercaseChar())
            }
        }
        return sb.toString()
    }

    fun saveDirOf(dir: File, profile: Profile): File =
        File(File(Paths.saveDirOf(dir), "account"), accountKeyOf(profile.uid))

    fun saveSizeOf(dir: File, profile: Profile): Long {
        val d = saveDirOf(dir, profile)
        if (!d.isDirectory) return 0L
        return d.walkTopDown().filter { it.isFile }.sumOf { it.length() }
    }

    fun cleanName(raw: String): String {
        val trimmed = raw.trim()
        if (trimmed.isEmpty()) throw ProfileException(ErrorCode.EMPTY_NAME, "Player name cannot be empty.")
        if (trimmed.codePointCount(0, trimmed.length) > MAX_NAME) {
            throw ProfileException(ErrorCode.NAME_TOO_LONG, "Player name must be at most $MAX_NAME characters.")
        }
        var i = 0
        while (i < trimmed.length) {
            val cp = trimmed.codePointAt(i)
            if (Character.isISOControl(cp)) {
                throw ProfileException(ErrorCode.CONTROL_CHARS, "Player name contains invalid control characters.")
            }
            i += Character.charCount(cp)
        }
        return trimmed
    }

    fun nicknameOf(name: String): String {
        val out = StringBuilder()
        var bytes = 0
        var i = 0
        while (i < name.length) {
            val cp = name.codePointAt(i)
            val charBytes = when {
                cp <= 0x7F -> 1
                cp <= 0x7FF -> 2
                cp <= 0xFFFF -> 3
                else -> 4
            }
            if (bytes + charBytes > MAX_NICK_BYTES) break
            out.appendCodePoint(cp)
            bytes += charBytes
            i += Character.charCount(cp)
        }
        return out.toString().ifEmpty { DEFAULT_NICKNAME }
    }

    private fun newUid(taken: Set<String>): String {
        val buf = ByteArray(16)
        while (true) {
            rng.nextBytes(buf)
            var hiZero = true
            var loZero = true
            for (i in 0 until 8) if (buf[i].toInt() != 0) hiZero = false
            for (i in 8 until 16) if (buf[i].toInt() != 0) loZero = false
            if (hiZero || loZero) continue
            val sb = StringBuilder(32)
            for (b in buf) sb.append(String.format(Locale.ROOT, "%02x", b.toInt() and 0xFF))
            val hex = sb.toString()
            if (asciiEqIgnoreCase(hex, BUILT_IN_UID)) continue
            if (taken.any { asciiEqIgnoreCase(it, hex) }) continue
            return hex
        }
    }

    private fun newProfileId(takenIds: Set<String>): String {
        val buf = ByteArray(4)
        while (true) {
            rng.nextBytes(buf)
            val sb = StringBuilder(9).append('p')
            for (b in buf) sb.append(String.format(Locale.ROOT, "%02x", b.toInt() and 0xFF))
            val id = sb.toString()
            if (id !in takenIds) return id
        }
    }

    private fun ownNetUid(dir: File, taken: Set<String>): String {
        val f = File(File(dir, "save"), COOP_UID_FILE)
        val fromFile = runCatching { f.readText() }.getOrNull()
            ?.trimEnd('\r', '\n', ' ')
            ?.takeIf { isHex32(it) && it.any { ch -> ch != '0' } }
            ?.lowercase(Locale.ROOT)
        if (fromFile != null && taken.none { asciiEqIgnoreCase(it, fromFile) }) return fromFile
        return newUid(taken)
    }

    private fun takenIds(profiles: List<Profile>): MutableSet<String> {
        val out = LinkedHashSet<String>()
        for (p in profiles) {
            if (p.uid.isNotEmpty()) out.add(p.uid.lowercase(Locale.ROOT))
            if (p.netUid.isNotEmpty()) out.add(p.netUid.lowercase(Locale.ROOT))
        }
        return out
    }

    private fun defaultProfile(dir: File): Profile {
        val ini = Ini.load(File(dir, PKP_INI))
        val uid = ini.get("account", "uid")?.trim().orEmpty()
        val nick = ini.get("account", "nickname")?.trim()?.takeIf { it.isNotEmpty() } ?: DEFAULT_NICKNAME
        val netUid = ini.get("net", "uid")?.trim().orEmpty()
        return Profile(id = DEFAULT_ID, name = nick, uid = uid, nickname = nick, netUid = netUid)
    }

    // ---- Store persistence (v1/v2 + damaged protection) -------------------------------------------------------------------------

    fun exists(dir: File = Paths.dataRoot): Boolean = File(dir, FILE).isFile

    fun isDamaged(dir: File = Paths.dataRoot): Boolean = find(dir) is Found.Damaged

    private fun parseProfileObj(obj: JSONObject, forcedId: String? = null): Profile? {
        val id = forcedId ?: obj.optString("id", "").takeIf { it.isNotEmpty() } ?: return null
        val name = obj.optString("name", "").takeIf { it.isNotEmpty() } ?: return null
        val uid = obj.optString("uid", "")
        val nickname = obj.optString("nickname", "")
        val netUid = obj.optString("net_uid", "")
        return Profile(id = id, name = name, uid = uid, nickname = nickname, netUid = netUid)
    }

    private fun readRecord(dir: File, id: String): Record? {
        val f = recordPath(dir, id)
        if (!f.isFile) return null
        val obj = runCatching { JSONObject(f.readText()) }.getOrNull() ?: return null
        val profile = parseProfileObj(obj, forcedId = id) ?: return null
        val launcher = obj.optJSONObject("launcher")
        return Record(profile = profile, launcher = launcher)
    }

    private fun find(dir: File): Found {
        val file = File(dir, FILE)
        if (!file.exists()) return Found.Missing
        val raw = runCatching { file.readText() }.getOrNull() ?: return Found.Damaged
        val root = runCatching { JSONObject(raw) }.getOrNull() ?: return Found.Damaged
        if (root.has("version")) {
            val ver = root.optInt("version", -1)
            if (ver != VERSION) return Found.Damaged
            val active = root.optString("active", "")
            val orderArr = root.optJSONArray("order") ?: return Found.Damaged
            val order = ArrayList<String>(orderArr.length())
            val seen = HashSet<String>()
            val records = ArrayList<Record>()
            for (i in 0 until orderArr.length()) {
                val id = orderArr.optString(i, "")
                if (!safeId(id) || !seen.add(id)) continue
                order.add(id)
                readRecord(dir, id)?.let { records.add(it) }
            }
            if (records.isEmpty()) return Found.Damaged
            val resolvedActive = if (records.any { it.profile.id == active }) active else records[0].profile.id
            return Found.V2(active = resolvedActive, order = order, records = records)
        }
        // Version 1 format: { active, profiles: [...] }
        val arr = root.optJSONArray("profiles") ?: return Found.Damaged
        val profiles = ArrayList<Profile>(arr.length())
        for (i in 0 until arr.length()) {
            val obj = arr.optJSONObject(i) ?: return Found.Damaged
            val p = parseProfileObj(obj) ?: return Found.Damaged
            profiles.add(p)
        }
        if (profiles.isEmpty()) return Found.Damaged
        val active = root.optString("active", "").takeIf { a -> profiles.any { it.id == a } } ?: profiles[0].id
        return Found.V1(Store(active = active, profiles = profiles))
    }

    fun load(dir: File = Paths.dataRoot): Store = when (val found = find(dir)) {
        is Found.V2 -> Store(active = found.active, profiles = found.records.map { it.profile })
        is Found.V1 -> migrateV1(dir, found.store)
        Found.Missing, Found.Damaged -> {
            val def = defaultProfile(dir)
            Store(active = def.id, profiles = listOf(def))
        }
    }

    private fun migrateV1(dir: File, v1: Store): Store {
        val usedIds = HashSet<String>()
        var active = v1.active
        val fixed = v1.profiles.map { p ->
            val newId = if (safeId(p.id) && usedIds.add(p.id)) {
                p.id
            } else {
                val gen = newProfileId(usedIds)
                usedIds.add(gen)
                if (active == p.id) active = gen
                gen
            }
            p.copy(id = newId)
        }
        val migrated = Store(active = if (fixed.any { it.id == active }) active else fixed[0].id, profiles = fixed)
        return runCatching { save(dir, migrated) }.getOrElse { migrated }
    }

    private fun keepDamaged(dir: File) {
        if (find(dir) !is Found.Damaged) return
        val src = File(dir, FILE)
        val stamp = SimpleDateFormat("yyyyMMdd-HHmmss", Locale.ROOT).format(Date())
        var dest = File(dir, "$FILE.damaged-$stamp")
        var n = 2
        while (dest.exists()) {
            dest = File(dir, "$FILE.damaged-$stamp-$n")
            n++
        }
        try {
            Files.copy(src.toPath(), dest.toPath())
        } catch (e: Exception) {
            throw ProfileException(ErrorCode.DAMAGED_BACKUP_FAILED, "Could not back up damaged $FILE: ${e.message}")
        }
    }

    private fun profileToJson(p: Profile): JSONObject = JSONObject().apply {
        put("id", p.id)
        put("name", p.name)
        put("uid", p.uid)
        put("nickname", p.nickname)
        put("net_uid", p.netUid)
    }

    private fun recordToJson(r: Record): JSONObject = profileToJson(r.profile).apply {
        if (r.launcher != null) put("launcher", r.launcher)
    }

    private fun writeAtomic(file: File, text: String) {
        file.parentFile?.mkdirs()
        val tmp = File(file.parentFile, "${file.name}.${Thread.currentThread().id}.${System.nanoTime()}.tmp")
        try {
            tmp.writeText(text, Charsets.UTF_8)
            try {
                Files.move(tmp.toPath(), file.toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE)
            } catch (_: Exception) {
                if (!tmp.renameTo(file)) file.writeText(text, Charsets.UTF_8)
            }
        } finally {
            tmp.delete()
        }
    }

    fun save(dir: File, store: Store): Store {
        keepDamaged(dir)
        // a player whose record does not read now keeps its place, as on the PC: it is there again when the file is
        val unread = (find(dir) as? Found.V2)?.order.orEmpty().filter { id -> store.get(id) == null && readRecord(dir, id) == null }
        val taken = takenIds(store.profiles)
        val existingById = HashMap<String, Record>()
        for (p in store.profiles) {
            if (safeId(p.id)) readRecord(dir, p.id)?.let { existingById[p.id] = it }
        }
        val finalized = store.profiles.map { p ->
            if (p.netUid.isNotEmpty()) p
            else {
                val net = ownNetUid(dir, taken)
                taken.add(net.lowercase(Locale.ROOT))
                p.copy(netUid = net)
            }
        }
        val active = if (finalized.any { it.id == store.active }) store.active else finalized[0].id

        for (p in finalized) {
            require(safeId(p.id)) { "Unsafe profile id: ${p.id}" }
            val prev = existingById[p.id]
            val rec = Record(profile = p, launcher = prev?.launcher)
            val recFile = recordPath(dir, p.id)
            if (prev == null || prev.profile != p || !recFile.isFile) {
                writeAtomic(recFile, recordToJson(rec).toString(2) + "\n")
            }
        }

        val orderArr = JSONArray().apply { finalized.forEach { put(it.id) }; unread.forEach { put(it) } }
        val profilesArr = JSONArray().apply { finalized.forEach { put(profileToJson(it)) } }
        val index = JSONObject().apply {
            put("version", VERSION)
            put("active", active)
            put("order", orderArr)
            put("profiles", profilesArr)
        }
        writeAtomic(File(dir, FILE), index.toString(2) + "\n")
        return Store(active = active, profiles = finalized)
    }

    // ---- Profile operations -----------------------------------------------------------------------------------------------------

    private fun takeOverShared(dir: File, ps: PlayerSettings, store: Store) {
        for (p in store.profiles) {
            if (!ps.hasPlayerIni(dir, p.id)) {
                ps.migrateFirstPlayer(dir, p.id)
            }
        }
    }

    fun applyActive(dir: File, ps: PlayerSettings) {
        val pkpFile = File(dir, PKP_INI)
        if (!exists(dir)) {
            if (!pkpFile.isFile) return
            val ini = Ini.loadForEdit(pkpFile) ?: return
            val r1 = ini.remove("play", "player_controls")
            val r2 = ini.remove("play", "player_ini")
            if (r1 || r2) ini.save(pkpFile)
            return
        }
        val store = load(dir)
        takeOverShared(dir, ps, store)
        val active = store.activeProfile()
        val ini = Ini.loadForEdit(pkpFile) ?: return
        if (active.uid.isEmpty()) ini.remove("account", "uid") else ini.set("account", "uid", active.uid)
        if (active.nickname.isEmpty()) ini.remove("account", "nickname") else ini.set("account", "nickname", active.nickname)
        if (active.netUid.isNotEmpty()) ini.set("net", "uid", active.netUid)
        ini.set("play", "player_controls", rel(active.id, CONTROLS))
        ini.set("play", "player_ini", rel(active.id, PLAYER_INI))
        ini.save(pkpFile)
    }

    fun applyActive(ctx: Context, dir: File = Paths.dataRoot) = applyActive(dir, playerSettings(ctx))

    fun add(dir: File, ps: PlayerSettings, rawName: String): Pair<Store, Profile> {
        val name = cleanName(rawName)
        val current = load(dir)
        if (current.profiles.any { asciiEqIgnoreCase(it.name, name) }) {
            throw ProfileException(ErrorCode.DUPLICATE_NAME, "A player named \"$name\" already exists.")
        }
        // Migrate existing players from shared files before seeding the new one
        takeOverShared(dir, ps, current)
        val taken = takenIds(current.profiles)
        val uid = newUid(taken).also { taken.add(it) }
        val netUid = newUid(taken).also { taken.add(it) }
        val id = newProfileId(current.profiles.map { it.id }.toSet())
        val added = Profile(id = id, name = name, uid = uid, nickname = nicknameOf(name), netUid = netUid)
        val fromId = current.activeProfile().id
        ps.seedNewPlayer(dir, fromId = fromId, toId = id)
        val saved = save(dir, Store(active = current.active, profiles = current.profiles + added))
        applyActive(dir, ps)
        return saved to (saved.get(id) ?: added)
    }

    fun add(ctx: Context, rawName: String, dir: File = Paths.dataRoot): Pair<Store, Profile> =
        add(dir, playerSettings(ctx), rawName)

    fun rename(dir: File, ps: PlayerSettings, id: String, rawName: String): Store {
        val name = cleanName(rawName)
        val current = load(dir)
        if (current.get(id) == null) throw ProfileException(ErrorCode.NOT_FOUND, "Player not found.")
        if (current.profiles.any { it.id != id && asciiEqIgnoreCase(it.name, name) }) {
            throw ProfileException(ErrorCode.DUPLICATE_NAME, "A player named \"$name\" already exists.")
        }
        val updated = current.profiles.map { p ->
            when {
                p.id != id -> p
                // the nickname follows the name unless the player set one of their own (as on the PC)
                p.nickname.isEmpty() || p.nickname == nicknameOf(p.name) -> p.copy(name = name, nickname = nicknameOf(name))
                else -> p.copy(name = name)
            }
        }
        val saved = save(dir, Store(active = current.active, profiles = updated))
        applyActive(dir, ps)
        return saved
    }

    fun rename(ctx: Context, id: String, rawName: String, dir: File = Paths.dataRoot): Store =
        rename(dir, playerSettings(ctx), id, rawName)

    fun remove(dir: File, ps: PlayerSettings, id: String): Store {
        if (id == DEFAULT_ID) {
            throw ProfileException(ErrorCode.CANNOT_REMOVE_DEFAULT, "The default player cannot be removed.")
        }
        val current = load(dir)
        if (current.get(id) == null) throw ProfileException(ErrorCode.NOT_FOUND, "Player not found.")
        val remaining = current.profiles.filter { it.id != id }
        val nextActive = if (current.active == id) {
            remaining.firstOrNull { it.id == DEFAULT_ID }?.id ?: remaining[0].id
        } else current.active
        val saved = save(dir, Store(active = nextActive, profiles = remaining))
        applyActive(dir, ps)
        return saved
    }

    fun remove(ctx: Context, id: String, dir: File = Paths.dataRoot): Store =
        remove(dir, playerSettings(ctx), id)

    fun select(dir: File, ps: PlayerSettings, id: String): Store {
        val current = load(dir)
        if (current.get(id) == null) throw ProfileException(ErrorCode.NOT_FOUND, "Player not found.")
        val saved = save(dir, Store(active = id, profiles = current.profiles))
        applyActive(dir, ps)
        return saved
    }

    fun select(ctx: Context, id: String, dir: File = Paths.dataRoot): Store =
        select(dir, playerSettings(ctx), id)
}

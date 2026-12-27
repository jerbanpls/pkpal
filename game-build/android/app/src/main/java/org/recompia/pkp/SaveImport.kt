// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
package org.recompia.pkp

import java.io.File
import org.recompia.pkp.build.Copier
import org.recompia.pkp.build.FileNode
import org.recompia.pkp.build.Node

/**
 * What a picked zip or folder brings, laid out as the save folder that takes the present one's place. The rule is the PC launcher's
 * (launcher/app/src/players/import.rs): one player's save goes to the active player whoever it belonged to, as the game only looks at
 * `account/<the active player's key>`. A whole save folder that holds the active player's save among others (this app's own export) is
 * taken as it is.
 */
object SaveImport {
    enum class Refusal { NONE, SEVERAL }
    class Refused(val why: Refusal) : Exception(why.name)

    /** Every folder the game keeps in a player's save. Older saves have no `E00`. */
    private val PARTS = listOf("B00", "E00", "G00", "S00")
    /** Size and journal size the runtime gives the account save, and the game's program id (account.rs). */
    private const val ACCOUNT_SAVE_SIZE = 0x4000000L
    private const val PROGRAM_ID = 0x0400A3A01EE4C000L

    private fun isSave(n: Node) = n.isDir && n.child("G00")?.isDir == true && n.child("S00")?.isDir == true

    /** The players' saves right in [n]; the runtime's and the launcher's leftovers carry a dot. */
    private fun saves(n: Node?) = n?.takeIf { it.isDir }?.children().orEmpty().filter { '.' !in it.name && isSave(it) }

    /**
     * Fills [into] from [picked] (only read) and [current], the files of the present save folder (only read); [key]: the active player's folder
     * name. One player's save: everything of [current] but that player's, then the save. Throws [Refused] before anything is written.
     */
    fun stage(picked: Node, current: SaveFolder, key: String, into: File) {
        val roots = listOfNotNull(picked, picked.child("save"))
        roots.firstOrNull(::isSave)?.let { return one(it, null, current, key, into) }
        // a save folder, or its account folder itself
        val root = roots.firstOrNull { saves(it.child("account")).isNotEmpty() }
        val account = root?.child("account") ?: picked
        val found = saves(account)
        when {
            found.isEmpty() -> throw Refused(Refusal.NONE)
            found.size == 1 -> one(found[0], root, current, key, into)
            found.none { it.name.equals(key, ignoreCase = true) } -> throw Refused(Refusal.SEVERAL)
            else -> Copier.copy(root ?: account, if (root != null) into else File(into, "account"), { false }) {}
        }
    }

    /** [root]: the save folder [save] is in, when there is one: its device save comes along. */
    private fun one(save: Node, root: Node?, current: SaveFolder, key: String, into: File) {
        val device = root?.child("device")?.takeIf { it.isDir && root.child("device.meta") != null }
        val account = File(into, "account").apply { mkdirs() }
        for (e in current.entries()) Copier.copy(FileNode(File(current.dir, e)), File(into, e), { false }, skip = { n ->
            val f = (n as FileNode).file
            // the player's own save goes, and with it what a killed game left of a commit: that must not be applied over the new one
            (f.parentFile == File(current.dir, "account") && f.name.startsWith(key, ignoreCase = true) && !f.name.endsWith(".meta")) ||
                (device != null && f.parentFile == current.dir && f.name in listOf("device", "device.meta"))
        }) {}
        for (part in PARTS) save.child(part)?.takeIf { it.isDir }?.let { Copier.copy(it, File(account, "$key/$part"), { false }) {} }
        val meta = File(account, "$key.meta")
        if (!meta.isFile) meta.writeText(metaText(key))
        if (device != null) for (n in listOf(device, root.child("device.meta")!!)) Copier.copy(n, File(into, n.name), { false }) {}
    }

    /** A .meta as the runtime's create_save writes it. */
    fun metaText(key: String): String {
        val app = (0..7).joinToString("") { "%02x".format(PROGRAM_ID shr (8 * it) and 0xFF) }
        return "size=$ACCOUNT_SAVE_SIZE\njournal=$ACCOUNT_SAVE_SIZE\nowner=${PROGRAM_ID.toString(16)}\n" +
            "attr=$app$key${"00".repeat(8)}01${"00".repeat(31)}\n"
    }
}

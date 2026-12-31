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
 * `account/<the active player's key>`. A whole save folder that holds the active player's save among others (this app's own export)
 * replaces the players it holds; the phone's other players keep theirs.
 */
object SaveImport {
    /**
     * WORLD: a co-op world of Recompia, which holds no player to go on with alone. UNFINISHED: its game was cut off while saving and has not
     * finished yet. CHANGED: it was written while it was copied. DAMAGED: [Refused.file] is (see [SaveCheck]).
     */
    enum class Refusal { NONE, SEVERAL, WORLD, UNFINISHED, CHANGED, DAMAGED }
    class Refused(val why: Refusal, val file: String = "") : Exception("${why.name} $file".trim())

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
     * name. What the import brings is never copied from [current], then it is added. Throws [Refused]; what is in [into] is of no use then.
     * [note] gets what the log should hold.
     */
    fun stage(picked: Node, current: SaveFolder, key: String, into: File, note: (String) -> Unit = {}) {
        val roots = listOfNotNull(picked, picked.child("save"))
        val direct = roots.firstOrNull(::isSave)
        // a save folder, or its account folder itself
        val root = if (direct != null) null else roots.firstOrNull { saves(it.child("account")).isNotEmpty() }
        val account = root?.child("account") ?: picked
        val found = if (direct != null) listOf(direct) else saves(account)
        val several = found.size > 1
        if (found.isEmpty()) throw Refused(Refusal.NONE)
        if (isWorld(root, picked)) throw Refused(Refusal.WORLD)
        if (several && found.none { it.name.equals(key, ignoreCase = true) }) throw Refused(Refusal.SEVERAL)
        val beside = if (direct === picked) parent(picked) else account
        if (found.any { beside?.child("${it.name}.commit") != null }) throw Refused(Refusal.UNFINISHED)

        val sources = if (several) listOf(root ?: account) else PARTS.mapNotNull { found[0].child(it) }
        fun state() = sources.flatMap { listing(it, it.name) }.sorted()
        val before = state()
        val copied = runCatching {
            if (several) all(found.map { it.name }, root, account, current, into)
            else one(found[0], root, current, key, into)
        }
        if (runCatching { state() }.getOrNull() != before) throw Refused(Refusal.CHANGED)
        copied.getOrThrow()
        for (name in if (several) found.map { it.name } else listOf(key))
            SaveCheck.damaged(File(into, "account/$name"), note)?.let { throw Refused(Refusal.DAMAGED, it) }
    }

    /** Every file below [n] with its size and time: the same before and after a copy when nobody wrote meanwhile. */
    private fun listing(n: Node, at: String): List<String> =
        if (n.isDir) n.children().flatMap { listing(it, "$at/${it.name}") } else listOf("$at ${n.length} ${n.modified}")

    /** The folder [n] is in, when that can be told: a document of the picker does not know it. */
    private fun parent(n: Node): Node? = (n as? FileNode)?.file?.absoluteFile?.parentFile?.let(::FileNode)

    /** The server of a co-op world keeps its own files beside `account/`. [root]: the folder with `account/`, null when less was picked. */
    private fun isWorld(root: Node?, picked: Node): Boolean {
        val world = root ?: listOfNotNull(picked, parent(picked)).firstOrNull { it.name == "account" }?.let(::parent) ?: return false
        return world.child("server.toml") != null || world.child("world-server")?.isDir == true
    }

    /**
     * The players [names] of [account] and what else its save folder [root] holds, beside what only [current] has. Nothing that comes from
     * both is copied from [current] first: [Copier.copy] takes a file of the same size for one that is there already.
     */
    private fun all(names: List<String>, root: Node?, account: Node, current: SaveFolder, into: File) {
        val top = root?.children().orEmpty().map { it.name }.toSet().let { if ("device" in it || "device.meta" in it) it + setOf("device", "device.meta") else it }
        val brought = account.children().map { it.name }.toSet()
        for (e in current.entries()) Copier.copy(FileNode(File(current.dir, e)), File(into, e), { false }, skip = { n ->
            val f = (n as FileNode).file
            when (f.parentFile) {
                current.dir -> f.name != "account" && f.name in top
                // a player who comes along: only a .meta the import lacks stays
                File(current.dir, "account") -> f.name in brought || (!f.name.endsWith(".meta") && names.any { f.name.startsWith(it, ignoreCase = true) })
                else -> false
            }
        }) {}
        Copier.copy(root ?: account, if (root != null) into else File(into, "account"), { false }) {}
        for (name in names) File(into, "account/$name.meta").let { if (!it.isFile) it.writeText(metaText(name)) }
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

// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
package org.recompia.pkp.build

import com.github.luben.zstd.ZstdIOException
import com.github.luben.zstd.ZstdInputStream
import java.io.File
import java.io.FileInputStream
import java.io.IOException
import java.io.InputStream
import java.math.BigInteger
import java.nio.ByteBuffer
import java.nio.channels.FileChannel
import java.security.MessageDigest

/**
 * A .nup game package (format: github.com/a55uka/nup, SPEC.md): its programs and add-ons with their files, and single files read
 * from it. The package is untrusted: [read] checks every number before it is used. The channel stays the caller's; it is read by
 * position only and must stay open while files are read.
 */
class Nup private constructor(
    private val ch: FileChannel,
    /** `<uuid hex>:<file size>:<SHA-256 hex of the table of contents>`: kept on players' phones ([NupUnpack]), so its form is fixed. */
    val stamp: String,
    /** The updates, newest first, then the base game. */
    val programs: List<Program>,
    /** Add-on id (16 capital hex digits) -> its romfs files. */
    val addOns: List<Pair<String, List<Entry>>>,
) {
    /** The content is not a sound package. A read error of the storage stays a plain [IOException]. */
    open class Damaged(message: String) : IOException(message)
    class NotNup(message: String) : Damaged(message)
    class Newer(message: String) : Damaged(message)

    /** A file: [path] below its exefs or romfs, [stored] the bytes it takes in the package. */
    class Entry internal constructor(
        val path: String, val size: Long, val stored: Long, val zstd: Boolean,
        internal val offset: Long, internal val sha256: ByteArray,
    )

    /**
     * [romfs]: for an update that is not standalone, completed with the base game's files ([merged]), or only its own when the
     * package has no base game ([needsBase]).
     */
    class Program internal constructor(
        val update: Boolean, val version: Long, val exefs: List<Entry>, val romfs: List<Entry>,
        val needsBase: Boolean, val merged: Boolean,
    )

    /** The first [n] plain bytes of [e], fewer when it is shorter. */
    fun head(e: Entry, n: Int): ByteArray {
        val out = ByteBuffer.allocate(minOf(n.toLong(), e.size).toInt())
        plain(e) { block ->
            out.put(block.array(), 0, minOf(block.limit(), out.remaining()))
            if (!out.hasRemaining()) return out.array()
        }
        if (out.hasRemaining()) throw Damaged("${e.path}: ends early")
        return out.array()
    }

    /**
     * Writes [e] to [dst] through a .part file, renamed once its length and hash are right. With [resume] a [dst] that already has
     * its size is kept (false). [moved] gets the bytes written since its last call.
     */
    fun extract(e: Entry, dst: File, resume: Boolean, cancelled: () -> Boolean, moved: (Long) -> Unit): Boolean {
        if (resume && dst.isFile && dst.length() == e.size) { moved(e.size); return false }
        clearWay(dst)
        val part = File(dst.path + ".part")
        try {
            write(e, part, cancelled, moved)
            if (!part.renameTo(dst)) throw IOException("cannot rename $part")
        } finally {
            part.delete()   // there only after an error or a cancel
        }
        return true
    }

    /** Makes the folders [dst] goes to and removes an old one, so that its room is free. */
    private fun clearWay(dst: File) {
        val dir = dst.absoluteFile.parentFile
        if (dir != null && !dir.isDirectory && !dir.mkdirs()) throw IOException("cannot create $dir")
        if (dst.exists() && !dst.delete()) throw IOException("cannot delete $dst")
    }

    /** Writes the plain bytes of [e] to [to]; returns only when they are the ones recorded. */
    private fun write(e: Entry, to: File, cancelled: () -> Boolean, moved: (Long) -> Unit) {
        fun goOn() { if (cancelled()) throw InterruptedException() }
        val sha = MessageDigest.getInstance("SHA-256")
        var written = 0L
        to.outputStream().use { out ->
            goOn()
            plain(e) { block ->
                val n = block.limit()
                if (written + n > e.size) throw Damaged("${e.path}: longer than its ${e.size} bytes")
                sha.update(block.array(), 0, n)
                out.write(block.array(), 0, n)
                written += n
                moved(n.toLong())
                goOn()
            }
        }
        if (written != e.size) throw Damaged("${e.path}: $written of ${e.size} bytes")
        if (!sha.digest().contentEquals(e.sha256)) throw Damaged("${e.path}: wrong SHA-256")
    }

    /** Hands the plain bytes of [e] to [take] in blocks from 0 to the limit, each good until the next. */
    private inline fun plain(e: Entry, take: (ByteBuffer) -> Unit) {
        val stored = stored(e)
        if (!e.zstd) return stored.forEach(take)
        val block = ByteBuffer.allocate(BLOCK)
        try {
            ZstdInputStream(BlockStream(stored.iterator())).use { input ->
                while (true) {
                    val n = input.read(block.array())
                    if (n < 0) break
                    block.limit(n)
                    take(block)
                }
            }
        } catch (x: ZstdIOException) {
            throw Damaged("${e.path}: ${x.message}")
        }
    }

    /** The bytes [e] takes in the package, block by block in one buffer. */
    private fun stored(e: Entry): Sequence<ByteBuffer> {
        val block = ByteBuffer.allocate(minOf(e.stored, BLOCK.toLong()).toInt())
        val end = e.offset + e.stored
        return (e.offset until end step BLOCK.toLong()).asSequence().map { at ->
            block.clear().limit(minOf(end - at, BLOCK.toLong()).toInt())
            ch.load(block, at)
        }
    }

    /** [blocks] as the stream the decoder wants. */
    private class BlockStream(private val blocks: Iterator<ByteBuffer>) : InputStream() {
        private var block = ByteBuffer.allocate(0)

        private fun more(): Boolean {
            if (!block.hasRemaining() && blocks.hasNext()) block = blocks.next()
            return block.hasRemaining()
        }

        override fun read(): Int = if (more()) block.get().toInt() and 0xFF else -1

        override fun read(b: ByteArray, off: Int, len: Int): Int =
            if (more()) minOf(len, block.remaining()).also { block.get(b, off, it) } else -1

        /** Lets the decoder fill a whole block at a time. */
        override fun available() = block.remaining()
    }

    companion object {
        private const val BLOCK = 1 shl 20
        private const val HEADER = 0x80
        private const val MAGIC = 0x0150554EL   // "NUP", 1
        // chosen, not measured: a real package holds a handful of programs and add-ons, and a table of contents of about 100 KiB,
        // which is held in memory whole
        private const val MAX_PACKAGES = 1024L
        private const val MAX_TOC = 4L shl 20

        /** [f] starts as a package does, whatever its name. */
        fun isNup(f: File): Boolean =
            runCatching { FileInputStream(f).use { it.channel.span(0, 4).number(0, 4) == MAGIC } }.getOrDefault(false)

        /** Reads and checks the header and the table of contents; the files' own hashes are checked as they are written. */
        fun read(ch: FileChannel): Nup {
            val size = ch.size()
            if (size < HEADER) throw NotNup("$size bytes, too short for a header")
            val h = ch.span(0, HEADER)
            if (h.number(0x00, 4) != MAGIC) throw NotNup("starts with ${hex(h.bytes(0x00, 4))}")
            if (h.number(0x4C, 4) != 0L) throw Newer("header flags ${h.number(0x4C, 4)}")
            val headerSize = h.number(0x04, 2)
            val tocAt = h.number(0x08, 8)
            val tocSize = h.number(0x10, 8)
            val dataAt = h.number(0x38, 8)
            val fileSize = h.number(0x40, 8)
            val packages = h.number(0x48, 4)
            if (fileSize != size) throw Damaged("$size bytes, the header says $fileSize")
            if (headerSize < HEADER || tocAt != headerSize) throw Damaged("header of $headerSize bytes, table of contents at $tocAt")
            if (tocSize > MAX_TOC || !inside(tocAt, tocSize, size)) throw Damaged("table of contents of $tocSize bytes")
            if (dataAt % ALIGN != 0L || dataAt !in tocAt + tocSize..size) throw Damaged("data at $dataAt")
            if (packages !in 1..MAX_PACKAGES) throw Damaged("$packages packages")
            val toc = ch.span(tocAt, tocSize.toInt())
            val sha = MessageDigest.getInstance("SHA-256").digest(toc.bytes(0, toc.size))
            if (!sha.contentEquals(h.bytes(0x18, 32))) throw Damaged("wrong SHA-256 of the table of contents")
            val contents = NupContents(toc, packages, dataAt, size)
            return Nup(ch, "${hex(h.bytes(0x50, 16))}:$size:${hex(sha)}", contents.programs(), contents.addOns())
        }

        private fun hex(b: ByteArray) = BigInteger(1, b).toString(16).padStart(b.size * 2, '0')
    }
}

/** Files, and the whole data area, start on a multiple of this. */
private const val ALIGN = 16

/** Fills [into] up to its limit from [at] on, and turns it round for reading. */
private fun FileChannel.load(into: ByteBuffer, at: Long): ByteBuffer {
    val end = at + into.remaining()
    do {
        if (read(into, end - into.remaining()) < 0) throw Nup.Damaged("the package ends early, before $end")
    } while (into.hasRemaining())
    into.flip()
    return into
}

private fun FileChannel.span(at: Long, size: Int) = Span(load(ByteBuffer.allocate(size), at).array(), 0, size)

/** A stretch of the header or the table of contents. [part] and [records] check what the package says; the rest is for fixed places in it. */
private class Span(private val data: ByteArray, private val from: Int, val size: Int) {
    /** The number of [bytes] bytes at [at], lowest first; one of 8 bytes past the signed range comes out negative. */
    fun number(at: Int, bytes: Int): Long {
        var n = 0L
        for (i in from + at + bytes - 1 downTo from + at) n = (n shl 8) or (data[i].toLong() and 0xFF)
        return n
    }

    fun bytes(at: Int, n: Int) = data.copyOfRange(from + at, from + at + n)

    fun text() = String(data, from, size, Charsets.UTF_8)

    fun part(at: Long, size: Long, what: String): Span {
        if (!inside(at, size, this.size.toLong())) throw Nup.Damaged("$what at $at, $size bytes of ${this.size}")
        return Span(data, from + at.toInt(), size.toInt())
    }

    /** [count] records of [each] bytes, from [at] on. */
    fun records(at: Long, count: Long, each: Int, what: String): Records {
        if (count !in 0..size / each) throw Nup.Damaged("$count ${what}s in $size bytes")
        return Records(part(at, count * each, what), count, each, at + count * each, what)
    }
}

/** A table of records of [each] bytes that ends at [end]. */
private class Records(private val span: Span, val count: Long, private val each: Int, val end: Long, private val what: String) {
    operator fun get(i: Long): Span {
        if (i !in 0 until count) throw Nup.Damaged("$what $i of $count")
        return span.part(i * each, each.toLong(), what)
    }

    /** The places of the [n] records from [first] on. */
    fun range(first: Long, n: Long): LongRange {
        if (!inside(first, n, count)) throw Nup.Damaged("$n ${what}s from $first on, of $count")
        return first until first + n
    }
}

/** [size] bytes at [at] lie below [end]; a number past the signed range is negative here and does not. */
private fun inside(at: Long, size: Long, end: Long) = at in 0..end && size in 0..end - at

/**
 * The table of contents [toc] of a package of [packages] records, whose files lie in [dataAt] until [dataEnd]. A folder or file
 * record is checked when a tree reaches it.
 */
private class NupContents(toc: Span, packages: Long, private val dataAt: Long, private val dataEnd: Long) {
    private class Package(val id: Long, val kind: Int, val standalone: Boolean, val version: Long, val exefs: Long, val romfs: Long)

    private val dirs: Records
    private val files: Records
    private val children: Records
    private val names: Span
    private val packages: List<Package>
    /** What may still be listed, see [spend]. */
    private var room = toc.size.toLong() * LISTING_FACTOR

    init {
        val head = toc.part(0, TOC_HEADER, "table of contents")
        if (head.number(0x00, 4) != TOC_MAGIC) throw Nup.Damaged("table of contents starts with ${head.number(0x00, 4)}")
        if (head.number(0x04, 4) != packages) throw Nup.Damaged("${head.number(0x04, 4)} packages in the table of contents, $packages in the header")
        val records = toc.records(TOC_HEADER, packages, 0x40, "package")
        dirs = toc.records(records.end, head.number(0x08, 8), 0x18, "folder")
        files = toc.records(dirs.end, head.number(0x10, 8), 0x50, "file")
        val namesAt = head.number(0x18, 8)
        names = toc.part(namesAt, head.number(0x20, 8), "names")
        if (namesAt < files.end) throw Nup.Damaged("names at $namesAt, inside the records")
        children = toc.records(files.end, (namesAt - files.end) / 4, 4, "child slot")
        this.packages = (0 until packages).map { readPackage(records[it]) }
    }

    /** The first base game with a romfs: some packers write a base record without one. */
    private val base = this.packages.firstOrNull { it.kind == BASE && it.romfs != NONE }
    private val baseFiles = base?.let { tree(it.romfs) }.orEmpty()

    fun programs(): List<Nup.Program> {
        val (updates, bases) = packages.filter { (it.kind == BASE || it.kind == UPDATE) && it.exefs != NONE }.partition { it.kind == UPDATE }
        return (updates.sortedByDescending { it.version } + bases).map(::program)
    }

    fun addOns() = packages.filter { it.kind == ADD_ON && it.romfs != NONE }.map { "%016X".format(it.id) to tree(it.romfs) }

    private fun program(p: Package): Nup.Program {
        val partial = p.kind == UPDATE && !p.standalone
        val merged = partial && base != null
        val own = if (p === base) baseFiles else tree(p.romfs)
        val romfs = if (!merged) own else {
            spend(baseFiles.size * LISTING_COST)
            (own + baseFiles).distinctBy { it.path }   // the first of a path stays: the update's
        }
        return Nup.Program(p.kind == UPDATE, p.version, tree(p.exefs), romfs, needsBase = partial && !merged, merged = merged)
    }

    private fun readPackage(r: Span): Package {
        val kind = r.number(0x18, 1).toInt()
        if (kind >= FIRST_UNKNOWN_KIND) throw Nup.Newer("package of kind $kind")
        dirs[r.number(0x08, 4)]   // its root, not used, but it has to be there
        val (exefs, romfs) = listOf(0x0C, 0x10).map { at -> r.number(at, 4).also { if (it != NONE) dirs[it] } }
        return Package(r.number(0x00, 8), kind, r.number(0x19, 1) and STANDALONE != 0L, r.number(0x14, 4), exefs, romfs)
    }

    /** Every file below folder [dir], in the package's order; none for [NONE]. */
    private fun tree(dir: Long): List<Nup.Entry> = ArrayList<Nup.Entry>().also { if (dir != NONE) walk(dirs[dir], "", 0, it) }

    /** A folder that contains itself ends at [MAX_DEPTH]. */
    private fun walk(dir: Span, prefix: String, depth: Int, out: MutableList<Nup.Entry>) {
        if (depth > MAX_DEPTH) throw Nup.Damaged("folders more than $MAX_DEPTH deep, or in a circle")
        for (i in children.range(dir.number(0x08, 4), dir.number(0x0C, 4))) {
            val node = children[i].number(0, 4)
            if (node < dirs.count) dirs[node].let { walk(it, path(prefix, it) + "/", depth + 1, out) }
            else out += entry(prefix, files[node - dirs.count])
        }
    }

    private fun entry(prefix: String, r: Span): Nup.Entry {
        val path = path(prefix, r)
        val size = r.number(0x08, 8)
        val offset = r.number(0x10, 8)
        val stored = r.number(0x18, 8)
        val codec = r.number(0x40, 1)
        if (codec > ZSTD) throw Nup.Newer("$path: compression $codec")
        if (size !in 0..MAX_FILE) throw Nup.Damaged("$path: $size bytes")
        if (codec != ZSTD && stored != size) throw Nup.Damaged("$path: $size bytes, stored in $stored")
        if (stored != 0L && (offset < dataAt || offset % ALIGN != 0L || !inside(offset, stored, dataEnd)))
            throw Nup.Damaged("$path: stored at $offset, $stored bytes")
        return Nup.Entry(path, size, stored, codec == ZSTD, offset, r.bytes(0x20, 32))
    }

    /** [prefix] and the name of the folder or file record [r]. */
    private fun path(prefix: String, r: Span): String {
        val part = names.part(r.number(0x00, 4), r.number(0x04, 4), "name")
        spend(LISTING_COST + prefix.length + part.size)
        val name = part.text()
        if (name.isEmpty() || name == "." || name == ".." || name.any { it < ' ' || it in "/\\:<>\"|?*" })
            throw Nup.Damaged("name not allowed: \"$name\"")
        return prefix + name
    }

    /** Folders that share folders can list far more than the table holds: the memory it takes stays in proportion to the table. */
    private fun spend(cost: Long) {
        room -= cost
        if (room < 0) throw Nup.Damaged("lists too many files for its table of contents")
    }

    private companion object {
        const val TOC_MAGIC = 0x01434F54L   // "TOC", 1
        const val TOC_HEADER = 0x30L
        const val NONE = 0xFFFFFFFFL
        const val BASE = 0
        const val UPDATE = 1
        const val ADD_ON = 2
        const val FIRST_UNKNOWN_KIND = 5
        const val STANDALONE = 1L
        const val ZSTD = 1L
        // chosen, not measured. The game's largest file is under 2 GiB. A listed file or folder costs about LISTING_COST bytes and
        // its path; LISTING_FACTOR times the table leaves room for a dozen updates over one base game
        const val MAX_FILE = 32L shl 30
        const val MAX_DEPTH = 64
        const val LISTING_COST = 128L
        const val LISTING_FACTOR = 16
    }
}

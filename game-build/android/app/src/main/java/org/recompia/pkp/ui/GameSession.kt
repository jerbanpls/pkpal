// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp.ui

import android.app.ActivityManager
import android.app.ApplicationExitInfo
import android.content.Context
import android.os.SystemClock
import android.util.Log
import kotlinx.coroutines.delay
import org.json.JSONObject
import org.recompia.pkp.Paths
import java.io.File

/**
 * What happened in the last game session, for Home: its length, whether it reached the first frame, whether an error ended it, and whether
 * the runtime fell back to the system driver. The game runs in the `:game` process, so the two processes share a small file: GameActivity writes the
 * start and the end, the UI reads it together with the runtime log once the game process is gone.
 * A custom GPU driver that ends two starts in a row before the first frame is reported as a crash loop (Home then offers the
 * system driver).
 */
object GameSession {
    /** Runtime log lines (runtime/src/gfx/nvn/nvn_replay.cpp, runtime/src/os/os_android_vkdriver.cpp). */
    private const val FIRST_FRAME = "first frame with"
    private const val FALLBACK = "using the system driver"
    private const val CLOSE_MS = 20_000L
    /** What the runtime writes into the data root when an error ends the game. Android ending it for memory leaves none. */
    val ERROR_REPORTS = listOf("_crash.txt", "_fatal.txt")

    data class Outcome(val lengthMs: Long, val firstFrame: Boolean, val crashed: Boolean, val fallback: String?, val driverActive: Boolean, val failedStarts: Int)

    private fun file(ctx: Context) = File(ctx.filesDir, "session.json")

    private fun read(ctx: Context) = runCatching { JSONObject(file(ctx).readText()) }.getOrNull()
    private fun write(ctx: Context, j: JSONObject) = runCatching { file(ctx).writeText(j.toString()) }

    /** GameActivity.onCreate (game process). */
    fun started(ctx: Context) {
        val old = read(ctx)
        write(ctx, JSONObject().put("start", System.currentTimeMillis()).put("failed", old?.optInt("failed") ?: 0)
            .put("driver", runCatching { GpuDriver.current() != null }.getOrDefault(false)))
    }

    /** GameActivity.onDestroy when finishing (game process). */
    fun ended(ctx: Context) {
        read(ctx)?.let { write(ctx, it.put("end", System.currentTimeMillis())) }
    }

    fun gameRunning(ctx: Context): Boolean = ctx.getSystemService(ActivityManager::class.java).runningAppProcesses
        ?.any { it.processName == ctx.packageName + ":game" } == true

    /**
     * Home is up again before the ended game's process is gone (it frees gigabytes first). Waits for that; true when [last] has
     * something new to read. False at once when no ended game is closing (one waiting in the background is not).
     */
    suspend fun awaitClosed(ctx: Context): Boolean {
        if (read(ctx)?.let { it.has("end") && !it.has("evaluated") } != true || !gameRunning(ctx)) return false
        val t0 = SystemClock.elapsedRealtime()
        while (gameRunning(ctx)) {
            if (SystemClock.elapsedRealtime() - t0 > CLOSE_MS) {
                Log.w(Paths.TAG, "game session: the ended game's process is still there after $CLOSE_MS ms, Home keeps what it has")
                return false
            }
            delay(200)
        }
        Log.i(Paths.TAG, "game session: the game's process closed after ${SystemClock.elapsedRealtime() - t0} ms")
        return true
    }

    /**
     * The last session once the game process is gone, evaluated once (later calls return the same result from the file).
     * Null when the game never ran or still runs.
     */
    fun last(ctx: Context): Outcome? {
        val j = read(ctx) ?: return null
        if (gameRunning(ctx)) return null
        if (!j.has("evaluated")) {
            val log = logFile()
            val text = log?.let { headOf(it) }.orEmpty()
            val first = text.contains(FIRST_FRAME)
            val fallback = text.lineSequence().lastOrNull { it.contains(FALLBACK) }?.substringAfter("custom Vulkan driver:")?.trim()
            val end = if (j.has("end")) j.getLong("end") else (log?.lastModified() ?: j.getLong("start"))
            val failed = if (!first && j.optBoolean("driver")) j.optInt("failed") + 1 else 0
            j.put("evaluated", true).put("first", first).put("crashed", reportSince(j.getLong("start"))).put("fallback", fallback ?: "").put("end", end).put("failed", failed)
            write(ctx, j)
            noteExit(ctx, j.getLong("start"), log)
        }
        return Outcome(
            (j.optLong("end") - j.optLong("start")).coerceAtLeast(0), j.optBoolean("first"), j.optBoolean("crashed"), j.optString("fallback").ifEmpty { null },
            j.optBoolean("driver"), j.optInt("failed"),
        )
    }

    /** After "Try again" or a driver change: count failed starts from zero. */
    fun resetFailures(ctx: Context) { read(ctx)?.let { write(ctx, it.put("failed", 0)) } }

    private fun reportSince(start: Long) =
        Paths.dataRoot.listFiles()?.any { f -> ERROR_REPORTS.any(f.name::endsWith) && f.lastModified() >= start } == true

    /** Why the game's process ended, by Android's own record, as the last line of the session's [log]: a log that just stops does not say it. */
    private fun noteExit(ctx: Context, start: Long, log: File?) {
        val exit = runCatching {
            ctx.getSystemService(ActivityManager::class.java).getHistoricalProcessExitReasons(ctx.packageName, 0, 0)
                .firstOrNull { it.processName == ctx.packageName + ":game" && it.timestamp >= start }   // newest first
        }.getOrNull()
        val line = "game session: Android's reason for the end of the game: " + if (exit == null) "none recorded" else
            "${reasonName(exit.reason)}, status ${exit.status}, importance ${exit.importance}, memory ${exit.rss / 1024} MB, ${exit.description ?: "no description"}"
        Log.i(Paths.TAG, line)
        runCatching { log?.appendText("\n$line\n") }
    }

    private fun reasonName(reason: Int): String = when (reason) {
        ApplicationExitInfo.REASON_EXIT_SELF -> "it ended itself"
        ApplicationExitInfo.REASON_SIGNALED -> "a signal"
        ApplicationExitInfo.REASON_LOW_MEMORY -> "low memory"
        ApplicationExitInfo.REASON_CRASH -> "a crash in the app"
        ApplicationExitInfo.REASON_CRASH_NATIVE -> "a crash in native code"
        ApplicationExitInfo.REASON_ANR -> "not responding"
        ApplicationExitInfo.REASON_EXCESSIVE_RESOURCE_USAGE -> "excessive resource usage"
        ApplicationExitInfo.REASON_USER_REQUESTED -> "the player closed it"
        else -> "reason $reason"   // the numbers of ApplicationExitInfo
    }

    /** The runtime log of the last session: pkp.ini [log] path (the app sets <dataRoot>/logs/pkp.log), relative to the data root. */
    private fun logFile(): File? {
        val p = Ini.load(Paths.pkpIni).get("log", "path")?.trim()?.ifEmpty { null } ?: "logs/pkp.log"
        return File(p).let { if (it.isAbsolute) it else File(Paths.dataRoot, p) }.takeIf { it.isFile }
    }

    private fun headOf(f: File): String = runCatching {
        f.inputStream().use { s ->
            // the first frame and the driver choice are logged early: the first 2 MiB hold them
            // (read here: InputStream.readNBytes(Int) came with Android 13)
            val head = ByteArray(2 shl 20)
            var n = 0
            while (n < head.size) n += s.read(head, n, head.size - n).takeIf { it > 0 } ?: break
            String(head, 0, n, Charsets.UTF_8)
        }
    }.getOrDefault("")
}

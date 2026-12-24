// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp.ui

import android.content.Context
import android.opengl.EGL14
import android.opengl.GLES20
import android.os.StatFs
import java.io.File

/** Reads [PhoneDefaults.Facts] on the phone, and the free-space check of the file-backed game heap. */
object DeviceFacts {
    fun read(ctx: Context): PhoneDefaults.Facts {
        val lines = runCatching { File("/proc/meminfo").readLines() }.getOrDefault(emptyList())
        fun bytes(key: String) = lines.firstOrNull { it.startsWith("$key:") }?.split(Regex("\\s+"))?.getOrNull(1)?.toLongOrNull()?.times(1024) ?: 0L
        val ram = bytes("MemTotal")
        val turnip = GpuDriver.isAdreno() && (GpuDriver.hasIncluded(ctx) || runCatching { GpuDriver.current() }.getOrNull() != null)
        // the screen the app runs on, landscape (the game is landscape only): a foldable's inner or cover screen, whichever is open now
        val b = runCatching { ctx.getSystemService(android.view.WindowManager::class.java).maximumWindowMetrics.bounds }.getOrNull()
        return PhoneDefaults.Facts(ram + bytes("SwapTotal"), glRenderer(), turnip,
            ctx.packageManager.hasSystemFeature(android.content.pm.PackageManager.FEATURE_SENSOR_HINGE_ANGLE), ctx.cacheDir.absolutePath,
            b?.let { maxOf(it.width(), it.height()) } ?: 0, b?.let { minOf(it.width(), it.height()) } ?: 0, ram)
    }

    /**
     * Refresh rates of the display's modes at its active resolution (switching resolution is not seamless), none above the player's peak
     * (Settings.System peak_refresh_rate: 60 with Smooth display off; missing or unreadable: no limit); empty when unknown. Read only.
     */
    fun refreshRates(ctx: Context, display: android.view.Display?, log: Boolean = false): List<Float> {
        val d = display ?: return emptyList()
        val peak = runCatching { android.provider.Settings.System.getFloat(ctx.contentResolver, "peak_refresh_rate") }
        // Samsung One UI: Settings.Secure refresh_rate_mode 0 is taken as "Standard" motion smoothness (60 Hz), 1 Adaptive
        val mode = runCatching { android.provider.Settings.Secure.getInt(ctx.contentResolver, "refresh_rate_mode") }.getOrNull()
        val active = d.mode
        val cap = if (mode == 0) 60f else peak.getOrNull()?.takeIf { it > 0f } ?: Float.MAX_VALUE
        val rates = d.supportedModes.filter {
            it.physicalWidth == active.physicalWidth && it.physicalHeight == active.physicalHeight && it.refreshRate <= cap + 0.5f
        }.map { it.refreshRate }.distinct().sorted()
        if (log) android.util.Log.i(org.recompia.pkp.Paths.TAG, "display: peak_refresh_rate " +
            (peak.getOrNull()?.toString() ?: "unread (${peak.exceptionOrNull()?.javaClass?.simpleName})") + ", refresh_rate_mode ${mode ?: "unset"}" +
            ", modes at ${active.physicalWidth}x${active.physicalHeight}: $rates")
        return rates
    }

    /** The display follows any frame rate evenly (Android 16 adaptive refresh). `debug.recompia.arr = 1` (adb setprop) makes any phone
     *  report it, to check the lists and the vote without such a display. */
    fun adaptiveRefresh(display: android.view.Display?): Boolean =
        (android.os.Build.VERSION.SDK_INT >= 36 && display?.hasArrSupport() == true) || arrProperty

    private val arrProperty: Boolean by lazy {
        runCatching {
            Runtime.getRuntime().exec(arrayOf("getprop", "debug.recompia.arr")).inputStream.bufferedReader().readText().trim() == "1"
        }.getOrDefault(false)
    }

    /** GL_RENDERER from a 1x1 pbuffer context ("Adreno (TM) 750", "Mali-G710"); "" when EGL fails. */
    private fun glRenderer(): String = runCatching {
        val d = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY)
        EGL14.eglInitialize(d, IntArray(1), 0, IntArray(1), 0)
        try {
            val cfg = arrayOfNulls<android.opengl.EGLConfig>(1)
            EGL14.eglChooseConfig(d, intArrayOf(EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT, EGL14.EGL_SURFACE_TYPE, EGL14.EGL_PBUFFER_BIT, EGL14.EGL_NONE), 0, cfg, 0, 1, IntArray(1), 0)
            val c = EGL14.eglCreateContext(d, cfg[0], EGL14.EGL_NO_CONTEXT, intArrayOf(EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE), 0)
            val s = EGL14.eglCreatePbufferSurface(d, cfg[0], intArrayOf(EGL14.EGL_WIDTH, 1, EGL14.EGL_HEIGHT, 1, EGL14.EGL_NONE), 0)
            EGL14.eglMakeCurrent(d, s, s, c)
            val r = GLES20.glGetString(GLES20.GL_RENDERER) ?: ""
            EGL14.eglMakeCurrent(d, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT)
            EGL14.eglDestroySurface(d, s); EGL14.eglDestroyContext(d, c)
            r
        } finally { EGL14.eglTerminate(d) }
    }.getOrDefault("")

    /** pkp.ini asks for a file-backed heap ([memory] section_dir) but its folder has less than [PhoneDefaults.HEAP_FILE_FREE_BYTES] free. */
    fun heapFileShort(): Boolean {
        val dir = Ini.load(org.recompia.pkp.Paths.pkpIni).get("memory", "section_dir")?.trim()?.ifEmpty { null } ?: return false
        return runCatching { StatFs(dir).availableBytes < PhoneDefaults.HEAP_FILE_FREE_BYTES }.getOrDefault(false)
    }
}

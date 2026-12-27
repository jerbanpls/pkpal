package org.recompia.pkp

import android.content.Context
import android.os.Environment
import java.io.File
import org.recompia.pkp.ui.Ini

/** Where everything lives (contract: data root on shared storage, game library in app-private storage). */
object Paths {
    const val TAG = "PKPal"

    /** `/sdcard/PKPal` (resolved through the primary external storage, same directory). */
    val dataRoot: File get() = File(Environment.getExternalStorageDirectory(), "PKPal")
    /** A Recompia install's data root, next to ours: read or renamed only after the player chose so ([OldFolder]). */
    val oldDataRoot: File get() = File(Environment.getExternalStorageDirectory(), "Recompia")
    val dumpDir: File get() = File(dataRoot, "dump")
    val exefsDir: File get() = File(dumpDir, "exefs")
    val romfsDir: File get() = File(dumpDir, "romfs")
    val shaderCacheDir: File get() = File(dataRoot, "shader_cache")
    val assetsDir: File get() = File(dataRoot, "assets")
    /** The save folder the game plays from. */
    val saveDir: File get() = saveDirOf(dataRoot)
    val logsDir: File get() = File(dataRoot, "logs")
    /** Work area of the on-device build, and the dev shortcut location of a PC-built `libpkpgame.so`. */
    val buildDir: File get() = File(dataRoot, "build")
    val pkpIni: File get() = File(dataRoot, "pkp.ini")
    val controlsIni: File get() = File(dataRoot, "controls.ini")
    val profilesFile: File get() = File(dataRoot, Profiles.FILE)
    val profilesDir: File get() = File(dataRoot, Profiles.DIR)
    val devGameLibrary: File get() = File(buildDir, GAME_LIBRARY)

    /** The save folder of the install in [root], as the runtime finds it: pkp.ini `[fs] save_dir` (relative to [root]), else save/. */
    fun saveDirOf(root: File): File {
        val set = Ini.load(File(root, "pkp.ini")).get("fs", "save_dir").orEmpty().trim().replace('\\', '/').ifEmpty { "save" }
        return File(set).let { if (it.isAbsolute) it else File(root, set) }
    }

    const val GAME_LIBRARY = "libpkpgame.so"

    /** `<filesDir>/game`: the only place the game library is loaded from (dlopen refuses shared storage). */
    fun gameDir(context: Context): File = File(context.filesDir, "game")
    fun gameLibrary(context: Context): File = File(gameDir(context), GAME_LIBRARY)
    /** The optimized build's test version while its play-test session runs (GameLauncher.launchSession). */
    fun sessionLibrary(context: Context): File = File(gameDir(context), "libpkpgame-test.so")

    /** Extracted APK native libs (libSDL3.so, libpkp_rt.so, on-device tools named lib*.so). */
    fun nativeLibraryDir(context: Context): File = File(context.applicationInfo.nativeLibraryDir)
}

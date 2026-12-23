package org.recompia.pkp

import android.content.Intent
import android.os.Bundle
import android.os.Process
import android.util.Log
import android.view.WindowManager
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import org.libsdl.app.SDLActivity
import org.recompia.pkp.overlay.TouchOverlay

/**
 * Hosts the game: SDL loads libSDL3.so and the runtime libpkp_rt.so from the APK, then dlopens
 * `<filesDir>/game/libpkpgame.so` and calls its `SDL_main`. Runs in its own process (":game")
 * so SDL's static state and the runtime's address-space reservation start fresh on every launch.
 */
class GameActivity : SDLActivity() {
    /** Why the game cannot start, shown by SDL's error dialog instead of a crash. */
    private var problem: String? = null
    /** This start is the optimized build's play-test session (GameLauncher.EXTRA_SESSION). */
    private var session: org.json.JSONObject? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        // Ensure pkp.ini reflects the active player profile before the runtime reads it.
        runCatching { Profiles.applyActive(this) }
        session = intent?.getStringExtra(GameLauncher.EXTRA_SESSION)?.let { runCatching { org.json.JSONObject(it) }.getOrNull() }
        problem = when {
            session == null -> checkGame()
            Paths.sessionLibrary(this).isFile -> null
            else -> "The optimized build's test version is missing. Build again."
        }
        // Environment for this start, set in ONE place below (NXRT_<SECTION>_<KEY> overrides pkp.ini; the runtime reads it at SDL_main;
        // the ":game" process is new for every start, so nothing carries over between starts).
        val env = linkedMapOf<String, String>()
        // Vulkan's swapchain dataspace tells Android how to composite the surface.
        // Pass the activity display's capabilities before SDL starts the renderer.
        hdrDisplayCapabilities(display)?.let { hdr ->
            env["NXRT_ANDROID_DISPLAY_HDR"] = "1"
            reportedHdrPeak(hdr)?.let { env["NXRT_ANDROID_DISPLAY_MAX_NITS"] = it.toString() }
            env["NXRT_ANDROID_DISPLAY_MIN_NITS"] = hdr.desiredMinLuminance.toString()
        }
        // the display's refresh rates (SDL's Android back end knows only the rate at start): frame caps divide the top one, and the
        // in-game Display tab lists the limits they show evenly (platform.cpp display_refresh_rates)
        displayRates()?.let { env[RATES_ENV] = it }
        // the game's own press vibration (touch feedback, platform.cpp haptic) follows the overlay's "Vibrate on press" switch
        env[HAPTICS_ENV] = hapticsEnv()
        // the file-backed heap ([memory] section_dir) must never fill the storage: below the free space it needs, this start uses the
        // zram heap instead and says so
        if (org.recompia.pkp.ui.DeviceFacts.heapFileShort()) {
            env["NXRT_MEMORY_HEAP_SECTION"] = "auto"; env["NXRT_MEMORY_SECTION_DIR"] = ""
            Log.i(Paths.TAG, "game start: too little free storage for the file-backed heap: the zram heap is used (may be less stable)")
            android.widget.Toast.makeText(this, R.string.ui_heap_file_short_toast, android.widget.Toast.LENGTH_LONG).show()
        }
        LinkPlay.dropRetiredRelay()
        // The network service account id (acc.cpp network_account_id): on a PC a hash of the machine id and the uid; a phone has no
        // /etc/machine-id, so every phone fell back to uid hi ^ lo, the same for all phones of a co-op group (they share the save's
        // account uid) and for every phone on the default uid: the game's session layer then refuses the second phone (error 9005).
        // One random id per install (app-private), unless the player set [account] network_account_id.
        if (org.recompia.pkp.ui.Ini.load(Paths.pkpIni).get("account", "network_account_id").isNullOrBlank())
            runCatching { env["NXRT_ACCOUNT_NETWORK_ACCOUNT_ID"] = installId() }
        // Link Play on the home network (the default; runtime ldn_lan.cpp): its search is a UDP broadcast, which many phones' Wi-Fi drops
        // while no app holds a multicast lock. Held for the game process's life (released in onDestroy).
        if (LinkPlay.read(org.recompia.pkp.ui.Ini.load(Paths.pkpIni)).choice == LinkPlay.Choice.HOME) {
            runCatching {
                lanLock = applicationContext.getSystemService(android.net.wifi.WifiManager::class.java)
                    ?.createMulticastLock("linkplay-lan")?.apply { setReferenceCounted(false); acquire() }
            }.onFailure { Log.w(Paths.TAG, "Link Play, home network: no Wi-Fi multicast lock: $it") }
            Log.i(Paths.TAG, "Link Play, home network: Wi-Fi multicast lock " + (if (lanLock?.isHeld == true) "held" else "not available"))
        }
        // [nvn] translator: a shader the cache does not have is translated when the game first uses it (nvn_shaders_translate.cpp), with
        // the translator the shader setup uses (BuildService.SHADER_TOOL in the native library folder, where the game may run it)
        java.io.File(applicationInfo.nativeLibraryDir, org.recompia.pkp.build.BuildService.SHADER_TOOL).takeIf { it.isFile }
            ?.let { env["NXRT_NVN_TRANSLATOR"] = it.path }
        // the optimized build's play-test (GameLauncher.launchSession): the session script, its output and the save copy; the
        // test version is the library SDL loads (getMainSharedObject)
        session?.let { j -> j.keys().forEach { k -> if (k != "library") env[k] = j.getString(k) } }
        runCatching { env.forEach { (k, v) -> android.system.Os.setenv(k, v, true) } }
        // the one start decision line that release builds keep too (a locked phone pauses a release build at once: it is not shown over the lock screen)
        Log.i(Paths.TAG, "game start: " + (if (problem == null) "library ready" else "no game library, SDL shows the reason") +
            (if (getSystemService(android.app.KeyguardManager::class.java).isKeyguardLocked)
                "; the lock screen is showing: a release build waits behind it until the phone is unlocked" else ""))
        // Settings > Portrait screen: set before SDL makes its surface, so the game's window (and the picture's shape, fixed at the
        // runtime's start) is upright from the first frame; the runtime then asks SDL for portrait too
        portrait = org.recompia.pkp.overlay.OverlayPrefs.portrait(org.recompia.pkp.overlay.OverlayPrefs.of(this))
        if (portrait) {
            requestedOrientation = android.content.pm.ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT
            runCatching { android.system.Os.setenv("NXRT_ANDROID_PORTRAIT", "1", true) }   // the runtime's SDL orientation hint (platform.cpp)
        }
        Log.i(Paths.TAG, "game screen: " + if (portrait) "portrait (Settings), the picture 16:9 across the width" else "landscape")
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        window.attributes = window.attributes.apply {
            layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
        }
        hideSystemBars()
        if (!mBrokenLibraries) {
            loading = LoadingScreen(this)
            TouchOverlay.attach(this)
            org.recompia.pkp.ui.GameSession.started(this)
            sessionStarted = true
        }
    }

    private var loading: LoadingScreen? = null
    private var portrait = false

    /** The runtime's poll for the app's messages (os_android_app_message.cpp, by name over JNI): see TouchOverlay.takeMessage. */
    @Suppress("unused")
    fun takeAppMessage(): Long = org.recompia.pkp.overlay.TouchOverlay.takeMessage()

    /** The runtime's start-up phases (runtime/src/os/os_app_phase.h), on the UI thread. */
    override fun onUnhandledMessage(command: Int, param: Any?): Boolean {
        if (org.recompia.pkp.overlay.TouchOverlay.onRuntimeMessage(command, param as? Int ?: 0)) return true
        if (command != LoadingScreen.COMMAND) return false
        loading?.phase(param as? Int ?: 0)
        return true
    }

    /** 16 hex digits, nonzero, made once from the OS random source and kept in the app's private files (never shared or logged). */
    private fun installId(): String {
        val f = java.io.File(filesDir, "network-account-id")
        f.takeIf { it.isFile }?.readText()?.trim()?.takeIf { it.length == 16 && it.all { c -> c in '0'..'9' || c in 'a'..'f' } && it.any { c -> c != '0' } }?.let { return it }
        var id: String
        do { id = "%016x".format(java.security.SecureRandom().nextLong()) } while (id.all { it == '0' })
        f.writeText(id)
        return id
    }

    private fun checkGame(): String? {
        if (!Storage.hasAllFilesAccess()) {
            Log.w(Paths.TAG, "no all-files access: ${Paths.dataRoot} is not readable")
        }
        val lib = GameLauncher.syncDevLibrary(this)
        val msg = when {
            lib == null -> "Game library not found.\n\nExpected ${Paths.gameLibrary(this)}.\n" +
                "Build the game in PKPal, or push a PC-built libpkpgame.so to ${Paths.devGameLibrary}" +
                (if (Storage.hasAllFilesAccess()) "." else " and grant all-files access.")
            else -> null
        }
        if (msg != null) Log.e(Paths.TAG, msg.replace('\n', ' '))
        return msg
    }

    override fun loadLibraries() {
        problem?.let { throw UnsatisfiedLinkError(it) }
        super.loadLibraries()
    }

    // libc++_shared.so resolves as NEEDED from the APK lib dir
    override fun getLibraries(): Array<String> = arrayOf("SDL3", "pkp_rt")

    override fun getMainSharedObject(): String = (if (session != null) Paths.sessionLibrary(this) else Paths.gameLibrary(this)).absolutePath

    override fun getMainFunction(): String = "SDL_main"

    override fun getArguments(): Array<String> {
        // extra runtime arguments from the intent only in test builds (adb harness); a release build passes nothing from an intent
        val extra = if (BuildConfig.TEST_ENTRY_POINTS) intent?.getStringArrayExtra(GameLauncher.EXTRA_ARGS) ?: emptyArray() else emptyArray()
        return (arrayOf("--game", Paths.dataRoot.absolutePath) + extra).also {
            Log.i(Paths.TAG, "game arguments: ${it.joinToString(" ")}")
        }
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) hideSystemBars()
    }

    /** Immersive sticky: bars come back on a swipe and hide again by themselves. */
    private fun hideSystemBars() {
        WindowCompat.setDecorFitsSystemWindows(window, false)
        WindowInsetsControllerCompat(window, window.decorView).apply {
            systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            hide(WindowInsetsCompat.Type.systemBars())
        }
    }

    // "60.0,120.0", with ";arr" after them on an adaptive refresh display (platform.cpp android_rates)
    private fun displayRates(): String? =
        org.recompia.pkp.ui.DeviceFacts.refreshRates(this, display, log = true).takeIf { it.isNotEmpty() }?.joinToString(",")
            ?.plus(if (org.recompia.pkp.ui.DeviceFacts.adaptiveRefresh(display)) ";arr" else "")

    // Smooth display may have changed while the game was in the background. Set before SDL resumes: the runtime reads the variable again
    // only for the new surface that follows (platform.cpp android_rates), so it is never read while being written
    override fun onResume() {
        val rates = displayRates()
        if (rates != System.getenv(RATES_ENV)) runCatching {
            if (rates != null) android.system.Os.setenv(RATES_ENV, rates, true) else android.system.Os.unsetenv(RATES_ENV)
        }
        // the switch may have changed in the app's Settings meanwhile; the game thread is blocked until super.onResume
        val haptics = hapticsEnv()
        if (haptics != System.getenv(HAPTICS_ENV)) runCatching { android.system.Os.setenv(HAPTICS_ENV, haptics, true) }
        super.onResume()
    }

    override fun onPause() {
        super.onPause()
        // The game ended (quit from the title, the overlay's exit, SDL_main returned): back to PKPal's Home, which reads the
        // session (length, first frame, driver fallback) from GameSession. Started here while our window is still visible, which
        // background-start rules allow; not when the system pauses us for other reasons (isFinishing false).
        if (isFinishing && !homeStarted) {
            homeStarted = true
            if (sessionStarted) org.recompia.pkp.ui.GameSession.ended(this)
            runCatching {
                startActivity(Intent(this, org.recompia.pkp.ui.MainActivity::class.java)
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_REORDER_TO_FRONT))
            }
        }
    }

    private var homeStarted = false
    /** Only a game that really started records its end (a missing library must not stretch the last session). */
    private var sessionStarted = false
    private var lanLock: android.net.wifi.WifiManager.MulticastLock? = null

    override fun onDestroy() {
        super.onDestroy()
        runCatching { lanLock?.takeIf { it.isHeld }?.release() }
        if (isFinishing) {
            if (!homeStarted && sessionStarted) org.recompia.pkp.ui.GameSession.ended(this)
            // ponytail: the ":game" process dies with the activity; SDL cannot re-create itself in a used process.
            Process.killProcess(Process.myPid())
        }
    }

    private fun hapticsEnv() = if (org.recompia.pkp.overlay.OverlayPrefs.haptics(org.recompia.pkp.overlay.OverlayPrefs.of(this))) "1" else "0"

    private companion object {
        const val RATES_ENV = "NXRT_ANDROID_DISPLAY_RATES"
        const val HAPTICS_ENV = "NXRT_ANDROID_HAPTICS"
    }
}

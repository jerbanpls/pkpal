// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp.overlay

import android.app.Activity
import android.app.AlertDialog
import android.app.Application
import android.content.Intent
import android.hardware.input.InputManager
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.util.Log
import android.view.Gravity
import android.view.InputDevice
import android.view.InputEvent
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.view.Window
import android.widget.Button
import android.widget.LinearLayout
import android.widget.RelativeLayout
import android.widget.Toast
import java.lang.reflect.Proxy
import org.libsdl.app.SDLActivity
import org.recompia.pkp.Paths
import org.recompia.pkp.R
import org.recompia.pkp.ui.Ini
import org.recompia.pkp.ui.isPhysicalPad

/**
 * The touch controls of GameActivity: an [InputOverlay] above SDL's surface feeding [SdlVirtualGamepad], the overlay
 * menu (the touch screen setting, show/hide the on-screen pad, edit layout, exit), the edit bar, and auto-hide while a physical gamepad is connected or used.
 * Auto-hide takes the menu button away too; the pad then reaches the exit through the runtime's quit combination (Minus + Plus by default).
 *
 * While a physical pad is present (and auto-hide is on) the virtual pad is also removed from SDL, so the runtime's pad
 * list holds only real pads ([pad] controller = 1 then means the real pad); it comes back on the next overlay touch.
 *
 * Touch mode full (picked by the player, an experimental mode) is full native touch: the runtime draws its own controls while
 * it counts no pad. The on-screen pad stays hidden and out of SDL there (never counted), whatever the "show on-screen pad"
 * preference says. Auto, hybrid and off keep the on-screen pad exactly as before.
 */
object TouchOverlay {
    private const val TAG = "PKPal"

    private lateinit var activity: SDLActivity
    private lateinit var overlay: InputOverlay
    private lateinit var editBar: LinearLayout
    private var padPresent = false
    private var editing = false

    /** Set when the last physical pad went away in touch auto: the pad stays hidden until "Show" or the next start. */
    private var keptHidden = false
    private var runtimeMode = MODE_OFF
    private var ownControls = OWN_OFF   // the last 0x8103 value; applied only while the runtime's mode is full
    /** The runtime's touch_mode setting: pkp.ini's at attach (before the runtime's first message), then each message's. */
    private var runtimeSetting = SETTING_AUTO

    // Runtime -> app messages (SDL user commands) and their values; the runtime sends mode | setting << 4.
    const val MSG_TOUCH_MODE = 0x8101
    /** The runtime's own controls (full native touch): OWN_OFF not drawn, OWN_HIDDEN hidden now, OWN_SHOWN shown. */
    const val MSG_OWN_CONTROLS = 0x8103
    /** App -> runtime: open the runtime's own layout editor for the buttons it draws in full native touch; the value is the Snap switch. */
    const val MSG_EDIT_LAYOUT = 0x8104
    /** The runtime's layout editor: its Snap switch was turned on (1) or off (0). */
    const val MSG_EDIT_SNAP = 0x8105
    const val OWN_OFF = 0
    const val OWN_HIDDEN = 1
    const val OWN_SHOWN = 2
    const val MODE_OFF = 0
    const val MODE_SURFACES = 1
    const val MODE_FULL = 2
    const val SETTING_AUTO = 0
    const val SETTING_FULL = 2
    private val SETTINGS = listOf("auto", "hybrid", "full", "off")   // [pkp] touch_mode's values, in SETTING_* order
    private val SETTING_LABELS = listOf(R.string.ui_set_touch_mode_auto, R.string.ui_set_touch_mode_hybrid, R.string.ui_set_touch_mode_full,
        R.string.ui_set_touch_mode_off)
    /** App -> runtime messages, command << 32 | value, taken by the runtime's poll ([takeMessage], any thread). */
    private val inbox = java.util.concurrent.ConcurrentLinkedQueue<Long>()
    private val main = Handler(Looper.getMainLooper())

    @JvmStatic
    fun attach(activity: SDLActivity) {
        this.activity = activity
        inbox.clear()   // a pick left from an earlier session in this process is not applied to this one
        OverlayPrefs.syncFromIni(OverlayPrefs.of(activity))
        val ini = Ini.load(Paths.pkpIni).get("pkp", "touch_mode")?.trim()?.lowercase()
        // as the runtime reads it: missing is the Android default auto (kTouchModeDefault), a value it does not know is off
        runtimeSetting = if (ini == null) SETTING_AUTO else SETTINGS.indexOf(ini).takeIf { it >= 0 } ?: SETTINGS.indexOf("off")
        val container = SDLActivity.getContentView() as ViewGroup
        overlay = InputOverlay(activity, SdlVirtualGamepad).apply {
            onMenu = ::showMenu
        }
        container.addView(overlay, ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))
        editBar = buildEditBar()
        container.addView(editBar, RelativeLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
            addRule(RelativeLayout.CENTER_HORIZONTAL)
            addRule(RelativeLayout.ALIGN_PARENT_TOP)
            topMargin = (96 * activity.resources.displayMetrics.density).toInt()   // below the menu button
            marginStart = (8 * activity.resources.displayMetrics.density).toInt()
            marginEnd = marginStart
        })

        val input = activity.getSystemService(InputManager::class.java)
        input.registerInputDeviceListener(object : InputManager.InputDeviceListener {
            override fun onInputDeviceAdded(deviceId: Int) = updatePads()
            override fun onInputDeviceRemoved(deviceId: Int) = updatePads()
            override fun onInputDeviceChanged(deviceId: Int) = updatePads()
        }, main)
        watchPadInput(activity.window)

        activity.application.registerActivityLifecycleCallbacks(object : Application.ActivityLifecycleCallbacks {
            override fun onActivityResumed(a: Activity) { if (a === activity) applyPrefs() }
            override fun onActivityPaused(a: Activity) { if (a === activity) overlay.releaseAll() }
            override fun onActivityDestroyed(a: Activity) {
                if (a !== activity) return
                SdlVirtualGamepad.unregister()
                activity.application.unregisterActivityLifecycleCallbacks(this)
            }
            override fun onActivityCreated(a: Activity, b: Bundle?) {}
            override fun onActivityStarted(a: Activity) {}
            override fun onActivityStopped(a: Activity) {}
            override fun onActivitySaveInstanceState(a: Activity, b: Bundle) {}
        })
        updatePads()
    }

    /** Handles the runtime's touch messages on the UI thread; true when [command] was one of them. */
    @JvmStatic
    fun onRuntimeMessage(command: Int, value: Int): Boolean {
        when (command) {
            MSG_TOUCH_MODE -> {
                runtimeMode = value and 0xf
                runtimeSetting = value shr 4
                overlay.touchMode = runtimeMode
                updateVisibility()
                applyOwnControls()
            }
            MSG_OWN_CONTROLS -> {
                ownControls = value
                main.removeCallbacks(hiddenTimeout)
                if (value == OWN_HIDDEN) main.postDelayed(hiddenTimeout, HIDDEN_TIMEOUT_MS)
                applyOwnControls()
            }
            MSG_EDIT_SNAP -> OverlayPrefs.of(activity).edit().putBoolean(OverlayPrefs.SNAP, value != 0).apply()
            else -> return false
        }
        return true
    }

    /** The oldest app -> runtime message (command << 32 | value), -1 with none; called by the runtime over JNI from its own thread. */
    @JvmStatic
    fun takeMessage(): Long = inbox.poll() ?: -1L

    /** The touch screen setting picked in the menu: the runtime saves it as the game's Settings row does and answers with 0x8101. */
    private fun pickSetting(which: Int) {
        if (which == runtimeSetting) return
        Log.i(TAG, "overlay: touch screen ${SETTINGS[runtimeSetting]} -> ${SETTINGS[which]} picked in the menu")
        inbox.add(MSG_TOUCH_MODE.toLong() shl 32 or which.toLong())
    }

    private fun showSettingChoice() {
        AlertDialog.Builder(activity, android.R.style.Theme_DeviceDefault_Dialog_Alert)
            .setTitle(R.string.ui_set_touch_mode)
            .setSingleChoiceItems(SETTING_LABELS.map { activity.getString(it) }.toTypedArray(), runtimeSetting) { d, which ->
                d.dismiss()
                pickSetting(which)
            }
            .show()
    }

    /**
     * The runtime re-sends OWN_HIDDEN every second while it holds; with none for [HIDDEN_TIMEOUT_MS] (a frozen or hung game) the menu
     * button comes back, so the app menu (exit to app) is never out of reach for good.
     */
    private const val HIDDEN_TIMEOUT_MS = 3000L
    private val hiddenTimeout = Runnable {
        Log.w(TAG, "overlay: menu button: no hidden refresh from the runtime for ${HIDDEN_TIMEOUT_MS} ms, shown")
        ownControls = OWN_SHOWN
        applyOwnControls()
    }

    /** The menu button follows the runtime's own controls only in full touch: in hybrid and off it stays as it always was. */
    private fun applyOwnControls() {
        val v = if (runtimeMode == MODE_FULL) ownControls else OWN_OFF
        if (v != overlay.ownControls) Log.i(TAG, "overlay: menu button ${listOf("as before", "hidden", "shown at 7 mm").getOrElse(v) { "?" }} (own controls $ownControls, runtime mode $runtimeMode)")
        overlay.ownControls = v
    }

    /** Re-reads the preferences (the app's Settings page or the game's own Settings rows may have changed them) and rebuilds the controls. */
    private fun applyPrefs() {
        OverlayPrefs.syncFromIni(OverlayPrefs.of(activity))
        overlay.refreshControls()
        updateVisibility()
    }

    /**
     * Full native touch: in touch mode full the on-screen pad is not shown and not registered (registered, it would count as a
     * pad and keep the runtime's own controls off). Every other setting keeps it as before.
     */
    private val hiddenForTouch: Boolean get() = runtimeSetting == SETTING_FULL
    private var lastVisibility = ""

    private fun updateVisibility() {
        val p = OverlayPrefs.of(activity)
        val hiddenForPad = padPresent && OverlayPrefs.autohide(p)
        overlay.controlsVisible = editing || (OverlayPrefs.enabled(p) && !hiddenForPad && !keptHidden && !hiddenForTouch)
        overlay.menuEnabled = !hiddenForPad
        val why = "on-screen pad ${if (overlay.controlsVisible) "shown" else "hidden"}, menu button ${if (overlay.menuEnabled) "on" else "off"} " +
            "(setting ${SETTINGS.getOrNull(runtimeSetting)}, " +
            "runtime mode $runtimeMode, physical pad $padPresent, preference ${OverlayPrefs.enabled(p)}, editing $editing)"
        if (why != lastVisibility) Log.i(TAG, "overlay: $why")
        lastVisibility = why
        // The runtime sees the on-screen pad only while it is shown: every hide unregisters it.
        if (!overlay.controlsVisible) SdlVirtualGamepad.unregister() else registerSoon()
    }

    /** Registers the virtual pad as soon as SDL is ready (polled: SDL has no Java-side signal), so no first press is lost. */
    private fun registerSoon() {
        main.removeCallbacks(registerTick)
        main.post(registerTick)
    }

    private val registerTick: Runnable = object : Runnable {
        override fun run() {
            if (!overlay.controlsVisible || SdlVirtualGamepad.ensureRegistered()) return
            main.postDelayed(this, 250)
        }
    }

    private fun updatePads() {
        val pads = InputDevice.getDeviceIds().toList().mapNotNull { InputDevice.getDevice(it) }.filter(::isPhysicalPad)
        val present = pads.isNotEmpty()
        if (present != padPresent) {
            Log.i(TAG, "overlay: physical gamepad ${if (present) "connected: ${pads.joinToString { it.name }}" else "gone"}")
        }
        if (present) keptHidden = false
        else if (padPresent && runtimeSetting == SETTING_AUTO && runtimeMode != MODE_OFF && OverlayPrefs.autohide(OverlayPrefs.of(activity))) {
            keptHidden = true
            Log.i(TAG, "overlay: physical gamepad gone: on-screen pad kept hidden (touch auto)")
        }
        padPresent = present
        updateVisibility()
    }

    /**
     * Sees every key and motion event of the window before SDL does, to notice a pad that is used (the device list may
     * lag, or a pad was connected before the game started). Wraps the window callback; everything is passed on.
     */
    private fun watchPadInput(window: Window) {
        val original = window.callback
        window.callback = Proxy.newProxyInstance(Window.Callback::class.java.classLoader, arrayOf(Window.Callback::class.java)) { _, method, args ->
            if (!padPresent && (method.name == "dispatchKeyEvent" || method.name == "dispatchGenericMotionEvent")) {
                val e = args?.getOrNull(0) as? InputEvent
                if (e?.device?.let(::isPhysicalPad) == true) main.post(::updatePads)
            }
            if (args == null) method.invoke(original) else method.invoke(original, *args)
        } as Window.Callback
    }

    private fun showMenu() {
        val p = OverlayPrefs.of(activity)
        val enabled = OverlayPrefs.enabled(p)
        // with full native touch the on-screen pad is out of play: no show / hide entry (showing it would end mode 2), and Edit layout is
        // the runtime's own editor (it draws, moves and saves its buttons), offered while those buttons are in use
        // the touch screen setting in every mode: the way back from full native touch
        // Back to the game leads and is highlighted; the panel's scrim, Back and the pad's B do the same
        val items = buildList<Pair<Int, () -> Unit>> {
            add(R.string.overlay_menu_close to {})
            add(R.string.overlay_menu_touch_mode to ::showSettingChoice)
            if (!hiddenForTouch) {
                add((if (enabled && !keptHidden) R.string.overlay_menu_hide else R.string.overlay_menu_show) to {
                    p.edit().putBoolean(OverlayPrefs.ENABLED, !enabled || keptHidden).apply()
                    keptHidden = false
                    updateVisibility()
                })
                add(R.string.overlay_menu_edit to { setEditing(true) })
            } else if (ownControls != OWN_OFF) {
                add(R.string.overlay_menu_edit to { inbox.add(MSG_EDIT_LAYOUT.toLong() shl 32 or (if (OverlayPrefs.snap(p)) 1L else 0L)) })
            }
            add(R.string.overlay_menu_exit to ::exitToApp)
        }
        overlay.releaseAll()
        val status = activity.getString(when {
            hiddenForTouch -> R.string.overlay_panel_status_full
            overlay.layout == OverlayLayout.Cover -> R.string.overlay_panel_status_wide
            else -> R.string.overlay_panel_status_square
        })
        SidePanel.show(activity, activity.getString(R.string.overlay_menu_title), status,
            items.map { activity.getString(it.first, activity.getString(SETTING_LABELS[runtimeSetting])) to it.second })
    }

    private fun setEditing(on: Boolean) {
        editing = on
        editBar.visibility = if (on) View.VISIBLE else View.GONE
        overlay.setEditMode(on)
        snapLabelRefresh()
        updateVisibility()
        if (on) Toast.makeText(activity, R.string.overlay_edit_hint, Toast.LENGTH_LONG).show()
    }

    private fun exitToApp() {
        overlay.releaseAll()
        activity.startActivity(Intent(activity, org.recompia.pkp.ui.MainActivity::class.java)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TOP))
        activity.finish()
    }

    /** The edit bar, in the panel's colours: resize the selected control, the snap toggle, reset (asks first), done. */
    private fun buildEditBar(): LinearLayout = object : LinearLayout(activity) {
        // The screen's width up to 600 dp, shared equally by the buttons, so the bar fits an upright phone too.
        override fun onMeasure(widthSpec: Int, heightSpec: Int) {
            val max = (600 * resources.displayMetrics.density).toInt()
            val w = minOf(MeasureSpec.getSize(widthSpec), max)
            super.onMeasure(MeasureSpec.makeMeasureSpec(w, MeasureSpec.EXACTLY), heightSpec)
        }
    }.apply {
        val dp = activity.resources.displayMetrics.density
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER
        background = panelBackground(activity)
        setPadding((8 * dp).toInt(), (6 * dp).toInt(), (8 * dp).toInt(), (6 * dp).toInt())
        visibility = View.GONE
        fun add(label: String, accent: Boolean = false, action: () -> Unit) = panelButton(activity, label, accent, action).also {
            it.gravity = Gravity.CENTER
            it.minHeight = (40 * dp).toInt()
            it.minimumHeight = (40 * dp).toInt()
            addView(it, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply {
                marginStart = (4 * dp).toInt()
                marginEnd = (4 * dp).toInt()
            })
        }
        add(activity.getString(R.string.overlay_edit_smaller)) { TouchOverlay.overlay.scaleSelected(1f / 1.1f) }
        add(activity.getString(R.string.overlay_edit_bigger)) { TouchOverlay.overlay.scaleSelected(1.1f) }
        val snapLabel = { activity.getString(R.string.overlay_edit_snap,
            activity.getString(if (TouchOverlay.overlay.snap) R.string.overlay_edit_on else R.string.overlay_edit_off)) }
        lateinit var snapButton: Button
        snapButton = add(snapLabel()) {
            val on = !TouchOverlay.overlay.snap
            OverlayPrefs.of(activity).edit().putBoolean(OverlayPrefs.SNAP, on).apply()
            TouchOverlay.overlay.snap = on
            snapButton.text = snapLabel()
        }
        snapLabelRefresh = { snapButton.text = snapLabel() }
        add(activity.getString(R.string.overlay_edit_reset)) {
            AlertDialog.Builder(activity, android.R.style.Theme_DeviceDefault_Dialog_Alert)
                .setTitle(R.string.overlay_edit_reset_title)
                .setMessage(R.string.overlay_edit_reset_body)
                .setPositiveButton(R.string.overlay_edit_reset) { _, _ -> TouchOverlay.overlay.resetLayout() }
                .setNegativeButton(android.R.string.cancel, null)
                .show()
        }
        add(activity.getString(R.string.overlay_edit_done), accent = true) { setEditing(false) }
    }

    /** Puts the snap button's label in step with the preference when edit mode starts. */
    private var snapLabelRefresh: () -> Unit = {}
}

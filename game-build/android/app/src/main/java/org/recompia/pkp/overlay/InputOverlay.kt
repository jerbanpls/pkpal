// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted for Recompia from Eden's overlay/InputOverlay.kt: input goes to an OverlayInputSink instead of
// NativeInput/NativeLibrary, settings come from OverlayPrefs (SharedPreferences) instead of the emulator's settings
// classes, no player index, no IME, no colour themes or preset previews, layouts per form factor (cover / inner
// screen), sliding between face buttons, a menu button, edit mode with selection and resize through TouchOverlay.

package org.recompia.pkp.overlay

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Rect
import android.graphics.RectF
import android.util.Log
import android.view.HapticFeedbackConstants
import android.view.MotionEvent
import kotlin.math.hypot
import org.libsdl.app.SDLActivity
import android.view.View
import android.view.WindowInsets
import androidx.core.content.ContextCompat
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt
import org.recompia.pkp.BuildConfig
import org.recompia.pkp.R

/**
 * Draws the interactive input overlay on top of the game's surface.
 */
@SuppressLint("ViewConstructor")
class InputOverlay(context: Context, private val sink: OverlayInputSink) : View(context), View.OnTouchListener {
    private val overlayButtons = ArrayList<InputOverlayDrawableButton>()
    private val overlayDpads = ArrayList<InputOverlayDrawableDpad>()
    private val overlayJoysticks = ArrayList<InputOverlayDrawableJoystick>()
    private var menuButton: InputOverlayDrawableButton? = null

    private val prefs get() = OverlayPrefs.of(context)
    private val layoutPrefs = OverlayPrefs.layouts(context)
    var layout = OverlayLayout.Cover
        private set
    private var controlData: List<OverlayControlData> = emptyList()
    private val safe = Rect()

    /** Draw and handle the game controls; the menu button follows [menuEnabled] and [ownControls] instead. */
    var controlsVisible = true
        set(value) {
            if (field == value) return
            field = value
            if (!value) releaseAll()
            invalidate()
        }

    /** The runtime's touch mode (TouchOverlay.MODE_*); set from the runtime's messages. */
    var touchMode = TouchOverlay.MODE_OFF
        set(value) {
            val old = field
            if (old != value) {
                freeFingers.cancelAll()
                cameraDrag.release()
            }
            field = value
            // The default layout differs between off and the touch modes.
            if ((old == TouchOverlay.MODE_OFF) != (value == TouchOverlay.MODE_OFF)) refreshControls()
            invalidate()
        }
    var onMenu: (() -> Unit)? = null

    /**
     * Full native touch's own controls (TouchOverlay.OWN_*), from the runtime's 0x8103: OFF, the menu button as always; SHOWN, it is
     * at least [MENU_MIN_MM]; HIDDEN (a game screen, a menu, a load or fade hides the runtime's controls), it is neither drawn nor
     * touched, so it covers nothing of a menu.
     */
    var ownControls = TouchOverlay.OWN_OFF
        set(value) {
            if (field == value) return
            val resize = (field == TouchOverlay.OWN_OFF) != (value == TouchOverlay.OWN_OFF)
            field = value
            if (value == TouchOverlay.OWN_HIDDEN) menuButton?.setTracked(-1)
            if (resize) refreshControls() else invalidate()
        }

    /**
     * Whether the menu button is there at all. TouchOverlay clears it while a physical pad hides the on-screen pad (auto-hide), so
     * nothing of the overlay covers the game then (#1279); the pad's way out is the runtime's quit combination ([quit] pad).
     */
    var menuEnabled = true
        set(value) {
            if (field == value) return
            field = value
            if (!value) menuButton?.setTracked(-1)
            invalidate()
        }
    private val menuShown: Boolean get() = inEditMode || (menuEnabled && ownControls != TouchOverlay.OWN_HIDDEN)

    private val cameraDrag = CameraDrag(sink, { resources.displayMetrics.density }) {
        overlayJoysticks.any { it.joystick == OverlayStick.RIGHT && it.trackId != -1 }
    }

    private val freeFingers = FreeFingers(::ownedByControl)

    private var inEditMode = false
    private var selected: OverlayControlData? = null
    private var dragging: Any? = null
    private var dragId = -1   // the finger that drags; the others change nothing until it lifts
    private var touchStartX = 0f
    private var touchStartY = 0f
    private var hasMoved = false
    private val moveThreshold = 20f

    private val selectionPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = PanelColors.ACCENT
        strokeWidth = 4.5f
        style = Paint.Style.STROKE
    }
    private val selectionGlowPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = PanelColors.GLOW
        strokeWidth = 9f
        style = Paint.Style.STROKE
    }
    private val gridPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = PanelColors.GRID
        strokeWidth = 1.5f
    }

    /** Edit mode: a dropped (and a dragged) control's centre snaps to a [GRID] step of the safe area. */
    var snap = true
        set(value) {
            field = value
            invalidate()
        }
    private val safePaint = Paint().apply {
        color = Color.argb(60, 255, 255, 255)
        strokeWidth = 2f
        style = Paint.Style.STROKE
    }

    init {
        setOnTouchListener(this)
        setWillNotDraw(false)
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        refreshControls()
    }

    override fun onApplyWindowInsets(insets: WindowInsets): WindowInsets {
        post { refreshControls() }
        return super.onApplyWindowInsets(insets)
    }

    override fun draw(canvas: Canvas) {
        super.draw(canvas)
        if (inEditMode) {
            if (snap) drawGrid(canvas)
            canvas.drawRect(safe, safePaint)
        }
        if (controlsVisible || inEditMode) {
            for (button in overlayButtons) shifted(canvas, button) { button.draw(canvas) }
            for (dpad in overlayDpads) shifted(canvas, dpad) { dpad.draw(canvas) }
            for (joystick in overlayJoysticks) shifted(canvas, joystick) { joystick.draw(canvas) }
        }
        if (menuShown) menuButton?.let { m -> shifted(canvas, m) { m.draw(canvas) } }
        if (inEditMode) selectedBounds()?.let { b ->
            val (dx, dy) = snapShift(dragging?.takeIf { dataOf(it) === selected })
            val r = RectF(b).apply { inset(-6f, -6f); offset(dx, dy) }
            canvas.drawRect(r, selectionGlowPaint)
            canvas.drawRect(r, selectionPaint)
        }
    }

    private fun drawGrid(canvas: Canvas) {
        var i = 1
        while (i * GRID < 1.0) {
            val x = safe.left + (i * GRID * safe.width()).toFloat()
            val y = safe.top + (i * GRID * safe.height()).toFloat()
            canvas.drawLine(x, safe.top.toFloat(), x, safe.bottom.toFloat(), gridPaint)
            canvas.drawLine(safe.left.toFloat(), y, safe.right.toFloat(), y, gridPaint)
            i++
        }
    }

    /** A centre as a fraction of the safe area, on the grid while [snap] is on. */
    private fun fractionX(px: Float) = snapped(((px - safe.left) / max(1, safe.width())).toDouble())
    private fun fractionY(px: Float) = snapped(((px - safe.top) / max(1, safe.height())).toDouble())
    private fun snapped(v: Double) = (if (snap) Math.round(v / GRID) * GRID else v).coerceIn(0.0, 1.0)

    /**
     * How far the control being dragged is drawn from where the finger put it: onto the grid point it will drop on. Only the
     * drawing moves; the control's own drag state stays under the finger, so it never sticks to a grid point.
     */
    private fun snapShift(d: Any?): Pair<Float, Float> {
        if (d == null || d !== dragging || !snap || !hasMoved) return 0f to 0f
        val b = boundsOf(d)
        return (safe.left + fractionX(b.exactCenterX()) * safe.width() - b.exactCenterX()).toFloat() to
            (safe.top + fractionY(b.exactCenterY()) * safe.height() - b.exactCenterY()).toFloat()
    }

    private inline fun shifted(canvas: Canvas, d: Any, draw: () -> Unit) {
        val (dx, dy) = snapShift(d)
        if (dx == 0f && dy == 0f) return draw()
        canvas.save()
        canvas.translate(dx, dy)
        draw()
        canvas.restore()
    }

    private fun selectedBounds(): Rect? {
        val sel = selected ?: return null
        overlayButtons.firstOrNull { it.overlayControlData === sel }?.let { return it.bounds }
        overlayDpads.firstOrNull { it.overlayControlData === sel }?.let { return it.bounds }
        overlayJoysticks.firstOrNull { it.overlayControlData === sel }?.let { return it.bounds }
        menuButton?.takeIf { it.overlayControlData === sel }?.let { return it.bounds }
        return null
    }

    override fun onTouch(v: View, event: MotionEvent): Boolean {
        if (inEditMode) return onTouchWhileEditing(event)

        val menu = menuButton
        if (!controlsVisible) {
            // Only the menu button takes touches; everything else falls through to SDL's surface.
            if (menu == null || !menuShown) return false
            if (event.actionMasked == MotionEvent.ACTION_DOWN && !menu.bounds.contains(event.x.toInt(), event.y.toInt())) return false
            return handleMenu(menu, event)
        }

        if (event.actionMasked == MotionEvent.ACTION_CANCEL) {
            releaseAll()
            return true
        }

        var shouldUpdateView = false
        var pressed = false
        for (button in overlayButtons) {
            if (!button.updateStatus(event)) continue
            sink.button(button.button!!, button.pressedState)
            pressed = pressed || button.pressedState
            shouldUpdateView = true
        }
        for (dpad in overlayDpads) {
            if (!dpad.updateStatus(event, true)) continue
            sink.button(dpad.up, dpad.upStatus)
            sink.button(dpad.down, dpad.downStatus)
            sink.button(dpad.left, dpad.leftStatus)
            sink.button(dpad.right, dpad.rightStatus)
            pressed = pressed || isDown(event)
            shouldUpdateView = true
        }
        for (joystick in overlayJoysticks) {
            if (!joystick.updateStatus(event)) continue
            sink.stick(joystick.joystick, joystick.xAxis, joystick.yAxis)
            pressed = pressed || isDown(event)
            shouldUpdateView = true
        }
        if (event.actionMasked == MotionEvent.ACTION_MOVE && slideFaceButtons(event)) {
            pressed = true
            shouldUpdateView = true
        }
        if (menu != null && (menu.trackId != -1 || isDown(event))) shouldUpdateView = handleMenu(menu, event) || shouldUpdateView
        // a finger on no control (and not on the menu button) drags the camera; a short tap there goes to the game instead
        if (touchMode == TouchOverlay.MODE_OFF) {
            cameraDrag.onTouch(event, ::ownedByControl)
            forwardTap(event)
        } else freeFingers.onTouch(event, width, height)

        if (pressed) playHaptics()
        if (shouldUpdateView) invalidate()
        return true
    }

    // Free-area taps reach the game: the runtime's own prompts (the quit prompt, the on-screen keyboard,
    // the F1 menu) take SDL's touch-made mouse events, and the overlay above SDL's surface would otherwise eat every finger.
    // Rule: down and up within TAP_MS and TAP_DP on no control = a tap, forwarded to SDL as one finger down then up at that spot;
    // anything longer or farther is the camera drag's and is never forwarded.
    private var tapId = -1
    private var tapAt = 0L
    private var tapX = 0f
    private var tapY = 0f
    private var tapFar = false

    private fun forwardTap(event: MotionEvent) {
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_POINTER_DOWN -> {
                val i = event.actionIndex
                val id = event.getPointerId(i)
                if (tapId != -1 || ownedByControl(id)) return
                tapId = id; tapAt = event.eventTime; tapX = event.getX(i); tapY = event.getY(i); tapFar = false
            }
            MotionEvent.ACTION_MOVE -> {
                val i = event.findPointerIndex(tapId)
                if (i >= 0 && hypot(event.getX(i) - tapX, event.getY(i) - tapY) > TAP_DP * resources.displayMetrics.density) tapFar = true
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP -> {
                if (event.getPointerId(event.actionIndex) != tapId) return
                tapId = -1
                if (tapFar || event.eventTime - tapAt > TAP_MS || width <= 1 || height <= 1) return
                val x = tapX / (width - 1)
                val y = tapY / (height - 1)
                runCatching {
                    SDLActivity.onNativeTouch(event.deviceId, TAP_FINGER, MotionEvent.ACTION_DOWN, x, y, 1f)
                    SDLActivity.onNativeTouch(event.deviceId, TAP_FINGER, MotionEvent.ACTION_UP, x, y, 0f)
                }
            }
            MotionEvent.ACTION_CANCEL -> tapId = -1
        }
    }

    private fun ownedByControl(pointerId: Int): Boolean =
        overlayButtons.any { it.trackId == pointerId } || overlayDpads.any { it.trackId == pointerId } ||
            overlayJoysticks.any { it.trackId == pointerId } || menuButton?.trackId == pointerId

    private fun isDown(event: MotionEvent) =
        event.actionMasked == MotionEvent.ACTION_DOWN || event.actionMasked == MotionEvent.ACTION_POINTER_DOWN

    /** The menu button opens the overlay menu when the finger that pressed it lifts on it. */
    private fun handleMenu(menu: InputOverlayDrawableButton, event: MotionEvent): Boolean {
        val wasTracked = menu.trackId
        if (!menu.updateStatus(event)) return false
        if (menu.trackId == -1 && wasTracked != -1) {
            val i = event.actionIndex
            if (menu.bounds.contains(event.getX(i).toInt(), event.getY(i).toInt())) onMenu?.invoke()
        }
        invalidate()
        return true
    }

    /**
     * A finger on a face button that slides onto another face button moves the press there (A B X Y only).
     * Returns whether a button got newly pressed.
     */
    private fun slideFaceButtons(event: MotionEvent): Boolean {
        var newPress = false
        for (i in 0 until event.pointerCount) {
            val id = event.getPointerId(i)
            val x = event.getX(i).toInt()
            val y = event.getY(i).toInt()
            val face = overlayButtons.filter { it.button in FACE }
            val owner = face.firstOrNull { it.trackId == id } ?: continue
            if (owner.bounds.contains(x, y)) continue
            val target = face.firstOrNull { it.trackId == -1 && it.bounds.contains(x, y) } ?: continue
            owner.setTracked(-1)
            sink.button(owner.button!!, false)
            target.setTracked(id)
            sink.button(target.button!!, true)
            newPress = true
        }
        return newPress
    }

    private fun playHaptics() {
        if (OverlayPrefs.haptics(prefs)) performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY)
    }

    /** Every control released and centred; the sink gets a release for everything (no stuck input). */
    fun releaseAll() {
        for (button in overlayButtons) {
            if (button.pressedState) sink.button(button.button!!, false)
            button.setTracked(-1)
        }
        for (dpad in overlayDpads) {
            dpad.reset()
            for (b in listOf(dpad.up, dpad.down, dpad.left, dpad.right)) sink.button(b, false)
        }
        for (joystick in overlayJoysticks) {
            joystick.reset()
            sink.stick(joystick.joystick, 0f, 0f)
        }
        menuButton?.setTracked(-1)
        cameraDrag.release()
        freeFingers.cancelAll()
        invalidate()
    }

    private fun onTouchWhileEditing(event: MotionEvent): Boolean {
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                val x = event.x.toInt()
                val y = event.y.toInt()
                dragging = (overlayJoysticks.firstOrNull { it.bounds.contains(x, y) }
                    ?: overlayDpads.firstOrNull { it.bounds.contains(x, y) }
                    ?: overlayButtons.firstOrNull { it.bounds.contains(x, y) }
                    ?: menuButton?.takeIf { it.bounds.contains(x, y) })
                dragId = event.getPointerId(0)
                selected = dataOf(dragging)
                touchStartX = event.x
                touchStartY = event.y
                hasMoved = false
                configure(dragging, MotionEvent.ACTION_DOWN, x, y)
                invalidate()
            }

            MotionEvent.ACTION_MOVE -> {
                val i = event.findPointerIndex(dragId)
                if (dragging == null || i < 0) return true
                val dx = event.getX(i) - touchStartX
                val dy = event.getY(i) - touchStartY
                if (hasMoved || dx * dx + dy * dy > moveThreshold * moveThreshold) {
                    hasMoved = true
                    configure(dragging, MotionEvent.ACTION_MOVE, event.getX(i).toInt(), event.getY(i).toInt())
                    invalidate()
                }
            }

            MotionEvent.ACTION_POINTER_UP -> if (event.getPointerId(event.actionIndex) == dragId) endDrag()

            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> endDrag()
        }
        return true
    }

    /** The dragging finger is gone: the control stays where it is, and its place is saved when it moved. */
    private fun endDrag() {
        val d = dragging
        dragging = null
        dragId = -1
        if (d == null || !hasMoved) return
        val b = boundsOf(d)
        dataOf(d)?.let {
            it.x = fractionX(b.exactCenterX())
            it.y = fractionY(b.exactCenterY())
            OverlayPrefs.saveControl(layoutPrefs, layout, it)
        }
        refreshControls()
    }

    private fun configure(d: Any?, action: Int, x: Int, y: Int) {
        when (d) {
            is InputOverlayDrawableButton -> d.onConfigureTouch(action, x, y)
            is InputOverlayDrawableDpad -> d.onConfigureTouch(action, x, y)
            is InputOverlayDrawableJoystick -> d.onConfigureTouch(action, x, y)
        }
    }

    private fun dataOf(d: Any?): OverlayControlData? = when (d) {
        is InputOverlayDrawableButton -> d.overlayControlData
        is InputOverlayDrawableDpad -> d.overlayControlData
        is InputOverlayDrawableJoystick -> d.overlayControlData
        else -> null
    }

    private fun boundsOf(d: Any): Rect = when (d) {
        is InputOverlayDrawableButton -> d.bounds
        is InputOverlayDrawableDpad -> d.bounds
        is InputOverlayDrawableJoystick -> d.bounds
        else -> Rect()
    }

    fun setEditMode(editMode: Boolean) {
        releaseAll()
        inEditMode = editMode
        selected = null
        dragging = null
        refreshControls()
    }

    /** Edit mode: the selected control's own size times [factor] (0.5..2). Returns false when nothing is selected. */
    fun scaleSelected(factor: Float): Boolean {
        val sel = selected ?: return false
        sel.individualScale = (sel.individualScale * factor).coerceIn(0.5f, 2f)
        OverlayPrefs.saveControl(layoutPrefs, layout, sel)
        refreshControls()
        return true
    }

    /** Edit mode: every control of the current layout back to its default place and size. */
    fun resetLayout() {
        OverlayPrefs.resetLayout(layoutPrefs, layout)
        selected = null
        refreshControls()
    }

    /** Rebuilds every control from the preferences (size, opacity, layout) and the current size and insets. */
    fun refreshControls() {
        if (width == 0 || height == 0) return
        releaseAll()
        layout = OverlayLayout.forSize(width, height)

        val insets = rootWindowInsets?.getInsets(WindowInsets.Type.displayCutout() or WindowInsets.Type.systemGestures())
        safe.set(insets?.left ?: 0, insets?.top ?: 0, width - (insets?.right ?: 0), height - (insets?.bottom ?: 0))

        // Upstream sizes controls from the screen's short side. Capped at 400 dp, so the large, nearly square inner
        // screen of a foldable gets controls of phone size instead of twice that.
        val density = resources.displayMetrics.density
        val unit = min(min(safe.width(), safe.height()).toFloat(), 400f * density)
        val base = unit * OverlayPrefs.scale(prefs) / 100f
        // physical mm, whatever the scale and the screen; only while full native touch's controls show (hybrid and off unchanged)
        val menuMinPx = if (ownControls == TouchOverlay.OWN_OFF) 0f else MENU_MIN_MM * resources.displayMetrics.xdpi / 25.4f
        val selId = selected?.control
        controlData = OverlayPrefs.loadLayout(layoutPrefs, layout) {
            it.defaultData(safe.width(), safe.height(), unit, touchMode != TouchOverlay.MODE_OFF && layout == OverlayLayout.Cover)
        }
        selected = controlData.firstOrNull { it.control == selId }
        snap = OverlayPrefs.snap(prefs)
        cameraDrag.enabled = OverlayPrefs.cameraDrag(prefs)
        cameraDrag.sensitivity = OverlayPrefs.cameraSensitivity(prefs) / 100f
        cameraDrag.invertY = OverlayPrefs.cameraInvertY(prefs)
        cameraDrag.invertX = OverlayPrefs.cameraInvertX(prefs)
        val alpha = if (inEditMode) max(OverlayPrefs.opacity(prefs), 80) * 255 / 100 else OverlayPrefs.opacity(prefs) * 255 / 100

        overlayButtons.clear()
        overlayDpads.clear()
        overlayJoysticks.clear()
        menuButton = null
        for (data in controlData) {
            val c = data.control
            val size = (c.size * base * data.individualScale).let { if (c == OverlayControl.MENU) max(it, menuMinPx) else it }
            val cx = (safe.left + data.x * safe.width()).roundToInt()
            val cy = (safe.top + data.y * safe.height()).roundToInt()
            when (c) {
                OverlayControl.STICK_L, OverlayControl.STICK_R -> {
                    val outer = getBitmap(R.drawable.overlay_joystick_range, size)
                    val innerSize = size / 1.66f
                    val rectOuter = Rect(cx - outer.width / 2, cy - outer.height / 2, cx + outer.width / 2, cy + outer.height / 2)
                    val stick = InputOverlayDrawableJoystick(
                        resources, outer,
                        getBitmap(R.drawable.overlay_joystick, innerSize),
                        getBitmap(R.drawable.overlay_joystick_depressed, innerSize),
                        rectOuter, Rect(0, 0, innerSize.toInt(), innerSize.toInt()),
                        if (c == OverlayControl.STICK_L) OverlayStick.LEFT else OverlayStick.RIGHT,
                        true, data
                    )
                    stick.setPosition(cx, cy)
                    stick.setOpacity(alpha)
                    overlayJoysticks.add(stick)
                }

                OverlayControl.COMBINED_DPAD -> {
                    val dpad = InputOverlayDrawableDpad(
                        resources,
                        getBitmap(R.drawable.overlay_dpad_standard, size),
                        getBitmap(R.drawable.overlay_dpad_standard_cardinal_depressed, size),
                        getBitmap(R.drawable.overlay_dpad_standard_diagonal_depressed, size),
                        data
                    )
                    dpad.setBounds(cx - dpad.width / 2, cy - dpad.height / 2, cx + dpad.width / 2, cy + dpad.height / 2)
                    dpad.setPosition(cx - dpad.width / 2, cy - dpad.height / 2)
                    dpad.setOpacity(alpha)
                    overlayDpads.add(dpad)
                }

                else -> {
                    val (res, resPressed, button) = BUTTON_ART.getValue(c)
                    val b = InputOverlayDrawableButton(resources, getBitmap(res, size), getBitmap(resPressed, size), button, data)
                    b.setBounds(cx - b.width / 2, cy - b.height / 2, cx + b.width / 2, cy + b.height / 2)
                    b.setPosition(cx - b.width / 2, cy - b.height / 2)
                    b.setOpacity(if (button == null) max(alpha, 140) else alpha)
                    if (button == null) menuButton = b else overlayButtons.add(b)
                }
            }
        }
        if (BuildConfig.DEBUG) {
            val centres = overlayButtons.map { "${it.overlayControlData.control.id}=${it.bounds.centerX()},${it.bounds.centerY()}" } +
                overlayDpads.map { "combined_dpad=${it.bounds.centerX()},${it.bounds.centerY()},${it.bounds.width()}" } +
                overlayJoysticks.map { "${it.overlayControlData.control.id}=${it.bounds.centerX()},${it.bounds.centerY()},${it.bounds.width()}" } +
                listOfNotNull(menuButton?.let { "menu=${it.bounds.centerX()},${it.bounds.centerY()}" })
            Log.d("PKPal", "overlay: layout $layout ${width}x$height safe=$safe ${centres.joinToString(" ")}")
        }
        invalidate()
    }

    /** Renders a vector drawable so that its longer side is [maxSide] pixels (upstream getBitmap without tinting). */
    private fun getBitmap(drawableId: Int, maxSide: Float): Bitmap {
        val drawable = ContextCompat.getDrawable(context, drawableId)!!
        val k = maxSide / max(drawable.intrinsicWidth, drawable.intrinsicHeight)
        val bitmap = Bitmap.createBitmap(
            max(1, (drawable.intrinsicWidth * k).roundToInt()),
            max(1, (drawable.intrinsicHeight * k).roundToInt()),
            Bitmap.Config.ARGB_8888
        )
        val canvas = Canvas(bitmap)
        drawable.setBounds(0, 0, canvas.width, canvas.height)
        drawable.draw(canvas)
        return bitmap
    }

    companion object {
        /** With full native touch's controls the menu (house) button is never smaller than this, in physical mm (about 4 mm on phones). */
        private const val MENU_MIN_MM = 7f
        /** Edit mode's snap step, a fraction of the safe area's width and height. */
        private const val GRID = 0.02
        private val FACE = setOf(OverlayButton.A, OverlayButton.B, OverlayButton.X, OverlayButton.Y)

        private val BUTTON_ART: Map<OverlayControl, Triple<Int, Int, OverlayButton?>> = mapOf(
            OverlayControl.BUTTON_A to Triple(R.drawable.overlay_facebutton_a, R.drawable.overlay_facebutton_a_depressed, OverlayButton.A),
            OverlayControl.BUTTON_B to Triple(R.drawable.overlay_facebutton_b, R.drawable.overlay_facebutton_b_depressed, OverlayButton.B),
            OverlayControl.BUTTON_X to Triple(R.drawable.overlay_facebutton_x, R.drawable.overlay_facebutton_x_depressed, OverlayButton.X),
            OverlayControl.BUTTON_Y to Triple(R.drawable.overlay_facebutton_y, R.drawable.overlay_facebutton_y_depressed, OverlayButton.Y),
            OverlayControl.BUTTON_PLUS to Triple(R.drawable.overlay_facebutton_plus, R.drawable.overlay_facebutton_plus_depressed, OverlayButton.PLUS),
            OverlayControl.BUTTON_MINUS to Triple(R.drawable.overlay_facebutton_minus, R.drawable.overlay_facebutton_minus_depressed, OverlayButton.MINUS),
            OverlayControl.BUTTON_L to Triple(R.drawable.overlay_l_shoulder, R.drawable.overlay_l_shoulder_depressed, OverlayButton.L),
            OverlayControl.BUTTON_R to Triple(R.drawable.overlay_r_shoulder, R.drawable.overlay_r_shoulder_depressed, OverlayButton.R),
            OverlayControl.BUTTON_ZL to Triple(R.drawable.overlay_zl_trigger, R.drawable.overlay_zl_trigger_depressed, OverlayButton.ZL),
            OverlayControl.BUTTON_ZR to Triple(R.drawable.overlay_zr_trigger, R.drawable.overlay_zr_trigger_depressed, OverlayButton.ZR),
            OverlayControl.BUTTON_STICK_L to Triple(R.drawable.overlay_button_l3, R.drawable.overlay_button_l3_depressed, OverlayButton.L3),
            OverlayControl.BUTTON_STICK_R to Triple(R.drawable.overlay_button_r3, R.drawable.overlay_button_r3_depressed, OverlayButton.R3),
            OverlayControl.MENU to Triple(R.drawable.overlay_facebutton_home, R.drawable.overlay_facebutton_home_depressed, null),
        )
    }
}

private const val TAP_MS = 250L
private const val TAP_DP = 10f
/** A finger id SDL never gets from the overlay otherwise (the overlay forwards no other fingers). */
private const val TAP_FINGER = 0x7a9

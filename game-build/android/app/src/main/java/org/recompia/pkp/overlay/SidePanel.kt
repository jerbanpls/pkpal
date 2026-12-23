// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp.overlay

import android.app.Activity
import android.app.Dialog
import android.content.Context
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.StateListDrawable
import android.view.Gravity
import android.view.KeyEvent
import android.view.View
import android.view.ViewGroup
import android.widget.Button
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView

/** The in-game panel's and the edit bar's colours (ARGB; Views cannot read the Compose palette). */
object PanelColors {
    const val SCRIM = 0x99000000.toInt()
    const val BG = 0xF21D1715.toInt()
    const val ACCENT = 0xFFD46A46.toInt()
    const val ACCENT_FOCUSED = 0xFFE88462.toInt()
    const val BUTTON_IDLE = 0xFF2E2522.toInt()
    const val BUTTON_FOCUSED = 0xFF433631.toInt()
    const val BUTTON_STROKE = 0x55E6D5C7
    const val FOCUS_RING = 0xFFFFE5B4.toInt()
    const val TEXT = 0xFFF7EFE8.toInt()
    const val TEXT_SUB = 0xFFCDBCB0.toInt()
    /** The accent at 16% (edit mode's grid lines) and 28% (the selected control's glow). */
    const val GRID = 0x29D46A46
    const val GLOW = 0x47D46A46
}

private fun Context.dp(v: Int) = (v * resources.displayMetrics.density).toInt()

/** The panel card: dark, rounded, a thin accent edge. */
fun panelBackground(context: Context) = GradientDrawable().apply {
    setColor(PanelColors.BG)
    cornerRadius = context.dp(12).toFloat()
    setStroke(context.dp(1).coerceAtLeast(1), PanelColors.ACCENT)
}

/** A panel button: rounded, the accent fill when [accent], a light ring when a gamepad focuses it. */
fun panelButton(context: Context, label: String, accent: Boolean = false, onClick: () -> Unit) = Button(context).apply {
    fun shape(fill: Int, strokeWidth: Int, stroke: Int) = GradientDrawable().apply {
        setColor(fill)
        cornerRadius = context.dp(10).toFloat()
        setStroke(strokeWidth, stroke)
    }
    background = StateListDrawable().apply {
        addState(intArrayOf(android.R.attr.state_focused),
            shape(if (accent) PanelColors.ACCENT_FOCUSED else PanelColors.BUTTON_FOCUSED, context.dp(3).coerceAtLeast(2), PanelColors.FOCUS_RING))
        addState(intArrayOf(), shape(if (accent) PanelColors.ACCENT else PanelColors.BUTTON_IDLE, context.dp(1).coerceAtLeast(1),
            if (accent) PanelColors.ACCENT else PanelColors.BUTTON_STROKE))
    }
    text = label
    isAllCaps = false
    textSize = 15f
    gravity = Gravity.CENTER_VERTICAL or Gravity.START
    setTextColor(Color.WHITE)
    stateListAnimator = null
    isFocusable = true
    isFocusableInTouchMode = false
    minHeight = context.dp(48)
    minimumHeight = context.dp(48)
    setPadding(context.dp(14), context.dp(10), context.dp(14), context.dp(10))
    setOnClickListener { onClick() }
}

/**
 * The in-game menu as a panel docked to the right edge, over a dark scrim: a title, a status line and a scrolling list of
 * buttons, the first one (back to the game) highlighted. Tapping the scrim, Back or the gamepad's B closes it; D-pad and A
 * move and press. It sits in a window of its own, as the dialog before it did, so a pad's presses reach the panel and not the game.
 */
object SidePanel {
    fun show(activity: Activity, title: String, status: String, entries: List<Pair<String, () -> Unit>>): Dialog {
        val dialog = Dialog(activity, android.R.style.Theme_Translucent_NoTitleBar_Fullscreen)
        val root = FrameLayout(activity)
        root.addView(View(activity).apply {
            setBackgroundColor(PanelColors.SCRIM)
            importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
            setOnClickListener { dialog.dismiss() }
        }, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))

        val card = LinearLayout(activity).apply {
            orientation = LinearLayout.VERTICAL
            isClickable = true
            setPadding(activity.dp(16), activity.dp(16), activity.dp(16), activity.dp(16))
            background = panelBackground(activity)
        }
        card.addView(TextView(activity).apply {
            text = title
            textSize = 24f
            typeface = Typeface.create(Typeface.create("serif", Typeface.NORMAL), 700, false)
            setTextColor(PanelColors.TEXT)
            setPadding(0, 0, 0, activity.dp(4))
        })
        card.addView(TextView(activity).apply {
            text = status
            textSize = 12f
            setTextColor(PanelColors.TEXT_SUB)
            setPadding(0, 0, 0, activity.dp(8))
            visibility = if (status.isBlank()) View.GONE else View.VISIBLE
        })
        val buttons = entries.mapIndexed { i, (label, action) ->
            panelButton(activity, label, accent = i == 0) {
                dialog.dismiss()
                action()
            }.also {
                card.addView(it, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                    bottomMargin = activity.dp(8)
                })
            }
        }
        root.addView(ScrollView(activity).apply { addView(card) },
            FrameLayout.LayoutParams(activity.dp(300), ViewGroup.LayoutParams.MATCH_PARENT, Gravity.END).apply {
                setMargins(activity.dp(12), activity.dp(12), activity.dp(12), activity.dp(12))
            })

        dialog.setContentView(root)
        dialog.setOnKeyListener { d, keyCode, event ->
            if (keyCode != KeyEvent.KEYCODE_BUTTON_B) return@setOnKeyListener false
            if (event.action == KeyEvent.ACTION_UP) d.dismiss()
            true
        }
        dialog.window?.apply {
            setLayout(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT)
            // the game's immersive mode stays: no system bars come up with the panel
            @Suppress("DEPRECATION")
            decorView.systemUiVisibility = activity.window.decorView.systemUiVisibility
        }
        dialog.show()
        buttons.firstOrNull()?.let { first -> first.requestFocus(); first.post { first.requestFocus() } }
        return dialog
    }
}

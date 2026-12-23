// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp.overlay

import android.view.MotionEvent
import org.libsdl.app.SDLActivity

// Finger ids for forwarded fingers: SDL adds 1, so the runtime sees 0x7a1 and up. Native SDL ids only appear while
// the controls are hidden, after a hide canceled every forwarded finger.
private const val FWD_BASE = 0x7a0

/**
 * Touch modes: a finger no control owns reaches the game live (down, moves, up) through SDLActivity.onNativeTouch,
 * instead of the Off mode's camera drag and tap rule. [owned] says whether a control took the pointer.
 * ACTION_CANCEL never gets here: InputOverlay.onTouch handles it with releaseAll, which calls [cancelAll].
 */
class FreeFingers(private val owned: (Int) -> Boolean) {
    private val devices = HashMap<Int, Int>() // pointerId -> deviceId

    fun onTouch(event: MotionEvent, width: Int, height: Int) {
        if (width <= 1 || height <= 1) return
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_POINTER_DOWN -> {
                val i = event.actionIndex
                val id = event.getPointerId(i)
                if (owned(id)) return
                devices[id] = event.deviceId
                send(event.deviceId, id, MotionEvent.ACTION_DOWN, event.getX(i), event.getY(i), event.getPressure(i), width, height)
            }
            MotionEvent.ACTION_MOVE -> for (i in 0 until event.pointerCount) {
                val id = event.getPointerId(i)
                val dev = devices[id] ?: continue
                send(dev, id, MotionEvent.ACTION_MOVE, event.getX(i), event.getY(i), event.getPressure(i), width, height)
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP -> {
                val i = event.actionIndex
                val id = event.getPointerId(i)
                val dev = devices.remove(id) ?: return
                send(dev, id, MotionEvent.ACTION_UP, event.getX(i), event.getY(i), 0f, width, height)
            }
        }
    }

    /** Every remembered finger ends as canceled (SDL_EVENT_FINGER_CANCELED: never a tap), then is forgotten. */
    fun cancelAll() {
        for ((id, dev) in devices) runCatching { SDLActivity.onNativeTouch(dev, FWD_BASE + id, MotionEvent.ACTION_CANCEL, 0f, 0f, 0f) }
        devices.clear()
    }

    private fun send(dev: Int, id: Int, action: Int, x: Float, y: Float, pressure: Float, width: Int, height: Int) {
        runCatching { SDLActivity.onNativeTouch(dev, FWD_BASE + id, action, x / (width - 1), y / (height - 1), pressure) }
    }
}

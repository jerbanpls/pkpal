// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp

import android.app.Activity
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.Build
import android.os.IBinder
import android.util.Log
import androidx.core.app.NotificationCompat
import androidx.core.app.ServiceCompat

/**
 * Tells Android that the game is in use while another app is in front of it. Without it the `:game` process, several GB large, is the
 * first one Android ends for memory once the player looks at something else, and what was not saved is lost. It runs in that process
 * and does no work: hidden, the game itself waits (platform.cpp, SDL's block on pause). The notification leads back to the game.
 *
 * Started plainly while the game is in front, not with startForegroundService: Android ends a process that asked for a foreground service
 * and did not get one in time, and a refusal here must leave the game as it was, only unprotected.
 */
class RunningGame : Service() {
    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        val type = if (Build.VERSION.SDK_INT >= 34) ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE else 0
        runCatching { ServiceCompat.startForeground(this, NOTIFY_ID, notification(), type) }
            .onSuccess { Log.i(Paths.TAG, "running game: kept while another app is in front") }
            .onFailure { Log.w(Paths.TAG, "running game: Android refused, it may end the game in the background: $it"); stopSelf() }
        return START_NOT_STICKY   // a game that is gone is not brought back by its service
    }

    /** The game was swiped away from the recent apps (PKPal's own card there does not count). */
    override fun onTaskRemoved(rootIntent: Intent?) {
        if (rootIntent?.component?.className == GameActivity::class.java.name) stopSelf()
    }

    private fun notification(): Notification {
        getSystemService(NotificationManager::class.java)
            .createNotificationChannel(NotificationChannel(CHANNEL, getString(R.string.ui_notify_game), NotificationManager.IMPORTANCE_LOW))
        val back = PendingIntent.getActivity(this, 0, Intent(this, GameActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK), PendingIntent.FLAG_IMMUTABLE)
        return NotificationCompat.Builder(this, CHANNEL)
            .setSmallIcon(R.drawable.ui_ic_notification)
            .setContentTitle(getString(R.string.ui_notify_game))
            .setContentText(getString(R.string.ui_notify_game_back))
            .setOngoing(true)
            .setSilent(true)
            .setContentIntent(back)
            .build()
    }

    companion object {
        private const val CHANNEL = "game"
        private const val NOTIFY_ID = 5101

        /** [game] is in front. */
        fun keep(game: Activity) {
            runCatching { game.startService(Intent(game, RunningGame::class.java)) }
                .onFailure { Log.w(Paths.TAG, "running game: not started, Android may end the game in the background: $it") }
        }

        /** [game] ended. */
        fun release(game: Activity) { runCatching { game.stopService(Intent(game, RunningGame::class.java)) } }
    }
}

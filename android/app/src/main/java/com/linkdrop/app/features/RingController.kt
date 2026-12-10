package com.linkdrop.app.features

import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.media.AudioAttributes
import android.media.MediaPlayer
import android.media.RingtoneManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.VibrationEffect
import android.os.Vibrator
import androidx.core.app.NotificationCompat
import com.linkdrop.app.R

object RingController {
    private const val CHANNEL_ID = "ring"
    private const val NOTIFICATION_ID = 71
    private var player: MediaPlayer? = null
    private var vibrator: Vibrator? = null
    private var appContext: Context? = null
    private val handler = Handler(Looper.getMainLooper())
    private val stopRunnable = Runnable { stop() }

    fun start(context: Context, durationSeconds: Int) {
        stop()
        appContext = context.applicationContext
        val ringtone = RingtoneManager.getDefaultUri(RingtoneManager.TYPE_RINGTONE)
            ?: RingtoneManager.getDefaultUri(RingtoneManager.TYPE_ALARM)
        val sound = MediaPlayer()
        try {
            sound.setAudioAttributes(
                AudioAttributes.Builder()
                    .setUsage(AudioAttributes.USAGE_ALARM)
                    .setContentType(AudioAttributes.CONTENT_TYPE_SONIFICATION)
                    .build(),
            )
            sound.setDataSource(context, ringtone)
            sound.isLooping = true
            sound.prepare()
            sound.start()
            player = sound
        } catch (_: Exception) {
            runCatching { sound.release() }
        }
        val vibratorService = context.getSystemService(Context.VIBRATOR_SERVICE) as? Vibrator
        vibrator = vibratorService
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            vibratorService?.vibrate(
                VibrationEffect.createWaveform(longArrayOf(0, 800, 500), 0),
            )
        } else {
            @Suppress("DEPRECATION")
            vibratorService?.vibrate(longArrayOf(0, 800, 500), 0)
        }
        showNotification(context)
        handler.removeCallbacks(stopRunnable)
        handler.postDelayed(stopRunnable, durationSeconds.coerceIn(1, 600) * 1000L)
    }

    fun stop() {
        handler.removeCallbacks(stopRunnable)
        runCatching { player?.stop() }
        runCatching { player?.release() }
        player = null
        runCatching { vibrator?.cancel() }
        vibrator = null
        appContext?.let {
            val manager = it.getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
            manager.cancel(NOTIFICATION_ID)
        }
    }

    private fun showNotification(context: Context) {
        val manager = context.getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            manager.createNotificationChannel(
                NotificationChannel(
                    CHANNEL_ID,
                    "Find phone",
                    NotificationManager.IMPORTANCE_HIGH,
                ).apply { setSound(null, null) },
            )
        }
        val stopIntent = PendingIntent.getBroadcast(
            context,
            0,
            Intent(context, RingActionReceiver::class.java).setAction(RingActionReceiver.ACTION_STOP),
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
        )
        val notification = NotificationCompat.Builder(context, CHANNEL_ID)
            .setSmallIcon(R.drawable.ic_linkdrop)
            .setContentTitle("LinkDrop is ringing this phone")
            .setContentText("Tap stop to silence the alarm")
            .setPriority(NotificationCompat.PRIORITY_HIGH)
            .setCategory(NotificationCompat.CATEGORY_ALARM)
            .setOngoing(true)
            .addAction(0, "Stop", stopIntent)
            .build()
        manager.notify(NOTIFICATION_ID, notification)
    }
}

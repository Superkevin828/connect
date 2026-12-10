package com.linkdrop.app.features

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import androidx.core.content.ContextCompat
import com.linkdrop.app.net.LinkDropService

class BootReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) {
        if (intent.action != Intent.ACTION_BOOT_COMPLETED &&
            intent.action != Intent.ACTION_MY_PACKAGE_REPLACED
        ) {
            return
        }
        val prefs = context.getSharedPreferences("linkdrop_settings", Context.MODE_PRIVATE)
        if (!prefs.getBoolean("start_on_boot", true)) return
        runCatching {
            ContextCompat.startForegroundService(
                context,
                Intent(context, LinkDropService::class.java),
            )
        }
    }
}

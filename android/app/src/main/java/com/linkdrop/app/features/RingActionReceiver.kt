package com.linkdrop.app.features

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent

class RingActionReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) {
        if (intent.action == ACTION_STOP) RingController.stop()
    }

    companion object {
        const val ACTION_STOP = "com.linkdrop.app.action.STOP_RING"
    }
}

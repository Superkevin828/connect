package com.linkdrop.app.features

import android.app.Notification
import android.content.Context
import android.content.Intent
import android.os.Bundle
import android.service.notification.NotificationListenerService
import android.service.notification.StatusBarNotification
import androidx.core.app.RemoteInput
import com.linkdrop.app.util.EventBus
import com.linkdrop.app.util.RelayEvent
import java.util.concurrent.ConcurrentHashMap

class NotificationRelay : NotificationListenerService() {
    private val notificationKeys = ConcurrentHashMap<String, String>()

    override fun onListenerConnected() {
        instance = this
        activeNotifications?.forEach(::publish)
    }

    override fun onListenerDisconnected() {
        if (instance === this) instance = null
    }

    override fun onDestroy() {
        if (instance === this) instance = null
        super.onDestroy()
    }

    override fun onNotificationPosted(sbn: StatusBarNotification) {
        publish(sbn)
    }

    private fun publish(sbn: StatusBarNotification) {
        if (sbn.packageName == packageName) return
        val notification = sbn.notification ?: return
        val extras = notification.extras ?: return
        val title = extras.getCharSequence(Notification.EXTRA_TITLE)?.toString()
            ?: extras.getCharSequence(Notification.EXTRA_CONVERSATION_TITLE)?.toString()
            ?: ""
        val text = extras.getCharSequence(Notification.EXTRA_BIG_TEXT)?.toString()
            ?: extras.getCharSequence(Notification.EXTRA_TEXT)?.toString()
            ?: ""
        if (title.isBlank() && text.isBlank()) return
        val appName = try {
            val info = packageManager.getApplicationInfo(sbn.packageName, 0)
            packageManager.getApplicationLabel(info).toString()
        } catch (_: Exception) {
            sbn.packageName
        }
        val msgId = "n-${sbn.postTime}-${sbn.key.hashCode().toUInt().toString(16)}"
        if (notificationKeys.size > 500) notificationKeys.clear()
        notificationKeys[msgId] = sbn.key
        EventBus.publish(
            RelayEvent.Notification(
                id = msgId,
                app = sbn.packageName,
                appName = appName,
                title = title.take(300),
                text = text.take(16000),
                postedAt = System.currentTimeMillis(),
                replyable = notification.actions.orEmpty().any {
                    it.remoteInputs?.isNotEmpty() == true
                },
            ),
        )
    }

    fun reply(msgId: String, text: String): Boolean {
        val key = notificationKeys[msgId] ?: return false
        val sbn = activeNotifications?.firstOrNull { it.key == key } ?: return false
        val action = sbn.notification.actions.orEmpty().firstOrNull {
            it.remoteInputs?.isNotEmpty() == true
        } ?: return false
        val remoteInputs = action.remoteInputs ?: return false
        val intent = Intent()
        val results = Bundle()
        for (input in remoteInputs) results.putCharSequence(input.resultKey, text)
        RemoteInput.addResultsToIntent(remoteInputs, intent, results)
        return try {
            action.actionIntent.send(this, 0, intent)
            true
        } catch (_: Exception) {
            false
        }
    }

    companion object {
        @Volatile
        var instance: NotificationRelay? = null
            private set
    }
}

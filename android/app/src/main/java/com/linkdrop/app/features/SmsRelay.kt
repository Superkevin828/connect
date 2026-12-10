package com.linkdrop.app.features

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.provider.Telephony
import android.telephony.SmsManager
import com.linkdrop.app.util.EventBus
import com.linkdrop.app.util.RelayEvent

class SmsRelay : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) {
        if (intent.action != Telephony.Sms.Intents.SMS_RECEIVED_ACTION) return
        val messages = try {
            Telephony.Sms.Intents.getMessagesFromIntent(intent).orEmpty()
        } catch (_: Exception) {
            return
        }
        if (messages.isEmpty()) return
        val subscriptionId = intent.getIntExtra("subscription", -1)
        val grouped = messages.groupBy { it.originatingAddress.orEmpty() }
        for ((sender, parts) in grouped) {
            if (sender.isBlank()) continue
            val body = parts.joinToString("") { it.messageBody.orEmpty() }
            if (body.isBlank()) continue
            val timestamp = parts.first().timestampMillis
            val id = "s-$timestamp-${sender.hashCode().toUInt().toString(16)}"
            EventBus.publish(
                RelayEvent.Sms(
                    id = id,
                    sender = sender,
                    text = body.take(16000),
                    receivedAt = timestamp,
                    subscriptionId = subscriptionId,
                ),
            )
        }
    }

    companion object {
        fun send(context: Context, to: String, text: String, subscriptionId: Int): Boolean {
            return try {
                val manager = if (subscriptionId > 0) {
                    SmsManager.getSmsManagerForSubscriptionId(subscriptionId)
                } else {
                    context.getSystemService(SmsManager::class.java) ?: SmsManager.getDefault()
                } ?: return false
                val parts = manager.divideMessage(text)
                if (parts.size == 1) {
                    manager.sendTextMessage(to, null, text, null, null)
                } else {
                    manager.sendMultipartTextMessage(to, null, parts, null, null)
                }
                true
            } catch (_: Exception) {
                false
            }
        }
    }
}

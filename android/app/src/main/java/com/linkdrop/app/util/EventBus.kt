package com.linkdrop.app.util

import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.asSharedFlow

sealed interface RelayEvent {
    data class Notification(
        val id: String,
        val app: String,
        val appName: String,
        val title: String,
        val text: String,
        val postedAt: Long,
        val replyable: Boolean,
    ) : RelayEvent

    data class Sms(
        val id: String,
        val sender: String,
        val text: String,
        val receivedAt: Long,
        val subscriptionId: Int,
    ) : RelayEvent

    data class Clipboard(val text: String, val sensitive: Boolean) : RelayEvent
}

object EventBus {
    private val _relays = MutableSharedFlow<RelayEvent>(extraBufferCapacity = 64)
    val relays = _relays.asSharedFlow()

    fun publish(event: RelayEvent) {
        _relays.tryEmit(event)
    }
}

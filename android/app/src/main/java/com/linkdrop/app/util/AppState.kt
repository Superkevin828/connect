package com.linkdrop.app.util

import com.linkdrop.app.identity.PeerRecord
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.asSharedFlow
import kotlinx.coroutines.flow.asStateFlow

data class DiscoveredDevice(
    val uuid: String,
    val name: String,
    val addresses: List<String>,
    val port: Int,
    val source: String,
    val paired: Boolean,
)

data class SessionStatus(
    val uuid: String,
    val name: String,
    val transport: String,
    val trusted: Boolean,
)

data class PairingPrompt(
    val uuid: String,
    val name: String,
    val code: String,
    val initiator: Boolean,
    val localConfirmed: Boolean = false,
    val remoteConfirmed: Boolean = false,
)

data class MessageItem(
    val id: String,
    val kind: String,
    val source: String,
    val title: String,
    val text: String,
    val replyable: Boolean,
    val receivedAt: Long,
    val subscriptionId: Int? = null,
    val peerUuid: String = "",
)

data class MirrorStatus(
    val uuid: String,
    val name: String,
    val active: Boolean,
)

data class TransferItem(
    val id: String,
    val name: String,
    val size: Long,
    val direction: String,
    val bytes: Long = 0,
    val state: String = "active",
    val path: String? = null,
    val error: String? = null,
)

object AppState {
    private val lock = Any()

    private val _running = MutableStateFlow(false)
    val running = _running.asStateFlow()

    private val _status = MutableStateFlow("Stopped")
    val status = _status.asStateFlow()

    private val _peers = MutableStateFlow<List<PeerRecord>>(emptyList())
    val peers = _peers.asStateFlow()

    private val _discovered = MutableStateFlow<List<DiscoveredDevice>>(emptyList())
    val discovered = _discovered.asStateFlow()

    private val _sessions = MutableStateFlow<List<SessionStatus>>(emptyList())
    val sessions = _sessions.asStateFlow()

    private val _pairing = MutableStateFlow<PairingPrompt?>(null)
    val pairing = _pairing.asStateFlow()

    private val _messages = MutableStateFlow<List<MessageItem>>(emptyList())
    val messages = _messages.asStateFlow()

    private val _transfers = MutableStateFlow<List<TransferItem>>(emptyList())
    val transfers = _transfers.asStateFlow()

    private val _mirror = MutableStateFlow<MirrorStatus?>(null)
    val mirror = _mirror.asStateFlow()

    private val _events = MutableSharedFlow<UiEvent>(extraBufferCapacity = 16)
    val events = _events.asSharedFlow()

    fun setRunning(value: Boolean) {
        _running.value = value
    }

    fun setStatus(value: String) {
        _status.value = value
    }

    fun setPeers(value: List<PeerRecord>) {
        _peers.value = value
    }

    fun setDiscovered(value: List<DiscoveredDevice>) {
        _discovered.value = value
    }

    fun setSessions(value: List<SessionStatus>) {
        _sessions.value = value
    }

    fun setPairing(value: PairingPrompt?) {
        _pairing.value = value
    }

    fun addMessage(value: MessageItem) {
        synchronized(lock) {
            val current = _messages.value.filterNot { it.id == value.id }
            _messages.value = (current + value).takeLast(200)
        }
    }

    fun removeMessage(id: String) {
        synchronized(lock) {
            _messages.value = _messages.value.filterNot { it.id == id }
        }
    }

    fun setMirror(value: MirrorStatus?) {
        _mirror.value = value
    }

    fun clearMessages() {
        synchronized(lock) {
            _messages.value = emptyList()
        }
    }

    fun upsertTransfer(value: TransferItem) {
        synchronized(lock) {
            val current = _transfers.value.toMutableList()
            val index = current.indexOfFirst { it.id == value.id }
            if (index >= 0) current[index] = value else current.add(0, value)
            _transfers.value = current.take(100)
        }
    }

    fun announce(event: UiEvent) {
        _events.tryEmit(event)
    }
}

sealed interface UiEvent {
    data class Toast(val message: String) : UiEvent
    data class Security(val message: String) : UiEvent
    data class PermissionNeeded(val permission: String) : UiEvent
}

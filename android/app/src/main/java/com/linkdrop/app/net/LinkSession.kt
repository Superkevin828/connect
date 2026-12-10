package com.linkdrop.app.net

import com.linkdrop.app.identity.Identity
import com.linkdrop.app.util.LdJson
import com.linkdrop.app.util.Protocol
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.contentOrNull
import kotlinx.serialization.json.put
import java.util.UUID
import java.util.concurrent.atomic.AtomicBoolean

class LinkSession(
    private val transport: LinkTransport,
    val local: Identity,
    val peer: PeerIdentity,
    val transcript: ByteArray,
    val serverSide: Boolean,
    private val onHeartbeatExpired: (LinkSession) -> Unit,
) {
    @Volatile
    var trusted: Boolean = peer.trusted

    val id: String = UUID.randomUUID().toString()
    val transportName: String get() = transport.transportName
    val peerAddress: String get() = transport.peerAddress
    val frames = Channel<Frame>(Channel.UNLIMITED)
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    private val writeMutex = Mutex()
    private val closed = AtomicBoolean(false)
    private var readJob: Job? = null
    private var heartbeatJob: Job? = null

    @Volatile
    var lastInboundAt: Long = System.currentTimeMillis()
        private set

    @Volatile
    var lastPongAt: Long = System.currentTimeMillis()
        private set

    val isOpen: Boolean get() = !closed.get()

    fun start() {
        if (readJob != null) return
        transport.setReadTimeout(0)
        readJob = scope.launch {
            try {
                while (isActive && isOpen) {
                    val frame = transport.readFrame() ?: break
                    lastInboundAt = System.currentTimeMillis()
                    if (frame.header.valueString("type") == "pong") {
                        lastPongAt = lastInboundAt
                    } else {
                        frames.send(frame)
                    }
                }
                close("peer closed connection")
            } catch (exception: Exception) {
                close(exception.message ?: "connection lost")
            }
        }
        heartbeatJob = scope.launch {
            while (isActive && isOpen) {
                delay(Protocol.PING_INTERVAL_MS)
                if (!isOpen) break
                sendAsync(LdJson.header("ping") { put("ts", System.currentTimeMillis()) })
                val now = System.currentTimeMillis()
                if (now - lastInboundAt > Protocol.PING_TIMEOUT_MS) {
                    close("heartbeat timeout")
                    break
                }
            }
        }
    }

    suspend fun send(header: JsonObject, payload: ByteArray = ByteArray(0)) {
        if (!isOpen) throw ProtocolException("session is closed")
        writeMutex.withLock {
            if (!isOpen) throw ProtocolException("session is closed")
            transport.writeFrame(header, payload)
        }
    }

    fun sendAsync(header: JsonObject, payload: ByteArray = ByteArray(0)) {
        scope.launch { runCatching { send(header, payload) } }
    }

    fun close(reason: String) {
        if (!closed.compareAndSet(false, true)) return
        runCatching { transport.close() }
        frames.close()
        readJob?.cancel()
        heartbeatJob?.cancel()
        onHeartbeatExpired(this)
        scope.cancel()
        android.util.Log.d("LinkDropSession", "closed $id: $reason")
    }

    private fun JsonObject.valueString(key: String): String =
        (this[key] as? JsonPrimitive)?.contentOrNull.orEmpty()
}

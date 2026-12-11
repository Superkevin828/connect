package com.linkdrop.app.net

import android.Manifest
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.app.admin.DevicePolicyManager
import android.content.ClipData
import android.content.ClipboardManager
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.media.projection.MediaProjection
import android.media.projection.MediaProjectionManager
import android.net.Uri
import android.net.wifi.WifiManager
import android.os.Binder
import android.os.Build
import android.os.IBinder
import android.provider.OpenableColumns
import androidx.core.app.NotificationCompat
import androidx.core.content.ContextCompat
import com.linkdrop.app.R
import com.linkdrop.app.features.DeviceAdminReceiver
import com.linkdrop.app.features.NotificationRelay
import com.linkdrop.app.features.RingController
import com.linkdrop.app.features.SmsRelay
import com.linkdrop.app.identity.Identity
import com.linkdrop.app.identity.IdentityStore
import com.linkdrop.app.identity.PeerPermissions
import com.linkdrop.app.identity.PeerRecord
import com.linkdrop.app.identity.PeerStore
import com.linkdrop.app.identity.SettingsStore
import com.linkdrop.app.identity.verify
import com.linkdrop.app.mirror.MirrorConfig
import com.linkdrop.app.mirror.MirrorSender
import com.linkdrop.app.ui.MainActivity
import com.linkdrop.app.util.AppState
import com.linkdrop.app.util.DiscoveredDevice
import com.linkdrop.app.util.EventBus
import com.linkdrop.app.util.LdJson
import com.linkdrop.app.util.MessageItem
import com.linkdrop.app.util.MirrorStatus
import com.linkdrop.app.util.PairingPrompt
import com.linkdrop.app.util.Protocol
import com.linkdrop.app.util.RelayEvent
import com.linkdrop.app.util.SessionStatus
import com.linkdrop.app.util.UiEvent
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.collect
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.serialization.json.JsonNull
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.booleanOrNull
import kotlinx.serialization.json.contentOrNull
import kotlinx.serialization.json.intOrNull
import kotlinx.serialization.json.jsonPrimitive
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.longOrNull
import kotlinx.serialization.json.put
import java.util.Collections
import java.util.UUID
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.atomic.AtomicBoolean

class LinkDropService : Service() {
    inner class LocalBinder : Binder() {
        val service: LinkDropService get() = this@LinkDropService
    }

    private val binder = LocalBinder()
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    private val initialized = AtomicBoolean(false)
    private val sessions = ConcurrentHashMap<String, LinkSession>()
    private val sessionsByUuid = ConcurrentHashMap<String, MutableSet<String>>()
    private val connecting = ConcurrentHashMap.newKeySet<String>()
    private val pendingPairs = ConcurrentHashMap<String, PendingPair>()
    private val discovered = ConcurrentHashMap<String, DiscoveredPeer>()
    private val messages = ConcurrentHashMap<String, MessageRecord>()

    @Volatile private var settings: SettingsStore? = null
    @Volatile private var peers: PeerStore? = null
    @Volatile private var identity: Identity? = null
    @Volatile private var tcp: TcpLink? = null
    @Volatile private var discovery: Discovery? = null
    @Volatile private var files: FileTransferManager? = null
    @Volatile private var clipboardManager: ClipboardManager? = null
    @Volatile private var running = false
    @Volatile private var destroying = false
    @Volatile private var lastLocalClipboardHash = ""
    @Volatile private var lastAppliedRemoteHash = ""
    @Volatile private var mirrorSender: MirrorSender? = null
    @Volatile private var pendingMirror: PendingMirror? = null
    @Volatile private var mirrorPeer: String? = null
    @Volatile private var mirrorProtocolId: String? = null
    @Volatile private var mirrorLinkSessionId: String? = null
    private val mirrorLock = Any()

    override fun onCreate() {
        super.onCreate()
        createChannels()
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_STOP -> {
                stopMirror("service_stop")
                stopSelf()
                return START_NOT_STICKY
            }
            ACTION_LOCK -> {
                lockConnectedPeers()
                return START_STICKY
            }
            ACTION_STOP_MIRROR -> {
                stopMirror("user_stop")
                return START_STICKY
            }
            ACTION_START_MIRROR -> {
                startForegroundWithTypes("Screen is being shared", true)
                startMirrorFromIntent(intent)
                return START_STICKY
            }
        }
        startForegroundWithTypes("Starting…", false)
        if (initialized.compareAndSet(false, true)) {
            scope.launch { startEverything() }
        }
        updateForeground()
        return START_STICKY
    }

    override fun onBind(intent: Intent?): IBinder = binder

    private suspend fun startEverything() {
        try {
            val settingsStore = SettingsStore(this)
            val peerStore = PeerStore(this)
            val loaded = IdentityStore(this).loadOrCreate(settingsStore.deviceName)
            if (settingsStore.deviceName.isBlank()) settingsStore.deviceName = loaded.name
            settings = settingsStore
            peers = peerStore
            identity = loaded
            peerStore.refreshState()

            val fileManager = FileTransferManager(this, settingsStore, scope) { name, data ->
                handleFileEvent(name, data)
            }
            files = fileManager

            val tcpLink = TcpLink(
                loaded,
                Protocol.APP_PORT,
                scope,
                onAccepted = { transport ->
                    scope.launch { acceptIncoming(transport) }
                },
                onError = { message -> android.util.Log.w("LinkDrop", message) },
            )
            tcp = tcpLink
            try {
                tcpLink.start()
            } catch (exception: Exception) {
                AppState.setStatus("TCP unavailable: ${exception.message}")
                AppState.announce(UiEvent.Toast("Cannot listen on ${Protocol.APP_PORT}"))
            }

            val peerDiscovery = Discovery(
                this,
                loaded,
                settingsStore,
                scope,
                onPeer = { peer ->
                    discovered[peer.uuid] = peer
                    refreshDiscovered()
                    if (peerStore.get(peer.uuid) != null) connectTo(peer.uuid, false, peer)
                },
                onLog = { message -> android.util.Log.d("LinkDrop", message) },
            )
            discovery = peerDiscovery
            peerDiscovery.start(Protocol.APP_PORT)

            clipboardManager = getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager

            scope.launch {
                EventBus.relays.collect { relay -> forwardRelay(relay) }
            }

            running = true
            AppState.setRunning(true)
            AppState.setStatus("Running")
            updateForeground()

            scope.launch {
                delay(1500)
                for (peer in peerStore.all()) {
                    if (peer.endpoints.isNotEmpty()) connectTo(peer.uuid, false, null)
                }
            }
        } catch (exception: Exception) {
            AppState.setRunning(false)
            AppState.setStatus("Error: ${exception.message}")
            AppState.announce(UiEvent.Security(exception.message ?: "Cannot start LinkDrop"))
        }
    }

    private suspend fun acceptIncoming(rawTransport: LinkTransport) {
        val transport = RenamedTransport(rawTransport, classifyHost(rawTransport.peerAddress))
        try {
            val localIdentity = identity ?: return
            val peerStore = peers ?: return
            val result = Handshake.server(transport, localIdentity, peerStore)
            val session = LinkSession(
                transport,
                localIdentity,
                result.peer,
                result.transcript,
                serverSide = true,
                onHeartbeatExpired = ::sessionClosed,
            )
            registerSession(session)
        } catch (exception: Exception) {
            runCatching { transport.close() }
            android.util.Log.d("LinkDrop", "incoming handshake failed: ${exception.message}")
        }
    }

    private fun registerSession(session: LinkSession) {
        sessions[session.id] = session
        sessionsByUuid.computeIfAbsent(session.peer.uuid) {
            Collections.synchronizedSet(linkedSetOf())
        }.add(session.id)
        session.start()
        if (session.trusted) {
            scope.launch {
                peers?.touch(
                    session.peer.uuid,
                    Protocol.formatEndpoint(session.peerAddress, session.peer.listenPort),
                    session.peer.btMac,
                )
            }
            AppState.setStatus("Connected to ${session.peer.name}")
        }
        refreshSessions()
        refreshDiscovered()
        scope.launch {
            try {
                while (session.isOpen) {
                    val frame = session.frames.receiveCatching().getOrNull() ?: break
                    handleFrame(session, frame)
                }
            } catch (exception: Exception) {
                android.util.Log.d("LinkDrop", "session loop ended: ${exception.message}")
            } finally {
                cleanupSession(session)
            }
        }
    }

    private fun sessionClosed(session: LinkSession) {
        cleanupSession(session)
    }

    private fun cleanupSession(session: LinkSession) {
        if (sessions.remove(session.id) == null) return
        session.close("cleanup")
        sessionsByUuid[session.peer.uuid]?.remove(session.id)
        files?.onSessionClosed(session.id)
        pendingPairs.values.firstOrNull { it.sessionId == session.id }?.let {
            pendingPairs.remove(it.uuid)
            AppState.setPairing(null)
        }
        if (mirrorLinkSessionId == session.id || pendingMirror?.session?.id == session.id) {
            stopMirror("connection_lost", false)
        }
        refreshSessions()
        refreshDiscovered()
        if (!hasTrustedSession(session.peer.uuid)) {
            val anyTrusted = sessions.values.any { it.isOpen && it.trusted }
            AppState.setStatus(if (anyTrusted) "Connected" else "Running")
        }
    }

    fun connectTo(uuid: String, pairRequested: Boolean, info: DiscoveredPeer?) {
        if (hasTrustedSession(uuid)) {
            if (pairRequested) bestSession(uuid)?.let(::beginPair)
            return
        }
        if (!connecting.add(uuid)) return
        val tcpLink = tcp
        if (tcpLink == null) {
            connecting.remove(uuid)
            return
        }
        scope.launch {
            try {
                val candidates = candidates(uuid, info)
                if (candidates.isEmpty()) {
                    if (pairRequested) AppState.announce(UiEvent.Toast("Peer is not reachable"))
                    return@launch
                }
                for ((host, port) in candidates) {
                    try {
                        val transport = tcpLink.connect(host, port, classifyHost(host))
                        val localIdentity = identity ?: return@launch
                        val peerStore = peers ?: return@launch
                        val result = Handshake.client(
                            transport,
                            localIdentity,
                            peerStore,
                            uuid,
                            Protocol.APP_PORT,
                        )
                        val session = LinkSession(
                            transport,
                            localIdentity,
                            result.peer,
                            result.transcript,
                            serverSide = false,
                            onHeartbeatExpired = ::sessionClosed,
                        )
                        registerSession(session)
                        if (pairRequested || !result.peer.trusted) beginPair(session)
                        return@launch
                    } catch (exception: Exception) {
                        android.util.Log.d(
                            "LinkDrop",
                            "connect $host:$port failed: ${exception.message}",
                        )
                    }
                }
                if (pairRequested) AppState.announce(UiEvent.Toast("Could not connect to peer"))
            } finally {
                connecting.remove(uuid)
            }
        }
    }

    fun pairWith(uuid: String) {
        val info = discovered[uuid]
        connectTo(uuid, true, info)
    }

    private fun candidates(uuid: String, info: DiscoveredPeer?): List<Pair<String, Int>> {
        val result = linkedSetOf<Pair<String, Int>>()
        val current = info ?: discovered[uuid]
        if (current != null) {
            for (address in current.addresses) result.add(address to current.port)
        }
        peers?.get(uuid)?.let { record ->
            for (endpoint in record.endpoints) {
                Protocol.parseEndpoint(endpoint)?.let(result::add)
            }
        }
        if (PeersLogger.enabled) android.util.Log.d("LinkDrop", "candidates $uuid: $result")
        if (result.isEmpty()) {
            for (gateway in Protocol.HOTSPOT_GATEWAYS) result.add(gateway to Protocol.APP_PORT)
        }
        return result.toList()
    }

    private fun beginPair(session: LinkSession) {
        if (session.trusted || !session.isOpen) return
        val existing = pendingPairs[session.peer.uuid]
        if (existing != null) {
            if (existing.sessionId == session.id) return
            pendingPairs.remove(session.peer.uuid)
        }
        val local = identity ?: return
        val code = LinkCrypto.pairCode(
            local.uuid,
            local.ed25519PublicB64,
            local.tlsFingerprint,
            session.peer.uuid,
            session.peer.ed25519Public,
            session.peer.tlsFingerprint,
        )
        val pending = PendingPair(
            uuid = session.peer.uuid,
            sessionId = session.id,
            code = code,
            initiator = true,
        )
        pendingPairs[session.peer.uuid] = pending
        showPairing(pending, session)
        session.sendAsync(
            LdJson.header("pair_request") {
                put("uuid", local.uuid)
                put("name", local.name)
                put("bt_mac", local.btMac?.let { JsonPrimitive(it) } ?: JsonNull)
            },
        )
        if (settings?.autoConfirmPairing == true) confirmPair(session.peer.uuid, true)
        schedulePairTimeout(session, pending)
    }

    private fun handlePairRequest(session: LinkSession) {
        if (session.trusted) {
            val local = identity ?: return
            val code = LinkCrypto.pairCode(
                local.uuid,
                local.ed25519PublicB64,
                local.tlsFingerprint,
                session.peer.uuid,
                session.peer.ed25519Public,
                session.peer.tlsFingerprint,
            )
            session.sendAsync(
                LdJson.header("pair_confirm") {
                    put("code", code)
                    put(
                        "sig",
                        local.signB64(LinkCrypto.pairConfirmMessage(session.transcript, code)),
                    )
                },
            )
            return
        }
        var pending = pendingPairs[session.peer.uuid]
        if (pending == null || pending.sessionId != session.id) {
            val local = identity ?: return
            val code = LinkCrypto.pairCode(
                local.uuid,
                local.ed25519PublicB64,
                local.tlsFingerprint,
                session.peer.uuid,
                session.peer.ed25519Public,
                session.peer.tlsFingerprint,
            )
            pending = PendingPair(
                uuid = session.peer.uuid,
                sessionId = session.id,
                code = code,
                initiator = false,
            )
            pendingPairs[session.peer.uuid] = pending
        }
        showPairing(pending, session)
        if (settings?.autoConfirmPairing == true) confirmPair(session.peer.uuid, true)
        schedulePairTimeout(session, pending)
    }

    private fun schedulePairTimeout(session: LinkSession, pending: PendingPair) {
        scope.launch {
            delay(Protocol.PAIR_TIMEOUT_MS)
            if (pendingPairs[pending.uuid] === pending) {
                pendingPairs.remove(pending.uuid)
                AppState.setPairing(null)
                session.sendAsync(
                    LdJson.header("pair_reject") { put("reason", "timeout") },
                )
            }
        }
    }

    private fun showPairing(pending: PendingPair, session: LinkSession) {
        AppState.setPairing(
            PairingPrompt(
                uuid = pending.uuid,
                name = session.peer.name,
                code = pending.code,
                initiator = pending.initiator,
                localConfirmed = pending.localConfirmed,
                remoteConfirmed = pending.remoteConfirmed,
            ),
        )
    }

    fun confirmPair(uuid: String, accept: Boolean) {
        val pending = pendingPairs[uuid] ?: return
        val session = sessions[pending.sessionId]
        if (session == null || !session.isOpen) {
            pendingPairs.remove(uuid)
            AppState.setPairing(null)
            return
        }
        if (!accept) {
            session.sendAsync(
                LdJson.header("pair_reject") { put("reason", "user_rejected") },
            )
            pendingPairs.remove(uuid)
            AppState.setPairing(null)
            AppState.announce(UiEvent.Toast("Pairing rejected"))
            return
        }
        val local = identity ?: return
        if (!pending.localConfirmed) {
            val signature = local.signB64(
                LinkCrypto.pairConfirmMessage(session.transcript, pending.code),
            )
            session.sendAsync(
                LdJson.header("pair_confirm") {
                    put("code", pending.code)
                    put("sig", signature)
                },
            )
            pending.localConfirmed = true
            showPairing(pending, session)
        }
        if (pending.remoteConfirmed) completePair(session, pending)
    }

    private fun handlePairConfirm(session: LinkSession, header: JsonObject) {
        val pending = pendingPairs[session.peer.uuid] ?: return
        if (pending.sessionId != session.id) return
        val code = header.str("code")
        val signature = runCatching {
            Protocol.base64Decode(header.str("sig"))
        }.getOrNull()
        if (signature == null || code != pending.code ||
            !verify(
                session.peer.ed25519Public,
                LinkCrypto.pairConfirmMessage(session.transcript, code),
                signature,
            )
        ) {
            pendingPairs.remove(session.peer.uuid)
            AppState.setPairing(null)
            AppState.announce(UiEvent.Security("Pair confirmation failed"))
            session.sendAsync(
                LdJson.header("error") {
                    put("code", "identity_mismatch")
                    put("message", "pair confirmation failed")
                },
            )
            return
        }
        pending.remoteConfirmed = true
        showPairing(pending, session)
        if (pending.localConfirmed) completePair(session, pending)
    }

    private fun completePair(session: LinkSession, pending: PendingPair) {
        pendingPairs.remove(pending.uuid)
        val existing = peers?.get(pending.uuid)
        val endpoint = Protocol.formatEndpoint(session.peerAddress, session.peer.listenPort)
        val endpoints = linkedSetOf(endpoint)
        existing?.endpoints?.forEach(endpoints::add)
        val record = PeerRecord(
            uuid = session.peer.uuid,
            name = session.peer.name,
            ed25519Public = session.peer.ed25519Public,
            tlsFingerprint = session.peer.tlsFingerprint,
            btMac = session.peer.btMac ?: existing?.btMac,
            pairedAt = existing?.pairedAt?.takeIf { it > 0 } ?: System.currentTimeMillis() / 1000,
            lastSeen = System.currentTimeMillis() / 1000,
            endpoints = endpoints.toList(),
            permissions = existing?.permissions ?: PeerPermissions(),
        )
        session.trusted = true
        sessionsByUuid[pending.uuid]?.forEach { id -> sessions[id]?.trusted = true }
        AppState.setPairing(null)
        AppState.announce(UiEvent.Toast("Paired with ${session.peer.name}"))
        refreshSessions()
        scope.launch {
            peers?.upsert(record)
            refreshDiscovered()
        }
    }

    private fun handleFrame(session: LinkSession, frame: Frame) {
        val header = frame.header
        val type = header.str("type")
        if (type.isBlank()) return
        when (type) {
            "ping" -> {
                session.sendAsync(LdJson.header("pong") { put("ts", header["ts"] ?: JsonNull) })
                return
            }
            "pong" -> return
            "pair_request" -> {
                handlePairRequest(session)
                return
            }
            "pair_confirm" -> {
                handlePairConfirm(session, header)
                return
            }
            "pair_reject" -> {
                pendingPairs.remove(session.peer.uuid)
                AppState.setPairing(null)
                AppState.announce(UiEvent.Toast("Pairing rejected by peer"))
                return
            }
            "unpair" -> {
                handleRemoteUnpair(session.peer.uuid)
                return
            }
            "error" -> {
                AppState.announce(
                    UiEvent.Toast(header.str("message").ifBlank { header.str("code") }),
                )
                return
            }
        }
        if (!session.trusted) {
            session.sendAsync(
                LdJson.header("error") {
                    put("code", "not_paired")
                    put("message", "pair this device first")
                },
            )
            return
        }
        val peer = peers?.get(session.peer.uuid) ?: return
        when (type) {
            "notification" -> {
                if (!peer.permissions.notifications) {
                    permissionDenied(session, type)
                    return
                }
                receiveMessage(session, header, type)
            }
            "sms" -> {
                if (!peer.permissions.sms) {
                    permissionDenied(session, type)
                    return
                }
                receiveMessage(session, header, type)
            }
            "clipboard" -> {
                if (!peer.permissions.clipboard) {
                    permissionDenied(session, type)
                    return
                }
                receiveClipboard(session, header)
            }
            "command" -> handleCommand(session, peer, header)
            "command_result" -> {
                AppState.announce(UiEvent.Toast(header.str("error").ifBlank { "Command sent" }))
            }
            "reply" -> handleReply(session, peer, header)
            "dismiss" -> {
                val id = header.str("msg_id")
                messages.remove(id)
                AppState.removeMessage(id)
            }
            else -> {
                when {
                    type == "mirror_offer" -> session.sendAsync(
                        LdJson.header("mirror_reject") { put("reason", "not_supported") },
                    )
                    type.startsWith("mirror_") -> handleMirrorMessage(session, type, header)
                    type.startsWith("file_") -> {
                        if (!peer.permissions.files) {
                            permissionDenied(session, type)
                            return
                        }
                        files?.handleMessage(session, type, header, frame.payload)
                    }
                }
            }
        }
    }

    private fun receiveMessage(session: LinkSession, header: JsonObject, type: String) {
        val id = header.str("msg_id").ifBlank { "$type-${System.currentTimeMillis()}" }
        val kind = header.str("kind").ifBlank { type }
        val title = header.str("title").ifBlank { header.str("sender") }
        val text = header.str("text")
        val source = header.str("app_name").ifBlank { header.str("sender") }
            .ifBlank { session.peer.name }
        val record = MessageRecord(
            id = id,
            kind = kind,
            source = source,
            sender = header.str("sender"),
            subscriptionId = header.optionalInt("subscription_id"),
            peer = session.peer.uuid,
        )
        if (messages.size > 1000) messages.clear()
        messages[id] = record
        AppState.addMessage(
            MessageItem(
                id = id,
                kind = kind,
                source = source,
                title = title,
                text = text,
                replyable = header.optionalBoolean("replyable") ?: false,
                receivedAt = header.optionalLong("received_at") ?: System.currentTimeMillis(),
                subscriptionId = record.subscriptionId,
                peerUuid = session.peer.uuid,
            ),
        )
        AppState.announce(UiEvent.Toast("$source: ${title.ifBlank { text }}".take(120)))
    }

    private fun receiveClipboard(session: LinkSession, header: JsonObject) {
        val text = header.str("text")
        if (text.isBlank() || text.toByteArray(Charsets.UTF_8).size > 100 * 1024) return
        val hash = header.str("hash").ifBlank { Protocol.sha256Hex(text) }
        if (hash == lastLocalClipboardHash || hash == lastAppliedRemoteHash) return
        val sensitive = header.optionalBoolean("sensitive") ?: false
        if (sensitive && settings?.dontSyncPasswords == true) {
            AppState.announce(UiEvent.Toast("Sensitive clipboard skipped"))
            return
        }
        if (settings?.clipboardSync == true) {
            val clipboard = getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
            lastLocalClipboardHash = hash
            lastAppliedRemoteHash = hash
            clipboard.setPrimaryClip(ClipData.newPlainText("LinkDrop", text))
        }
        val id = "c-${hash.take(16)}"
        AppState.addMessage(
            MessageItem(
                id = id,
                kind = "clipboard",
                source = session.peer.name,
                title = "Clipboard",
                text = text.take(4096),
                replyable = false,
                receivedAt = System.currentTimeMillis(),
                peerUuid = session.peer.uuid,
            ),
        )
        AppState.announce(UiEvent.Toast("Clipboard received from ${session.peer.name}"))
    }

    private fun handleCommand(session: LinkSession, peer: PeerRecord, header: JsonObject) {
        val command = header.str("cmd")
        val action = header.str("action")
        val required = if (command == "lock") "lock" else "ring"
        val allowed = when (required) {
            "lock" -> peer.permissions.lock
            else -> peer.permissions.ring
        }
        if (!allowed) {
            permissionDenied(session, command)
            return
        }
        var ok = true
        var error: String? = null
        when (command) {
            "lock" -> {
                val admin = getSystemService(Context.DEVICE_POLICY_SERVICE) as DevicePolicyManager
                val component = ComponentName(this, DeviceAdminReceiver::class.java)
                if (!admin.isAdminActive(component)) {
                    ok = false
                    error = "device_admin_not_active"
                } else {
                    try {
                        admin.lockNow()
                    } catch (exception: Exception) {
                        ok = false
                        error = exception.message ?: "lock_failed"
                    }
                }
            }
            "ring", "find" -> {
                if (action == "stop" || action == "cancel") {
                    RingController.stop()
                } else {
                    val duration = header.optionalInt("duration_s") ?: 60
                    RingController.start(this, duration)
                }
            }
            else -> {
                ok = false
                error = "unsupported_command"
            }
        }
        session.sendAsync(
            LdJson.header("command_result") {
                put("cmd", command)
                put("action", action)
                put("ok", ok)
                put("error", error?.let { JsonPrimitive(it) } ?: JsonNull)
            },
        )
        AppState.announce(
            UiEvent.Toast(
                when {
                    !ok -> "Command failed: ${error ?: "unknown"}"
                    command == "lock" -> "Phone locked"
                    else -> "Phone is ringing"
                },
            ),
        )
    }

    private fun handleReply(session: LinkSession, peer: PeerRecord, header: JsonObject) {
        val id = header.str("msg_id")
        val text = header.str("text")
        val record = messages[id] ?: return
        if (text.isBlank()) return
        var success = false
        when (record.kind) {
            "sms" -> {
                if (!peer.permissions.sms) return
                success = SmsRelay.send(
                    this,
                    record.sender,
                    text,
                    record.subscriptionId ?: -1,
                )
            }
            "notification" -> {
                if (!peer.permissions.notifications) return
                success = NotificationRelay.instance?.reply(id, text) ?: false
            }
        }
        if (success) {
            messages.remove(id)
            AppState.removeMessage(id)
            AppState.announce(UiEvent.Toast("Reply sent"))
        } else {
            AppState.announce(UiEvent.Toast("Cannot send reply"))
        }
    }

    private fun handleRemoteUnpair(uuid: String) {
        val name = peers?.get(uuid)?.name.orEmpty()
        pendingPairs.remove(uuid)
        AppState.setPairing(null)
        closeSessions(uuid)
        scope.launch {
            peers?.remove(uuid)
            refreshDiscovered()
            AppState.announce(UiEvent.Toast("${name.ifBlank { "Peer" }} unpaired"))
        }
    }

    private fun permissionDenied(session: LinkSession, kind: String) {
        session.sendAsync(
            LdJson.header("error") {
                put("code", "permission_denied")
                put("message", "feature disabled: $kind")
            },
        )
    }

    private fun forwardRelay(event: RelayEvent) {
        when (event) {
            is RelayEvent.Notification -> {
                val header = LdJson.header("notification") {
                    put("msg_id", event.id)
                    put("app", event.app)
                    put("app_name", event.appName)
                    put("title", event.title)
                    put("text", event.text)
                    put("replyable", event.replyable)
                    put("kind", "notification")
                    put("posted_at", event.postedAt)
                }
                broadcastToTrusted(header, "notifications")
            }
            is RelayEvent.Sms -> {
                val header = LdJson.header("sms") {
                    put("msg_id", event.id)
                    put("sender", event.sender)
                    put("text", event.text)
                    put("subscription_id", event.subscriptionId)
                    put("replyable", true)
                    put("kind", "sms")
                    put("received_at", event.receivedAt)
                }
                broadcastToTrusted(header, "sms")
            }
            is RelayEvent.Clipboard -> sendClipboard(event.text)
        }
    }

    private fun broadcastToTrusted(header: JsonObject, feature: String): Int {
        val peerStore = peers ?: return 0
        val done = HashSet<String>()
        var sent = 0
        for (peer in peerStore.all()) {
            if (!done.add(peer.uuid)) continue
            val allowed = when (feature) {
                "notifications" -> peer.permissions.notifications
                "sms" -> peer.permissions.sms
                "clipboard" -> peer.permissions.clipboard
                "files" -> peer.permissions.files
                else -> true
            }
            if (!allowed) continue
            val session = bestSession(peer.uuid) ?: continue
            session.sendAsync(header)
            sent++
        }
        return sent
    }

    fun sendClipboardFromDevice() {
        val clipboard = clipboardManager
            ?: getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
        val text = runCatching {
            val clip = clipboard.primaryClip
            if (clip == null || clip.itemCount < 1) {
                ""
            } else {
                clip.getItemAt(0).coerceToText(this)?.toString().orEmpty()
            }
        }.getOrNull().orEmpty()
        if (text.isBlank()) {
            AppState.announce(UiEvent.Toast("Clipboard is empty"))
            return
        }
        if (settings?.dontSyncPasswords == true && looksLikePassword(text)) {
            AppState.announce(UiEvent.Toast("Sensitive clipboard skipped"))
            return
        }
        if (sendClipboard(text, force = true)) {
            AppState.announce(UiEvent.Toast("Clipboard sent to PC"))
        } else {
            AppState.announce(UiEvent.Toast("No connected PC with clipboard permission"))
        }
    }

    fun sendClipboard(text: String, force: Boolean = false): Boolean {
        if (text.isBlank() || text.toByteArray(Charsets.UTF_8).size > 100 * 1024) return false
        if (settings?.dontSyncPasswords == true && looksLikePassword(text)) return false
        val hash = Protocol.sha256Hex(text)
        if (!force && (hash == lastLocalClipboardHash || hash == lastAppliedRemoteHash)) {
            return false
        }
        lastLocalClipboardHash = hash
        return broadcastToTrusted(
            LdJson.header("clipboard") {
                put("text", text)
                put("hash", hash)
                put("ts", System.currentTimeMillis())
                put("sensitive", false)
            },
            "clipboard",
        ) > 0
    }

    private fun looksLikePassword(text: String): Boolean {
        val value = text.lowercase()
        return value.startsWith("password") || value.length < 4
    }

    private fun handleFileEvent(name: String, data: JsonObject) {
        val direction = data.str("direction")
        val transferId = data.str("transfer_id")
        val fileName = data.str("name").ifBlank { "file" }
        val size = data.optionalLong("size") ?: 0
        val path = data.optionalString("path")
        when (name) {
            "file_start" -> {
                if (direction == "receive") {
                    AppState.addMessage(
                        MessageItem(
                            id = "f-$transferId",
                            kind = "file",
                            source = data.str("peer"),
                            title = "Incoming file",
                            text = fileName,
                            replyable = false,
                            receivedAt = System.currentTimeMillis(),
                        ),
                    )
                }
            }
            "file_complete" -> {
                if (direction == "receive") {
                    AppState.addMessage(
                        MessageItem(
                            id = "f-$transferId",
                            kind = "file",
                            source = data.str("peer"),
                            title = "File received",
                            text = "$fileName\n${path.orEmpty()}",
                            replyable = false,
                            receivedAt = System.currentTimeMillis(),
                        ),
                    )
                    AppState.announce(UiEvent.Toast("Received $fileName"))
                } else {
                    AppState.announce(UiEvent.Toast("Sent $fileName"))
                }
            }
            "file_error" -> {
                AppState.announce(
                    UiEvent.Toast(
                        "File transfer failed: ${data.str("error").ifBlank { fileName }}",
                    ),
                )
            }
        }
        if (size > 0) android.util.Log.d("LinkDrop", "file $name $fileName ($size)")
    }

    private fun bestSession(uuid: String): LinkSession? {
        val ids = sessionsByUuid[uuid]?.toList().orEmpty()
        return ids.asSequence()
            .mapNotNull(sessions::get)
            .filter { it.isOpen && it.trusted }
            .sortedBy { if (it.transportName == "bluetooth") 1 else 0 }
            .firstOrNull()
    }

    fun isPeerConnected(uuid: String): Boolean = bestSession(uuid) != null

    private fun hasTrustedSession(uuid: String): Boolean = bestSession(uuid) != null

    private fun closeSessions(uuid: String) {
        sessionsByUuid[uuid]?.toList().orEmpty().forEach { id -> sessions[id]?.close("unpair") }
    }

    fun forgetPeer(uuid: String) {
        bestSession(uuid)?.sendAsync(LdJson.header("unpair"))
        pendingPairs.remove(uuid)
        AppState.setPairing(null)
        closeSessions(uuid)
        scope.launch {
            peers?.remove(uuid)
            refreshDiscovered()
            AppState.announce(UiEvent.Toast("Peer removed"))
        }
    }

    fun setPermission(uuid: String, feature: String, allowed: Boolean) {
        scope.launch { peers?.setPermission(uuid, feature, allowed) }
    }

    private fun startMirrorFromIntent(intent: Intent) {
        val uuid = intent.getStringExtra(EXTRA_MIRROR_UUID).orEmpty()
        val resultCode = intent.getIntExtra(
            EXTRA_MIRROR_RESULT_CODE,
            android.app.Activity.RESULT_CANCELED,
        )
        val data = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            intent.getParcelableExtra(EXTRA_MIRROR_DATA, Intent::class.java)
        } else {
            @Suppress("DEPRECATION")
            intent.getParcelableExtra(EXTRA_MIRROR_DATA) as? Intent
        }
        startMirror(uuid, resultCode, data)
    }

    fun startMirror(uuid: String, resultCode: Int, data: Intent?) {
        val session = bestSession(uuid)
        if (session == null) {
            AppState.announce(UiEvent.Toast("Connect the devices first"))
            return
        }
        if (resultCode != android.app.Activity.RESULT_OK || data == null) {
            AppState.announce(UiEvent.Toast("Screen capture permission missing"))
            return
        }
        synchronized(mirrorLock) {
            if (mirrorSender != null || pendingMirror != null) {
                AppState.announce(UiEvent.Toast("Mirroring is already active"))
                return
            }
        }
        startForegroundWithTypes("Screen is being shared", true)
        val manager = getSystemService(Context.MEDIA_PROJECTION_SERVICE) as MediaProjectionManager
        val projection = runCatching { manager.getMediaProjection(resultCode, data) }.getOrNull()
        if (projection == null) {
            AppState.announce(UiEvent.Toast("Cannot start screen capture"))
            updateForeground()
            return
        }
        val includeAudio = Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q &&
            ContextCompat.checkSelfPermission(this, Manifest.permission.RECORD_AUDIO) ==
            android.content.pm.PackageManager.PERMISSION_GRANTED
        val config = MirrorSender.config(this, includeAudio)
        val protocolId = "mirror-${UUID.randomUUID()}"
        val pending = PendingMirror(
            uuid = uuid,
            name = session.peer.name,
            protocolId = protocolId,
            session = session,
            projection = projection,
            config = config,
        )
        val alreadyPending = synchronized(mirrorLock) {
            if (mirrorSender != null || pendingMirror != null) {
                true
            } else {
                pendingMirror = pending
                false
            }
        }
        if (alreadyPending) {
            runCatching { projection.stop() }
            AppState.announce(UiEvent.Toast("Mirroring is already active"))
            return
        }
        AppState.setMirror(MirrorStatus(uuid, session.peer.name, false))
        updateForeground()
        scope.launch {
            val sent = runCatching { session.send(mirrorOffer(pending)) }.isSuccess
            if (!sent) {
                val stillPending = synchronized(mirrorLock) {
                    if (pendingMirror === pending) {
                        pendingMirror = null
                        true
                    } else {
                        false
                    }
                }
                if (stillPending) {
                    runCatching { projection.stop() }
                    AppState.setMirror(null)
                    AppState.announce(UiEvent.Toast("Peer is offline"))
                    updateForeground()
                }
            }
        }
        scope.launch {
            delay(30_000)
            val expired = synchronized(mirrorLock) {
                if (pendingMirror === pending) {
                    pendingMirror = null
                    true
                } else {
                    false
                }
            }
            if (expired) {
                if (session.isOpen) sendMirrorStop(session, protocolId, "timeout")
                runCatching { projection.stop() }
                AppState.setMirror(null)
                AppState.announce(UiEvent.Toast("Mirror request timed out"))
                updateForeground()
            }
        }
    }

    fun stopMirror(reason: String = "user_stop", sendStop: Boolean = true) {
        var sender: MirrorSender? = null
        var pending: PendingMirror? = null
        var protocolId: String? = null
        var linkId: String? = null
        var peerUuid: String? = null
        synchronized(mirrorLock) {
            sender = mirrorSender
            pending = pendingMirror
            protocolId = mirrorProtocolId ?: pending?.protocolId
            linkId = mirrorLinkSessionId ?: pending?.session?.id
            peerUuid = mirrorPeer ?: pending?.uuid
            mirrorSender = null
            pendingMirror = null
            mirrorPeer = null
            mirrorProtocolId = null
            mirrorLinkSessionId = null
        }
        val session = linkId?.let { sessions[it] } ?: peerUuid?.let { bestSession(it) }
        val stopProtocolId = protocolId
        val stopSession = session
        if (sendStop && stopProtocolId != null && stopSession != null && stopSession.isOpen) {
            sendMirrorStop(stopSession, stopProtocolId, reason)
        }
        sender?.stop(reason)
        pending?.let { runCatching { it.projection.stop() } }
        AppState.setMirror(null)
        if (!destroying) updateForeground()
    }

    private fun mirrorOffer(pending: PendingMirror): JsonObject =
        LdJson.header("mirror_offer") {
            put("session_id", pending.protocolId)
            put(
                "video",
                buildJsonObject {
                    put("codec", "h264")
                    put("width", pending.config.width)
                    put("height", pending.config.height)
                    put("fps", 30)
                    put("bitrate", pending.config.bitrate)
                },
            )
            if (pending.config.audio) {
                put(
                    "audio",
                    buildJsonObject {
                        put("codec", "aac")
                        put("sample_rate", 48_000)
                        put("channels", 2)
                        put("bitrate", 128_000)
                    },
                )
            }
        }

    private fun handleMirrorMessage(session: LinkSession, type: String, header: JsonObject) {
        val protocolId = header.str("session_id")
        when (type) {
            "mirror_accept" -> {
                val pending = synchronized(mirrorLock) {
                    val current = pendingMirror
                    if (current != null &&
                        current.uuid == session.peer.uuid &&
                        current.protocolId == protocolId &&
                        current.session.id == session.id
                    ) {
                        pendingMirror = null
                        current
                    } else {
                        null
                    }
                } ?: return
                val sender = MirrorSender(
                    this,
                    session,
                    pending.protocolId,
                    pending.projection,
                    pending.config,
                    onStopped = { reason ->
                        handleMirrorStopped(
                            pending.uuid,
                            pending.protocolId,
                            pending.session.id,
                            reason,
                        )
                    },
                    onError = { message ->
                        AppState.announce(UiEvent.Toast("Mirroring error: $message"))
                        stopMirror("sender_error")
                    },
                )
                synchronized(mirrorLock) {
                    mirrorSender = sender
                    mirrorPeer = pending.uuid
                    mirrorProtocolId = pending.protocolId
                    mirrorLinkSessionId = pending.session.id
                }
                AppState.setMirror(MirrorStatus(pending.uuid, pending.name, true))
                sender.start()
                sender.requestKeyframe()
                updateForeground()
            }
            "mirror_reject" -> {
                val pending = synchronized(mirrorLock) {
                    val current = pendingMirror
                    if (current != null &&
                        current.uuid == session.peer.uuid &&
                        current.protocolId == protocolId
                    ) {
                        pendingMirror = null
                        current
                    } else {
                        null
                    }
                } ?: return
                runCatching { pending.projection.stop() }
                AppState.setMirror(null)
                AppState.announce(
                    UiEvent.Toast(
                        "Mirror %s".format(
                            header.str("reason").ifBlank { "rejected" }.replace('_', ' '),
                        ),
                    ),
                )
                updateForeground()
            }
            "mirror_stop" -> {
                val matches = synchronized(mirrorLock) {
                    (mirrorPeer == session.peer.uuid && mirrorProtocolId == protocolId) ||
                        (pendingMirror?.uuid == session.peer.uuid &&
                            pendingMirror?.protocolId == protocolId)
                }
                if (matches) stopMirror("peer_stop", false)
            }
            "mirror_keyframe" -> {
                val sender = synchronized(mirrorLock) {
                    if (mirrorPeer == session.peer.uuid &&
                        mirrorProtocolId == protocolId &&
                        mirrorLinkSessionId == session.id
                    ) {
                        mirrorSender
                    } else {
                        null
                    }
                }
                sender?.requestKeyframe()
            }
        }
    }

    private fun handleMirrorStopped(
        uuid: String,
        protocolId: String,
        linkId: String,
        reason: String,
    ) {
        val wasActive = synchronized(mirrorLock) {
            if (mirrorPeer != uuid ||
                mirrorProtocolId != protocolId ||
                mirrorLinkSessionId != linkId
            ) {
                false
            } else {
                mirrorSender = null
                mirrorPeer = null
                mirrorProtocolId = null
                mirrorLinkSessionId = null
                true
            }
        }
        if (!wasActive) return
        AppState.setMirror(null)
        updateForeground()
        if (reason in setOf(
                "user_stop",
                "peer_stop",
                "connection_lost",
                "service_stop",
                "service_stopped",
                "sender_error",
            )
        ) {
            return
        }
        sessions[linkId]?.let { session ->
            if (session.isOpen) sendMirrorStop(session, protocolId, reason)
        }
        AppState.announce(UiEvent.Toast("Mirroring stopped: ${reason.replace('_', ' ')}"))
    }

    private fun sendMirrorStop(session: LinkSession, protocolId: String, reason: String) {
        session.sendAsync(
            LdJson.header("mirror_stop") {
                put("session_id", protocolId)
                put("reason", reason)
            },
        )
    }

    fun sendFile(uuid: String, uri: Uri) {
        val session = bestSession(uuid)
        if (session == null) {
            AppState.announce(UiEvent.Toast("Peer is offline"))
            return
        }
        val resolver = contentResolver
        var name = "file"
        var size = -1L
        runCatching {
            resolver.query(
                uri,
                arrayOf(OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE),
                null,
                null,
                null,
            )?.use { cursor ->
                if (cursor.moveToFirst()) {
                    val nameIndex = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME)
                    val sizeIndex = cursor.getColumnIndex(OpenableColumns.SIZE)
                    if (nameIndex >= 0) name = cursor.getString(nameIndex) ?: name
                    if (sizeIndex >= 0 && !cursor.isNull(sizeIndex)) {
                        size = cursor.getLong(sizeIndex)
                    }
                }
            }
        }
        if (size < 0) {
            AppState.announce(UiEvent.Toast("Cannot determine file size"))
            return
        }
        files?.sendFile(
            session,
            uri,
            name,
            size,
            resolver.getType(uri) ?: "application/octet-stream",
        )
    }

    fun replyTo(uuid: String, msgId: String, kind: String, text: String) {
        if (text.isBlank()) return
        bestSession(uuid)?.sendAsync(
            LdJson.header("reply") {
                put("msg_id", msgId)
                put("kind", kind)
                put("text", text)
            },
        ) ?: AppState.announce(UiEvent.Toast("Peer is offline"))
    }

    fun dismissMessage(uuid: String, msgId: String, kind: String) {
        AppState.removeMessage(msgId)
        messages.remove(msgId)
        if (kind != "clipboard") {
            bestSession(uuid)?.sendAsync(
                LdJson.header("dismiss") { put("msg_id", msgId) },
            )
        }
    }

    fun cancelTransfer(transferId: String) {
        files?.cancel(transferId)
    }

    fun renameDevice(name: String) {
        val clean = name.trim().take(80)
        if (clean.isBlank()) return
        val current = identity ?: return
        scope.launch {
            try {
                IdentityStore(this@LinkDropService).rename(current, clean)
                settings?.deviceName = clean
                AppState.announce(UiEvent.Toast("Device name saved; restart to advertise it"))
            } catch (exception: Exception) {
                AppState.announce(UiEvent.Toast("Cannot rename: ${exception.message}"))
            }
        }
    }

    fun ringPeer(uuid: String) {
        val peer = peers?.get(uuid) ?: return
        if (!peer.permissions.ring) {
            AppState.announce(UiEvent.Toast("Ring permission is disabled"))
            return
        }
        bestSession(uuid)?.sendAsync(
            LdJson.header("command") {
                put("cmd", "ring")
                put("action", "start")
                put("duration_s", 60)
            },
        ) ?: AppState.announce(UiEvent.Toast("Peer is offline"))
    }

    fun stopRingingPeer(uuid: String) {
        bestSession(uuid)?.sendAsync(
            LdJson.header("command") {
                put("cmd", "ring")
                put("action", "stop")
            },
        )
    }

    fun lockPeer(uuid: String) {
        val peer = peers?.get(uuid) ?: return
        if (!peer.permissions.lock) {
            AppState.announce(UiEvent.Toast("Lock permission is disabled"))
            return
        }
        if (!sendLock(peer))
            AppState.announce(UiEvent.Toast("Peer is offline"))
    }

    private fun sendLock(peer: PeerRecord): Boolean {
        val session = bestSession(peer.uuid) ?: return false
        session.sendAsync(
            LdJson.header("command") {
                put("cmd", "lock")
            },
        )
        return true
    }

    private fun lockConnectedPeers() {
        val all = peers?.all().orEmpty()
        if (all.isEmpty()) {
            AppState.announce(UiEvent.Toast("Pair a device first"))
            return
        }
        val allowed = all.filter { it.permissions.lock }
        if (allowed.isEmpty()) {
            AppState.announce(UiEvent.Toast("Lock permission is disabled"))
            return
        }
        val sent = allowed.count { sendLock(it) }
        AppState.announce(
            UiEvent.Toast(
                if (sent > 0) "Lock request sent" else "No paired device is online",
            ),
        )
    }

    fun reconnectAll() {
        peers?.all()?.forEach { peer -> connectTo(peer.uuid, false, null) }
    }

    fun refresh() {
        peers?.refreshState()
        refreshDiscovered()
        refreshSessions()
    }

    fun shutdown() {
        stopSelf()
    }

    private fun refreshSessions() {
        val list = sessionsByUuid.keys.mapNotNull { uuid ->
            val session = bestSession(uuid) ?: sessionsByUuid[uuid]?.toList()
                ?.mapNotNull(sessions::get)?.firstOrNull() ?: return@mapNotNull null
            SessionStatus(
                uuid = uuid,
                name = session.peer.name,
                transport = session.transportName,
                trusted = session.trusted,
            )
        }.sortedBy { it.name.lowercase() }
        AppState.setSessions(list)
        if (running) updateForeground()
    }

    private fun refreshDiscovered() {
        val peerStore = peers ?: return
        val list = discovered.values.map { peer ->
            DiscoveredDevice(
                uuid = peer.uuid,
                name = peer.name,
                addresses = peer.addresses,
                port = peer.port,
                source = peer.source,
                paired = peerStore.get(peer.uuid) != null,
            )
        }.sortedBy { it.name.lowercase() }
        AppState.setDiscovered(list)
    }

    private fun classifyHost(host: String): String {
        val clean = host.substringBefore('%')
        return try {
            val wifi = applicationContext.getSystemService(Context.WIFI_SERVICE) as WifiManager
            val gateway = wifi.dhcpInfo?.gateway?.let { value ->
                "${value and 0xff}.${(value shr 8) and 0xff}.${(value shr 16) and 0xff}.${(value shr 24) and 0xff}"
            }
            when {
                clean == gateway -> "wifi"
                clean.startsWith("192.168.43.") ||
                    clean.startsWith("192.168.137.") ||
                    clean.startsWith("10.42.0.") ||
                    clean.startsWith("172.20.10.") -> "hotspot"
                else -> "wifi"
            }
        } catch (_: Exception) {
            "wifi"
        }
    }

    private fun createChannels() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            val manager = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
            manager.createNotificationChannel(
                NotificationChannel(
                    CHANNEL_SERVICE,
                    "LinkDrop connection",
                    NotificationManager.IMPORTANCE_LOW,
                ),
            )
        }
    }

    private fun foregroundNotification(
        text: String,
        mirroring: Boolean = false,
    ): android.app.Notification {
        val openIntent = packageManager.getLaunchIntentForPackage(packageName)
        val content = PendingIntent.getActivity(
            this,
            0,
            openIntent,
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
        )
        val sendClip = PendingIntent.getActivity(
            this,
            4,
            Intent(this, MainActivity::class.java)
                .setAction(ACTION_SEND_CLIP)
                .addFlags(Intent.FLAG_ACTIVITY_CLEAR_TOP or Intent.FLAG_ACTIVITY_SINGLE_TOP),
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
        )
        val lock = PendingIntent.getService(
            this,
            2,
            Intent(this, LinkDropService::class.java).setAction(ACTION_LOCK),
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
        )
        val sendFiles = PendingIntent.getActivity(
            this,
            3,
            Intent(this, MainActivity::class.java)
                .setAction(ACTION_SEND_FILES)
                .addFlags(Intent.FLAG_ACTIVITY_CLEAR_TOP or Intent.FLAG_ACTIVITY_SINGLE_TOP),
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
        )
        val stop = PendingIntent.getService(
            this,
            1,
            Intent(this, LinkDropService::class.java).setAction(ACTION_STOP),
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
        )
        val stopMirror = PendingIntent.getService(
            this,
            5,
            Intent(this, LinkDropService::class.java).setAction(ACTION_STOP_MIRROR),
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
        )
        val builder = NotificationCompat.Builder(this, CHANNEL_SERVICE)
            .setSmallIcon(R.drawable.ic_linkdrop)
            .setContentTitle("LinkDrop")
            .setContentText(text)
            .setContentIntent(content)
            .setOngoing(true)
            .setPriority(NotificationCompat.PRIORITY_LOW)
        if (mirroring) {
            builder.addAction(0, "STOP MIRROR", stopMirror)
        } else {
            builder
                .addAction(0, "Send clip", sendClip)
                .addAction(0, "Lock", lock)
                .addAction(0, "Send files", sendFiles)
                .addAction(0, "Stop", stop)
        }
        return builder.build()
    }

    private fun startForegroundWithTypes(text: String, mirroring: Boolean) {
        val notification = foregroundNotification(text, mirroring)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            val types = if (mirroring) {
                ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION
            } else {
                ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE
            }
            startForeground(NOTIFICATION_ID, notification, types)
        } else {
            startForeground(NOTIFICATION_ID, notification)
        }
    }

    private fun updateForeground() {
        if (destroying) return
        val mirroring = mirrorSender != null || pendingMirror != null
        val text = if (mirroring) {
            "Screen is being shared"
        } else if (running) {
            val count = sessions.values.count { it.trusted }
            if (count > 0) "$count trusted connection${if (count == 1) "" else "s"}" else "Discovering peers"
        } else {
            "Stopped"
        }
        startForegroundWithTypes(text, mirroring)
    }

    override fun onDestroy() {
        destroying = true
        running = false
        stopMirror("service_stopped", false)
        discovery?.stop()
        tcp?.close()
        sessions.values.toList().forEach { it.close("service stopped") }
        files?.cancelAll()
        messages.clear()
        discovered.clear()
        AppState.clearMessages()
        AppState.setPairing(null)
        AppState.setSessions(emptyList())
        AppState.setDiscovered(emptyList())
        AppState.setRunning(false)
        AppState.setStatus("Stopped")
        scope.cancel()
        stopForeground(STOP_FOREGROUND_REMOVE)
        super.onDestroy()
    }

    private fun JsonObject.str(key: String): String =
        optionalString(key).orEmpty()

    private fun JsonObject.optionalString(key: String): String? =
        (this[key] as? JsonPrimitive)?.contentOrNull

    private fun JsonObject.optionalInt(key: String): Int? =
        (this[key] as? JsonPrimitive)?.intOrNull

    private fun JsonObject.optionalLong(key: String): Long? =
        (this[key] as? JsonPrimitive)?.longOrNull

    private fun JsonObject.optionalBoolean(key: String): Boolean? =
        (this[key] as? JsonPrimitive)?.booleanOrNull

    private data class PendingMirror(
        val uuid: String,
        val name: String,
        val protocolId: String,
        val session: LinkSession,
        val projection: MediaProjection,
        val config: MirrorConfig,
    )

    private class PendingPair(
        val uuid: String,
        val sessionId: String,
        val code: String,
        val initiator: Boolean,
        var localConfirmed: Boolean = false,
        var remoteConfirmed: Boolean = false,
    )

    private data class MessageRecord(
        val id: String,
        val kind: String,
        val source: String,
        val sender: String,
        val subscriptionId: Int?,
        val peer: String,
    )

    private object PeersLogger {
        const val enabled = false
    }

    companion object {
        const val ACTION_STOP = "com.linkdrop.app.action.STOP_SERVICE"
        const val ACTION_LOCK = "com.linkdrop.app.action.LOCK_PEERS"
        const val ACTION_SEND_FILES = "com.linkdrop.app.action.SEND_FILES"
        const val ACTION_SEND_CLIP = "com.linkdrop.app.action.SEND_CLIP"
        const val ACTION_START_MIRROR = "com.linkdrop.app.action.START_MIRROR"
        const val ACTION_STOP_MIRROR = "com.linkdrop.app.action.STOP_MIRROR"
        const val EXTRA_MIRROR_UUID = "mirror_uuid"
        const val EXTRA_MIRROR_RESULT_CODE = "mirror_result_code"
        const val EXTRA_MIRROR_DATA = "mirror_data"
        private const val CHANNEL_SERVICE = "service"
        private const val NOTIFICATION_ID = 41
    }
}

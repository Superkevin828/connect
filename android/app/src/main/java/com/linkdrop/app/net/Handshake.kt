package com.linkdrop.app.net

import com.linkdrop.app.identity.Identity
import com.linkdrop.app.identity.PeerRecord
import com.linkdrop.app.identity.PeerStore
import com.linkdrop.app.identity.verify
import com.linkdrop.app.util.LdJson
import com.linkdrop.app.util.Protocol
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import kotlinx.serialization.json.JsonNull
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.contentOrNull
import kotlinx.serialization.json.intOrNull
import kotlinx.serialization.json.jsonPrimitive
import kotlinx.serialization.json.put

class HandshakeException(message: String) : Exception(message)

object Handshake {
    suspend fun client(
        transport: LinkTransport,
        identity: Identity,
        peers: PeerStore,
        targetUuid: String,
        localPort: Int,
    ): HandshakeResult = withContext(Dispatchers.IO) {
        transport.setReadTimeout(Protocol.HANDSHAKE_TIMEOUT_MS.toInt())
        val clientNonce = LinkCrypto.nonce()
        val hello = LdJson.header("hello") {
            put("uuid", identity.uuid)
            put("name", identity.name)
            put("pub", identity.ed25519PublicB64)
            put("tls_fp", identity.tlsFingerprint)
            put("nonce", Protocol.base64(clientNonce))
            put("bt_mac", identity.btMac?.let { JsonPrimitive(it) } ?: JsonNull)
            put("port", localPort)
            if (targetUuid.isNotBlank()) put("target", targetUuid)
        }
        transport.writeFrame(hello)

        val ack = transport.readFrame() ?: throw HandshakeException("connection closed before hello_ack")
        if (ack.header.valueString("type") != "hello_ack") {
            throw HandshakeException("expected hello_ack")
        }
        if (ack.header.valueInt("v") != Protocol.VERSION) {
            throw HandshakeException("protocol version mismatch")
        }
        val serverUuid = ack.header.valueString("uuid")
        val serverName = ack.header.valueString("name").take(80)
        val serverPublic = ack.header.valueString("pub")
        val serverFp = ack.header.valueString("tls_fp")
        val serverNonce = runCatching {
            Protocol.base64Decode(ack.header.valueString("nonce"))
        }.getOrNull()
        if (serverUuid.isBlank() || serverPublic.isBlank() || serverFp.isBlank() ||
            serverNonce == null || serverNonce.size != 32
        ) {
            throw HandshakeException("invalid hello_ack identity fields")
        }
        if (targetUuid.isNotBlank() && serverUuid != targetUuid) {
            throw HandshakeException("server UUID does not match expected peer")
        }
        val observedFingerprint = transport.peerTlsFingerprint
        if (observedFingerprint.isNotEmpty() && observedFingerprint != serverFp) {
            throw HandshakeException("server TLS certificate does not match hello_ack")
        }

        val transcript = LinkCrypto.sessionTranscript(
            identity.uuid,
            serverUuid,
            clientNonce,
            serverNonce,
            identity.tlsFingerprint,
            serverFp,
        )
        if (!identity.verifyPeer(
                serverPublic,
                LinkCrypto.authMessage(transcript),
                ack.header.valueString("sig"),
            )
        ) {
            throw HandshakeException("invalid server authentication signature")
        }

        val pinned = peers.get(serverUuid)
        if (pinned != null && (pinned.ed25519Public != serverPublic ||
                pinned.tlsFingerprint != serverFp)
        ) {
            throw HandshakeException("pinned server identity mismatch")
        }

        transport.writeFrame(
            LdJson.header("auth") {
                put("sig", identity.signB64(LinkCrypto.authMessage(transcript)))
            },
        )
        HandshakeResult(
            PeerIdentity(
                uuid = serverUuid,
                name = serverName,
                ed25519Public = serverPublic,
                tlsFingerprint = serverFp,
                btMac = ack.header.optionalString("bt_mac"),
                listenPort = ack.header.valueInt("port", Protocol.APP_PORT),
                trusted = pinned != null,
            ),
            transcript,
        )
    }

    suspend fun server(
        transport: LinkTransport,
        identity: Identity,
        peers: PeerStore,
    ): HandshakeResult = withContext(Dispatchers.IO) {
        transport.setReadTimeout(Protocol.HANDSHAKE_TIMEOUT_MS.toInt())
        val helloFrame = transport.readFrame()
            ?: throw HandshakeException("connection closed before hello")
        if (helloFrame.header.valueString("type") != "hello") {
            throw HandshakeException("expected hello")
        }
        if (helloFrame.header.valueInt("v") != Protocol.VERSION) {
            throw HandshakeException("protocol version mismatch")
        }
        val clientUuid = helloFrame.header.valueString("uuid")
        val clientName = helloFrame.header.valueString("name").take(80)
        val clientPublic = helloFrame.header.valueString("pub")
        val clientFp = helloFrame.header.valueString("tls_fp")
        val clientNonce = runCatching {
            Protocol.base64Decode(helloFrame.header.valueString("nonce"))
        }.getOrNull()
        val target = helloFrame.header.optionalString("target").orEmpty()
        if (clientUuid.isBlank() || clientPublic.isBlank() || clientFp.isBlank() ||
            clientNonce == null || clientNonce.size != 32
        ) {
            throw HandshakeException("missing hello identity fields")
        }
        if (clientUuid == identity.uuid) {
            throw HandshakeException("peer has the same identity")
        }
        if (target.isNotBlank() && target != identity.uuid) {
            throw HandshakeException("hello target mismatch")
        }
        val observedFingerprint = transport.peerTlsFingerprint
        if (observedFingerprint.isNotEmpty() && observedFingerprint != clientFp) {
            throw HandshakeException("client TLS certificate does not match hello")
        }

        val pinned = peers.get(clientUuid)
        if (pinned != null && (pinned.ed25519Public != clientPublic ||
                pinned.tlsFingerprint != clientFp)
        ) {
            throw HandshakeException("pinned client identity mismatch")
        }

        val serverNonce = LinkCrypto.nonce()
        val transcript = LinkCrypto.sessionTranscript(
            clientUuid,
            identity.uuid,
            clientNonce,
            serverNonce,
            clientFp,
            identity.tlsFingerprint,
        )
        val ack = LdJson.header("hello_ack") {
            put("uuid", identity.uuid)
            put("name", identity.name)
            put("pub", identity.ed25519PublicB64)
            put("tls_fp", identity.tlsFingerprint)
            put("nonce", Protocol.base64(serverNonce))
            put("bt_mac", identity.btMac?.let { JsonPrimitive(it) } ?: JsonNull)
            put("port", Protocol.APP_PORT)
            put("sig", identity.signB64(LinkCrypto.authMessage(transcript)))
            put("paired", pinned != null)
        }
        transport.writeFrame(ack)

        val auth = transport.readFrame() ?: throw HandshakeException("connection closed before auth")
        if (auth.header.valueString("type") != "auth") {
            throw HandshakeException("expected auth")
        }
        if (!verify(
                clientPublic,
                LinkCrypto.authMessage(transcript),
                Protocol.base64Decode(auth.header.valueString("sig")),
            )
        ) {
            throw HandshakeException("invalid client authentication signature")
        }
        HandshakeResult(
            PeerIdentity(
                uuid = clientUuid,
                name = clientName,
                ed25519Public = clientPublic,
                tlsFingerprint = clientFp,
                btMac = helloFrame.header.optionalString("bt_mac"),
                listenPort = helloFrame.header.valueInt("port", Protocol.APP_PORT),
                trusted = pinned != null,
            ),
            transcript,
        )
    }

    private fun kotlinx.serialization.json.JsonObject.valueString(key: String): String =
        (this[key] as? kotlinx.serialization.json.JsonPrimitive)?.contentOrNull.orEmpty()

    private fun kotlinx.serialization.json.JsonObject.optionalString(key: String): String? =
        (this[key] as? kotlinx.serialization.json.JsonPrimitive)?.contentOrNull

    private fun kotlinx.serialization.json.JsonObject.valueInt(
        key: String,
        fallback: Int = Protocol.VERSION,
    ): Int = (this[key] as? kotlinx.serialization.json.JsonPrimitive)?.intOrNull ?: fallback
}

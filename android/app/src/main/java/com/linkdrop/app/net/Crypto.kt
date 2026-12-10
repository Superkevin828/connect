package com.linkdrop.app.net

import com.linkdrop.app.util.Protocol
import java.security.SecureRandom
import java.util.Locale

object LinkCrypto {
    private val random = SecureRandom()

    fun nonce(): ByteArray = ByteArray(32).also(random::nextBytes)

    fun sortedPairMaterial(
        uuidA: String,
        pubA: String,
        fpA: String,
        uuidB: String,
        pubB: String,
        fpB: String,
    ): String {
        val entries = listOf(
            "$uuidA:$pubA:$fpA",
            "$uuidB:$pubB:$fpB",
        ).sorted()
        return entries.joinToString("|")
    }

    fun pairCode(
        uuidA: String,
        pubA: String,
        fpA: String,
        uuidB: String,
        pubB: String,
        fpB: String,
    ): String {
        val material = "linkdrop-pair-v1|" +
            sortedPairMaterial(uuidA, pubA, fpA, uuidB, pubB, fpB)
        val hash = Protocol.sha256(material.toByteArray(Charsets.UTF_8))
        var value = 0L
        for (index in 0 until 8) {
            value = (value shl 8) or (hash[index].toLong() and 0xff)
        }
        return String.format(Locale.ROOT, "%06d", value % 1_000_000L)
    }

    fun sessionTranscript(
        clientUuid: String,
        serverUuid: String,
        clientNonce: ByteArray,
        serverNonce: ByteArray,
        clientFingerprint: String,
        serverFingerprint: String,
    ): ByteArray {
        val material = listOf(
            "linkdrop-auth-v1",
            clientUuid,
            serverUuid,
            Protocol.base64(clientNonce),
            Protocol.base64(serverNonce),
            clientFingerprint,
            serverFingerprint,
        ).joinToString("|")
        return Protocol.sha256(material.toByteArray(Charsets.UTF_8))
    }

    fun authMessage(transcript: ByteArray): ByteArray =
        ("linkdrop-auth-v1|" + Protocol.hex(transcript)).toByteArray(Charsets.UTF_8)

    fun pairConfirmMessage(transcript: ByteArray, code: String): ByteArray =
        ("linkdrop-pair-confirm-v1|" + Protocol.hex(transcript) + "|" + code)
            .toByteArray(Charsets.UTF_8)
}

data class PeerIdentity(
    val uuid: String,
    val name: String,
    val ed25519Public: String,
    val tlsFingerprint: String,
    val btMac: String?,
    val listenPort: Int,
    val trusted: Boolean,
)

data class HandshakeResult(
    val peer: PeerIdentity,
    val transcript: ByteArray,
)

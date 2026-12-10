package com.linkdrop.app.util

import java.net.URLDecoder
import java.security.MessageDigest
import java.util.Base64
import java.util.Locale

object Protocol {
    const val VERSION = 1
    const val APP_PORT = 47391
    const val DISCOVERY_PORT = 47392
    const val MDNS_SERVICE = "_linkdrop._tcp."
    const val MULTICAST_GROUP = "239.255.42.99"
    const val LARGE_FILE_THRESHOLD = 5L * 1024 * 1024
    const val MAX_HEADER = 1024 * 1024
    const val MAX_PAYLOAD = 8 * 1024 * 1024
    const val CHUNK_SIZE = 256 * 1024
    const val PAIR_TIMEOUT_MS = 30_000L
    const val HANDSHAKE_TIMEOUT_MS = 10_000L
    const val PING_INTERVAL_MS = 20_000L
    const val PING_TIMEOUT_MS = 60_000L
    const val BEACON_INTERVAL_MS = 5_000L
    const val BLUETOOTH_SPP_UUID = "6b9c7f52-6f4f-4b3a-9d9f-6c6f6f6c64726f70"
    val HOTSPOT_GATEWAYS = listOf("192.168.43.1", "192.168.137.1", "10.42.0.1", "172.20.10.1")

    fun base64(bytes: ByteArray): String = Base64.getEncoder().encodeToString(bytes)
    fun base64Decode(value: String): ByteArray = Base64.getDecoder().decode(value)
    fun hex(bytes: ByteArray): String =
        bytes.joinToString("") { String.format(Locale.ROOT, "%02x", it) }
    fun sha256(bytes: ByteArray): ByteArray =
        MessageDigest.getInstance("SHA-256").digest(bytes)
    fun sha256Hex(bytes: ByteArray): String = hex(sha256(bytes))
    fun sha256Hex(text: String): String = sha256Hex(text.toByteArray(Charsets.UTF_8))

    fun transferId(name: String, size: Long): String =
        sha256Hex("$name|$size").take(32)

    fun parseEndpoint(value: String): Pair<String, Int>? {
        val text = value.trim()
        if (text.isEmpty()) return null
        if (text.startsWith("[")) {
            val end = text.indexOf(']')
            if (end < 0 || end + 1 >= text.length || text[end + 1] != ':') return null
            val port = text.substring(end + 2).toIntOrNull() ?: return null
            if (port !in 1..65535) return null
            return text.substring(1, end) to port
        }
        val split = text.lastIndexOf(':')
        if (split <= 0) return null
        val port = text.substring(split + 1).toIntOrNull() ?: return null
        val host = text.substring(0, split)
        if (host.isEmpty() || port !in 1..65535) return null
        return host to port
    }

    fun formatEndpoint(host: String, port: Int): String =
        if (host.contains(':')) "[$host]:$port" else "$host:$port"

    fun urlDecode(value: String): String = URLDecoder.decode(value, "UTF-8")
}

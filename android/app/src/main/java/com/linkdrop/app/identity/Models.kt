package com.linkdrop.app.identity

import kotlinx.serialization.SerialName
import kotlinx.serialization.Serializable

@Serializable
data class PeerPermissions(
    val notifications: Boolean = true,
    val sms: Boolean = true,
    val clipboard: Boolean = true,
    val files: Boolean = true,
    val ring: Boolean = true,
    val lock: Boolean = true,
    val mirror: Boolean = false,
)

@Serializable
data class PeerRecord(
    val uuid: String,
    val name: String,
    @SerialName("ed25519_public") val ed25519Public: String,
    @SerialName("tls_fingerprint") val tlsFingerprint: String,
    @SerialName("bt_mac") val btMac: String? = null,
    @SerialName("paired_at") val pairedAt: Long = 0,
    @SerialName("last_seen") val lastSeen: Long = 0,
    val endpoints: List<String> = emptyList(),
    val permissions: PeerPermissions = PeerPermissions(),
)

@Serializable
data class PeerFile(
    val peers: Map<String, PeerRecord> = emptyMap(),
)

@Serializable
data class IdentityDto(
    @SerialName("protocol_version") val protocolVersion: Int = 1,
    val uuid: String,
    val name: String,
    @SerialName("created_at") val createdAt: Long,
    @SerialName("ed25519_public") val ed25519Public: String,
    @SerialName("tls_fingerprint") val tlsFingerprint: String,
    @SerialName("bt_mac") val btMac: String? = null,
)

@Serializable
data class SettingsDto(
    val deviceName: String = "",
    val enableUdp: Boolean = true,
    val enableMdns: Boolean = true,
    val clipboardSync: Boolean = true,
    val dontSyncPasswords: Boolean = true,
    val startOnBoot: Boolean = true,
    val autoConfirmPairing: Boolean = false,
    val downloadsFolder: String = "Download/LinkDrop",
)

package com.linkdrop.app.identity

import android.content.Context
import com.linkdrop.app.util.AppState
import com.linkdrop.app.util.LdJson
import kotlinx.serialization.decodeFromString
import kotlinx.serialization.encodeToString
import java.io.File

class PeerStore(context: Context) {
    private val file = File(context.filesDir, "peers.json")
    private val lock = Any()
    private val peers = LinkedHashMap<String, PeerRecord>()

    init {
        load()
    }

    fun all(): List<PeerRecord> = synchronized(lock) {
        peers.values.sortedBy { it.name.lowercase() }
    }

    fun get(uuid: String): PeerRecord? = synchronized(lock) { peers[uuid] }

    fun refreshState() {
        AppState.setPeers(all())
    }

    suspend fun upsert(peer: PeerRecord) = synchronized(lock) {
        peers[peer.uuid] = peer
        persist()
        AppState.setPeers(all())
    }

    suspend fun remove(uuid: String): Boolean = synchronized(lock) {
        val removed = peers.remove(uuid) != null
        if (removed) persist()
        AppState.setPeers(all())
        removed
    }

    suspend fun touch(uuid: String, endpoint: String? = null, btMac: String? = null) {
        synchronized(lock) {
            val existing = peers[uuid] ?: return
            val endpoints = existing.endpoints.toMutableList()
            if (!endpoint.isNullOrBlank()) {
                endpoints.remove(endpoint)
                endpoints.add(0, endpoint)
                while (endpoints.size > 8) endpoints.removeAt(endpoints.lastIndex)
            }
            peers[uuid] = existing.copy(
                lastSeen = System.currentTimeMillis() / 1000,
                endpoints = endpoints,
                btMac = btMac?.takeIf { it.isNotBlank() } ?: existing.btMac,
            )
            persist()
            AppState.setPeers(all())
        }
    }

    suspend fun setPermission(uuid: String, feature: String, allowed: Boolean) {
        synchronized(lock) {
            val existing = peers[uuid] ?: return
            val permissions = when (feature) {
                "notifications" -> existing.permissions.copy(notifications = allowed)
                "sms" -> existing.permissions.copy(sms = allowed)
                "clipboard" -> existing.permissions.copy(clipboard = allowed)
                "files" -> existing.permissions.copy(files = allowed)
                "ring" -> existing.permissions.copy(ring = allowed)
                "lock" -> existing.permissions.copy(lock = allowed)
                "mirror" -> existing.permissions.copy(mirror = allowed)
                else -> existing.permissions
            }
            peers[uuid] = existing.copy(permissions = permissions)
            persist()
            AppState.setPeers(all())
        }
    }

    private fun load() {
        if (!file.exists()) return
        synchronized(lock) {
            try {
                val parsed = LdJson.format.decodeFromString<PeerFile>(file.readText())
                peers.clear()
                peers.putAll(parsed.peers)
            } catch (_: Exception) {
                peers.clear()
            }
        }
    }

    private fun persist() {
        val temp = File(file.parentFile, "${file.name}.tmp")
        temp.writeText(LdJson.format.encodeToString(PeerFile(peers.toMap())))
        if (!temp.renameTo(file)) {
            file.writeText(temp.readText())
            temp.delete()
        }
    }
}

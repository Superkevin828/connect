package com.linkdrop.app.net

import android.content.Context
import android.net.nsd.NsdManager
import android.net.nsd.NsdServiceInfo
import android.net.wifi.WifiManager
import com.linkdrop.app.identity.Identity
import com.linkdrop.app.identity.SettingsStore
import com.linkdrop.app.util.LdJson
import com.linkdrop.app.util.Protocol
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.serialization.json.JsonNull
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.contentOrNull
import kotlinx.serialization.json.intOrNull
import kotlinx.serialization.json.jsonPrimitive
import kotlinx.serialization.json.put
import java.net.DatagramPacket
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.MulticastSocket

data class DiscoveredPeer(
    val uuid: String,
    val name: String,
    val addresses: List<String>,
    val port: Int,
    val source: String,
    val ed25519Public: String,
    val tlsFingerprint: String,
    val btMac: String?,
    val lastSeen: Long,
)

class Discovery(
    context: Context,
    private val identity: Identity,
    private val settings: SettingsStore,
    private val scope: CoroutineScope,
    private val onPeer: (DiscoveredPeer) -> Unit,
    private val onLog: (String) -> Unit,
) {
    private val appContext = context.applicationContext
    private val nsd = appContext.getSystemService(Context.NSD_SERVICE) as NsdManager
    private val wifi = appContext.getSystemService(Context.WIFI_SERVICE) as WifiManager
    private val peers = LinkedHashMap<String, DiscoveredPeer>()
    private var udpJob: Job? = null
    private var beaconJob: Job? = null
    private var socket: MulticastSocket? = null
    private var multicastLock: WifiManager.MulticastLock? = null
    private var localPort = Protocol.APP_PORT
    private var registrationListener: NsdManager.RegistrationListener? = null
    private var discoveryListener: NsdManager.DiscoveryListener? = null
    private var started = false

    fun start(localPort: Int) {
        if (started) return
        started = true
        this.localPort = localPort
        startNsd()
        startUdp()
    }

    fun stop() {
        started = false
        runCatching { nsd.unregisterService(registrationListener) }
        runCatching { nsd.stopServiceDiscovery(discoveryListener) }
        registrationListener = null
        discoveryListener = null
        beaconJob?.cancel()
        udpJob?.cancel()
        beaconJob = null
        udpJob = null
        runCatching { socket?.close() }
        socket = null
        runCatching { multicastLock?.release() }
        multicastLock = null
    }

    private fun startNsd() {
        if (!settings.enableMdns) return
        val service = NsdServiceInfo().apply {
            serviceName = "LinkDrop-" + identity.uuid.replace("-", "").take(8)
            serviceType = Protocol.MDNS_SERVICE
            port = localPort
            setAttribute("uuid", identity.uuid)
            setAttribute("name", identity.name.take(60))
            setAttribute("pub", identity.ed25519PublicB64)
            setAttribute("fp", identity.tlsFingerprint)
            setAttribute("v", Protocol.VERSION.toString())
            setAttribute("port", localPort.toString())
        }
        val registration = object : NsdManager.RegistrationListener {
            override fun onServiceRegistered(info: NsdServiceInfo) {
                onLog("mDNS registered as ${info.serviceName}")
            }

            override fun onRegistrationFailed(info: NsdServiceInfo, errorCode: Int) {
                onLog("mDNS registration failed: $errorCode")
            }

            override fun onServiceUnregistered(info: NsdServiceInfo) = Unit
            override fun onUnregistrationFailed(info: NsdServiceInfo, errorCode: Int) = Unit
        }
        registrationListener = registration
        runCatching { nsd.registerService(service, NsdManager.PROTOCOL_DNS_SD, registration) }
            .onFailure { onLog("mDNS registration unavailable: ${it.message}") }

        val discovery = object : NsdManager.DiscoveryListener {
            override fun onDiscoveryStarted(serviceType: String) {
                onLog("mDNS discovery started")
            }

            override fun onServiceFound(info: NsdServiceInfo) {
                if (!info.serviceType.contains("_linkdrop._tcp")) return
                resolve(info)
            }

            override fun onServiceLost(info: NsdServiceInfo) = Unit
            override fun onDiscoveryStopped(serviceType: String) = Unit
            override fun onStartDiscoveryFailed(serviceType: String, errorCode: Int) {
                onLog("mDNS discovery failed: $errorCode")
            }

            override fun onStopDiscoveryFailed(serviceType: String, errorCode: Int) = Unit
        }
        discoveryListener = discovery
        runCatching { nsd.discoverServices(Protocol.MDNS_SERVICE, NsdManager.PROTOCOL_DNS_SD, discovery) }
            .onFailure { onLog("mDNS discovery unavailable: ${it.message}") }
    }

    @Suppress("DEPRECATION")
    private fun resolve(info: NsdServiceInfo) {
        runCatching {
            nsd.resolveService(info, object : NsdManager.ResolveListener {
                override fun onResolveFailed(serviceInfo: NsdServiceInfo, errorCode: Int) {
                    onLog("mDNS resolve failed: $errorCode")
                }

                override fun onServiceResolved(serviceInfo: NsdServiceInfo) {
                    val attributes = serviceInfo.attributes
                    val uuid = attributes["uuid"]?.toString(Charsets.UTF_8)
                        ?: info.serviceName.removePrefix("LinkDrop-")
                    if (uuid.isBlank() || uuid == identity.uuid) return
                    val host = serviceInfo.host?.hostAddress ?: return
                    accept(
                        DiscoveredPeer(
                            uuid = uuid,
                            name = attribute(attributes, "name").ifBlank { info.serviceName },
                            addresses = listOf(host),
                            port = if (serviceInfo.port > 0) serviceInfo.port else Protocol.APP_PORT,
                            source = "mdns",
                            ed25519Public = attribute(attributes, "pub"),
                            tlsFingerprint = attribute(attributes, "fp"),
                            btMac = null,
                            lastSeen = System.currentTimeMillis(),
                        ),
                    )
                }
            })
        }.onFailure { onLog("mDNS resolve unavailable: ${it.message}") }
    }

    private fun attribute(attributes: Map<String, ByteArray>, key: String): String =
        attributes[key]?.toString(Charsets.UTF_8).orEmpty()

    private fun kotlinx.serialization.json.JsonObject.safeString(key: String): String? =
        (this[key] as? kotlinx.serialization.json.JsonPrimitive)?.contentOrNull

    private fun kotlinx.serialization.json.JsonObject.safeInt(key: String): Int? =
        (this[key] as? kotlinx.serialization.json.JsonPrimitive)?.intOrNull

    private fun startUdp() {
        if (!settings.enableUdp) return
        try {
            multicastLock = wifi.createMulticastLock("linkdrop-discovery").apply {
                setReferenceCounted(false)
                acquire()
            }
            val newSocket = MulticastSocket(null as InetSocketAddress?).apply {
                reuseAddress = true
                bind(InetSocketAddress(Protocol.DISCOVERY_PORT))
                broadcast = true
                timeToLive = 2
                joinGroup(InetSocketAddress(InetAddress.getByName(Protocol.MULTICAST_GROUP), Protocol.DISCOVERY_PORT))
            }
            socket = newSocket
        } catch (exception: Exception) {
            onLog("UDP discovery unavailable: ${exception.message}")
            return
        }
        val activeSocket = socket ?: return
        udpJob = scope.launch(Dispatchers.IO) {
            val buffer = ByteArray(64 * 1024)
            while (isActive) {
                try {
                    val packet = DatagramPacket(buffer, buffer.size)
                    activeSocket.receive(packet)
                    handleDatagram(packet)
                } catch (exception: Exception) {
                    if (isActive) onLog("UDP receive failed: ${exception.message}")
                    break
                }
            }
        }
        beaconJob = scope.launch(Dispatchers.IO) {
            while (isActive) {
                sendBeacon()
                delay(Protocol.BEACON_INTERVAL_MS)
            }
        }
    }

    private fun handleDatagram(packet: DatagramPacket) {
        val payload = try {
            LdJson.format.parseToJsonElement(
                String(packet.data, packet.offset, packet.length, Charsets.UTF_8),
            )
        } catch (_: Exception) {
            return
        }
        val obj = payload as? kotlinx.serialization.json.JsonObject ?: return
        if (obj.safeString("type") != "linkdrop.beacon") return
        if (obj.safeInt("v") != Protocol.VERSION) return
        val uuid = obj.safeString("uuid").orEmpty()
        val port = obj.safeInt("port") ?: 0
        if (uuid.isBlank() || uuid == identity.uuid || port !in 1..65535) return
        val source = packet.address?.hostAddress ?: return
        accept(
            DiscoveredPeer(
                uuid = uuid,
                name = obj.safeString("name").orEmpty().take(80),
                addresses = listOf(source),
                port = port,
                source = "udp",
                ed25519Public = obj.safeString("ed25519_public").orEmpty(),
                tlsFingerprint = obj.safeString("tls_fingerprint").orEmpty(),
                btMac = obj.safeString("bt_mac"),
                lastSeen = System.currentTimeMillis(),
            ),
        )
    }

    @Synchronized
    private fun accept(peer: DiscoveredPeer) {
        val existing = peers[peer.uuid]
        val addresses = buildList {
            if (existing != null) addAll(existing.addresses)
            if (peer.addresses.isNotEmpty()) addAll(peer.addresses)
        }.distinct().take(12)
        val merged = if (existing == null) {
            peer.copy(addresses = addresses)
        } else {
            existing.copy(
                name = peer.name.ifBlank { existing.name },
                addresses = addresses,
                port = if (peer.port > 0) peer.port else existing.port,
                source = peer.source,
                ed25519Public = peer.ed25519Public.ifBlank { existing.ed25519Public },
                tlsFingerprint = peer.tlsFingerprint.ifBlank { existing.tlsFingerprint },
                btMac = peer.btMac ?: existing.btMac,
                lastSeen = System.currentTimeMillis(),
            )
        }
        peers[peer.uuid] = merged
        onPeer(merged)
    }

    private fun sendBeacon() {
        val activeSocket = socket ?: return
        val beacon = buildJsonObject {
            put("type", "linkdrop.beacon")
            put("v", Protocol.VERSION)
            put("uuid", identity.uuid)
            put("name", identity.name)
            put("ed25519_public", identity.ed25519PublicB64)
            put("tls_fingerprint", identity.tlsFingerprint)
            put("bt_mac", identity.btMac?.let { JsonPrimitive(it) } ?: JsonNull)
            put("port", localPort)
        }.toString().toByteArray(Charsets.UTF_8)

        val targets = buildList {
            add(Protocol.MULTICAST_GROUP)
            add("255.255.255.255")
            addAll(Protocol.HOTSPOT_GATEWAYS)
        }
        for (host in targets) {
            runCatching {
                val address = InetAddress.getByName(host)
                activeSocket.send(
                    DatagramPacket(beacon, beacon.size, address, Protocol.DISCOVERY_PORT),
                )
            }
        }
    }
}

package com.linkdrop.app.net

import com.linkdrop.app.identity.Identity
import com.linkdrop.app.util.Protocol
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import java.net.InetSocketAddress
import javax.net.ssl.SSLServerSocket
import javax.net.ssl.SSLSocket

class TcpLink(
    private val identity: Identity,
    private val port: Int,
    private val scope: CoroutineScope,
    private val onAccepted: (LinkTransport) -> Unit,
    private val onError: (String) -> Unit,
) {
    private var server: SSLServerSocket? = null
    private var acceptJob: Job? = null

    fun start() {
        if (server != null) return
        val socket = identity.sslContext.serverSocketFactory
            .createServerSocket() as SSLServerSocket
        socket.reuseAddress = true
        socket.bind(InetSocketAddress(port), 32)
        server = socket
        acceptJob = scope.launch(Dispatchers.IO) {
            while (isActive) {
                val accepted = try {
                    socket.accept() as SSLSocket
                } catch (exception: Exception) {
                    if (isActive) onError("TCP accept failed: ${exception.message}")
                    break
                }
                scope.launch(Dispatchers.IO) {
                    try {
                        accepted.tcpNoDelay = true
                        accepted.soTimeout = Protocol.HANDSHAKE_TIMEOUT_MS.toInt()
                        accepted.startHandshake()
                        accepted.soTimeout = 0
                        onAccepted(TlsSocketTransport(accepted, "wifi"))
                    } catch (exception: Exception) {
                        runCatching { accepted.close() }
                        onError("TLS handshake failed: ${exception.message}")
                    }
                }
            }
        }
    }

    fun connect(host: String, port: Int, transport: String = "wifi"): LinkTransport {
        val socket = identity.sslContext.socketFactory.createSocket() as SSLSocket
        try {
            socket.tcpNoDelay = true
            socket.soTimeout = Protocol.HANDSHAKE_TIMEOUT_MS.toInt()
            socket.connect(InetSocketAddress(host, port), Protocol.HANDSHAKE_TIMEOUT_MS.toInt())
            socket.startHandshake()
            socket.soTimeout = 0
            return TlsSocketTransport(socket, transport)
        } catch (exception: Exception) {
            runCatching { socket.close() }
            throw exception
        }
    }

    fun close() {
        acceptJob?.cancel()
        acceptJob = null
        runCatching { server?.close() }
        server = null
    }
}

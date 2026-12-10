package com.linkdrop.app.net

import com.linkdrop.app.util.Protocol
import kotlinx.serialization.json.JsonObject
import java.io.Closeable
import javax.net.ssl.SSLSocket

interface LinkTransport : Closeable {
    val transportName: String
    val peerAddress: String
    val peerTlsFingerprint: String

    fun readFrame(): Frame?
    fun writeFrame(header: JsonObject, payload: ByteArray = ByteArray(0))
    fun setReadTimeout(milliseconds: Int)
    override fun close()
}

class TlsSocketTransport(
    private val socket: SSLSocket,
    override val transportName: String,
) : LinkTransport {
    private val codec = FrameCodec(socket.inputStream, socket.outputStream)

    override val peerAddress: String
        get() = socket.inetAddress?.hostAddress ?: socket.remoteSocketAddress?.toString().orEmpty()

    override val peerTlsFingerprint: String
        get() = try {
            val certificate = socket.session.peerCertificates.first()
            Protocol.sha256Hex(certificate.encoded)
        } catch (_: Exception) {
            ""
        }

    override fun readFrame(): Frame? = codec.read()

    override fun writeFrame(header: JsonObject, payload: ByteArray) {
        codec.write(header, payload)
    }

    override fun setReadTimeout(milliseconds: Int) {
        runCatching { socket.soTimeout = milliseconds }
    }

    override fun close() {
        runCatching { socket.close() }
    }
}

class RenamedTransport(
    private val delegate: LinkTransport,
    override val transportName: String,
) : LinkTransport by delegate

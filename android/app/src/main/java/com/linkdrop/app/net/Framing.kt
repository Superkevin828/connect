package com.linkdrop.app.net

import com.linkdrop.app.util.Protocol
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.jsonPrimitive
import java.io.DataInputStream
import java.io.DataOutputStream
import java.io.EOFException
import java.io.InputStream
import java.io.OutputStream

data class Frame(val header: JsonObject, val payload: ByteArray)

class FrameCodec(input: InputStream, output: OutputStream) {
    private val reader = DataInputStream(input)
    private val writer = DataOutputStream(output)

    fun read(): Frame? {
        return try {
            val length = reader.readInt()
            if (length < 0 || length > Protocol.MAX_HEADER) {
                throw ProtocolException("invalid frame header length")
            }
            val headerBytes = ByteArray(length)
            reader.readFully(headerBytes)
            val header = Json.parseToJsonElement(headerBytes.toString(Charsets.UTF_8)) as? JsonObject
                ?: throw ProtocolException("frame header is not a JSON object")
            val type = header["type"]
            if (type !is kotlinx.serialization.json.JsonPrimitive || type.isString.not()) {
                throw ProtocolException("frame header must contain a string type")
            }
            val payloadValue = header["payload"]
            val payloadLength = when {
                payloadValue == null || payloadValue is kotlinx.serialization.json.JsonNull -> 0
                payloadValue is kotlinx.serialization.json.JsonPrimitive &&
                    !payloadValue.isString -> payloadValue.content.toIntOrNull()
                    ?: throw ProtocolException("invalid frame payload length")
                else -> throw ProtocolException("invalid frame payload length")
            }
            if (payloadLength < 0 || payloadLength > Protocol.MAX_PAYLOAD) {
                throw ProtocolException("invalid frame payload length")
            }
            val payload = ByteArray(payloadLength)
            if (payloadLength > 0) reader.readFully(payload)
            Frame(header, payload)
        } catch (_: EOFException) {
            null
        }
    }

    fun write(header: JsonObject, payload: ByteArray = ByteArray(0)) {
        val body = withPayload(header, payload.size)
        val encoded = body.toString().toByteArray(Charsets.UTF_8)
        if (encoded.size > Protocol.MAX_HEADER) throw ProtocolException("frame header too large")
        if (payload.size > Protocol.MAX_PAYLOAD) throw ProtocolException("frame payload too large")
        writer.writeInt(encoded.size)
        writer.write(encoded)
        if (payload.isNotEmpty()) writer.write(payload)
        writer.flush()
    }

    private fun withPayload(header: JsonObject, size: Int): JsonObject =
        JsonObject(header + ("payload" to kotlinx.serialization.json.JsonPrimitive(size)))

    fun close() {
        runCatching { writer.close() }
        runCatching { reader.close() }
    }
}

class ProtocolException(message: String) : Exception(message)

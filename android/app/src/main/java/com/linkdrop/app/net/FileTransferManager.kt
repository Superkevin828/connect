package com.linkdrop.app.net

import android.content.ContentValues
import android.content.Context
import android.net.Uri
import android.os.Build
import android.os.Environment
import android.provider.MediaStore
import com.linkdrop.app.identity.SettingsStore
import com.linkdrop.app.util.AppState
import com.linkdrop.app.util.LdJson
import com.linkdrop.app.util.Protocol
import com.linkdrop.app.util.TransferItem
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withTimeout
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.contentOrNull
import kotlinx.serialization.json.jsonPrimitive
import kotlinx.serialization.json.longOrNull
import kotlinx.serialization.json.put
import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.util.UUID
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.atomic.AtomicBoolean

private const val MAX_FILE_SIZE = 200L * 1024 * 1024 * 1024

class FileTransferManager(
    context: Context,
    private val settings: SettingsStore,
    private val scope: CoroutineScope,
    private val onEvent: (String, JsonObject) -> Unit,
) {
    private val resolver = context.applicationContext.contentResolver
    private val appContext = context.applicationContext
    private val downloadsDir = Environment.getExternalStoragePublicDirectory(
        Environment.DIRECTORY_DOWNLOADS,
    )
    private val partsDir = File(
        appContext.getExternalFilesDir(null) ?: appContext.filesDir,
        ".parts",
    ).apply { mkdirs() }
    private val incoming = ConcurrentHashMap<String, Incoming>()
    private val outgoing = ConcurrentHashMap<String, Outgoing>()
    private val cancelled = ConcurrentHashMap.newKeySet<String>()
    private val reserved = ConcurrentHashMap.newKeySet<String>()

    init {
        partsDir.listFiles()
            ?.filter { it.name.endsWith(".final") }
            ?.forEach { it.delete() }
    }

    fun handleMessage(
        session: LinkSession,
        type: String,
        header: JsonObject,
        payload: ByteArray,
    ) {
        when (type) {
            "file_start" -> handleStart(session, header)
            "file_resume" -> handleResume(session, header)
            "file_chunk" -> handleChunk(session, header, payload)
            "file_end" -> handleEnd(session, header)
            "file_cancel" -> handleCancel(header)
            "file_result" -> handleResult(session, header)
        }
    }

    fun sendFile(session: LinkSession, uri: Uri, name: String, size: Long, mime: String) {
        if (!session.isOpen) return
        val safe = safeName(name) ?: return
        if (size < 0 || size > MAX_FILE_SIZE) return
        val transferId = reserveTransferId(Protocol.transferId(safe, size))
        scope.launch(Dispatchers.IO) {
            cancelled.remove(transferId)
            try {
                val sha = hashUri(session, transferId, safe, size, uri)
                if (cancelled.remove(transferId)) return@launch
                if (sha.isBlank()) throw IllegalStateException("cannot hash file")
                val resumeSignal = CompletableDeferred<Long>()
                val resultSignal = CompletableDeferred<JsonObject>()
                val state = Outgoing(
                    id = transferId,
                    name = safe,
                    size = size,
                    uri = uri,
                    sha256 = sha,
                    session = session,
                    resume = resumeSignal,
                    result = resultSignal,
                )
                outgoing[transferId] = state
                AppState.upsertTransfer(
                    TransferItem(transferId, safe, size, "send", state = "waiting"),
                )
                session.send(
                    LdJson.header("file_start") {
                        put("transfer_id", transferId)
                        put("name", safe)
                        put("size", size)
                        put("mime", mime.ifBlank { guessMime(safe) })
                        put("sha256", sha)
                    },
                )
                setTransfer(state, "active", bytes = 0)
                val offset = withTimeout(Protocol.PAIR_TIMEOUT_MS * 2) {
                    resumeSignal.await()
                }
                val input = resolver.openInputStream(uri)
                    ?: throw IllegalStateException("cannot open file")
                input.use { stream ->
                    var skipped = 0L
                    while (skipped < offset) {
                        val step = stream.skip(offset - skipped)
                        if (step <= 0) throw IllegalStateException("cannot seek file")
                        skipped += step
                    }
                    var sent = offset
                    var lastProgress = 0L
                    val buffer = ByteArray(Protocol.CHUNK_SIZE)
                    while (sent < size) {
                        if (state.cancelled.get()) throw IllegalStateException("cancelled")
                        val wanted = minOf(buffer.size.toLong(), size - sent).toInt()
                        val read = stream.read(buffer, 0, wanted)
                        if (read <= 0) throw IllegalStateException("file changed while sending")
                        if (state.cancelled.get()) throw IllegalStateException("cancelled")
                        session.send(
                            LdJson.header("file_chunk") {
                                put("transfer_id", transferId)
                                put("offset", sent)
                            },
                            buffer.copyOf(read),
                        )
                        sent += read
                        val now = System.currentTimeMillis()
                        if (now - lastProgress >= 200 || sent >= size) {
                            lastProgress = now
                            setTransfer(state, "active", sent)
                        }
                    }
                }
                if (state.cancelled.get()) throw IllegalStateException("cancelled")
                session.send(
                    LdJson.header("file_end") {
                        put("transfer_id", transferId)
                        put("sha256", sha)
                    },
                )
                setTransfer(state, "finishing", size)
                val result = withTimeout(120_000L) { resultSignal.await() }
                if (result.stringOrNull("ok")?.toBoolean() == true) {
                    val path = state.uri.toString()
                    setTransfer(state, "complete", size, path = path)
                    onEvent(
                        "file_complete",
                        LdJson.header("file") {
                            put("transfer_id", transferId)
                            put("name", safe)
                            put("path", path)
                            put("size", size)
                            put("peer", session.peer.uuid)
                            put("direction", "send")
                        },
                    )
                } else {
                    val error = result.stringOrNull("error") ?: "rejected"
                    setTransfer(state, "failed", size, error = error)
                    onEvent(
                        "file_error",
                        LdJson.header("file") {
                            put("transfer_id", transferId)
                            put("name", safe)
                            put("size", size)
                            put("peer", session.peer.uuid)
                            put("direction", "send")
                            put("error", error)
                        },
                    )
                }
            } catch (exception: Exception) {
                outgoing.remove(transferId)?.let {
                    val error = exception.message ?: "send_failed"
                    it.session.sendAsync(cancelHeader(transferId))
                    setTransfer(it, "failed", error = error)
                    onEvent(
                        "file_error",
                        LdJson.header("file") {
                            put("transfer_id", transferId)
                            put("name", safe)
                            put("size", size)
                            put("peer", session.peer.uuid)
                            put("direction", "send")
                            put("error", error)
                        },
                    )
                }
            } finally {
                outgoing.remove(transferId)
                cancelled.remove(transferId)
                reserved.remove(transferId)
            }
        }
    }

    fun cancel(transferId: String) {
        val incomingState = incoming.remove(transferId)
        if (incomingState != null) {
            incomingState.part.delete()
            incomingState.session.sendAsync(cancelHeader(transferId))
            setTransfer(
                incomingState.item,
                "failed",
                bytes = incomingState.received,
                error = "cancelled",
            )
            return
        }
        val outgoingState = outgoing.remove(transferId)
        if (outgoingState != null) {
            outgoingState.cancelled.set(true)
            outgoingState.session.sendAsync(cancelHeader(transferId))
            outgoingState.resume.cancel()
            outgoingState.result.cancel()
            setTransfer(outgoingState, "failed", outgoingState.size, error = "cancelled")
            return
        }
        val item = AppState.transfers.value.firstOrNull { it.id == transferId }
        if (item != null && item.state !in setOf("complete", "failed")) {
            cancelled.add(transferId)
            AppState.upsertTransfer(item.copy(state = "failed", error = "cancelled"))
        }
    }

    private fun cancelHeader(transferId: String): JsonObject =
        LdJson.header("file_cancel") {
            put("transfer_id", transferId)
            put("reason", "cancelled")
        }

    fun onSessionClosed(sessionId: String) {
        for ((id, state) in outgoing) {
            if (state.session.id == sessionId) {
                outgoing.remove(id)
                state.cancelled.set(true)
                state.resume.completeExceptionally(IllegalStateException("connection_lost"))
                state.result.completeExceptionally(
                    IllegalStateException("connection_lost"),
                )
                setTransfer(state, "failed", error = "connection_lost")
            }
        }
        for ((id, state) in incoming) {
            if (state.session.id == sessionId) {
                incoming.remove(id)
                setTransfer(state.item, "failed", error = "connection_lost")
            }
        }
    }

    fun cancelAll() {
        incoming.values.forEach { it.part.delete() }
        incoming.clear()
        outgoing.values.forEach { it.cancelled.set(true) }
        outgoing.clear()
        cancelled.clear()
    }

    private suspend fun hashUri(
        session: LinkSession,
        transferId: String,
        name: String,
        size: Long,
        uri: Uri,
    ): String {
        val input = resolver.openInputStream(uri) ?: return ""
        return input.use { stream ->
            val digest = java.security.MessageDigest.getInstance("SHA-256")
            val buffer = ByteArray(Protocol.CHUNK_SIZE)
            var total = 0L
            var lastProgress = 0L
            while (true) {
                currentCoroutineContext().ensureActive()
                if (cancelled.contains(transferId)) throw IllegalStateException("cancelled")
                val read = stream.read(buffer)
                if (read < 0) break
                digest.update(buffer, 0, read)
                total += read
                val now = System.currentTimeMillis()
                if (now - lastProgress >= 300) {
                    lastProgress = now
                    AppState.upsertTransfer(
                        TransferItem(
                            transferId,
                            name,
                            size,
                            "send",
                            bytes = total,
                            state = "hashing",
                        ),
                    )
                }
            }
            if (total != size) throw IllegalStateException("file size changed")
            Protocol.hex(digest.digest())
        }
    }

    private fun handleStart(session: LinkSession, header: JsonObject) {
        val name = safeName(header.str("name"))
        val size = header.long("size")
        val provided = header.str("transfer_id")
        val transferId = provided.ifBlank {
            if (name != null && size >= 0) Protocol.transferId(name, size) else ""
        }
        if (name == null || size < 0 || size > MAX_FILE_SIZE || !validTransferId(transferId)) {
            session.sendAsync(
                LdJson.header("file_result") {
                    put("transfer_id", transferId)
                    put("ok", false)
                    put("error", "invalid_file")
                },
            )
            return
        }
        incoming[transferId]?.let { active ->
            session.sendAsync(
                LdJson.header("file_resume") {
                    put("transfer_id", transferId)
                    put("offset", active.received)
                },
            )
            return
        }
        val part = File(partsDir, "$transferId.part")
        if (size == 0L) {
            part.delete()
            runCatching { part.createNewFile() }
        }
        val existing = if (part.exists()) part.length() else 0L
        val offset = if (existing in 0..size) existing else 0L
        if (offset != existing) part.delete()
        val item = TransferItem(transferId, name, size, "receive", bytes = offset)
        val state = Incoming(
            id = transferId,
            name = name,
            size = size,
            part = part,
            received = offset,
            mime = header.str("mime"),
            session = session,
            senderUuid = session.peer.uuid,
            item = item,
        )
        incoming[transferId] = state
        AppState.upsertTransfer(item)
        session.sendAsync(
            LdJson.header("file_resume") {
                put("transfer_id", transferId)
                put("offset", offset)
            },
        )
        onEvent(
            "file_start",
            LdJson.header("file") {
                put("transfer_id", transferId)
                put("name", name)
                put("size", size)
                put("offset", offset)
                put("peer", session.peer.uuid)
                put("direction", "receive")
            },
        )
    }

    private fun handleResume(session: LinkSession, header: JsonObject) {
        val id = header.str("transfer_id")
        val state = outgoing[id] ?: return
        val offset = header.long("offset")
        if (offset < 0 || offset > state.size) {
            state.resume.completeExceptionally(IllegalStateException("invalid resume offset"))
            return
        }
        state.resume.complete(offset)
    }

    private fun handleChunk(session: LinkSession, header: JsonObject, payload: ByteArray) {
        val id = header.str("transfer_id")
        val state = incoming[id] ?: return
        val offset = header.long("offset")
        if (offset < 0 || offset != state.received ||
            payload.size.toLong() > state.size - state.received
        ) {
            incoming.remove(id)
            state.part.delete()
            setTransfer(state.item, "failed", error = "offset_mismatch")
            session.sendAsync(
                LdJson.header("file_cancel") {
                    put("transfer_id", id)
                    put("reason", "offset_mismatch")
                },
            )
            return
        }
        try {
            FileOutputStream(state.part, true).use { it.write(payload) }
        } catch (exception: Exception) {
            incoming.remove(id)
            state.part.delete()
            setTransfer(state.item, "failed", error = "write_failed")
            session.sendAsync(
                LdJson.header("file_cancel") {
                    put("transfer_id", id)
                    put("reason", "write_failed")
                },
            )
            return
        }
        state.received += payload.size
        val now = System.currentTimeMillis()
        if (now - state.lastProgress >= 200 || state.received >= state.size) {
            state.lastProgress = now
            setTransfer(state.item, "active", state.received)
        }
    }

    private fun handleEnd(session: LinkSession, header: JsonObject) {
        val id = header.str("transfer_id")
        val state = incoming.remove(id) ?: return
        val expected = header.str("sha256")
        val source = runCatching {
            val finalPart = File(state.part.parentFile, state.part.name + ".final")
            finalPart.delete()
            if (state.part.renameTo(finalPart)) finalPart else state.part
        }.getOrDefault(state.part)
        scope.launch(Dispatchers.IO) {
            var actual = ""
            try {
                FileInputStream(source).use { input ->
                    val digest = java.security.MessageDigest.getInstance("SHA-256")
                    val buffer = ByteArray(Protocol.CHUNK_SIZE)
                    while (true) {
                        if (cancelled.contains(id)) throw IllegalStateException("cancelled")
                        val read = input.read(buffer)
                        if (read < 0) break
                        digest.update(buffer, 0, read)
                    }
                    actual = Protocol.hex(digest.digest())
                }
            } catch (_: Exception) {
            }
            coroutineContext.ensureActive()
            if (cancelled.remove(id)) {
                source.delete()
                setTransfer(state.item, "failed", error = "cancelled")
                session.sendAsync(
                    LdJson.header("file_result") {
                        put("transfer_id", id)
                        put("ok", false)
                        put("error", "cancelled")
                    },
                )
                return@launch
            }
            if (state.received != state.size || actual.isBlank() ||
                (expected.isNotBlank() && expected != actual)
            ) {
                source.delete()
                val error = if (expected.isNotBlank() && actual != expected) {
                    "hash_mismatch"
                } else {
                    "size_mismatch"
                }
                setTransfer(state.item, "failed", error = error)
                session.sendAsync(
                    LdJson.header("file_result") {
                        put("transfer_id", id)
                        put("ok", false)
                        put("error", error)
                    },
                )
                return@launch
            }
            if (cancelled.contains(id)) {
                source.delete()
                setTransfer(state.item, "failed", error = "cancelled")
                return@launch
            }
            val published = runCatching { publishPart(source, state.name, state.mime) }.getOrNull()
            if (published == null) {
                source.delete()
                setTransfer(state.item, "failed", error = "publish_failed")
                session.sendAsync(
                    LdJson.header("file_result") {
                        put("transfer_id", id)
                        put("ok", false)
                        put("error", "publish_failed")
                    },
                )
                return@launch
            }
            val path = published.toString()
            setTransfer(state.item, "complete", state.size, path = path)
            session.sendAsync(
                LdJson.header("file_result") {
                    put("transfer_id", id)
                    put("ok", true)
                    put("path", path)
                },
            )
            onEvent(
                "file_complete",
                LdJson.header("file") {
                    put("transfer_id", id)
                    put("name", state.name)
                    put("path", path)
                    put("size", state.size)
                    put("peer", state.senderUuid)
                    put("direction", "receive")
                },
            )
        }
    }

    private fun handleCancel(header: JsonObject) {
        val id = header.str("transfer_id")
        incoming.remove(id)?.let {
            it.part.delete()
            setTransfer(it.item, "failed", error = "cancelled_by_peer")
        }
        outgoing.remove(id)?.let {
            it.cancelled.set(true)
            it.resume.completeExceptionally(IllegalStateException("cancelled_by_peer"))
            it.result.completeExceptionally(IllegalStateException("cancelled_by_peer"))
            setTransfer(it, "failed", error = "cancelled_by_peer")
        }
    }

    private fun handleResult(session: LinkSession, header: JsonObject) {
        val id = header.str("transfer_id")
        outgoing[id]?.result?.complete(header)
    }

    private fun publishPart(part: File, name: String, mime: String): Uri? {
        val effectiveMime = mime.ifBlank { guessMime(name) }
        val relative = settings.downloadsFolder.trim().trim('/').ifBlank { "Download/LinkDrop" }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            val values = ContentValues().apply {
                put(MediaStore.Downloads.DISPLAY_NAME, name)
                put(MediaStore.Downloads.MIME_TYPE, effectiveMime)
                put(MediaStore.Downloads.RELATIVE_PATH, "$relative/")
                put(MediaStore.Downloads.IS_PENDING, 1)
            }
            val uri = resolver.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, values)
                ?: return null
            return try {
                resolver.openOutputStream(uri)?.use { output ->
                    part.inputStream().use { input -> input.copyTo(output) }
                } ?: throw IllegalStateException("cannot open destination")
                resolver.update(
                    uri,
                    ContentValues().apply { put(MediaStore.Downloads.IS_PENDING, 0) },
                    null,
                    null,
                )
                part.delete()
                uri
            } catch (_: Exception) {
                runCatching { resolver.delete(uri, null, null) }
                null
            }
        }
        return try {
            val folder = File(downloadsDir, relative.removePrefix("Download/").ifBlank { "LinkDrop" })
            folder.mkdirs()
            val destination = uniqueFile(folder, name)
            part.inputStream().use { input ->
                FileOutputStream(destination).use { output -> input.copyTo(output) }
            }
            part.delete()
            Uri.fromFile(destination)
        } catch (_: Exception) {
            val fallback = File(appContext.getExternalFilesDir(Environment.DIRECTORY_DOWNLOADS), name)
            try {
                fallback.parentFile?.mkdirs()
                val destination = uniqueFile(fallback.parentFile ?: appContext.cacheDir, name)
                part.inputStream().use { input ->
                    FileOutputStream(destination).use { output -> input.copyTo(output) }
                }
                part.delete()
                Uri.fromFile(destination)
            } catch (_: Exception) {
                null
            }
        }
    }

    private fun uniqueFile(folder: File, name: String): File {
        val first = File(folder, name)
        if (!first.exists()) return first
        val dot = name.lastIndexOf('.')
        val stem = if (dot > 0) name.substring(0, dot) else name
        val suffix = if (dot > 0) name.substring(dot) else ""
        for (index in 1 until 1000) {
            val candidate = File(folder, "$stem ($index)$suffix")
            if (!candidate.exists()) return candidate
        }
        return File(folder, "$stem-${UUID.randomUUID().toString().take(8)}$suffix")
    }

    private fun setTransfer(
        state: Outgoing,
        status: String,
        bytes: Long = state.size,
        path: String? = null,
        error: String? = null,
    ) {
        AppState.upsertTransfer(
            TransferItem(
                state.id,
                state.name,
                state.size,
                "send",
                bytes = bytes,
                state = status,
                path = path,
                error = error,
            ),
        )
    }

    private fun setTransfer(
        item: TransferItem,
        status: String,
        bytes: Long = item.bytes,
        path: String? = item.path,
        error: String? = null,
    ) {
        AppState.upsertTransfer(item.copy(bytes = bytes, state = status, path = path, error = error))
    }

    private fun reserveTransferId(base: String): String {
        var candidate = base
        while (!reserved.add(candidate)) {
            candidate = "$base-${UUID.randomUUID().toString().take(6)}"
        }
        return candidate
    }

    private fun safeName(requested: String): String? {
        val normalized = requested.replace('\\', '/')
        val base = normalized.substringAfterLast('/').trim()
        if (base.isEmpty() || base == "." || base == ".." || base.length > 255) return null
        return base
    }

    private fun validTransferId(value: String): Boolean =
        value.isNotEmpty() && value.length <= 80 && value.all {
            it.isLetterOrDigit() || it == '-' || it == '_'
        }

    private fun guessMime(name: String): String {
        val extension = name.substringAfterLast('.', "").lowercase()
        return android.webkit.MimeTypeMap.getSingleton().getMimeTypeFromExtension(extension)
            ?: "application/octet-stream"
    }

    private fun JsonObject.str(key: String): String =
        stringOrNull(key).orEmpty()

    private fun JsonObject.stringOrNull(key: String): String? =
        (this[key] as? kotlinx.serialization.json.JsonPrimitive)?.contentOrNull

    private fun JsonObject.long(key: String): Long =
        (this[key] as? kotlinx.serialization.json.JsonPrimitive)?.longOrNull ?: -1L

    private data class Outgoing(
        val id: String,
        val name: String,
        val size: Long,
        val uri: Uri,
        val sha256: String,
        val session: LinkSession,
        val resume: CompletableDeferred<Long>,
        val result: CompletableDeferred<JsonObject>,
        val cancelled: AtomicBoolean = AtomicBoolean(false),
    )

    private data class Incoming(
        val id: String,
        val name: String,
        val size: Long,
        val part: File,
        var received: Long,
        val mime: String,
        val session: LinkSession,
        val senderUuid: String,
        val item: TransferItem,
        var lastProgress: Long = 0,
    )
}

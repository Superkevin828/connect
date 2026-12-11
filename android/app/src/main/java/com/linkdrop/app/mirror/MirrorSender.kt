package com.linkdrop.app.mirror

import android.content.Context
import android.hardware.display.DisplayManager
import android.hardware.display.VirtualDisplay
import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioPlaybackCaptureConfiguration
import android.media.AudioRecord
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaFormat
import android.media.projection.MediaProjection
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import com.linkdrop.app.net.LinkSession
import com.linkdrop.app.util.LdJson
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.serialization.json.put
import java.util.ArrayDeque
import java.util.concurrent.atomic.AtomicBoolean
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt

data class MirrorConfig(
    val width: Int,
    val height: Int,
    val bitrate: Int,
    val audio: Boolean,
)

class MirrorSender(
    context: Context,
    private val session: LinkSession,
    private val sessionId: String,
    private val projection: MediaProjection,
    private val config: MirrorConfig,
    private val onStopped: (String) -> Unit,
    private val onError: (String) -> Unit,
) {
    private data class Packet(
        val data: ByteArray,
        val ptsMs: Long,
        val keyframe: Boolean = false,
    )

    private val appContext = context.applicationContext
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    private val lock = Any()
    private val videoQueue = ArrayDeque<Packet>()
    private val audioQueue = ArrayDeque<Packet>()
    private val running = AtomicBoolean(true)
    private val keyframeRequested = AtomicBoolean(true)

    @Volatile private var videoCodec: MediaCodec? = null
    @Volatile private var audioCodec: MediaCodec? = null
    @Volatile private var audioRecord: AudioRecord? = null
    @Volatile private var virtualDisplay: VirtualDisplay? = null
    @Volatile private var codecConfig: ByteArray? = null
    private var videoJob: Job? = null
    private var audioJob: Job? = null
    private var senderJob: Job? = null

    private val projectionCallback = object : MediaProjection.Callback() {
        override fun onStop() {
            stop("projection_stopped")
        }
    }

    fun start() {
        try {
            projection.registerCallback(projectionCallback, Handler(Looper.getMainLooper()))
            startVideo()
            if (config.audio && Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                runCatching { startAudio() }.onFailure {
                    android.util.Log.w("LinkDropMirror", "audio capture failed: ${it.message}")
                }
            }
            senderJob = scope.launch(Dispatchers.IO) { sendLoop() }
        } catch (exception: Exception) {
            onError(exception.message ?: "cannot start mirror capture")
            stop("start_failed")
        }
    }

    fun requestKeyframe() {
        keyframeRequested.set(true)
        val codec = videoCodec ?: return
        runCatching {
            codec.setParameters(
                Bundle().apply {
                    putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0)
                },
            )
        }
    }

    fun stop(reason: String) {
        if (!running.compareAndSet(true, false)) return
        synchronized(lock) {
            videoQueue.clear()
            audioQueue.clear()
        }
        videoJob?.cancel()
        audioJob?.cancel()
        senderJob?.cancel()
        runCatching { virtualDisplay?.release() }
        virtualDisplay = null
        runCatching { videoCodec?.stop() }
        runCatching { videoCodec?.release() }
        videoCodec = null
        runCatching { audioRecord?.stop() }
        runCatching { audioRecord?.release() }
        audioRecord = null
        runCatching { audioCodec?.stop() }
        runCatching { audioCodec?.release() }
        audioCodec = null
        runCatching { projection.unregisterCallback(projectionCallback) }
        runCatching { projection.stop() }
        scope.cancel()
        onStopped(reason)
    }

    private fun startVideo() {
        val codec = MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_VIDEO_AVC)
        val format = MediaFormat.createVideoFormat(
            MediaFormat.MIMETYPE_VIDEO_AVC,
            config.width,
            config.height,
        ).apply {
            setInteger(
                MediaFormat.KEY_COLOR_FORMAT,
                MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface,
            )
            setInteger(MediaFormat.KEY_BIT_RATE, config.bitrate)
            setInteger(MediaFormat.KEY_FRAME_RATE, VIDEO_FPS)
            setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 1)
            setInteger(MediaFormat.KEY_PROFILE, MediaCodecInfo.CodecProfileLevel.AVCProfileBaseline)
            setInteger(MediaFormat.KEY_LEVEL, MediaCodecInfo.CodecProfileLevel.AVCLevel31)
        }
        codec.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
        val surface = codec.createInputSurface()
        codec.start()
        videoCodec = codec
        virtualDisplay = projection.createVirtualDisplay(
            "LinkDropMirror",
            config.width,
            config.height,
            appContext.resources.displayMetrics.densityDpi,
            DisplayManager.VIRTUAL_DISPLAY_FLAG_AUTO_MIRROR,
            surface,
            null,
            null,
        )
        videoJob = scope.launch(Dispatchers.Default) { videoLoop(codec) }
    }

    private fun startAudio() {
        var createdRecord: AudioRecord? = null
        var createdCodec: MediaCodec? = null
        try {
            val capture = AudioPlaybackCaptureConfiguration.Builder(projection)
                .addMatchingUsage(AudioAttributes.USAGE_MEDIA)
                .addMatchingUsage(AudioAttributes.USAGE_GAME)
                .addMatchingUsage(AudioAttributes.USAGE_UNKNOWN)
                .build()
            val format = AudioFormat.Builder()
                .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                .setSampleRate(AUDIO_SAMPLE_RATE)
                .setChannelMask(AudioFormat.CHANNEL_IN_STEREO)
                .build()
            val minimum = AudioRecord.getMinBufferSize(
                AUDIO_SAMPLE_RATE,
                AudioFormat.CHANNEL_IN_STEREO,
                AudioFormat.ENCODING_PCM_16BIT,
            )
            val record = AudioRecord.Builder()
                .setAudioPlaybackCaptureConfig(capture)
                .setAudioFormat(format)
                .setBufferSizeInBytes(max(minimum, AUDIO_SAMPLE_RATE * 2 * 2 / 5))
                .build()
            createdRecord = record
            if (record.state != AudioRecord.STATE_INITIALIZED)
                throw IllegalStateException("AudioRecord unavailable")

            val codec = MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_AUDIO_AAC)
            createdCodec = codec
            val audioFormat = MediaFormat.createAudioFormat(
                MediaFormat.MIMETYPE_AUDIO_AAC,
                AUDIO_SAMPLE_RATE,
                AUDIO_CHANNELS,
            ).apply {
                setInteger(
                    MediaFormat.KEY_AAC_PROFILE,
                    MediaCodecInfo.CodecProfileLevel.AACObjectLC,
                )
                setInteger(MediaFormat.KEY_BIT_RATE, AUDIO_BITRATE)
                setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, 16384)
            }
            codec.configure(audioFormat, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
            codec.start()
            record.startRecording()
            audioRecord = record
            audioCodec = codec
            createdRecord = null
            createdCodec = null
            audioJob = scope.launch(Dispatchers.Default) { audioLoop(record, codec) }
        } finally {
            createdRecord?.let {
                runCatching { it.stop() }
                runCatching { it.release() }
            }
            createdCodec?.let {
                runCatching { it.stop() }
                runCatching { it.release() }
            }
        }
    }

    private suspend fun sendLoop() {
        try {
            while (scope.isActive && running.get()) {
                val video = synchronized(lock) { videoQueue.pollFirst() }
                val audio = synchronized(lock) { audioQueue.pollFirst() }
                if (video != null) {
                    session.send(
                        LdJson.header("mirror_video") {
                            put("session_id", sessionId)
                            put("pts_ms", video.ptsMs)
                            put("codec", "h264")
                            put("keyframe", video.keyframe)
                        },
                        video.data,
                    )
                }
                if (audio != null) {
                    session.send(
                        LdJson.header("mirror_audio") {
                            put("session_id", sessionId)
                            put("pts_ms", audio.ptsMs)
                            put("codec", "aac")
                            put("sample_rate", AUDIO_SAMPLE_RATE)
                            put("channels", AUDIO_CHANNELS)
                        },
                        audio.data,
                    )
                }
                if (video == null && audio == null) delay(2)
            }
        } catch (exception: Exception) {
            if (running.get()) stop("connection_lost")
        }
    }

    private suspend fun videoLoop(codec: MediaCodec) {
        val info = MediaCodec.BufferInfo()
        try {
            while (scope.isActive && running.get()) {
                val index = codec.dequeueOutputBuffer(info, 10_000)
                when {
                    index == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED -> {
                        codecConfig = readCodecConfig(codec.outputFormat)
                    }
                    index >= 0 -> {
                        if (info.size > 0) {
                            val buffer = codec.getOutputBuffer(index)
                            if (buffer != null) {
                                buffer.position(info.offset)
                                buffer.limit(info.offset + info.size)
                                var data = ByteArray(info.size)
                                buffer.get(data)
                                val keyframe =
                                    (info.flags and MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0
                                if (keyframe) {
                                    keyframeRequested.set(false)
                                    codecConfig?.let { configBytes -> data = configBytes + data }
                                }
                                enqueueVideo(
                                    Packet(
                                        data = data,
                                        ptsMs = info.presentationTimeUs / 1000,
                                        keyframe = keyframe,
                                    ),
                                )
                            }
                        }
                        codec.releaseOutputBuffer(index, false)
                    }
                }
            }
        } catch (exception: Exception) {
            if (running.get()) {
                onError(exception.message ?: "video encoder failed")
                stop("video_error")
            }
        }
    }

    private suspend fun audioLoop(record: AudioRecord, codec: MediaCodec) {
        val info = MediaCodec.BufferInfo()
        val pcm = ByteArray(4096)
        try {
            while (scope.isActive && running.get()) {
                val read = record.read(pcm, 0, pcm.size, AudioRecord.READ_BLOCKING)
                if (read > 0) {
                    val inputIndex = codec.dequeueInputBuffer(10_000)
                    if (inputIndex >= 0) {
                        val input = codec.getInputBuffer(inputIndex)
                        if (input != null) {
                            input.clear()
                            input.put(pcm, 0, read)
                            codec.queueInputBuffer(
                                inputIndex,
                                0,
                                read,
                                System.nanoTime() / 1000,
                                0,
                            )
                        } else {
                            codec.queueInputBuffer(inputIndex, 0, 0, 0, 0)
                        }
                    }
                }
                while (true) {
                    val index = codec.dequeueOutputBuffer(info, 0)
                    if (index < 0) break
                    if (info.size > 0) {
                        val buffer = codec.getOutputBuffer(index)
                        if (buffer != null) {
                            buffer.position(info.offset)
                            buffer.limit(info.offset + info.size)
                            val raw = ByteArray(info.size)
                            buffer.get(raw)
                            enqueueAudio(
                                Packet(
                                    data = withAdts(raw),
                                    ptsMs = info.presentationTimeUs / 1000,
                                ),
                            )
                        }
                    }
                    codec.releaseOutputBuffer(index, false)
                }
            }
        } catch (exception: Exception) {
            android.util.Log.w("LinkDropMirror", "audio encoder stopped: ${exception.message}")
        }
    }

    private fun enqueueVideo(packet: Packet) {
        var dropped = 0
        synchronized(lock) {
            while (videoQueue.size >= VIDEO_QUEUE_LIMIT) {
                videoQueue.pollFirst()
                dropped++
            }
            videoQueue.addLast(packet)
        }
        if (dropped > 0)
            requestKeyframe()
    }

    private fun enqueueAudio(packet: Packet) {
        synchronized(lock) {
            while (audioQueue.size >= AUDIO_QUEUE_LIMIT) audioQueue.pollFirst()
            audioQueue.addLast(packet)
        }
    }

    private fun readCodecConfig(format: MediaFormat): ByteArray? {
        val parts = mutableListOf<ByteArray>()
        for (name in listOf("csd-0", "csd-1", "csd-2")) {
            val buffer = runCatching { format.getByteBuffer(name) }.getOrNull() ?: continue
            buffer.rewind()
            val bytes = ByteArray(buffer.remaining())
            buffer.get(bytes)
            if (bytes.isNotEmpty()) parts.add(bytes)
        }
        return if (parts.isEmpty()) null else parts.reduce { all, part -> all + part }
    }

    private fun withAdts(raw: ByteArray): ByteArray {
        val frame = ByteArray(7 + raw.size)
        val length = frame.size
        frame[0] = 0xff.toByte()
        frame[1] = 0xf1.toByte()
        frame[2] = ((1 shl 6) or (AUDIO_RATE_INDEX shl 2) or
            ((AUDIO_CHANNELS shr 2) and 0x01)).toByte()
        frame[3] = (((AUDIO_CHANNELS and 0x03) shl 6) or ((length shr 11) and 0x03)).toByte()
        frame[4] = ((length shr 3) and 0xff).toByte()
        frame[5] = (((length and 0x07) shl 5) or 0x1f).toByte()
        frame[6] = 0xfc.toByte()
        raw.copyInto(frame, 7)
        return frame
    }

    companion object {
        private const val VIDEO_FPS = 30
        private const val VIDEO_BITRATE = 3_500_000
        private const val AUDIO_SAMPLE_RATE = 48_000
        private const val AUDIO_CHANNELS = 2
        private const val AUDIO_BITRATE = 128_000
        private const val AUDIO_RATE_INDEX = 3
        private const val VIDEO_QUEUE_LIMIT = 4
        private const val AUDIO_QUEUE_LIMIT = 16

        fun config(context: Context, includeAudio: Boolean): MirrorConfig {
            val metrics = context.resources.displayMetrics
            var width = max(2, metrics.widthPixels)
            var height = max(2, metrics.heightPixels)
            val scale = min(1.0, 1280.0 / max(width, height).toDouble())
            width = ((width * scale).roundToInt() / 2 * 2).coerceAtLeast(2)
            height = ((height * scale).roundToInt() / 2 * 2).coerceAtLeast(2)
            return MirrorConfig(
                width = width,
                height = height,
                bitrate = VIDEO_BITRATE,
                audio = includeAudio && Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q,
            )
        }
    }
}

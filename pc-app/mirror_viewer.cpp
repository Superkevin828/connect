#include "mirror_viewer.h"

#include <QAudioFormat>
#include <QAudioSink>
#include <QCheckBox>
#include <QCloseEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QMediaDevices>
#include <QPixmap>
#include <QPushButton>
#include <QThread>
#include <QVBoxLayout>

#include <cstring>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/imgutils.h>
#include <libavutil/samplefmt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

namespace {

QString avError(int code)
{
    char text[256] = {};
    av_strerror(code, text, sizeof(text));
    return QString::fromUtf8(text);
}

bool stripAdts(QByteArray *data, int *objectType)
{
    if (data->size() < 7)
        return false;
    const auto *raw = reinterpret_cast<const unsigned char *>(data->constData());
    if (raw[0] != 0xff || (raw[1] & 0xf6) != 0xf0)
        return false;
    const int profile = (raw[2] >> 6) & 0x3;
    const int headerSize = (raw[1] & 1) ? 7 : 9;
    if (data->size() <= headerSize)
        return false;
    *objectType = profile + 1;
    data->remove(0, headerSize);
    return true;
}

void setAacExtradata(AVCodecContext *context, int objectType, int sampleRate,
                     int channels)
{
    static const int rates[] = {96000, 88200, 64000, 48000, 44100, 32000,
                                24000, 22050, 16000, 12000, 11025, 8000,
                                7350};
    int frequencyIndex = 15;
    for (int i = 0; i < static_cast<int>(sizeof(rates) / sizeof(rates[0])); ++i) {
        if (rates[i] == sampleRate) {
            frequencyIndex = i;
            break;
        }
    }
    unsigned char asc[2] = {
        static_cast<unsigned char>(((objectType & 0x1f) << 3)
                                   | ((frequencyIndex >> 1) & 0x07)),
        static_cast<unsigned char>(((frequencyIndex & 0x01) << 7)
                                   | ((channels & 0x0f) << 3)),
    };
    context->extradata = static_cast<uint8_t *>(
        av_mallocz(sizeof(asc) + AV_INPUT_BUFFER_PADDING_SIZE));
    if (!context->extradata)
        return;
    std::memcpy(context->extradata, asc, sizeof(asc));
    context->extradata_size = sizeof(asc);
}

} // namespace

struct MirrorDecoder::Private {
    AVCodecContext *video = nullptr;
    AVCodecContext *audio = nullptr;
    AVPacket *packet = nullptr;
    AVFrame *frame = nullptr;
    SwsContext *sws = nullptr;
    int swsWidth = 0;
    int swsHeight = 0;
    int swsFormat = -1;
    SwrContext *swr = nullptr;
    AVChannelLayout swrInput{};
    int swrRate = 0;
    AVSampleFormat swrFormat = AV_SAMPLE_FMT_NONE;
    bool waitingKeyframe = true;
    bool failed = false;
};

MirrorDecoder::MirrorDecoder(QObject *parent)
    : QObject(parent)
    , d_(std::make_unique<Private>())
{
    av_channel_layout_default(&d_->swrInput, 0);
}

MirrorDecoder::~MirrorDecoder()
{
    if (d_->swr)
        swr_free(&d_->swr);
    if (d_->sws)
        sws_freeContext(d_->sws);
    if (d_->video)
        avcodec_free_context(&d_->video);
    if (d_->audio)
        avcodec_free_context(&d_->audio);
    if (d_->packet)
        av_packet_free(&d_->packet);
    if (d_->frame)
        av_frame_free(&d_->frame);
    av_channel_layout_uninit(&d_->swrInput);
}

void MirrorDecoder::reset()
{
    if (d_->video)
        avcodec_flush_buffers(d_->video);
    if (d_->audio)
        avcodec_flush_buffers(d_->audio);
    if (d_->packet)
        av_packet_unref(d_->packet);
    if (d_->frame)
        av_frame_unref(d_->frame);
    d_->waitingKeyframe = true;
}

void MirrorDecoder::decodeVideo(const QByteArray &data, qint64 ptsMs, bool keyframe)
{
    if (data.isEmpty() || d_->failed)
        return;
    if (!d_->video) {
        const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
        if (!codec) {
            d_->failed = true;
            emit decoderError(QStringLiteral("H.264 decoder unavailable"));
            return;
        }
        d_->video = avcodec_alloc_context3(codec);
        if (!d_->video) {
            d_->failed = true;
            emit decoderError(QStringLiteral("Cannot allocate H.264 decoder"));
            return;
        }
        d_->video->thread_count = 1;
        d_->video->flags |= AV_CODEC_FLAG_LOW_DELAY;
        d_->video->flags2 |= AV_CODEC_FLAG2_FAST;
        int result = avcodec_open2(d_->video, codec, nullptr);
        if (result < 0) {
            d_->failed = true;
            emit decoderError(QStringLiteral("Cannot open H.264 decoder: ")
                              + avError(result));
            return;
        }
        d_->packet = av_packet_alloc();
        d_->frame = av_frame_alloc();
    }
    if (d_->waitingKeyframe) {
        if (!keyframe)
            return;
        d_->waitingKeyframe = false;
    }
    if (av_new_packet(d_->packet, data.size()) < 0)
        return;
    std::memcpy(d_->packet->data, data.constData(), data.size());
    d_->packet->pts = ptsMs;
    d_->packet->dts = ptsMs;
    int result = avcodec_send_packet(d_->video, d_->packet);
    av_packet_unref(d_->packet);
    if (result < 0) {
        d_->waitingKeyframe = true;
        return;
    }

    while (true) {
        result = avcodec_receive_frame(d_->video, d_->frame);
        if (result == AVERROR(EAGAIN) || result == AVERROR_EOF)
            break;
        if (result < 0) {
            d_->waitingKeyframe = true;
            break;
        }
        const int width = d_->frame->width;
        const int height = d_->frame->height;
        if (width <= 0 || height <= 0) {
            av_frame_unref(d_->frame);
            continue;
        }
        if (!d_->sws || d_->swsWidth != width || d_->swsHeight != height
            || d_->swsFormat != d_->frame->format) {
            if (d_->sws)
                sws_freeContext(d_->sws);
            d_->sws = sws_getContext(width, height,
                                     static_cast<AVPixelFormat>(d_->frame->format),
                                     width, height, AV_PIX_FMT_RGBA,
                                     SWS_BILINEAR, nullptr, nullptr, nullptr);
            d_->swsWidth = width;
            d_->swsHeight = height;
            d_->swsFormat = d_->frame->format;
        }
        if (!d_->sws) {
            av_frame_unref(d_->frame);
            continue;
        }
        QImage image(width, height, QImage::Format_RGBA8888);
        uint8_t *destination[4] = {image.bits(), nullptr, nullptr, nullptr};
        int strides[4] = {static_cast<int>(image.bytesPerLine()), 0, 0, 0};
        sws_scale(d_->sws, d_->frame->data, d_->frame->linesize, 0, height,
                  destination, strides);
        qint64 framePts = ptsMs;
        if (d_->frame->best_effort_timestamp != AV_NOPTS_VALUE)
            framePts = d_->frame->best_effort_timestamp;
        emit imageReady(image, framePts);
        av_frame_unref(d_->frame);
    }
}

void MirrorDecoder::decodeAudio(const QByteArray &data, qint64 ptsMs,
                                int sampleRate, int channels)
{
    if (data.isEmpty() || d_->failed)
        return;
    QByteArray packetData = data;
    int objectType = 2;
    const bool adts = stripAdts(&packetData, &objectType);
    if (packetData.isEmpty())
        return;
    if (!d_->audio) {
        const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_AAC);
        if (!codec) {
            emit decoderError(QStringLiteral("AAC decoder unavailable"));
            return;
        }
        d_->audio = avcodec_alloc_context3(codec);
        if (!d_->audio) {
            emit decoderError(QStringLiteral("Cannot allocate AAC decoder"));
            return;
        }
        d_->audio->thread_count = 1;
        d_->audio->sample_rate = sampleRate;
        av_channel_layout_default(&d_->audio->ch_layout, channels);
        if (adts)
            setAacExtradata(d_->audio, objectType, sampleRate, channels);
        int result = avcodec_open2(d_->audio, codec, nullptr);
        if (result < 0) {
            emit decoderError(QStringLiteral("Cannot open AAC decoder: ")
                              + avError(result));
            return;
        }
        if (!d_->packet)
            d_->packet = av_packet_alloc();
        if (!d_->frame)
            d_->frame = av_frame_alloc();
    }
    if (av_new_packet(d_->packet, packetData.size()) < 0)
        return;
    std::memcpy(d_->packet->data, packetData.constData(), packetData.size());
    d_->packet->pts = ptsMs;
    d_->packet->dts = ptsMs;
    int result = avcodec_send_packet(d_->audio, d_->packet);
    av_packet_unref(d_->packet);
    if (result < 0)
        return;

    while (true) {
        result = avcodec_receive_frame(d_->audio, d_->frame);
        if (result == AVERROR(EAGAIN) || result == AVERROR_EOF)
            break;
        if (result < 0)
            break;
        const int frameRate = d_->frame->sample_rate > 0
            ? d_->frame->sample_rate
            : sampleRate;
        const AVChannelLayout inputLayout = d_->frame->ch_layout;
        const bool needsSwr = !d_->swr || d_->swrRate != frameRate
            || d_->swrFormat != d_->frame->format
            || av_channel_layout_compare(&d_->swrInput, &inputLayout) != 0;
        if (needsSwr) {
            if (d_->swr)
                swr_free(&d_->swr);
            av_channel_layout_uninit(&d_->swrInput);
            av_channel_layout_copy(&d_->swrInput, &inputLayout);
            AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
            result = swr_alloc_set_opts2(&d_->swr, &stereo,
                                         AV_SAMPLE_FMT_S16, 48000,
                                         &inputLayout,
                                         static_cast<AVSampleFormat>(d_->frame->format),
                                         frameRate, 0, nullptr);
            if (result < 0 || !d_->swr
                || swr_init(d_->swr) < 0) {
                if (d_->swr)
                    swr_free(&d_->swr);
                av_frame_unref(d_->frame);
                break;
            }
            d_->swrRate = frameRate;
            d_->swrFormat = static_cast<AVSampleFormat>(d_->frame->format);
        }
        const int outputSamples = av_rescale_rnd(
            swr_get_delay(d_->swr, frameRate) + d_->frame->nb_samples,
            48000, frameRate, AV_ROUND_UP);
        QByteArray pcm(outputSamples * 2 * static_cast<int>(sizeof(qint16)),
                       Qt::Uninitialized);
        uint8_t *output[1] = {
            reinterpret_cast<uint8_t *>(pcm.data())};
        const int converted = swr_convert(
            d_->swr, output, outputSamples,
            const_cast<const uint8_t **>(d_->frame->extended_data),
            d_->frame->nb_samples);
        if (converted > 0) {
            pcm.resize(converted * 2 * static_cast<int>(sizeof(qint16)));
            emit audioReady(pcm, ptsMs, 48000, 2);
        }
        av_frame_unref(d_->frame);
    }
}

struct MirrorAudio::Private {
    QAudioSink *sink = nullptr;
    QIODevice *device = nullptr;
    QAudioFormat format;
    qint64 anchorPts = -1;
};

MirrorAudio::MirrorAudio(QObject *parent)
    : QObject(parent)
    , d_(std::make_unique<Private>())
{
}

MirrorAudio::~MirrorAudio()
{
    stop();
}

void MirrorAudio::play(const QByteArray &pcm, qint64 ptsMs, int sampleRate,
                       int channels)
{
    if (pcm.isEmpty())
        return;
    const bool needsRestart = !d_->sink || !d_->device
        || d_->format.sampleRate() != sampleRate
        || d_->format.channelCount() != channels
        || d_->sink->state() == QAudio::StoppedState;
    if (needsRestart) {
        stop();
        const QAudioDevice output = QMediaDevices::defaultAudioOutput();
        if (output.isNull())
            return;
        QAudioFormat format;
        format.setSampleRate(sampleRate);
        format.setChannelCount(channels);
        format.setSampleFormat(QAudioFormat::Int16);
        d_->format = format;
        d_->sink = new QAudioSink(output, format, this);
        d_->sink->setBufferSize(sampleRate * channels * 2 / 5);
        d_->device = d_->sink->start();
        if (!d_->device) {
            delete d_->sink;
            d_->sink = nullptr;
            return;
        }
        d_->anchorPts = ptsMs;
    }
    const qint64 freeBytes = d_->sink->bytesFree();
    qint64 writable = qMin<qint64>(pcm.size(), freeBytes);
    writable -= writable % (2 * channels);
    if (writable > 0)
        d_->device->write(pcm.constData(), writable);
}

void MirrorAudio::stop()
{
    if (d_->sink) {
        d_->sink->stop();
        d_->sink->deleteLater();
    }
    d_->sink = nullptr;
    d_->device = nullptr;
    d_->anchorPts = -1;
}

bool MirrorAudio::hasClock() const
{
    return d_->sink && d_->anchorPts >= 0;
}

qint64 MirrorAudio::clockMs() const
{
    if (!hasClock())
        return -1;
    return d_->anchorPts + d_->sink->processedUSecs() / 1000;
}

MirrorViewer::MirrorViewer(QWidget *parent)
    : QWidget(parent)
{
    setWindowTitle(QStringLiteral("LinkDrop mirror"));
    resize(980, 640);
    setMinimumSize(480, 320);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);
    auto *controls = new QHBoxLayout;
    controls->setSpacing(8);
    stopButton_ = new QPushButton(QStringLiteral("STOP MIRROR"), this);
    debugCheck_ = new QCheckBox(QStringLiteral("Debug"), this);
    debugLabel_ = new QLabel(this);
    debugLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    debugLabel_->setVisible(false);
    controls->addWidget(stopButton_);
    controls->addWidget(debugCheck_);
    controls->addWidget(debugLabel_, 1);
    layout->addLayout(controls);

    videoLabel_ = new QLabel(this);
    videoLabel_->setAlignment(Qt::AlignCenter);
    videoLabel_->setMinimumSize(320, 180);
    videoLabel_->setStyleSheet(QStringLiteral("background:#000;color:#aaa;"));
    videoLabel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    videoLabel_->setText(QStringLiteral("Waiting for video…"));
    layout->addWidget(videoLabel_, 1);

    decoderThread_ = new QThread(this);
    decoder_ = new MirrorDecoder;
    decoder_->moveToThread(decoderThread_);
    connect(decoderThread_, &QThread::finished, decoder_, &QObject::deleteLater);
    connect(this, &MirrorViewer::decodeVideoRequested, decoder_,
            &MirrorDecoder::decodeVideo, Qt::QueuedConnection);
    connect(this, &MirrorViewer::decodeAudioRequested, decoder_,
            &MirrorDecoder::decodeAudio, Qt::QueuedConnection);
    connect(this, &MirrorViewer::resetDecoderRequested, decoder_,
            &MirrorDecoder::reset, Qt::QueuedConnection);
    connect(decoder_, &MirrorDecoder::imageReady, this,
            &MirrorViewer::onImageReady, Qt::QueuedConnection);
    connect(decoder_, &MirrorDecoder::audioReady, this,
            &MirrorViewer::onAudioReady, Qt::QueuedConnection);
    connect(decoder_, &MirrorDecoder::decoderError, this,
            &MirrorViewer::onDecoderError, Qt::QueuedConnection);
    decoderThread_->start();

    audio_ = new MirrorAudio(this);
    renderTimer_.setInterval(10);
    connect(&renderTimer_, &QTimer::timeout, this, &MirrorViewer::renderTick);
    statsTimer_.setInterval(1000);
    connect(&statsTimer_, &QTimer::timeout, this, &MirrorViewer::updateStats);
    statsTimer_.start();

    connect(stopButton_, &QPushButton::clicked, this, &MirrorViewer::requestStop);
    connect(debugCheck_, &QCheckBox::toggled, this, [this](bool checked) {
        debugLabel_->setVisible(checked);
    });
}

MirrorViewer::~MirrorViewer()
{
    renderTimer_.stop();
    statsTimer_.stop();
    audio_->stop();
    decoderThread_->quit();
    decoderThread_->wait(3000);
}

void MirrorViewer::startSession(const QString &peerUuid, const QString &peerName,
                                const QJsonObject &offer)
{
    if (streaming_)
        stopSession(QStringLiteral("restart"));
    peerUuid_ = peerUuid;
    peerName_ = peerName;
    offer_ = offer;
    streaming_ = true;
    closing_ = false;
    images_.clear();
    videoBytes_ = 0;
    audioBytes_ = 0;
    framesReceived_ = 0;
    framesDisplayed_ = 0;
    lastStatsFrames_ = 0;
    dropped_ = 0;
    statsBytes_ = 0;
    lastDisplayedPts_ = 0;
    haveVideoAnchor_ = false;
    videoAnchorPts_ = 0;
    statsClock_.start();
    emit resetDecoderRequested();
    audio_->stop();
    videoLabel_->setPixmap(QPixmap());
    videoLabel_->setText(QStringLiteral("Waiting for video…"));
    setWindowTitle(QStringLiteral("Mirror — ") + peerName.left(80));
    renderTimer_.start();
    showNormal();
    raise();
    activateWindow();
}

void MirrorViewer::stopSession(const QString &reason)
{
    const bool wasStreaming = streaming_;
    streaming_ = false;
    renderTimer_.stop();
    images_.clear();
    if (audio_)
        audio_->stop();
    if (decoder_)
        emit resetDecoderRequested();
    videoLabel_->setPixmap(QPixmap());
    if (wasStreaming)
        videoLabel_->setText(QStringLiteral("Mirror stopped (%1)").arg(reason));
    hide();
    peerUuid_.clear();
    offer_ = {};
}

void MirrorViewer::enqueueVideo(const QString &peerUuid, const QByteArray &data,
                                qint64 ptsMs, bool keyframe)
{
    if (!streaming_ || peerUuid != peerUuid_ || data.isEmpty())
        return;
    ++framesReceived_;
    videoBytes_ += data.size();
    emit decodeVideoRequested(data, ptsMs, keyframe);
}

void MirrorViewer::enqueueAudio(const QString &peerUuid, const QByteArray &data,
                                qint64 ptsMs, int sampleRate, int channels)
{
    if (!streaming_ || peerUuid != peerUuid_ || data.isEmpty())
        return;
    audioBytes_ += data.size();
    emit decodeAudioRequested(data, ptsMs, sampleRate, channels);
}

void MirrorViewer::notifyFramesDropped(const QString &peerUuid, int count)
{
    if (!streaming_ || peerUuid != peerUuid_ || count <= 0)
        return;
    dropped_ += count;
    images_.clear();
    emit resetDecoderRequested();
}

void MirrorViewer::onImageReady(const QImage &image, qint64 ptsMs)
{
    if (!streaming_ || image.isNull())
        return;
    images_.enqueue({image, ptsMs});
    while (images_.size() > 8) {
        images_.dequeue();
        ++dropped_;
    }
    if (!renderTimer_.isActive())
        renderTimer_.start();
}

void MirrorViewer::onAudioReady(const QByteArray &pcm, qint64 ptsMs,
                                int sampleRate, int channels)
{
    if (!streaming_ || !audio_)
        return;
    audio_->play(pcm, ptsMs, sampleRate, channels);
}

void MirrorViewer::onDecoderError(const QString &message)
{
    if (!streaming_)
        return;
    videoLabel_->setText(QStringLiteral("Decoder error: ") + message);
    debugLabel_->setText(message);
    debugLabel_->setVisible(true);
    debugCheck_->setChecked(true);
}

void MirrorViewer::renderTick()
{
    if (!streaming_ || images_.isEmpty())
        return;

    qint64 clock = audio_ ? audio_->clockMs() : -1;
    if (clock < 0) {
        if (!haveVideoAnchor_) {
            haveVideoAnchor_ = true;
            videoAnchorPts_ = images_.first().ptsMs;
            videoClock_.start();
        }
        clock = videoAnchorPts_ + videoClock_.elapsed();
    }

    while (images_.size() > 1 && images_.at(1).ptsMs <= clock + 20) {
        images_.dequeue();
        ++dropped_;
    }
    if (images_.first().ptsMs > clock + 80)
        return;

    const PendingImage frame = images_.dequeue();
    if (frame.ptsMs + 300 < clock && images_.isEmpty())
        ++dropped_;
    const QPixmap pixmap = QPixmap::fromImage(frame.image).scaled(
        videoLabel_->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation);
    videoLabel_->setPixmap(pixmap);
    lastDisplayedPts_ = frame.ptsMs;
    ++framesDisplayed_;
}

void MirrorViewer::updateStats()
{
    const qint64 elapsed = qMax<qint64>(1, statsClock_.elapsed());
    const qint64 newFrames = framesReceived_ - lastStatsFrames_;
    lastStatsFrames_ = framesReceived_;
    statsClock_.restart();
    const double mbps =
        (videoBytes_ + audioBytes_ - statsBytes_) * 8.0 / 1000.0 / elapsed;
    statsBytes_ = videoBytes_ + audioBytes_;
    const qint64 latency = lastDisplayedPts_ > 0 && audio_ && audio_->hasClock()
        ? audio_->clockMs() - lastDisplayedPts_
        : 0;
    if (!debugCheck_->isChecked())
        return;
    debugLabel_->setText(
        QStringLiteral("FPS %1  •  %2 Mb/s  •  AV %3 ms  •  drops %4  •  %5")
            .arg(newFrames)
            .arg(mbps, 0, 'f', 1)
            .arg(latency)
            .arg(dropped_)
            .arg(peerName_));
}

void MirrorViewer::requestStop()
{
    if (!streaming_)
        return;
    const QString uuid = peerUuid_;
    stopSession(QStringLiteral("local_stop"));
    emit stopRequested(uuid);
}

void MirrorViewer::closeEvent(QCloseEvent *event)
{
    if (!closing_ && streaming_) {
        closing_ = true;
        const QString uuid = peerUuid_;
        stopSession(QStringLiteral("window_closed"));
        emit stopRequested(uuid);
    }
    event->accept();
}

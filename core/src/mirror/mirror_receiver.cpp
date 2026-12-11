#include "linkdrop/mirror/mirror_receiver.h"

#include "linkdrop/constants.h"

#include <QDateTime>

namespace linkdrop {
namespace {

QString cleanReason(const QString &reason, const QString &fallback)
{
    const QString value = reason.trimmed().left(120);
    return value.isEmpty() ? fallback : value;
}

bool readOffer(const QJsonObject &header, QJsonObject *clean, QString *reason)
{
    const QString sessionId = header.value("session_id").toString();
    if (sessionId.isEmpty() || sessionId.size() > 64) {
        *reason = QStringLiteral("bad_session");
        return false;
    }

    const QJsonObject video = header.value("video").toObject();
    const QString videoCodec = video.value("codec").toString().toLower();
    const int width = video.value("width").toInt();
    const int height = video.value("height").toInt();
    const int fps = video.value("fps").toInt();
    const int bitrate = video.value("bitrate").toInt();
    if (videoCodec != QStringLiteral("h264") || width < 16 || width > 4096
        || height < 16 || height > 4096 || fps < 1 || fps > 60
        || bitrate < 100000 || bitrate > 20000000) {
        *reason = QStringLiteral("unsupported_video");
        return false;
    }

    QJsonObject audio;
    const QJsonObject offeredAudio = header.value("audio").toObject();
    if (!offeredAudio.isEmpty()) {
        const QString audioCodec = offeredAudio.value("codec").toString().toLower();
        const int sampleRate = offeredAudio.value("sample_rate").toInt();
        const int channels = offeredAudio.value("channels").toInt();
        if (audioCodec != QStringLiteral("aac") || sampleRate < 8000
            || sampleRate > 48000 || channels < 1 || channels > 2) {
            *reason = QStringLiteral("unsupported_audio");
            return false;
        }
        audio.insert("codec", QStringLiteral("aac"));
        audio.insert("sample_rate", sampleRate);
        audio.insert("channels", channels);
    }

    clean->insert("session_id", sessionId);
    clean->insert("video", QJsonObject{{"codec", QStringLiteral("h264")},
                                       {"width", width},
                                       {"height", height},
                                       {"fps", fps},
                                       {"bitrate", bitrate}});
    clean->insert("audio", audio);
    return true;
}

} // namespace

MirrorReceiver::MirrorReceiver(QObject *parent)
    : QObject(parent)
{
    frameTimer_.setInterval(2);
    frameTimer_.setTimerType(Qt::PreciseTimer);
    connect(&frameTimer_, &QTimer::timeout, this, &MirrorReceiver::drainFrames);
}

void MirrorReceiver::setSendCallback(SendCallback callback)
{
    send_ = std::move(callback);
}

bool MirrorReceiver::send(const QJsonObject &header, const QByteArray &payload)
{
    if (!send_ || peerUuid_.isEmpty())
        return false;
    return send_(peerUuid_, header, payload);
}

void MirrorReceiver::handleMessage(const QString &peerUuid, const QString &peerName,
                                   const QString &type, const QJsonObject &header,
                                   const QByteArray &payload, bool alwaysAllow)
{
    if (peerUuid.isEmpty())
        return;

    if (type == QStringLiteral("mirror_offer")) {
        QJsonObject clean;
        QString reason;
        if (!readOffer(header, &clean, &reason)) {
            send_(peerUuid,
                  {{"type", "mirror_reject"},
                   {"v", kProtocolVersion},
                   {"reason", reason}}, {});
            return;
        }
        if (active_ || offering_) {
            send_(peerUuid,
                  {{"type", "mirror_reject"},
                   {"v", kProtocolVersion},
                   {"session_id", clean.value("session_id")},
                   {"reason", QStringLiteral("busy")}}, {});
            return;
        }
        peerUuid_ = peerUuid;
        peerName_ = peerName.left(80);
        sessionId_ = clean.value("session_id").toString();
        offer_ = clean;
        offering_ = true;
        if (alwaysAllow) {
            accept(peerUuid);
        } else {
            emit offerReceived(peerUuid, peerName_, offer_);
        }
        return;
    }

    if (type == QStringLiteral("mirror_accept")) {
        return;
    }

    if (type == QStringLiteral("mirror_reject")) {
        if (offering_ && peerUuid == peerUuid_) {
            const QString reason = cleanReason(header.value("reason").toString(),
                                               QStringLiteral("rejected"));
            const QString rejectedBy = peerUuid_;
            resetState();
            emit stopped(rejectedBy, reason);
        }
        return;
    }

    if (type == QStringLiteral("mirror_stop")) {
        if ((active_ || offering_) && peerUuid == peerUuid_) {
            const QString reason = cleanReason(header.value("reason").toString(),
                                               QStringLiteral("peer_stop"));
            const QString stoppedBy = peerUuid_;
            resetState();
            emit stopped(stoppedBy, reason);
        }
        return;
    }

    if (type == QStringLiteral("mirror_keyframe"))
        return;

    if (type != QStringLiteral("mirror_video") && type != QStringLiteral("mirror_audio"))
        return;
    if (!active_ || peerUuid != peerUuid_
        || header.value("session_id").toString() != sessionId_
        || payload.isEmpty() || payload.size() > kMaxFrameBytes) {
        return;
    }

    const qint64 ptsMs =
        static_cast<qint64>(header.value("pts_ms").toDouble());
    if (type == QStringLiteral("mirror_video")) {
        enqueueVideo(payload, ptsMs, header.value("keyframe").toBool(false));
        return;
    }

    const QJsonObject audio = offer_.value("audio").toObject();
    if (audio.isEmpty() || header.value("codec").toString().toLower()
            != QStringLiteral("aac")) {
        return;
    }
    const int sampleRate = header.value("sample_rate").toInt(
        audio.value("sample_rate").toInt());
    const int channels = header.value("channels").toInt(
        audio.value("channels").toInt());
    if (sampleRate < 8000 || sampleRate > 48000 || channels < 1 || channels > 2)
        return;
    enqueueAudio(payload, ptsMs, sampleRate, channels);
}

bool MirrorReceiver::accept(const QString &peerUuid)
{
    if (!offering_ || peerUuid != peerUuid_)
        return false;
    QJsonObject accept{
        {"type", "mirror_accept"},
        {"v", kProtocolVersion},
        {"session_id", sessionId_},
        {"request_keyframe", true},
    };
    if (!send(accept)) {
        const QString failedPeer = peerUuid_;
        resetState();
        emit errorOccurred(failedPeer, QStringLiteral("connection_lost"));
        return false;
    }
    offering_ = false;
    active_ = true;
    lastKeyframeRequestMs_ = QDateTime::currentMSecsSinceEpoch();
    emit started(peerUuid_, peerName_, offer_);
    return true;
}

bool MirrorReceiver::reject(const QString &peerUuid, const QString &reason)
{
    if (!offering_ || peerUuid != peerUuid_)
        return false;
    send({{"type", "mirror_reject"},
          {"v", kProtocolVersion},
          {"session_id", sessionId_},
          {"reason", cleanReason(reason, QStringLiteral("user_rejected"))}});
    resetState();
    return true;
}

bool MirrorReceiver::stop(const QString &peerUuid, const QString &reason)
{
    if ((!active_ && !offering_) || peerUuid != peerUuid_)
        return false;
    if (send_)
        send({{"type", "mirror_stop"},
              {"v", kProtocolVersion},
              {"session_id", sessionId_},
              {"reason", cleanReason(reason, QStringLiteral("user_stop"))}});
    resetState();
    emit stopped(peerUuid, cleanReason(reason, QStringLiteral("user_stop")));
    return true;
}

bool MirrorReceiver::requestKeyframe(const QString &peerUuid)
{
    if (!active_ || peerUuid != peerUuid_ || !send_)
        return false;
    lastKeyframeRequestMs_ = QDateTime::currentMSecsSinceEpoch();
    return send({{"type", "mirror_keyframe"},
                 {"v", kProtocolVersion},
                 {"session_id", sessionId_}});
}

void MirrorReceiver::peerDisconnected(const QString &peerUuid)
{
    if ((!active_ && !offering_) || peerUuid != peerUuid_)
        return;
    const QString previousPeer = peerUuid_;
    resetState();
    emit stopped(previousPeer, QStringLiteral("connection_lost"));
}

void MirrorReceiver::shutdown()
{
    resetState();
}

void MirrorReceiver::resetState()
{
    frameTimer_.stop();
    videoQueue_.clear();
    audioQueue_.clear();
    offer_ = {};
    peerUuid_.clear();
    peerName_.clear();
    sessionId_.clear();
    offering_ = false;
    active_ = false;
    lastKeyframeRequestMs_ = 0;
}

void MirrorReceiver::enqueueVideo(const QByteArray &data, qint64 ptsMs,
                                  bool keyframe)
{
    int dropped = 0;
    if (videoQueue_.size() >= kMaxVideoFrames) {
        if (keyframe) {
            dropped = videoQueue_.size();
            videoQueue_.clear();
        } else {
            videoQueue_.dequeue();
            dropped = 1;
        }
    }
    videoQueue_.enqueue({data, ptsMs, keyframe});
    if (dropped > 0) {
        emit framesDropped(peerUuid_, dropped);
        requestKeyframeThrottled();
    }
    if (!frameTimer_.isActive())
        frameTimer_.start();
}

void MirrorReceiver::enqueueAudio(const QByteArray &data, qint64 ptsMs,
                                  int sampleRate, int channels)
{
    while (audioQueue_.size() >= kMaxAudioFrames)
        audioQueue_.dequeue();
    audioQueue_.enqueue({data, ptsMs, sampleRate, channels});
    if (!frameTimer_.isActive())
        frameTimer_.start();
}

void MirrorReceiver::drainFrames()
{
    if (!active_) {
        frameTimer_.stop();
        return;
    }
    if (!audioQueue_.isEmpty()) {
        const AudioFrame frame = audioQueue_.dequeue();
        emit audioFrame(peerUuid_, frame.data, frame.ptsMs, frame.sampleRate,
                        frame.channels);
    }
    if (!videoQueue_.isEmpty()) {
        const VideoFrame frame = videoQueue_.dequeue();
        emit videoFrame(peerUuid_, frame.data, frame.ptsMs, frame.keyframe);
    }
    if (audioQueue_.isEmpty() && videoQueue_.isEmpty())
        frameTimer_.stop();
}

void MirrorReceiver::requestKeyframeThrottled()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - lastKeyframeRequestMs_ < 500)
        return;
    lastKeyframeRequestMs_ = now;
    if (send_)
        send({{"type", "mirror_keyframe"},
              {"v", kProtocolVersion},
              {"session_id", sessionId_}});
}

} // namespace linkdrop

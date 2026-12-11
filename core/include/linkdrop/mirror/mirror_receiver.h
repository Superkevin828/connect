#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QObject>
#include <QQueue>
#include <QString>
#include <QTimer>

#include <functional>

namespace linkdrop {

class MirrorReceiver : public QObject {
    Q_OBJECT
public:
    using SendCallback =
        std::function<bool(const QString &, const QJsonObject &, const QByteArray &)>;

    explicit MirrorReceiver(QObject *parent = nullptr);

    void setSendCallback(SendCallback callback);
    void handleMessage(const QString &peerUuid, const QString &peerName,
                       const QString &type, const QJsonObject &header,
                       const QByteArray &payload, bool alwaysAllow);
    bool accept(const QString &peerUuid);
    bool reject(const QString &peerUuid, const QString &reason = {});
    bool stop(const QString &peerUuid, const QString &reason = {});
    bool requestKeyframe(const QString &peerUuid);
    void peerDisconnected(const QString &peerUuid);
    void shutdown();

    bool isActive() const { return active_; }
    bool isOffering() const { return offering_; }
    QString activePeer() const { return peerUuid_; }
    QString activeSessionId() const { return sessionId_; }

signals:
    void offerReceived(const QString &peerUuid, const QString &peerName,
                       const QJsonObject &offer);
    void started(const QString &peerUuid, const QString &peerName,
                 const QJsonObject &offer);
    void stopped(const QString &peerUuid, const QString &reason);
    void errorOccurred(const QString &peerUuid, const QString &message);
    void videoFrame(const QString &peerUuid, const QByteArray &data, qint64 ptsMs,
                    bool keyframe);
    void audioFrame(const QString &peerUuid, const QByteArray &data, qint64 ptsMs,
                    int sampleRate, int channels);
    void framesDropped(const QString &peerUuid, int count);

private:
    struct VideoFrame {
        QByteArray data;
        qint64 ptsMs = 0;
        bool keyframe = false;
    };

    struct AudioFrame {
        QByteArray data;
        qint64 ptsMs = 0;
        int sampleRate = 48000;
        int channels = 2;
    };

    bool send(const QJsonObject &header, const QByteArray &payload = {});
    void resetState();
    void enqueueVideo(const QByteArray &data, qint64 ptsMs, bool keyframe);
    void enqueueAudio(const QByteArray &data, qint64 ptsMs, int sampleRate,
                      int channels);
    void drainFrames();
    void requestKeyframeThrottled();

    SendCallback send_;
    QJsonObject offer_;
    QString peerUuid_;
    QString peerName_;
    QString sessionId_;
    bool offering_ = false;
    bool active_ = false;
    qint64 lastKeyframeRequestMs_ = 0;

    QQueue<VideoFrame> videoQueue_;
    QQueue<AudioFrame> audioQueue_;
    QTimer frameTimer_;

    static constexpr int kMaxVideoFrames = 6;
    static constexpr int kMaxAudioFrames = 32;
    static constexpr int kMaxFrameBytes = 4 * 1024 * 1024;
};

} // namespace linkdrop

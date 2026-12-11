#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QImage>
#include <QJsonObject>
#include <QObject>
#include <QQueue>
#include <QString>
#include <QTimer>
#include <QWidget>

#include <memory>

class QCheckBox;
class QCloseEvent;
class QLabel;
class QPushButton;
class QThread;

class MirrorDecoder : public QObject {
    Q_OBJECT
public:
    explicit MirrorDecoder(QObject *parent = nullptr);
    ~MirrorDecoder() override;

public slots:
    void reset();
    void decodeVideo(const QByteArray &data, qint64 ptsMs, bool keyframe);
    void decodeAudio(const QByteArray &data, qint64 ptsMs, int sampleRate,
                     int channels);

signals:
    void imageReady(const QImage &image, qint64 ptsMs);
    void audioReady(const QByteArray &pcm, qint64 ptsMs, int sampleRate,
                    int channels);
    void decoderError(const QString &message);

private:
    struct Private;
    std::unique_ptr<Private> d_;
};

class MirrorAudio : public QObject {
    Q_OBJECT
public:
    explicit MirrorAudio(QObject *parent = nullptr);
    ~MirrorAudio() override;

    void play(const QByteArray &pcm, qint64 ptsMs, int sampleRate, int channels);
    void stop();
    bool hasClock() const;
    qint64 clockMs() const;

private:
    struct Private;
    std::unique_ptr<Private> d_;
};

class MirrorViewer : public QWidget {
    Q_OBJECT
public:
    explicit MirrorViewer(QWidget *parent = nullptr);
    ~MirrorViewer() override;

    void startSession(const QString &peerUuid, const QString &peerName,
                      const QJsonObject &offer);
    void stopSession(const QString &reason);
    bool isStreaming() const { return streaming_; }
    QString peerUuid() const { return peerUuid_; }

public slots:
    void enqueueVideo(const QString &peerUuid, const QByteArray &data,
                      qint64 ptsMs, bool keyframe);
    void enqueueAudio(const QString &peerUuid, const QByteArray &data,
                      qint64 ptsMs, int sampleRate, int channels);
    void notifyFramesDropped(const QString &peerUuid, int count);

signals:
    void stopRequested(const QString &peerUuid);
    void decodeVideoRequested(const QByteArray &data, qint64 ptsMs, bool keyframe);
    void decodeAudioRequested(const QByteArray &data, qint64 ptsMs, int sampleRate,
                              int channels);
    void resetDecoderRequested();

protected:
    void closeEvent(QCloseEvent *event) override;

private slots:
    void renderTick();
    void updateStats();
    void onImageReady(const QImage &image, qint64 ptsMs);
    void onAudioReady(const QByteArray &pcm, qint64 ptsMs, int sampleRate,
                      int channels);
    void onDecoderError(const QString &message);
    void requestStop();

private:
    QThread *decoderThread_ = nullptr;
    MirrorDecoder *decoder_ = nullptr;
    MirrorAudio *audio_ = nullptr;
    QLabel *videoLabel_ = nullptr;
    QLabel *debugLabel_ = nullptr;
    QPushButton *stopButton_ = nullptr;
    QCheckBox *debugCheck_ = nullptr;
    QTimer renderTimer_;
    QTimer statsTimer_;

    QString peerUuid_;
    QString peerName_;
    QJsonObject offer_;
    bool streaming_ = false;
    bool closing_ = false;

    struct PendingImage {
        QImage image;
        qint64 ptsMs = 0;
    };
    QQueue<PendingImage> images_;
    qint64 lastDisplayedPts_ = 0;
    bool haveVideoAnchor_ = false;
    qint64 videoAnchorPts_ = 0;
    QElapsedTimer videoClock_;

    qint64 videoBytes_ = 0;
    qint64 audioBytes_ = 0;
    qint64 framesReceived_ = 0;
    qint64 framesDisplayed_ = 0;
    qint64 lastStatsFrames_ = 0;
    qint64 dropped_ = 0;
    qint64 statsBytes_ = 0;
    QElapsedTimer statsClock_;
};

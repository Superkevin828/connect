#pragma once

#include <QJsonObject>
#include <QMap>
#include <QMetaObject>
#include <QObject>
#include <QString>

#include <functional>
#include <memory>

class QFile;

namespace linkdrop {

class PeerSession;

class FileTransferManager : public QObject {
    Q_OBJECT
public:
    using EventCallback = std::function<void(const QString &, const QJsonObject &)>;
    using DownloadPathCallback = std::function<QString()>;
    using TcpSessionLookup = std::function<PeerSession *(const QString &)>;

    FileTransferManager(DownloadPathCallback downloads, EventCallback emitCallback,
                        QObject *parent = nullptr);
    ~FileTransferManager() override;

    void setTcpSessionLookup(TcpSessionLookup lookup);
    bool sendFile(PeerSession *session, const QString &path);
    void handleMessage(PeerSession *session, const QString &type,
                       const QJsonObject &header, const QByteArray &payload);
    void cancelAll();

private:
    struct Incoming {
        QString transferId;
        QString name;
        QString partPath;
        QString finalPath;
        QString senderUuid;
        qint64 size = 0;
        qint64 received = 0;
        qint64 startedAt = 0;
        qint64 lastProgress = 0;
    };

    struct Outgoing {
        QString transferId;
        QString name;
        QString path;
        QString sha256;
        qint64 size = 0;
        qint64 sent = 0;
        qint64 startedAt = 0;
        qint64 lastProgress = 0;
        PeerSession *session = nullptr;
        QString peerUuid;
        QMetaObject::Connection sessionClosed;
        std::unique_ptr<QFile> file;
        bool awaitingResume = false;
        bool awaitingResult = false;
        bool upgrading = false;
    };

    QString partsDir() const;
    QString uniquePath(const QString &path) const;
    QString transferIdFor(const QString &name, qint64 size) const;
    QString hashFile(const QString &path) const;

    bool startOutgoing(const std::shared_ptr<Outgoing> &out, PeerSession *session);
    void restartOnTcp(const QString &transferId);
    void sendNextChunk(const QString &transferId);
    void finishOutgoing(const QString &transferId, const QJsonObject &result);
    void failOutgoing(const QString &transferId, const QString &error);

    void handleStart(PeerSession *session, const QJsonObject &header);
    void handleResume(const QJsonObject &header);
    void handleChunk(PeerSession *session, const QJsonObject &header, const QByteArray &payload);
    void handleEnd(PeerSession *session, const QJsonObject &header);
    void handleCancel(const QJsonObject &header);
    void handleResult(const QJsonObject &header);

    void emitEvent(const QString &name, const QJsonObject &data);

    DownloadPathCallback downloads_;
    EventCallback emit_;
    TcpSessionLookup tcpLookup_;
    QMap<QString, Incoming> incoming_;
    QMap<QString, std::shared_ptr<Outgoing>> outgoing_;
};

} // namespace linkdrop

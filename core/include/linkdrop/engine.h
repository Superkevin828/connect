#pragma once

#include "linkdrop/identity.h"
#include "linkdrop/netinfo.h"
#include "linkdrop/peers.h"
#include "linkdrop/platform.h"
#include "linkdrop/settings.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <QTimer>

#include <functional>
#include <optional>

class QTcpServer;
class QSslSocket;

namespace linkdrop {

class AvahiDiscovery;
class Channel;
class FileTransferManager;
class MirrorReceiver;
class PeerSession;
class UdpDiscovery;

class Engine : public QObject {
    Q_OBJECT
public:
    struct Options {
        QString configDir;
        QJsonObject overrides;
        bool autoConfirmPairing = false;
        bool enablePcActions = true;
        QString identityName;
        std::optional<bool> enableUdp;
        std::optional<bool> enableMdns;
        std::optional<bool> enableBt;
    };

    explicit Engine(QObject *parent = nullptr);
    explicit Engine(const Options &options, QObject *parent = nullptr);
    ~Engine() override;

    bool start(QString *error = nullptr);
    void stop();
    bool isRunning() const { return running_; }

    const Identity &identity() const { return identity_; }
    const Settings &settings() const { return settings_; }
    Settings &settings() { return settings_; }
    PeerStore &peers() { return peers_; }
    const PeerStore &peers() const { return peers_; }
    quint16 port() const { return port_; }

    QJsonArray peerStatus() const;
    QJsonArray unpairedDevices() const;

    bool connectToPeer(const QString &uuid);
    bool initiatePair(const QString &uuid);
    bool confirmPair(const QString &uuid, bool accept = true);
    bool forgetPeer(const QString &uuid, bool notifyPeer = true);
    bool setPermission(const QString &uuid, const QString &feature, bool allowed);

    bool sendClipboard(const QString &text, const QString &toUuid = {});
    bool sendCurrentClipboard(const QString &toUuid = {});
    bool setClipboardAutoSend(bool enabled);

    bool sendNotification(const QString &title, const QString &text,
                          const QString &app = QStringLiteral("com.example.app"),
                          const QString &appName = QStringLiteral("Test App"),
                          bool replyable = true);
    bool sendSms(const QString &sender, const QString &text,
                 int subscriptionId = 1);
    bool replyTo(const QString &messageId, const QString &text);
    bool dismissMessage(const QString &messageId);
    QJsonObject message(const QString &messageId) const;
    QStringList messageIds() const;

    bool sendCommand(const QString &uuid, const QString &cmd,
                     const QString &action = {}, int durationSeconds = 60);
    bool ringPhone(const QString &uuid, int durationSeconds = 120);
    bool stopRingingPhone(const QString &uuid);
    bool lockPhone(const QString &uuid);
    bool lockPc(const QString &uuid);
    bool findPc(const QString &uuid);

    bool sendFile(const QString &uuid, const QString &path);

    bool acceptMirror(const QString &uuid, bool remember = false);
    bool rejectMirror(const QString &uuid, const QString &reason = {});
    bool stopMirror(const QString &uuid, const QString &reason = {});
    bool requestMirrorKeyframe(const QString &uuid);
    MirrorReceiver *mirrorReceiver() const { return mirror_; }

    bool updateSetting(const QString &key, const QJsonValue &value);

    PeerSession *anySession(const QString &uuid) const;
    PeerSession *tcpSession(const QString &uuid) const;
    PeerSession *btSession(const QString &uuid) const;
    PeerSession *bestSession(const QString &uuid, bool preferSmall = true) const;

signals:
    void eventOccurred(const QString &name, const QJsonObject &data);
    void mirrorControlReceived(const QString &peerUuid, const QString &type,
                               const QJsonObject &header, const QByteArray &payload);

private:
    struct PendingPair {
        QString uuid;
        PeerSession *session = nullptr;
        QString code;
        bool localConfirmed = false;
        bool remoteConfirmed = false;
        qint64 createdAt = 0;
    };

    void initialize();
    void applyOverrides();
    void startTimers();
    void stopTimers();

    void emitEvent(const QString &name, QJsonObject data = {});

    void onTlsSocketEncrypted(QSslSocket *socket);
    void connectEndpoint(const QString &host, quint16 port, const QString &targetUuid,
                         const std::function<void(PeerSession *)> &callback);
    void beginServerHandshake(Channel *channel, const QString &transport);
    void registerSession(PeerSession *session);
    void removeSession(PeerSession *session);
    bool hasTrustedSession(const QString &uuid) const;

    QList<Endpoint> buildCandidates(const QString &uuid) const;
    void scheduleConnect(const QString &uuid, int delayMs = 0);
    void attemptNext(const QString &uuid);

    void onBeacon(const QByteArray &data, const QString &sourceAddress,
                  quint16 sourcePort);
    void onMdnsService(const QJsonObject &info);
    void recordDiscovered(const QJsonObject &info);
    void sendBeaconNow();
    QList<QPair<QString, quint16>> beaconTargets() const;
    QString classifyHost(const QString &host) const;

    void onFrame(PeerSession *session, const QJsonObject &header,
                 const QByteArray &payload);
    void onPairRequest(PeerSession *session);
    void onPairConfirm(PeerSession *session, const QJsonObject &header);
    void schedulePairTimeout(const QString &uuid);
    void storePairedPeer(PeerSession *session);
    QString pendingCode(PeerSession *session) const;

    void onRemoteClipboard(PeerSession *session, const QJsonObject &header);
    void onMessage(PeerSession *session, const QJsonObject &header,
                   const QString &type);
    void onCommand(PeerSession *session, const QJsonObject &header);
    void onFileMessage(PeerSession *session, const QString &type,
                       const QJsonObject &header, const QByteArray &payload);
    void sendPeerError(PeerSession *session, const QString &code,
                       const QString &message);
    void permissionDenied(PeerSession *session, const QString &kind);
    bool broadcast(const QJsonObject &header);
    void heartbeat();
    void clipboardTick();
    void networkTick();

    Options options_;
    Settings settings_;
    Identity identity_;
    PeerStore peers_;
    quint16 port_ = 0;
    bool running_ = false;
    bool initialized_ = false;

    QTcpServer *server_ = nullptr;
    UdpDiscovery *udp_ = nullptr;
    AvahiDiscovery *mdns_ = nullptr;
    FileTransferManager *files_ = nullptr;
    MirrorReceiver *mirror_ = nullptr;

    QTimer beaconTimer_;
    QTimer networkTimer_;
    QTimer reconnectTimer_;
    QTimer heartbeatTimer_;
    QTimer clipboardTimer_;

    QMap<QString, QMap<QString, PeerSession *>> sessions_;
    QMap<QString, QJsonObject> discovered_;
    QMap<QString, qint64> lastBeaconEmit_;
    QMap<QString, PendingPair> pendingPairs_;
    QMap<QString, QJsonObject> messages_;
    QSet<QString> connecting_;
    QMap<QString, QList<Endpoint>> connectCandidates_;

    QString lastLocalClipboardHash_;
    QString lastAppliedRemoteHash_;
    qint64 lastAppliedRemoteTs_ = 0;
    QPair<QStringList, QString> lastNetworkSignature_;
    PcRinger ringer_;
};

} // namespace linkdrop

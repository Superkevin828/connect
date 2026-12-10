#pragma once

#include "linkdrop/framing.h"

#include <QByteArray>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTimer>

namespace linkdrop {

class Channel;
class Identity;
class PeerStore;

class PeerSession : public QObject {
    Q_OBJECT
public:
    PeerSession(Channel *channel, QString transport, QString uuid, QString name,
                QString pub, QString tlsFingerprint, QString btMac,
                QByteArray transcript, bool serverSide, bool trusted,
                quint16 listenPort, QObject *parent = nullptr);
    ~PeerSession() override;

    void start(const QByteArray &initialData = {});
    bool send(const QJsonObject &header, const QByteArray &payload = {});
    void close();

    QString transport() const { return transport_; }
    QString uuid() const { return uuid_; }
    QString name() const { return name_; }
    QString pub() const { return pub_; }
    QString tlsFingerprint() const { return tlsFingerprint_; }
    QString btMac() const { return btMac_; }
    QByteArray transcript() const { return transcript_; }
    bool serverSide() const { return serverSide_; }
    bool trusted() const { return trusted_; }
    void setTrusted(bool trusted) { trusted_ = trusted; }
    quint16 listenPort() const { return listenPort_; }
    bool isOpen() const;
    bool isClosed() const { return closed_; }
    qint64 lastReceiveMs() const { return lastReceiveMs_; }
    QString peerAddress() const;
    QString endpoint() const;

signals:
    void frameReceived(const QJsonObject &header, const QByteArray &payload);
    void closed(PeerSession *session);

private slots:
    void onData(const QByteArray &data);
    void onChannelClosed();

private:
    void processFrames();
    void markClosed();

    Channel *channel_ = nullptr;
    FrameReader reader_;
    QString transport_;
    QString uuid_;
    QString name_;
    QString pub_;
    QString tlsFingerprint_;
    QString btMac_;
    QByteArray transcript_;
    bool serverSide_ = false;
    bool trusted_ = false;
    quint16 listenPort_ = 0;
    qint64 lastReceiveMs_ = 0;
    bool closed_ = false;
};

class Handshake : public QObject {
    Q_OBJECT
public:
    enum class Role { Client, Server };

    Handshake(Channel *channel, const Identity *identity, const PeerStore *peers,
              Role role, QString transport, QString targetUuid = {},
              quint16 localPort = 0, QObject *parent = nullptr);
    ~Handshake() override;

    void start();

signals:
    void finished(PeerSession *session, const QByteArray &remainingData);
    void failed(const QString &message);
    void security(const QString &reason, const QString &uuid);

private slots:
    void onData(const QByteArray &data);
    void onChannelClosed();
    void onTimeout();

private:
    enum class State { WaitHello, WaitAck, WaitAuth, Done };

    void processIncoming();
    void handleHello(const Frame &frame);
    void handleHelloAck(const Frame &frame);
    void handleAuth(const Frame &frame);
    void sendError(const QString &code, const QString &message);
    void fail(const QString &message, bool sendPeerError = false,
              const QString &code = {}, const QString &peerMessage = {});
    void complete(PeerSession *session);

    Channel *channel_ = nullptr;
    const Identity *identity_ = nullptr;
    const PeerStore *peers_ = nullptr;
    Role role_ = Role::Client;
    QString transport_;
    QString targetUuid_;
    quint16 localPort_ = 0;
    State state_ = State::WaitHello;
    FrameReader reader_;
    QTimer timeout_;

    QString peerUuid_;
    QString peerName_;
    QString peerPub_;
    QString peerFingerprint_;
    QString peerBtMac_;
    QByteArray clientNonce_;
    QByteArray serverNonce_;
    QByteArray transcript_;
    quint16 peerListenPort_ = 0;
    bool done_ = false;
};

} // namespace linkdrop

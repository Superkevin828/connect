#include "linkdrop/peer_session.h"

#include "linkdrop/channel.h"
#include "linkdrop/constants.h"
#include "linkdrop/crypto.h"
#include "linkdrop/identity.h"
#include "linkdrop/netinfo.h"
#include "linkdrop/peers.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QRandomGenerator>

#include <openssl/rand.h>

#include <utility>

namespace linkdrop {
namespace {

QByteArray randomBytes(int size)
{
    QByteArray out(size, Qt::Uninitialized);
    if (RAND_bytes(reinterpret_cast<unsigned char *>(out.data()), size) != 1) {
        for (int i = 0; i < size; ++i)
            out[i] = static_cast<char>(QRandomGenerator::system()->generate() & 0xff);
    }
    return out;
}

QString shortName(const QJsonValue &value)
{
    return value.toString(QStringLiteral("unknown")).left(80);
}

} // namespace

PeerSession::PeerSession(Channel *channel, QString transport, QString uuid, QString name,
                         QString pub, QString tlsFingerprint, QString btMac,
                         QByteArray transcript, bool serverSide, bool trusted,
                         quint16 listenPort, QObject *parent)
    : QObject(parent)
    , channel_(channel)
    , transport_(std::move(transport))
    , uuid_(std::move(uuid))
    , name_(std::move(name))
    , pub_(std::move(pub))
    , tlsFingerprint_(std::move(tlsFingerprint))
    , btMac_(std::move(btMac))
    , transcript_(std::move(transcript))
    , serverSide_(serverSide)
    , trusted_(trusted)
    , listenPort_(listenPort)
    , lastReceiveMs_(QDateTime::currentMSecsSinceEpoch())
{
    if (channel_)
        channel_->setParent(this);
}

PeerSession::~PeerSession()
{
    closed_ = true;
    if (channel_) {
        channel_->close();
        channel_ = nullptr;
    }
}

void PeerSession::start(const QByteArray &initialData)
{
    if (!channel_)
        return;
    connect(channel_, &Channel::dataReceived, this, &PeerSession::onData);
    connect(channel_, &Channel::closed, this, &PeerSession::onChannelClosed);
    connect(channel_, &Channel::errorOccurred, this, [this](const QString &) {
        onChannelClosed();
    });
    if (!initialData.isEmpty())
        onData(initialData);
}

bool PeerSession::send(const QJsonObject &header, const QByteArray &payload)
{
    if (closed_ || !channel_ || !channel_->isOpen())
        return false;
    QJsonObject copy = header;
    if (!copy.contains("v"))
        copy.insert("v", kProtocolVersion);
    QString error;
    const QByteArray frame = encodeFrame(copy, payload, &error);
    if (frame.isEmpty())
        return false;
    channel_->write(frame);
    return true;
}

void PeerSession::close()
{
    if (closed_)
        return;
    closed_ = true;
    if (channel_)
        channel_->close();
    emit closed(this);
}

bool PeerSession::isOpen() const
{
    return !closed_ && channel_ && channel_->isOpen();
}

QString PeerSession::peerAddress() const
{
    return channel_ ? channel_->peerAddress() : QString();
}

QString PeerSession::endpoint() const
{
    const QString address = peerAddress();
    if (address.isEmpty() || listenPort_ == 0)
        return {};
    return formatEndpoint(address, listenPort_);
}

void PeerSession::onData(const QByteArray &data)
{
    if (closed_)
        return;
    reader_.feed(data);
    processFrames();
}

void PeerSession::onChannelClosed()
{
    markClosed();
}

void PeerSession::processFrames()
{
    while (!closed_) {
        Frame frame;
        QString error;
        const FrameReader::Result result = reader_.next(&frame, &error);
        if (result == FrameReader::Result::NeedMore)
            return;
        if (result == FrameReader::Result::Error) {
            close();
            return;
        }
        lastReceiveMs_ = QDateTime::currentMSecsSinceEpoch();
        emit frameReceived(frame.header, frame.payload);
    }
}

void PeerSession::markClosed()
{
    if (closed_)
        return;
    closed_ = true;
    emit closed(this);
}

Handshake::Handshake(Channel *channel, const Identity *identity, const PeerStore *peers,
                     Role role, QString transport, QString targetUuid, quint16 localPort,
                     QObject *parent)
    : QObject(parent)
    , channel_(channel)
    , identity_(identity)
    , peers_(peers)
    , role_(role)
    , transport_(std::move(transport))
    , targetUuid_(std::move(targetUuid))
    , localPort_(localPort)
    , state_(role == Role::Client ? State::WaitAck : State::WaitHello)
{
    timeout_.setSingleShot(true);
    timeout_.setInterval(10000);
    connect(&timeout_, &QTimer::timeout, this, &Handshake::onTimeout);
}

Handshake::~Handshake()
{
    if (channel_) {
        channel_->close();
        channel_ = nullptr;
    }
}

void Handshake::start()
{
    if (!channel_ || !identity_)
        return;
    connect(channel_, &Channel::dataReceived, this, &Handshake::onData);
    connect(channel_, &Channel::closed, this, &Handshake::onChannelClosed);
    connect(channel_, &Channel::errorOccurred, this, [this](const QString &message) {
        fail(message);
    });
    timeout_.start();

    if (role_ == Role::Client) {
        clientNonce_ = randomBytes(32);
        QJsonObject hello{
            {"type", "hello"},
            {"v", kProtocolVersion},
            {"uuid", identity_->uuid},
            {"name", identity_->name},
            {"pub", identity_->ed25519PublicB64},
            {"tls_fp", identity_->tlsFingerprint},
            {"nonce", b64e(clientNonce_)},
            {"bt_mac", identity_->btMac.isEmpty() ? QJsonValue(QJsonValue::Null)
                                                  : QJsonValue(identity_->btMac)},
            {"port", static_cast<int>(localPort_)},
        };
        if (!targetUuid_.isEmpty())
            hello.insert("target", targetUuid_);
        channel_->write(encodeFrame(hello));
    }
}

void Handshake::onData(const QByteArray &data)
{
    if (done_)
        return;
    reader_.feed(data);
    processIncoming();
}

void Handshake::onChannelClosed()
{
    fail(QStringLiteral("connection closed during handshake"));
}

void Handshake::onTimeout()
{
    fail(QStringLiteral("handshake timeout"));
}

void Handshake::processIncoming()
{
    while (!done_) {
        Frame frame;
        QString error;
        const FrameReader::Result result = reader_.next(&frame, &error);
        if (result == FrameReader::Result::NeedMore)
            return;
        if (result == FrameReader::Result::Error) {
            fail(error);
            return;
        }
        if (state_ == State::WaitHello) {
            handleHello(frame);
        } else if (state_ == State::WaitAck) {
            handleHelloAck(frame);
        } else if (state_ == State::WaitAuth) {
            handleAuth(frame);
        } else {
            return;
        }
    }
}

void Handshake::handleHello(const Frame &frame)
{
    const QJsonObject hello = frame.header;
    if (hello.value("type").toString() != QStringLiteral("hello")
        || hello.value("v").toInt() != kProtocolVersion) {
        fail(QStringLiteral("expected hello v1"), true, QStringLiteral("bad_magic"),
             QStringLiteral("expected hello v1"));
        return;
    }

    peerUuid_ = hello.value("uuid").toString();
    peerName_ = shortName(hello.value("name"));
    peerPub_ = hello.value("pub").toString();
    peerFingerprint_ = hello.value("tls_fp").toString();
    peerBtMac_ = hello.value("bt_mac").toString();
    clientNonce_ = b64d(hello.value("nonce").toString());
    if (clientNonce_.size() != 32 || peerUuid_.isEmpty() || peerPub_.isEmpty()
        || peerFingerprint_.isEmpty()) {
        fail(QStringLiteral("missing identity fields"), true, QStringLiteral("bad_magic"),
             QStringLiteral("missing identity fields"));
        return;
    }
    if (peerUuid_ == identity_->uuid) {
        fail(QStringLiteral("peer has the same identity"));
        return;
    }

    const QString target = hello.value("target").toString();
    if (!target.isEmpty() && target != identity_->uuid) {
        fail(QStringLiteral("target mismatch"), true, QStringLiteral("bad_request"),
             QStringLiteral("target mismatch"));
        return;
    }

    const QString observed = channel_->peerCertificateFingerprint();
    if (!observed.isEmpty() && observed != peerFingerprint_) {
        fail(QStringLiteral("claimed certificate mismatch"), true,
             QStringLiteral("identity_mismatch"),
             QStringLiteral("claimed certificate mismatch"));
        return;
    }

    peerListenPort_ = static_cast<quint16>(
        qBound(0, hello.value("port").toInt(), 65535));
    serverNonce_ = randomBytes(32);
    transcript_ = sessionTranscript(peerUuid_, identity_->uuid, clientNonce_,
                                    serverNonce_, peerFingerprint_,
                                    identity_->tlsFingerprint);

    const Peer *peer = peers_ ? peers_->get(peerUuid_) : nullptr;
    QJsonObject ack{
        {"type", "hello_ack"},
        {"v", kProtocolVersion},
        {"uuid", identity_->uuid},
        {"name", identity_->name},
        {"pub", identity_->ed25519PublicB64},
        {"tls_fp", identity_->tlsFingerprint},
        {"nonce", b64e(serverNonce_)},
        {"bt_mac", identity_->btMac.isEmpty() ? QJsonValue(QJsonValue::Null)
                                              : QJsonValue(identity_->btMac)},
        {"port", static_cast<int>(localPort_)},
        {"sig", signAuth(*identity_, transcript_)},
        {"paired", peer != nullptr},
    };
    if (!channel_->isOpen()
        || encodeFrame(ack).isEmpty()) {
        fail(QStringLiteral("cannot send hello_ack"));
        return;
    }
    channel_->write(encodeFrame(ack));
    state_ = State::WaitAuth;
}

void Handshake::handleHelloAck(const Frame &frame)
{
    const QJsonObject ack = frame.header;
    if (ack.value("type").toString() != QStringLiteral("hello_ack")) {
        fail(QStringLiteral("expected hello_ack"));
        return;
    }
    if (ack.value("v").toInt() != kProtocolVersion)
        return fail(QStringLiteral("protocol version mismatch"));

    peerUuid_ = ack.value("uuid").toString();
    peerName_ = shortName(ack.value("name"));
    peerPub_ = ack.value("pub").toString();
    peerFingerprint_ = ack.value("tls_fp").toString();
    peerBtMac_ = ack.value("bt_mac").toString();
    serverNonce_ = b64d(ack.value("nonce").toString());
    if (serverNonce_.size() != 32 || peerUuid_.isEmpty() || peerPub_.isEmpty()
        || peerFingerprint_.isEmpty()) {
        fail(QStringLiteral("invalid hello_ack"));
        return;
    }
    if (!targetUuid_.isEmpty() && peerUuid_ != targetUuid_) {
        fail(QStringLiteral("unexpected peer uuid"), true, QStringLiteral("bad_request"),
             QStringLiteral("unexpected peer uuid"));
        return;
    }

    const QString observed = channel_->peerCertificateFingerprint();
    if (!observed.isEmpty() && observed != peerFingerprint_) {
        emit security(QStringLiteral("server_certificate_mismatch"), peerUuid_);
        fail(QStringLiteral("server certificate mismatch"));
        return;
    }

    transcript_ = sessionTranscript(identity_->uuid, peerUuid_, clientNonce_,
                                    serverNonce_, identity_->tlsFingerprint,
                                    peerFingerprint_);
    if (!verifyAuth(peerPub_, transcript_, ack.value("sig").toString())) {
        emit security(QStringLiteral("bad_server_auth_signature"), peerUuid_);
        fail(QStringLiteral("bad server auth signature"));
        return;
    }

    const Peer *peer = peers_ ? peers_->get(peerUuid_) : nullptr;
    if (peer
        && (peer->ed25519Public != peerPub_
            || peer->tlsFingerprint != peerFingerprint_)) {
        emit security(QStringLiteral("pinned_server_identity_mismatch"), peerUuid_);
        fail(QStringLiteral("pinned server identity mismatch"));
        return;
    }

    QJsonObject auth{
        {"type", "auth"},
        {"v", kProtocolVersion},
        {"sig", signAuth(*identity_, transcript_)},
    };
    channel_->write(encodeFrame(auth));
    peerListenPort_ = static_cast<quint16>(
        qBound(0, ack.value("port").toInt(), 65535));
    complete(new PeerSession(channel_, transport_, peerUuid_, peerName_, peerPub_,
                             peerFingerprint_, peerBtMac_, transcript_, false,
                             peer != nullptr, peerListenPort_, parent()));
}

void Handshake::handleAuth(const Frame &frame)
{
    const QJsonObject auth = frame.header;
    if (auth.value("type").toString() != QStringLiteral("auth")) {
        fail(QStringLiteral("expected auth"), true, QStringLiteral("bad_magic"),
             QStringLiteral("expected auth"));
        return;
    }
    if (!verifyAuth(peerPub_, transcript_, auth.value("sig").toString())) {
        emit security(QStringLiteral("bad_auth_signature"), peerUuid_);
        fail(QStringLiteral("bad auth signature"), true,
             QStringLiteral("identity_mismatch"),
             QStringLiteral("bad auth signature"));
        return;
    }

    const Peer *peer = peers_ ? peers_->get(peerUuid_) : nullptr;
    if (peer
        && (peer->ed25519Public != peerPub_
            || peer->tlsFingerprint != peerFingerprint_)) {
        emit security(QStringLiteral("pinned_identity_mismatch"), peerUuid_);
        fail(QStringLiteral("pinned identity mismatch"), true,
             QStringLiteral("identity_mismatch"),
             QStringLiteral("pinned identity mismatch for known peer"));
        return;
    }

    complete(new PeerSession(channel_, transport_, peerUuid_, peerName_, peerPub_,
                             peerFingerprint_, peerBtMac_, transcript_, true,
                             peer != nullptr, peerListenPort_, parent()));
}

void Handshake::sendError(const QString &code, const QString &message)
{
    if (!channel_ || !channel_->isOpen())
        return;
    const QJsonObject header{
        {"type", "error"},
        {"v", kProtocolVersion},
        {"code", code},
        {"message", message},
    };
    channel_->write(encodeFrame(header));
}

void Handshake::fail(const QString &message, bool sendPeerError, const QString &code,
                     const QString &peerMessage)
{
    if (done_)
        return;
    done_ = true;
    timeout_.stop();
    emit failed(message);
    if (sendPeerError)
        sendError(code, peerMessage);
    if (channel_) {
        QObject::disconnect(channel_, nullptr, this, nullptr);
        channel_->close();
        channel_->deleteLater();
        channel_ = nullptr;
    }
    deleteLater();
}

void Handshake::complete(PeerSession *session)
{
    if (done_)
        return;
    done_ = true;
    timeout_.stop();
    QObject::disconnect(channel_, nullptr, this, nullptr);
    channel_ = nullptr;
    emit finished(session, reader_.takeBuffer());
    deleteLater();
}

} // namespace linkdrop

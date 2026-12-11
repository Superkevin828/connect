#include "linkdrop/engine.h"

#include "linkdrop/avahi_discovery.h"
#include "linkdrop/bluetooth.h"
#include "linkdrop/channel.h"
#include "linkdrop/constants.h"
#include "linkdrop/crypto.h"
#include "linkdrop/file_transfer.h"
#include "linkdrop/framing.h"
#include "linkdrop/mirror/mirror_receiver.h"
#include "linkdrop/netinfo.h"
#include "linkdrop/peer_session.h"
#include "linkdrop/udp_discovery.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHostAddress>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QSslConfiguration>
#include <QSslSocket>
#include <QTcpServer>

#include <algorithm>
#include <exception>
#include <memory>

namespace linkdrop {
namespace {

QString randomHex(int bytes)
{
    QByteArray data(bytes, Qt::Uninitialized);
    for (int i = 0; i < bytes; ++i)
        data[i] = static_cast<char>(QRandomGenerator::global()->generate() & 0xff);
    return QString::fromLatin1(data.toHex());
}

QJsonArray stringArray(const QStringList &values)
{
    QJsonArray array;
    for (const QString &value : values)
        array.append(value);
    return array;
}

class TlsServer : public QTcpServer {
public:
    TlsServer(const QSslConfiguration &configuration,
              std::function<void(QSslSocket *)> onEncrypted, QObject *parent)
        : QTcpServer(parent)
        , configuration_(configuration)
        , onEncrypted_(std::move(onEncrypted))
    {
    }

protected:
    void incomingConnection(qintptr descriptor) override
    {
        auto *socket = new QSslSocket(this);
        socket->setSslConfiguration(configuration_);
        socket->setPeerVerifyMode(QSslSocket::VerifyNone);
        if (!socket->setSocketDescriptor(descriptor)) {
            socket->deleteLater();
            return;
        }
        connect(socket, &QSslSocket::encrypted, this, [this, socket] {
            onEncrypted_(socket);
        });
        connect(socket, &QSslSocket::errorOccurred, this,
                [socket](QAbstractSocket::SocketError) {
                    if (socket->state() == QAbstractSocket::UnconnectedState)
                        socket->deleteLater();
                });
        socket->startServerEncryption();
    }

private:
    QSslConfiguration configuration_;
    std::function<void(QSslSocket *)> onEncrypted_;
};

} // namespace

Engine::Engine(QObject *parent)
    : Engine(Options{}, parent)
{
}

Engine::Engine(const Options &options, QObject *parent)
    : QObject(parent)
    , options_(options)
{
    connect(&beaconTimer_, &QTimer::timeout, this, &Engine::sendBeaconNow);
    connect(&networkTimer_, &QTimer::timeout, this, &Engine::networkTick);
    connect(&heartbeatTimer_, &QTimer::timeout, this, &Engine::heartbeat);
    connect(&clipboardTimer_, &QTimer::timeout, this, &Engine::clipboardTick);
    if (auto *application =
            qobject_cast<QGuiApplication *>(QCoreApplication::instance())) {
        if (QClipboard *clipboard = application->clipboard()) {
            connect(clipboard, &QClipboard::dataChanged, this,
                    &Engine::clipboardTick);
        }
    }
    connect(&reconnectTimer_, &QTimer::timeout, this, [this] {
        for (const Peer &peer : peers_.all()) {
            if (!tcpSession(peer.uuid))
                scheduleConnect(peer.uuid);
        }
    });
}

Engine::~Engine()
{
    stop();
}

void Engine::initialize()
{
    const QString configDir = options_.configDir.isEmpty()
        ? defaultConfigDir()
        : QDir::cleanPath(options_.configDir);
    if (!QDir().mkpath(configDir))
        throw std::runtime_error("cannot create config directory");
    QFile::setPermissions(configDir, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                        | QFileDevice::ExeOwner);
    settings_ = Settings::load(QDir(configDir).filePath(QStringLiteral("settings.json")));
    applyOverrides();
    const QString requestedName = !options_.identityName.isEmpty()
        ? options_.identityName
        : settings_.string("device_name");
    identity_ = Identity::loadOrCreate(configDir, requestedName);
    peers_ = PeerStore(QDir(configDir).filePath(QStringLiteral("peers.json")));
    initialized_ = true;
}

void Engine::applyOverrides()
{
    for (auto it = options_.overrides.begin(); it != options_.overrides.end(); ++it)
        settings_.set(it.key(), it.value(), false);
}

bool Engine::start(QString *error)
{
    if (running_)
        return true;
    try {
        if (!initialized_)
            initialize();
    } catch (const std::exception &exception) {
        if (error)
            *error = QString::fromUtf8(exception.what());
        return false;
    }

    const QSslConfiguration serverConfiguration = makeServerSslConfiguration(identity_);
    server_ = new TlsServer(serverConfiguration,
                            [this](QSslSocket *socket) {
                                onTlsSocketEncrypted(socket);
                            },
                            this);

    QHostAddress bindAddress(settings_.string("bind_host", QStringLiteral("0.0.0.0")));
    if (bindAddress.isNull())
        bindAddress = QHostAddress::AnyIPv4;
    const quint16 requestedPort =
        static_cast<quint16>(qBound(0, settings_.integer("port", kAppPort), 65535));
    if (!server_->listen(bindAddress, requestedPort)) {
        if (error)
            *error = QStringLiteral("cannot listen on %1:%2: %3")
                         .arg(bindAddress.toString())
                         .arg(requestedPort)
                         .arg(server_->errorString());
        server_->deleteLater();
        server_ = nullptr;
        return false;
    }
    port_ = server_->serverPort();
    settings_.set("port", port_, false);

    files_ = new FileTransferManager(
        [this] { return settings_.downloadsPath(); },
        [this](const QString &name, const QJsonObject &data) { emitEvent(name, data); },
        this);
    files_->setTcpSessionLookup([this](const QString &uuid) { return tcpSession(uuid); });

    mirror_ = new MirrorReceiver(this);
    mirror_->setSendCallback([this](const QString &uuid, const QJsonObject &header,
                                    const QByteArray &payload) {
        PeerSession *session = anySession(uuid);
        return session && session->trusted() && session->send(header, payload);
    });

    const quint16 discoveryPort = static_cast<quint16>(
        qBound(0, settings_.integer("discovery_port", kDiscoveryPort), 65535));
    const bool udpEnabled =
        options_.enableUdp.value_or(settings_.boolean("enable_udp", true));
    if (udpEnabled) {
        udp_ = new UdpDiscovery(this);
        connect(udp_, &UdpDiscovery::beaconReceived, this, &Engine::onBeacon);
        QString udpError;
        if (!udp_->start(discoveryPort, &udpError)) {
            emitEvent(QStringLiteral("warning"),
                      {{"component", "udp"}, {"message", udpError}});
            udp_->deleteLater();
            udp_ = nullptr;
        }
    }

    const bool mdnsEnabled =
        options_.enableMdns.value_or(settings_.boolean("enable_mdns", true));
    if (mdnsEnabled) {
        mdns_ = new AvahiDiscovery(this);
        connect(mdns_, &AvahiDiscovery::serviceResolved, this, &Engine::onMdnsService);
        connect(mdns_, &AvahiDiscovery::errorOccurred, this,
                [this](const QString &message) {
                    emitEvent(QStringLiteral("warning"),
                              {{"component", "mdns"}, {"message", message}});
                });
        QString mdnsError;
        mdns_->start(identity_, port_, &mdnsError);
    }

    const bool btEnabled =
        options_.enableBt.value_or(settings_.boolean("enable_bt", true));
    if (btEnabled && !bluetoothAvailable())
        emitEvent(QStringLiteral("warning"),
                  {{"component", "bluetooth"}, {"message", bluetoothStatus()}});

    lastNetworkSignature_ = networkSignature();
    running_ = true;
    startTimers();
    sendBeaconNow();
    emitEvent(QStringLiteral("started"),
              {{"uuid", identity_.uuid},
               {"name", identity_.name},
               {"port", static_cast<int>(port_)}});
    return true;
}

void Engine::stop()
{
    if (!running_ && !initialized_ && !server_)
        return;
    running_ = false;
    stopTimers();
    ringer_.stop();
    if (mirror_)
        mirror_->shutdown();

    const auto sessionMaps = sessions_;
    sessions_.clear();
    for (const auto &perTransport : sessionMaps) {
        for (PeerSession *session : perTransport) {
            if (!session)
                continue;
            session->close();
            session->deleteLater();
        }
    }
    pendingPairs_.clear();
    messages_.clear();
    connecting_.clear();
    connectCandidates_.clear();

    if (server_) {
        server_->close();
        server_->deleteLater();
        server_ = nullptr;
    }
    if (udp_) {
        udp_->stop();
        udp_->deleteLater();
        udp_ = nullptr;
    }
    if (mdns_) {
        mdns_->stop();
        mdns_->deleteLater();
        mdns_ = nullptr;
    }
    if (files_) {
        files_->cancelAll();
        files_->deleteLater();
        files_ = nullptr;
    }
    if (initialized_)
        peers_.save();
    initialized_ = false;
    emitEvent(QStringLiteral("stopped"));
}

void Engine::startTimers()
{
    beaconTimer_.setInterval(5000);
    networkTimer_.setInterval(
        qMax(500, static_cast<int>(settings_.number("network_poll_interval", 3.0) * 1000)));
    reconnectTimer_.setInterval(
        qMax(1000, static_cast<int>(settings_.number("reconnect_interval", 8.0) * 1000)));
    heartbeatTimer_.setInterval(20000);
    clipboardTimer_.setInterval(
        qobject_cast<QGuiApplication *>(QCoreApplication::instance()) ? 2000 : 1200);
    beaconTimer_.start();
    networkTimer_.start();
    reconnectTimer_.start();
    heartbeatTimer_.start();
    if (settings_.boolean("clipboard_auto_send", false))
        clipboardTimer_.start();
}

void Engine::stopTimers()
{
    beaconTimer_.stop();
    networkTimer_.stop();
    reconnectTimer_.stop();
    heartbeatTimer_.stop();
    clipboardTimer_.stop();
}

void Engine::emitEvent(const QString &name, QJsonObject data)
{
    if (!data.contains("ts"))
        data.insert("ts", static_cast<double>(QDateTime::currentMSecsSinceEpoch()));
    emit eventOccurred(name, data);
}

void Engine::onTlsSocketEncrypted(QSslSocket *socket)
{
    if (!socket)
        return;
    const QString peerIp = socket->peerAddress().toString();
    auto *channel = SocketChannel::adopt(socket, this);
    beginServerHandshake(channel, classifyHost(peerIp));
}

void Engine::beginServerHandshake(Channel *channel, const QString &transport)
{
    auto *handshake =
        new Handshake(channel, &identity_, &peers_, Handshake::Role::Server,
                      transport, {}, port_, this);
    connect(handshake, &Handshake::finished, this,
            [this](PeerSession *session, const QByteArray &remaining) {
                session->start(remaining);
                registerSession(session);
            });
    connect(handshake, &Handshake::failed, this, [this](const QString &message) {
        emitEvent(QStringLiteral("handshake_failed"), {{"message", message}});
    });
    connect(handshake, &Handshake::security, this,
            [this](const QString &reason, const QString &uuid) {
                emitEvent(QStringLiteral("security"),
                          {{"reason", reason}, {"uuid", uuid}});
            });
    handshake->start();
}

void Engine::connectEndpoint(const QString &host, quint16 port,
                             const QString &targetUuid,
                             const std::function<void(PeerSession *)> &callback)
{
    auto *channel =
        SocketChannel::connectToHost(host, port, makeClientSslConfiguration(identity_), this);
    auto started = std::make_shared<bool>(false);
    auto settled = std::make_shared<bool>(false);
    auto failBeforeReady = [this, host, port, targetUuid, started, settled, callback](
                               const QString &message) {
        if (*started || *settled)
            return;
        *settled = true;
        emitEvent(QStringLiteral("connection_failed"),
                  {{"host", host},
                   {"port", static_cast<int>(port)},
                   {"uuid", targetUuid},
                   {"message", message}});
        if (callback)
            callback(nullptr);
    };
    connect(channel, &Channel::errorOccurred, this,
            [channel, started, failBeforeReady](const QString &message) {
                if (*started)
                    return;
                failBeforeReady(message);
                channel->deleteLater();
            });
    connect(channel, &Channel::closed, this,
            [channel, started, failBeforeReady] {
                if (*started)
                    return;
                failBeforeReady(QStringLiteral("connection closed"));
                channel->deleteLater();
            });
    connect(channel, &Channel::ready, this,
            [this, channel, host, port, targetUuid, started, settled, callback] {
                if (*settled)
                    return;
                *started = true;
                auto *handshake =
                    new Handshake(channel, &identity_, &peers_,
                                  Handshake::Role::Client, classifyHost(host),
                                  targetUuid, port_, this);
                connect(handshake, &Handshake::finished, this,
                        [this, settled, callback](PeerSession *session,
                                                  const QByteArray &remaining) {
                            if (*settled)
                                return;
                            *settled = true;
                            session->start(remaining);
                            registerSession(session);
                            if (callback)
                                callback(session);
                        });
                connect(handshake, &Handshake::failed, this,
                        [this, host, port, targetUuid, settled, callback](
                            const QString &message) {
                            if (*settled)
                                return;
                            *settled = true;
                            emitEvent(QStringLiteral("connection_failed"),
                                      {{"host", host},
                                       {"port", static_cast<int>(port)},
                                       {"uuid", targetUuid},
                                       {"message", message}});
                            if (callback)
                                callback(nullptr);
                        });
                connect(handshake, &Handshake::security, this,
                        [this](const QString &reason, const QString &uuid) {
                            emitEvent(QStringLiteral("security"),
                                      {{"reason", reason}, {"uuid", uuid}});
                        });
                handshake->start();
            });
}

void Engine::registerSession(PeerSession *session)
{
    if (!session)
        return;
    auto &perTransport = sessions_[session->uuid()];
    PeerSession *previous = perTransport.value(session->transport());
    if (previous && previous != session) {
        previous->close();
        previous->deleteLater();
    }
    perTransport.insert(session->transport(), session);
    connect(session, &PeerSession::frameReceived, this,
            [this, session](const QJsonObject &header, const QByteArray &payload) {
                onFrame(session, header, payload);
            });
    connect(session, &PeerSession::closed, this, &Engine::removeSession);

    if (session->trusted()) {
        peers_.touch(session->uuid(), session->endpoint(), session->btMac());
        for (PeerSession *other : sessions_.value(session->uuid()))
            other->setTrusted(true);
        if (settings_.boolean("clipboard_auto_send", false)) {
            lastLocalClipboardHash_.clear();
            QTimer::singleShot(0, this, &Engine::clipboardTick);
        }
    }

    QJsonObject info = discovered_.value(session->uuid());
    info.insert("uuid", session->uuid());
    info.insert("name", session->name());
    info.insert("pub", session->pub());
    info.insert("fp", session->tlsFingerprint());
    if (!session->btMac().isEmpty())
        info.insert("bt_mac", session->btMac());
    info.insert("last_seen", static_cast<double>(QDateTime::currentMSecsSinceEpoch()));
    if (!info.contains("addresses"))
        info.insert("addresses", QJsonArray{session->peerAddress()});
    discovered_.insert(session->uuid(), info);

    emitEvent(QStringLiteral("connected"),
              {{"uuid", session->uuid()},
               {"name", session->name()},
               {"transport", session->transport()},
               {"trusted", session->trusted()}});
}

void Engine::removeSession(PeerSession *session)
{
    if (!session)
        return;
    auto pendingIt = pendingPairs_.find(session->uuid());
    if (pendingIt != pendingPairs_.end() && pendingIt.value().session == session)
        pendingPairs_.erase(pendingIt);
    auto it = sessions_.find(session->uuid());
    if (it == sessions_.end())
        return;
    auto &perTransport = it.value();
    if (perTransport.value(session->transport()) == session)
        perTransport.remove(session->transport());
    if (perTransport.isEmpty())
        sessions_.erase(it);
    if (!anySession(session->uuid()) && mirror_)
        mirror_->peerDisconnected(session->uuid());
    emitEvent(QStringLiteral("disconnected"),
              {{"uuid", session->uuid()},
               {"name", session->name()},
               {"transport", session->transport()}});
    session->deleteLater();
}

bool Engine::hasTrustedSession(const QString &uuid) const
{
    const auto it = sessions_.constFind(uuid);
    if (it == sessions_.cend())
        return false;
    for (PeerSession *session : it.value()) {
        if (session && session->trusted() && session->isOpen())
            return true;
    }
    return false;
}

PeerSession *Engine::anySession(const QString &uuid) const
{
    const auto it = sessions_.constFind(uuid);
    if (it == sessions_.cend())
        return nullptr;
    for (const QString &transport :
         {QStringLiteral("bluetooth"), QStringLiteral("hotspot"), QStringLiteral("wifi")}) {
        PeerSession *session = it.value().value(transport);
        if (session && session->isOpen())
            return session;
    }
    for (PeerSession *session : it.value()) {
        if (session && session->isOpen())
            return session;
    }
    return nullptr;
}

PeerSession *Engine::tcpSession(const QString &uuid) const
{
    const auto it = sessions_.constFind(uuid);
    if (it == sessions_.cend())
        return nullptr;
    for (const QString &transport :
         {QStringLiteral("wifi"), QStringLiteral("hotspot")}) {
        PeerSession *session = it.value().value(transport);
        if (session && session->isOpen())
            return session;
    }
    return nullptr;
}

PeerSession *Engine::btSession(const QString &uuid) const
{
    const auto it = sessions_.constFind(uuid);
    if (it == sessions_.cend())
        return nullptr;
    PeerSession *session = it.value().value(QStringLiteral("bluetooth"));
    return session && session->isOpen() ? session : nullptr;
}

PeerSession *Engine::bestSession(const QString &uuid, bool preferSmall) const
{
    if (preferSmall)
        return btSession(uuid) ? btSession(uuid) : tcpSession(uuid);
    return tcpSession(uuid) ? tcpSession(uuid) : btSession(uuid);
}

QList<Endpoint> Engine::buildCandidates(const QString &uuid) const
{
    QList<Endpoint> candidates;
    const Peer *peer = peers_.get(uuid);
    if (peer) {
        for (const QString &value : peer->endpoints) {
            if (const auto endpoint = parseEndpoint(value))
                candidates.append(*endpoint);
        }
    }
    const QJsonObject info = discovered_.value(uuid);
    const int discoveredPort = info.value("port").toInt();
    for (const QJsonValue &value : info.value("addresses").toArray()) {
        if (value.isString() && discoveredPort > 0)
            candidates.append({value.toString(), static_cast<quint16>(discoveredPort)});
    }
    for (const QString &host : gatewayCandidates(settings_))
        candidates.append({host, port_});
    for (const QString &value : settings_.stringList("extra_probe_endpoints")) {
        if (const auto endpoint = parseEndpoint(value))
            candidates.append(*endpoint);
    }

    QList<Endpoint> unique;
    for (const Endpoint &endpoint : candidates) {
        if (endpoint.host.isEmpty() || endpoint.port == 0)
            continue;
        const bool duplicate =
            std::any_of(unique.cbegin(), unique.cend(), [&](const Endpoint &item) {
                return item.host == endpoint.host && item.port == endpoint.port;
            });
        if (!duplicate)
            unique.append(endpoint);
    }
    return unique;
}

void Engine::scheduleConnect(const QString &uuid, int delayMs)
{
    if (!running_ || uuid.isEmpty() || connecting_.contains(uuid))
        return;
    QList<Endpoint> candidates = buildCandidates(uuid);
    if (candidates.isEmpty()) {
        emitEvent(QStringLiteral("peer_offline"), {{"uuid", uuid}});
        return;
    }
    connecting_.insert(uuid);
    connectCandidates_.insert(uuid, candidates);
    QTimer::singleShot(delayMs, this, [this, uuid] { attemptNext(uuid); });
}

void Engine::attemptNext(const QString &uuid)
{
    if (!running_ || !connecting_.contains(uuid))
        return;
    auto it = connectCandidates_.find(uuid);
    if (it == connectCandidates_.end() || it.value().isEmpty()) {
        connectCandidates_.remove(uuid);
        connecting_.remove(uuid);
        emitEvent(QStringLiteral("peer_offline"), {{"uuid", uuid}});
        return;
    }
    const Endpoint endpoint = it.value().takeFirst();
    connectEndpoint(endpoint.host, endpoint.port, uuid,
                    [this, uuid](PeerSession *session) {
                        if (!session) {
                            attemptNext(uuid);
                            return;
                        }
                        if (session->trusted()) {
                            connecting_.remove(uuid);
                            connectCandidates_.remove(uuid);
                            return;
                        }
                        if (peers_.get(uuid)) {
                            session->close();
                            attemptNext(uuid);
                        } else {
                            connecting_.remove(uuid);
                            connectCandidates_.remove(uuid);
                        }
                    });
}

bool Engine::connectToPeer(const QString &uuid)
{
    if (!running_)
        return false;
    if (hasTrustedSession(uuid))
        return true;
    if (connecting_.contains(uuid))
        return true;
    scheduleConnect(uuid);
    return connecting_.contains(uuid);
}

QString Engine::classifyHost(const QString &host) const
{
    QString value = host;
    if (value.startsWith(QLatin1Char('[')) && value.endsWith(QLatin1Char(']')))
        value = value.mid(1, value.size() - 2);
    return classifyLink(value, defaultGateway(), settings_.stringList("hotspot_ips"));
}

void Engine::onBeacon(const QByteArray &data, const QString &sourceAddress,
                      quint16 sourcePort)
{
    Q_UNUSED(sourcePort);
    if (sourceAddress.isEmpty())
        return;
    const QJsonDocument document = QJsonDocument::fromJson(data);
    if (!document.isObject())
        return;
    const QJsonObject payload = document.object();
    if (payload.value("type").toString() != QStringLiteral("linkdrop.beacon")
        || payload.value("v").toInt() != kProtocolVersion)
        return;
    const QString uuid = payload.value("uuid").toString();
    const int port = payload.value("port").toInt();
    if (uuid.isEmpty() || uuid == identity_.uuid || port <= 0 || port > 65535)
        return;
    QJsonObject info{
        {"uuid", uuid},
        {"name", payload.value("name").toString(QStringLiteral("unknown")).left(80)},
        {"pub", payload.value("ed25519_public").toString()},
        {"fp", payload.value("tls_fingerprint").toString()},
        {"bt_mac", payload.value("bt_mac")},
        {"addresses", QJsonArray{sourceAddress}},
        {"port", port},
        {"source", "udp"},
    };
    recordDiscovered(info);
}

void Engine::onMdnsService(const QJsonObject &info)
{
    const QString uuid = info.value("uuid").toString();
    const int port = info.value("port").toInt();
    const QJsonArray addresses = info.value("addresses").toArray();
    if (uuid.isEmpty() || uuid == identity_.uuid || port <= 0 || addresses.isEmpty())
        return;
    QJsonObject copy = info;
    copy.insert("name", info.value("name").toString(QStringLiteral("unknown")).left(80));
    copy.insert("source", QStringLiteral("mdns"));
    recordDiscovered(copy);
}

void Engine::recordDiscovered(const QJsonObject &info)
{
    const QString uuid = info.value("uuid").toString();
    if (uuid.isEmpty() || uuid == identity_.uuid)
        return;
    QJsonObject copy = info;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    copy.insert("last_seen", static_cast<double>(now));
    discovered_.insert(uuid, copy);

    const qint64 previous = lastBeaconEmit_.value(uuid);
    if (now - previous > 2000) {
        lastBeaconEmit_.insert(uuid, now);
        emitEvent(QStringLiteral("discovered"),
                  {{"uuid", uuid},
                   {"name", copy.value("name").toString()},
                   {"paired", peers_.get(uuid) != nullptr},
                   {"addresses", copy.value("addresses")},
                   {"port", copy.value("port")},
                   {"source", copy.value("source")}});
    }
    if (peers_.get(uuid) && !hasTrustedSession(uuid))
        scheduleConnect(uuid);
}

QList<QPair<QString, quint16>> Engine::beaconTargets() const
{
    const quint16 discoveryPort = static_cast<quint16>(
        qBound(0, settings_.integer("discovery_port", kDiscoveryPort), 65535));
    QList<QPair<QString, quint16>> targets{
        {QStringLiteral("255.255.255.255"), discoveryPort},
        {kMulticastGroup, discoveryPort},
    };
    for (const QString &host : gatewayCandidates(settings_))
        targets.append({host, discoveryPort});
    for (const QString &value : settings_.stringList("extra_probe_endpoints")) {
        if (const auto endpoint = parseEndpoint(value))
            targets.append({endpoint->host, discoveryPort});
    }
    for (const Peer &peer : peers_.all()) {
        for (const QString &value : peer.endpoints) {
            if (const auto endpoint = parseEndpoint(value))
                targets.append({endpoint->host, discoveryPort});
        }
    }
    for (const QJsonObject &info : discovered_) {
        for (const QJsonValue &address : info.value("addresses").toArray()) {
            if (address.isString())
                targets.append({address.toString(), discoveryPort});
        }
    }
    QList<QPair<QString, quint16>> unique;
    for (const auto &target : targets) {
        if (target.first.isEmpty() || target.second == 0)
            continue;
        if (!unique.contains(target))
            unique.append(target);
    }
    return unique;
}

void Engine::sendBeaconNow()
{
    if (!udp_ || !running_)
        return;
    QJsonObject beacon{
        {"type", "linkdrop.beacon"},
        {"v", kProtocolVersion},
        {"uuid", identity_.uuid},
        {"name", identity_.name},
        {"ed25519_public", identity_.ed25519PublicB64},
        {"tls_fingerprint", identity_.tlsFingerprint},
        {"bt_mac", identity_.btMac.isEmpty() ? QJsonValue(QJsonValue::Null)
                                             : QJsonValue(identity_.btMac)},
        {"port", static_cast<int>(port_)},
    };
    udp_->send(QJsonDocument(beacon).toJson(QJsonDocument::Compact), beaconTargets());
}

QString Engine::pendingCode(PeerSession *session) const
{
    return derivePairCode(identity_.uuid, identity_.ed25519PublicB64,
                          identity_.tlsFingerprint, session->uuid(), session->pub(),
                          session->tlsFingerprint());
}

bool Engine::initiatePair(const QString &uuid)
{
    PeerSession *session = anySession(uuid);
    if (!session)
        return false;
    if (session->trusted())
        return true;
    PendingPair pending;
    pending.uuid = uuid;
    pending.session = session;
    pending.code = pendingCode(session);
    pending.createdAt = QDateTime::currentMSecsSinceEpoch();
    pendingPairs_.insert(uuid, pending);
    schedulePairTimeout(uuid);
    if (!session->send({{"type", "pair_request"},
                        {"v", kProtocolVersion},
                        {"uuid", identity_.uuid},
                        {"name", identity_.name},
                        {"bt_mac", identity_.btMac.isEmpty()
                                       ? QJsonValue(QJsonValue::Null)
                                       : QJsonValue(identity_.btMac)}})) {
        pendingPairs_.remove(uuid);
        return false;
    }
    emitEvent(QStringLiteral("pairing_code"),
              {{"uuid", uuid},
               {"name", session->name()},
               {"code", pending.code},
               {"role", "initiator"}});
    if (options_.autoConfirmPairing)
        confirmPair(uuid, true);
    return true;
}

bool Engine::confirmPair(const QString &uuid, bool accept)
{
    auto it = pendingPairs_.find(uuid);
    if (it == pendingPairs_.end())
        return false;
    PendingPair pending = it.value();
    const auto sessionMap = sessions_.constFind(uuid);
    bool sessionValid = false;
    if (sessionMap != sessions_.cend()) {
        for (PeerSession *candidate : sessionMap.value()) {
            if (candidate == pending.session) {
                sessionValid = true;
                break;
            }
        }
    }
    if (!pending.session || !sessionValid || !pending.session->isOpen()) {
        pendingPairs_.remove(uuid);
        return false;
    }
    if (!accept) {
        pending.session->send({{"type", "pair_reject"},
                               {"v", kProtocolVersion},
                               {"reason", "user_rejected"}});
        pendingPairs_.remove(uuid);
        emitEvent(QStringLiteral("pairing_rejected"), {{"uuid", uuid}});
        return true;
    }
    if (!pending.localConfirmed) {
        it.value().localConfirmed = true;
        const QString signature =
            signPairConfirm(identity_, pending.session->transcript(), pending.code);
        if (!pending.session->send({{"type", "pair_confirm"},
                                    {"v", kProtocolVersion},
                                    {"code", pending.code},
                                    {"sig", signature}})) {
            pendingPairs_.remove(uuid);
            return false;
        }
        emitEvent(QStringLiteral("pairing_local_confirmed"),
                  {{"uuid", uuid}, {"code", pending.code}});
        const auto refreshed = pendingPairs_.constFind(uuid);
        if (refreshed == pendingPairs_.cend())
            return true;
        pending = refreshed.value();
    }
    if (pending.remoteConfirmed)
        storePairedPeer(pending.session);
    return true;
}

void Engine::onPairRequest(PeerSession *session)
{
    if (session->trusted()) {
        PendingPair pending;
        pending.uuid = session->uuid();
        pending.session = session;
        pending.code = pendingCode(session);
        pending.createdAt = QDateTime::currentMSecsSinceEpoch();
        pendingPairs_.insert(session->uuid(), pending);
        schedulePairTimeout(session->uuid());
        confirmPair(session->uuid(), true);
        return;
    }
    auto pendingIt = pendingPairs_.find(session->uuid());
    if (pendingIt == pendingPairs_.end() || pendingIt.value().session != session) {
        PendingPair pending;
        pending.uuid = session->uuid();
        pending.session = session;
        pending.code = pendingCode(session);
        pending.createdAt = QDateTime::currentMSecsSinceEpoch();
        pendingIt = pendingPairs_.insert(session->uuid(), pending);
        schedulePairTimeout(session->uuid());
    }
    const PendingPair pending = pendingIt.value();
    emitEvent(QStringLiteral("pairing_request"),
              {{"uuid", session->uuid()},
               {"name", session->name()},
               {"code", pending.code},
               {"role", "responder"}});
    if (options_.autoConfirmPairing)
        confirmPair(session->uuid(), true);
}

void Engine::schedulePairTimeout(const QString &uuid)
{
    QTimer::singleShot(30000, this, [this, uuid] {
        auto it = pendingPairs_.find(uuid);
        if (it == pendingPairs_.end())
            return;
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (now - it.value().createdAt < 30000)
            return;
        PeerSession *session = it.value().session;
        pendingPairs_.erase(it);
        if (session && session->isOpen())
            session->send({{"type", "pair_reject"},
                           {"v", kProtocolVersion},
                           {"reason", "timeout"}});
        emitEvent(QStringLiteral("pairing_rejected"),
                  {{"uuid", uuid}, {"reason", "timeout"}});
    });
}

void Engine::onPairConfirm(PeerSession *session, const QJsonObject &header)
{
    auto it = pendingPairs_.find(session->uuid());
    if (it == pendingPairs_.end() || it.value().session != session)
        return;
    PendingPair pending = it.value();
    const QString code = header.value("code").toString();
    const QString signature = header.value("sig").toString();
    if (code != pending.code
        || !verifyPairConfirm(session->pub(), session->transcript(), code, signature)) {
        emitEvent(QStringLiteral("security"),
                  {{"reason", "bad_pair_confirmation"}, {"uuid", session->uuid()}});
        pendingPairs_.remove(session->uuid());
        session->send({{"type", "error"},
                       {"v", kProtocolVersion},
                       {"code", "identity_mismatch"},
                       {"message", "pair confirmation failed"}});
        return;
    }
    it.value().remoteConfirmed = true;
    pending.remoteConfirmed = true;
    emitEvent(QStringLiteral("pairing_remote_confirmed"),
              {{"uuid", session->uuid()}});
    if (pending.localConfirmed)
        storePairedPeer(session);
}

void Engine::storePairedPeer(PeerSession *session)
{
    Peer peer;
    if (const Peer *existing = peers_.get(session->uuid()))
        peer = *existing;
    peer.uuid = session->uuid();
    peer.name = session->name();
    peer.ed25519Public = session->pub();
    peer.tlsFingerprint = session->tlsFingerprint();
    if (!session->btMac().isEmpty())
        peer.btMac = session->btMac();
    if (peer.pairedAt == 0)
        peer.pairedAt = QDateTime::currentSecsSinceEpoch();
    if (!session->endpoint().isEmpty())
        peer.addEndpoint(session->endpoint());
    peers_.add(peer);
    session->setTrusted(true);
    for (PeerSession *other : sessions_.value(session->uuid()))
        other->setTrusted(true);
    if (settings_.boolean("clipboard_auto_send", false)) {
        lastLocalClipboardHash_.clear();
        QTimer::singleShot(0, this, &Engine::clipboardTick);
    }
    pendingPairs_.remove(session->uuid());
    emitEvent(QStringLiteral("paired"),
              {{"uuid", peer.uuid},
               {"name", peer.name},
               {"transport", session->transport()},
               {"endpoints", stringArray(peer.endpoints)}});
}

bool Engine::forgetPeer(const QString &uuid, bool notifyPeer)
{
    if (notifyPeer) {
        if (PeerSession *session = bestSession(uuid, false))
            session->send({{"type", "unpair"}, {"v", kProtocolVersion}});
    }
    const Peer *existing = peers_.get(uuid);
    const QString name = existing ? existing->name : QString();
    const bool removed = peers_.remove(uuid);
    pendingPairs_.remove(uuid);
    const auto perTransport = sessions_.value(uuid);
    for (PeerSession *session : perTransport) {
        if (session)
            session->close();
    }
    if (removed)
        emitEvent(QStringLiteral("unpaired"), {{"uuid", uuid}, {"name", name}});
    return removed;
}

bool Engine::setPermission(const QString &uuid, const QString &feature, bool allowed)
{
    const bool result = peers_.setPermission(uuid, feature, allowed);
    const Peer *peer = peers_.get(uuid);
    emitEvent(QStringLiteral("peer_update"),
              {{"uuid", uuid},
               {"permissions", peer ? QJsonValue(peer->permissions)
                                    : QJsonValue(QJsonObject())}});
    return result;
}

void Engine::onFrame(PeerSession *session, const QJsonObject &header,
                     const QByteArray &payload)
{
    const QString type = header.value("type").toString();
    if (type.isEmpty())
        return;
    if (type == QStringLiteral("ping")) {
        session->send({{"type", "pong"}, {"ts", header.value("ts")}});
        return;
    }
    if (type == QStringLiteral("pong"))
        return;
    if (type == QStringLiteral("error")) {
        emitEvent(QStringLiteral("peer_error"),
                  {{"peer", session->uuid()},
                   {"code", header.value("code")},
                   {"message", header.value("message").toString().left(300)}});
        return;
    }
    if (type == QStringLiteral("pair_request")) {
        onPairRequest(session);
        return;
    }
    if (type == QStringLiteral("pair_confirm")) {
        onPairConfirm(session, header);
        return;
    }
    if (type == QStringLiteral("pair_reject")) {
        pendingPairs_.remove(session->uuid());
        emitEvent(QStringLiteral("pairing_rejected"), {{"uuid", session->uuid()}});
        return;
    }
    if (type == QStringLiteral("unpair")) {
        const Peer *existing = peers_.get(session->uuid());
        const QString name = existing ? existing->name : QString();
        const bool removed = peers_.remove(session->uuid());
        pendingPairs_.remove(session->uuid());
        const auto perTransport = sessions_.value(session->uuid());
        for (PeerSession *other : perTransport)
            if (other)
                other->close();
        if (removed)
            emitEvent(QStringLiteral("unpaired"),
                      {{"uuid", session->uuid()}, {"name", name}});
        return;
    }

    if (!session->trusted()) {
        sendPeerError(session, QStringLiteral("not_paired"),
                      QStringLiteral("pair this device first"));
        return;
    }
    const Peer *peer = peers_.get(session->uuid());
    if (!peer)
        return;

    if (type == QStringLiteral("notification") || type == QStringLiteral("sms")) {
        const QString feature =
            type == QStringLiteral("notification") ? QStringLiteral("notifications")
                                                   : QStringLiteral("sms");
        if (!peer->allows(feature)) {
            permissionDenied(session, type);
            return;
        }
        onMessage(session, header, type);
        return;
    }
    if (type == QStringLiteral("clipboard")) {
        if (!peer->allows("clipboard")) {
            permissionDenied(session, type);
            return;
        }
        onRemoteClipboard(session, header);
        return;
    }
    if (type == QStringLiteral("command")) {
        onCommand(session, header);
        return;
    }
    if (type == QStringLiteral("command_result")) {
        emitEvent(QStringLiteral("command_result"),
                  {{"peer", session->uuid()},
                   {"cmd", header.value("cmd")},
                   {"ok", header.value("ok").toBool()},
                   {"error", header.value("error")}});
        return;
    }
    if (type == QStringLiteral("reply")) {
        emitEvent(QStringLiteral("reply_received"),
                  {{"peer", session->uuid()},
                   {"msg_id", header.value("msg_id")},
                   {"kind", header.value("kind")},
                   {"text", header.value("text")}});
        return;
    }
    if (type == QStringLiteral("dismiss")) {
        dismissMessage(header.value("msg_id").toString());
        return;
    }
    if (type.startsWith(QStringLiteral("mirror_"))) {
        if (!mirror_)
            return;
        mirror_->handleMessage(session->uuid(), session->name(), type, header,
                               payload, peer->allows("mirror"));
        emit mirrorControlReceived(session->uuid(), type, header, payload);
        return;
    }
    if (type.startsWith(QStringLiteral("file_"))) {
        if (!peer->allows("files")) {
            permissionDenied(session, type);
            return;
        }
        onFileMessage(session, type, header, payload);
        return;
    }
}

void Engine::sendPeerError(PeerSession *session, const QString &code,
                           const QString &message)
{
    if (session)
        session->send({{"type", "error"},
                       {"v", kProtocolVersion},
                       {"code", code},
                       {"message", message}});
}

void Engine::permissionDenied(PeerSession *session, const QString &kind)
{
    sendPeerError(session, QStringLiteral("permission_denied"),
                  QStringLiteral("feature disabled: ") + kind);
}

void Engine::onRemoteClipboard(PeerSession *session, const QJsonObject &header)
{
    const QString text = header.value("text").toString();
    if (text.isEmpty())
        return;
    const QString digest = header.value("hash").toString().isEmpty()
        ? sha256Hex(text.toUtf8())
        : header.value("hash").toString();
    if (digest == lastLocalClipboardHash_ || digest == lastAppliedRemoteHash_)
        return;
    const qint64 ts = static_cast<qint64>(header.value("ts").toDouble());
    if (header.value("sensitive").toBool()
        && !settings_.boolean("sync_passwords", false)) {
        emitEvent(QStringLiteral("clipboard_skipped"),
                  {{"reason", "sensitive"}, {"peer", session->uuid()}});
        return;
    }
    if (text.toUtf8().size() > 100 * 1024)
        return;
    const bool applied = writeClipboard(text);
    lastAppliedRemoteHash_ = digest;
    lastAppliedRemoteTs_ = ts;
    lastLocalClipboardHash_ = digest;
    emitEvent(QStringLiteral("clipboard"),
              {{"peer", session->uuid()},
               {"text", text},
               {"hash", digest},
               {"sensitive", header.value("sensitive").toBool()},
               {"applied", applied}});
}

bool Engine::sendClipboard(const QString &text, const QString &toUuid)
{
    if (text.isEmpty())
        return false;
    const QString digest = sha256Hex(text.toUtf8());
    QList<Peer> targets;
    if (toUuid.isEmpty())
        targets = peers_.all();
    else if (const Peer *peer = peers_.get(toUuid))
        targets.append(*peer);
    int sent = 0;
    for (const Peer &peer : targets) {
        if (!peer.allows("clipboard"))
            continue;
        PeerSession *session = bestSession(peer.uuid);
        if (!session || !session->trusted() || !session->isOpen())
            continue;
        if (session->send({{"type", "clipboard"},
                           {"v", kProtocolVersion},
                           {"text", text},
                           {"hash", digest},
                           {"ts", static_cast<double>(QDateTime::currentMSecsSinceEpoch())},
                           {"sensitive", false}}))
            ++sent;
    }
    lastLocalClipboardHash_ = digest;
    return sent > 0;
}

bool Engine::sendCurrentClipboard(const QString &toUuid)
{
    const ClipboardData clipboard = readClipboard();
    if (!clipboard.valid || clipboard.text.isEmpty())
        return false;
    if (clipboard.sensitive && !settings_.boolean("sync_passwords", false))
        return false;
    return sendClipboard(clipboard.text, toUuid);
}

bool Engine::setClipboardAutoSend(bool enabled)
{
    settings_.set("clipboard_auto_send", enabled);
    if (enabled && running_)
        clipboardTimer_.start();
    else if (!enabled)
        clipboardTimer_.stop();
    return true;
}

void Engine::clipboardTick()
{
    if (!settings_.boolean("clipboard_auto_send", false))
        return;
    const ClipboardData clipboard = readClipboard();
    if (!clipboard.valid || clipboard.text.isEmpty())
        return;
    const QString digest = sha256Hex(clipboard.text.toUtf8());
    if (digest == lastLocalClipboardHash_ || digest == lastAppliedRemoteHash_)
        return;
    lastLocalClipboardHash_ = digest;
    if (clipboard.sensitive && !settings_.boolean("sync_passwords", false)) {
        emitEvent(QStringLiteral("clipboard_skipped"),
                  {{"reason", "password_manager_hint"}});
        return;
    }
    sendClipboard(clipboard.text);
}

void Engine::onMessage(PeerSession *session, const QJsonObject &header,
                       const QString &type)
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QString messageId = header.value("msg_id").toString();
    if (messageId.isEmpty())
        messageId = type + QLatin1Char('-') + QString::number(now);
    QJsonObject record{
        {"msg_id", messageId},
        {"kind", type},
        {"peer", session->uuid()},
        {"peer_name", session->name()},
        {"app", header.value("app")},
        {"app_name", header.value("app_name")},
        {"title", header.value("title").toString().left(300)},
        {"text", header.value("text").toString().left(16000)},
        {"sender", header.value("sender")},
        {"subscription_id", header.value("subscription_id")},
        {"replyable", header.value("replyable").toBool(false)},
        {"received_at", static_cast<double>(now)},
    };
    messages_.insert(messageId, record);
    emitEvent(type, record);
    if (settings_.boolean("notify_desktop", true)) {
        QString title = record.value("app_name").toString();
        if (title.isEmpty())
            title = record.value("sender").toString();
        if (title.isEmpty())
            title = session->name();
        QString body = record.value("title").toString();
        const QString text = record.value("text").toString();
        if (!text.isEmpty())
            body += body.isEmpty() ? text : QStringLiteral("\n") + text;
        QStringList actions;
        if (record.value("replyable").toBool())
            actions << QStringLiteral("reply") << QStringLiteral("Reply");
        actions << QStringLiteral("dismiss") << QStringLiteral("Dismiss");
        sendDesktopNotification(
            title, body, QStringLiteral("LinkDrop"), actions,
            [this, messageId](const QString &action) {
                if (action == QStringLiteral("reply")) {
                    emitEvent(QStringLiteral("notification_action"),
                              {{"msg_id", messageId}, {"action", action}});
                } else if (action == QStringLiteral("dismiss")) {
                    dismissMessage(messageId);
                }
            },
            settings_.boolean("notify_sound", true));
    }
}

bool Engine::dismissMessage(const QString &messageId)
{
    if (messages_.remove(messageId) == 0)
        return false;
    emitEvent(QStringLiteral("message_removed"),
              {{"msg_id", messageId}, {"reason", "dismissed"}});
    return true;
}

bool Engine::replyTo(const QString &messageId, const QString &text)
{
    if (!messages_.contains(messageId))
        return false;
    const QJsonObject record = messages_.value(messageId);
    PeerSession *session = bestSession(record.value("peer").toString());
    if (!session || !session->trusted() || !session->isOpen())
        return false;
    QJsonObject header{
        {"type", "reply"},
        {"v", kProtocolVersion},
        {"msg_id", messageId},
        {"text", text},
        {"kind", record.value("kind")},
    };
    if (record.value("kind").toString() == QStringLiteral("sms"))
        header.insert("to", record.value("sender"));
    if (!session->send(header))
        return false;
    messages_.remove(messageId);
    emitEvent(QStringLiteral("message_removed"),
              {{"msg_id", messageId}, {"reason", "replied"}});
    return true;
}

QJsonObject Engine::message(const QString &messageId) const
{
    return messages_.value(messageId);
}

QStringList Engine::messageIds() const
{
    return messages_.keys();
}

bool Engine::sendNotification(const QString &title, const QString &text,
                              const QString &app, const QString &appName,
                              bool replyable)
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const QString messageId = QStringLiteral("n-%1-%2").arg(now).arg(randomHex(2));
    return broadcast({{"type", "notification"},
                      {"v", kProtocolVersion},
                      {"msg_id", messageId},
                      {"app", app},
                      {"app_name", appName},
                      {"title", title},
                      {"text", text},
                      {"replyable", replyable},
                      {"kind", "notification"},
                      {"posted_at", static_cast<double>(now)}});
}

bool Engine::sendSms(const QString &sender, const QString &text,
                     int subscriptionId)
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const QString messageId = QStringLiteral("s-%1-%2").arg(now).arg(randomHex(2));
    return broadcast({{"type", "sms"},
                      {"v", kProtocolVersion},
                      {"msg_id", messageId},
                      {"sender", sender},
                      {"text", text},
                      {"subscription_id", subscriptionId},
                      {"replyable", true},
                      {"kind", "sms"},
                      {"received_at", static_cast<double>(now)}});
}

bool Engine::broadcast(const QJsonObject &header)
{
    int sent = 0;
    for (const Peer &peer : peers_.all()) {
        PeerSession *session = bestSession(peer.uuid);
        if (!session || !session->trusted() || !session->isOpen())
            continue;
        if (session->send(header))
            ++sent;
    }
    return sent > 0;
}

void Engine::onCommand(PeerSession *session, const QJsonObject &header)
{
    const Peer *peer = peers_.get(session->uuid());
    if (!peer)
        return;
    const QString cmd = header.value("cmd").toString();
    const QString action = header.value("action").toString();
    const QString required =
        cmd == QStringLiteral("lock") ? QStringLiteral("lock") : QStringLiteral("ring");
    if (!peer->allows(required)) {
        permissionDenied(session, cmd);
        return;
    }
    bool ok = true;
    QString error;
    if (!options_.enablePcActions) {
        ok = false;
        error = QStringLiteral("pc_actions_disabled");
    } else if (cmd == QStringLiteral("lock")) {
        const auto result = ::linkdrop::lockPc();
        ok = result.first;
        error = result.second;
    } else if (cmd == QStringLiteral("ring") || cmd == QStringLiteral("find")) {
        if (action == QStringLiteral("stop") || action == QStringLiteral("cancel"))
            ringer_.stop();
        else
            ringer_.start(header.value("duration_s").toInt(60));
    } else {
        ok = false;
        error = QStringLiteral("unsupported command");
    }
    emitEvent(QStringLiteral("command"),
              {{"peer", session->uuid()},
               {"cmd", cmd},
               {"action", action},
               {"ok", ok},
               {"error", error.isEmpty() ? QJsonValue(QJsonValue::Null)
                                         : QJsonValue(error)}});
    session->send({{"type", "command_result"},
                   {"v", kProtocolVersion},
                   {"cmd", cmd},
                   {"action", action},
                   {"ok", ok},
                   {"error", error.isEmpty() ? QJsonValue(QJsonValue::Null)
                                             : QJsonValue(error)}});
}

bool Engine::sendCommand(const QString &uuid, const QString &cmd,
                         const QString &action, int durationSeconds)
{
    const Peer *peer = peers_.get(uuid);
    if (!peer)
        return false;
    const QString required =
        cmd == QStringLiteral("lock") ? QStringLiteral("lock") : QStringLiteral("ring");
    if (!peer->allows(required))
        return false;
    PeerSession *session = bestSession(uuid);
    if (!session || !session->trusted() || !session->isOpen())
        return false;
    return session->send({{"type", "command"},
                          {"v", kProtocolVersion},
                          {"cmd", cmd},
                          {"action", action},
                          {"duration_s", durationSeconds}});
}

bool Engine::ringPhone(const QString &uuid, int durationSeconds)
{
    return sendCommand(uuid, QStringLiteral("ring"), QStringLiteral("start"),
                       durationSeconds);
}

bool Engine::stopRingingPhone(const QString &uuid)
{
    return sendCommand(uuid, QStringLiteral("ring"), QStringLiteral("stop"));
}

bool Engine::lockPhone(const QString &uuid)
{
    return sendCommand(uuid, QStringLiteral("lock"));
}

bool Engine::lockPc(const QString &uuid)
{
    return sendCommand(uuid, QStringLiteral("lock"));
}

bool Engine::findPc(const QString &uuid)
{
    return sendCommand(uuid, QStringLiteral("find"), QStringLiteral("start"));
}

void Engine::onFileMessage(PeerSession *session, const QString &type,
                           const QJsonObject &header, const QByteArray &payload)
{
    if (files_)
        files_->handleMessage(session, type, header, payload);
}

bool Engine::acceptMirror(const QString &uuid, bool remember)
{
    if (remember)
        setPermission(uuid, QStringLiteral("mirror"), true);
    return mirror_ && mirror_->accept(uuid);
}

bool Engine::rejectMirror(const QString &uuid, const QString &reason)
{
    return mirror_ && mirror_->reject(uuid, reason);
}

bool Engine::stopMirror(const QString &uuid, const QString &reason)
{
    return mirror_ && mirror_->stop(uuid, reason);
}

bool Engine::requestMirrorKeyframe(const QString &uuid)
{
    return mirror_ && mirror_->requestKeyframe(uuid);
}

bool Engine::sendFile(const QString &uuid, const QString &path)
{
    const Peer *peer = peers_.get(uuid);
    if (!peer || !peer->allows("files") || !files_)
        return false;
    PeerSession *session = tcpSession(uuid);
    if (!session)
        session = btSession(uuid);
    if (!session || !session->trusted() || !session->isOpen()) {
        scheduleConnect(uuid);
        return false;
    }
    return files_->sendFile(session, path);
}

bool Engine::updateSetting(const QString &key, const QJsonValue &value)
{
    settings_.set(key, value);
    if (key == QStringLiteral("clipboard_auto_send")) {
        if (value.toBool())
            clipboardTimer_.start();
        else
            clipboardTimer_.stop();
    }
    return true;
}

void Engine::heartbeat()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const auto sessionMaps = sessions_;
    for (const auto &perTransport : sessionMaps) {
        for (PeerSession *session : perTransport) {
            if (!session || session->isClosed())
                continue;
            if (now - session->lastReceiveMs() > 60000) {
                session->close();
                continue;
            }
            session->send({{"type", "ping"}, {"ts", static_cast<double>(now)}});
        }
    }
}

void Engine::networkTick()
{
    const auto signature = networkSignature();
    if (signature == lastNetworkSignature_)
        return;
    lastNetworkSignature_ = signature;
    emitEvent(QStringLiteral("network_change"),
              {{"local_ips", stringArray(signature.first)},
               {"gateway", signature.second}});
    sendBeaconNow();
    for (const Peer &peer : peers_.all())
        scheduleConnect(peer.uuid);
}

QJsonArray Engine::peerStatus() const
{
    QJsonArray rows;
    for (const Peer &peer : peers_.all()) {
        const auto perTransport = sessions_.value(peer.uuid);
        QStringList transports;
        for (auto it = perTransport.cbegin(); it != perTransport.cend(); ++it) {
            if (it.value() && it.value()->isOpen())
                transports.append(it.key());
        }
        transports.sort();
        QString status;
        if (!transports.isEmpty()) {
            QStringList labels;
            for (const QString &transport : transports) {
                if (transport == QStringLiteral("wifi"))
                    labels.append(QStringLiteral("Wi-Fi"));
                else if (transport == QStringLiteral("hotspot"))
                    labels.append(QStringLiteral("Hotspot"));
                else if (transport == QStringLiteral("bluetooth"))
                    labels.append(QStringLiteral("Bluetooth"));
                else
                    labels.append(transport);
            }
            status = QStringLiteral("Connected via ") + labels.join(QStringLiteral(" + "));
        } else {
            status = QStringLiteral("Disconnected - searching...");
        }
        rows.append(QJsonObject{
            {"uuid", peer.uuid},
            {"name", peer.name},
            {"status", status},
            {"transports", stringArray(transports)},
            {"trusted", true},
            {"permissions", peer.permissions},
            {"endpoints", stringArray(peer.endpoints)},
        });
    }
    return rows;
}

QJsonArray Engine::unpairedDevices() const
{
    QJsonArray rows;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (auto it = discovered_.cbegin(); it != discovered_.cend(); ++it) {
        if (peers_.get(it.key()))
            continue;
        if (now - static_cast<qint64>(it.value().value("last_seen").toDouble()) > 300000)
            continue;
        rows.append(QJsonObject{
            {"uuid", it.key()},
            {"name", it.value().value("name")},
            {"addresses", it.value().value("addresses")},
            {"port", it.value().value("port")},
            {"source", it.value().value("source")},
        });
    }
    return rows;
}

} // namespace linkdrop

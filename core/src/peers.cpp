#include "linkdrop/peers.h"

#include "linkdrop/settings.h"

#include <QDateTime>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>

namespace linkdrop {

QJsonObject defaultPermissions()
{
    QJsonObject o;
    o.insert("notifications", true);
    o.insert("sms", true);
    o.insert("clipboard", true);
    o.insert("files", true);
    o.insert("ring", true);
    o.insert("lock", true);
    o.insert("mirror", false);
    return o;
}

bool Peer::allows(const QString &feature) const
{
    return permissions.value(feature).toBool(false);
}

void Peer::addEndpoint(const QString &endpoint, int maxEntries)
{
    const QString trimmed = endpoint.trimmed();
    if (trimmed.isEmpty())
        return;
    endpoints.removeAll(trimmed);
    endpoints.prepend(trimmed);
    while (endpoints.size() > maxEntries)
        endpoints.removeLast();
}

QJsonObject Peer::toJson() const
{
    QJsonObject o;
    o.insert("uuid", uuid);
    o.insert("name", name);
    o.insert("ed25519_public", ed25519Public);
    o.insert("tls_fingerprint", tlsFingerprint);
    o.insert("bt_mac", btMac.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(btMac));
    o.insert("paired_at", static_cast<double>(pairedAt));
    o.insert("last_seen", static_cast<double>(lastSeen));
    o.insert("endpoints", QJsonArray::fromStringList(endpoints));
    o.insert("permissions", permissions);
    return o;
}

Peer Peer::fromJson(const QJsonObject &object)
{
    Peer peer;
    peer.uuid = object.value("uuid").toString();
    peer.name = object.value("name").toString(QStringLiteral("unknown"));
    peer.ed25519Public = object.value("ed25519_public").toString();
    peer.tlsFingerprint = object.value("tls_fingerprint").toString();
    peer.btMac = object.value("bt_mac").toString();
    peer.pairedAt = static_cast<qint64>(object.value("paired_at").toDouble());
    peer.lastSeen = static_cast<qint64>(object.value("last_seen").toDouble());
    for (const QJsonValue &value : object.value("endpoints").toArray()) {
        if (value.isString())
            peer.endpoints.append(value.toString());
    }
    const QJsonObject stored = object.value("permissions").toObject();
    for (auto it = stored.begin(); it != stored.end(); ++it) {
        if (peer.permissions.contains(it.key()) && it.value().isBool())
            peer.permissions.insert(it.key(), it.value().toBool());
    }
    return peer;
}

PeerStore::PeerStore(QString path)
    : path_(std::move(path))
{
    load();
}

bool PeerStore::load()
{
    peers_.clear();
    if (path_.isEmpty())
        return true;
    QFile file(path_);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject())
        return false;
    const QJsonObject rawPeers = doc.object().value("peers").toObject();
    for (auto it = rawPeers.begin(); it != rawPeers.end(); ++it) {
        if (!it.value().isObject())
            continue;
        QJsonObject object = it.value().toObject();
        if (object.value("uuid").toString().isEmpty())
            object.insert("uuid", it.key());
        const Peer peer = Peer::fromJson(object);
        if (!peer.uuid.isEmpty() && !peer.ed25519Public.isEmpty())
            peers_.insert(peer.uuid, peer);
    }
    return true;
}

bool PeerStore::save() const
{
    if (path_.isEmpty())
        return false;
    QJsonObject peers;
    for (auto it = peers_.cbegin(); it != peers_.cend(); ++it)
        peers.insert(it.key(), it.value().toJson());
    QJsonObject root;
    root.insert("peers", peers);
    return atomicWriteFile(path_, QJsonDocument(root).toJson(QJsonDocument::Indented));
}

Peer *PeerStore::get(const QString &uuid)
{
    auto it = peers_.find(uuid);
    return it == peers_.end() ? nullptr : &it.value();
}

const Peer *PeerStore::get(const QString &uuid) const
{
    auto it = peers_.constFind(uuid);
    return it == peers_.cend() ? nullptr : &it.value();
}

QList<Peer> PeerStore::all() const
{
    return peers_.values();
}

void PeerStore::add(const Peer &peer)
{
    peers_.insert(peer.uuid, peer);
    save();
}

bool PeerStore::remove(const QString &uuid)
{
    const bool removed = peers_.remove(uuid) > 0;
    if (removed)
        save();
    return removed;
}

void PeerStore::touch(const QString &uuid, const QString &endpoint, const QString &btMac)
{
    Peer *peer = get(uuid);
    if (!peer)
        return;
    peer->lastSeen = QDateTime::currentSecsSinceEpoch();
    if (!endpoint.isEmpty())
        peer->addEndpoint(endpoint);
    if (!btMac.isEmpty() && peer->btMac.isEmpty())
        peer->btMac = btMac;
    save();
}

bool PeerStore::setPermission(const QString &uuid, const QString &feature, bool allowed)
{
    Peer *peer = get(uuid);
    if (!peer || !peer->permissions.contains(feature))
        return false;
    peer->permissions.insert(feature, allowed);
    save();
    return true;
}

} // namespace linkdrop

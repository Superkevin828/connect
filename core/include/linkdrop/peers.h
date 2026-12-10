#pragma once

#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>

namespace linkdrop {

QJsonObject defaultPermissions();

struct Peer {
    QString uuid;
    QString name;
    QString ed25519Public;
    QString tlsFingerprint;
    QString btMac;
    qint64 pairedAt = 0;
    qint64 lastSeen = 0;
    QStringList endpoints;
    QJsonObject permissions = defaultPermissions();

    bool allows(const QString &feature) const;
    void addEndpoint(const QString &endpoint, int maxEntries = 8);
    QJsonObject toJson() const;
    static Peer fromJson(const QJsonObject &object);
};

class PeerStore {
public:
    explicit PeerStore(QString path = {});
    bool load();
    bool save() const;
    Peer *get(const QString &uuid);
    const Peer *get(const QString &uuid) const;
    QList<Peer> all() const;
    void add(const Peer &peer);
    bool remove(const QString &uuid);
    void touch(const QString &uuid, const QString &endpoint = {}, const QString &btMac = {});
    bool setPermission(const QString &uuid, const QString &feature, bool allowed);

private:
    QString path_;
    QMap<QString, Peer> peers_;
};

} // namespace linkdrop

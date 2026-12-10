#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QSslCertificate>
#include <QSslKey>
#include <QString>

#include <stdexcept>

namespace linkdrop {

class IdentityError : public std::runtime_error {
public:
    explicit IdentityError(const QString &message)
        : std::runtime_error(message.toStdString())
    {
    }
};

struct Identity {
    QString configDir;
    QString uuid;
    QString name;
    qint64 createdAt = 0;
    QByteArray ed25519PrivatePem;
    QByteArray ed25519PublicRaw;
    QString ed25519PublicB64;
    QString tlsFingerprint;
    QByteArray tlsPem;
    QByteArray tlsKeyPem;
    QByteArray tlsCertPem;
    QSslCertificate tlsCertificate;
    QSslKey tlsKey;
    QString btMac;

    QJsonObject publicMetadata() const;

    static Identity loadOrCreate(const QString &configDir, const QString &name = {});
    static Identity load(const QString &configDir);
    static Identity create(const QString &configDir, const QString &name = {});
    static Identity reset(const QString &configDir, const QString &name = {});
};

QString detectBluetoothMac();

} // namespace linkdrop

#include "linkdrop/identity.h"

#include "linkdrop/constants.h"
#include "linkdrop/settings.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostInfo>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QUuid>

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>

#include <memory>

namespace linkdrop {
namespace {

using BioPtr = std::unique_ptr<BIO, decltype(&BIO_free)>;
using PkeyPtr = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
using X509Ptr = std::unique_ptr<X509, decltype(&X509_free)>;
using CtxPtr = std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)>;

QByteArray bioBytes(BIO *bio)
{
    char *data = nullptr;
    const long size = BIO_get_mem_data(bio, &data);
    if (size <= 0 || data == nullptr)
        return {};
    return QByteArray(data, static_cast<int>(size));
}

QByteArray pemForPkey(EVP_PKEY *key)
{
    BioPtr bio(BIO_new(BIO_s_mem()), &BIO_free);
    if (!bio)
        return {};
    if (PEM_write_bio_PrivateKey(bio.get(), key, nullptr, nullptr, 0, nullptr, nullptr) != 1)
        return {};
    return bioBytes(bio.get());
}

QByteArray pemForCert(X509 *cert)
{
    BioPtr bio(BIO_new(BIO_s_mem()), &BIO_free);
    if (!bio)
        return {};
    if (PEM_write_bio_X509(bio.get(), cert) != 1)
        return {};
    return bioBytes(bio.get());
}

QByteArray extractPemBlock(const QByteArray &data, const QByteArray &label)
{
    const QByteArray begin = "-----BEGIN " + label + "-----";
    const QByteArray end = "-----END " + label + "-----";
    const int start = data.indexOf(begin);
    if (start < 0)
        return {};
    const int stop = data.indexOf(end, start);
    if (stop < 0)
        return {};
    return data.mid(start, stop + end.size() - start);
}

PkeyPtr readPrivateKey(const QByteArray &pem)
{
    BioPtr bio(BIO_new_mem_buf(pem.constData(), pem.size()), &BIO_free);
    if (!bio)
        return {nullptr, &EVP_PKEY_free};
    return {PEM_read_bio_PrivateKey(bio.get(), nullptr, nullptr, nullptr), &EVP_PKEY_free};
}

X509Ptr readCertificate(const QByteArray &pem)
{
    BioPtr bio(BIO_new_mem_buf(pem.constData(), pem.size()), &BIO_free);
    if (!bio)
        return {nullptr, &X509_free};
    return {PEM_read_bio_X509(bio.get(), nullptr, nullptr, nullptr), &X509_free};
}

QString fingerprintOfCert(X509 *cert)
{
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int length = 0;
    if (X509_digest(cert, EVP_sha256(), digest, &length) != 1)
        return {};
    return QString::fromLatin1(QByteArray(reinterpret_cast<char *>(digest),
                                         static_cast<int>(length))
                                   .toHex());
}

QByteArray rawEd25519Public(EVP_PKEY *key)
{
    size_t length = 0;
    if (EVP_PKEY_get_raw_public_key(key, nullptr, &length) != 1 || length == 0)
        return {};
    QByteArray out(static_cast<int>(length), Qt::Uninitialized);
    if (EVP_PKEY_get_raw_public_key(key, reinterpret_cast<unsigned char *>(out.data()),
                                    &length)
        != 1)
        return {};
    out.resize(static_cast<int>(length));
    return out;
}

PkeyPtr generateEd25519()
{
    CtxPtr ctx(EVP_PKEY_CTX_new_from_name(nullptr, "ED25519", nullptr), &EVP_PKEY_CTX_free);
    if (!ctx || EVP_PKEY_keygen_init(ctx.get()) != 1)
        return {nullptr, &EVP_PKEY_free};
    EVP_PKEY *key = nullptr;
    if (EVP_PKEY_keygen(ctx.get(), &key) != 1)
        return {nullptr, &EVP_PKEY_free};
    return {key, &EVP_PKEY_free};
}

PkeyPtr generateP256()
{
    return {EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "P-256"), &EVP_PKEY_free};
}

struct TlsMaterial {
    QByteArray keyPem;
    QByteArray certPem;
    QByteArray combinedPem;
    QString fingerprint;
};

TlsMaterial generateTls(const QString &uuid)
{
    PkeyPtr key = generateP256();
    if (!key)
        throw IdentityError("cannot generate TLS key");
    X509Ptr cert(X509_new(), &X509_free);
    if (!cert)
        throw IdentityError("cannot allocate TLS certificate");
    X509_set_version(cert.get(), 2);
    ASN1_INTEGER_set(X509_get_serialNumber(cert.get()),
                     static_cast<long>(QRandomGenerator::global()->generate() & 0x7fffffff));
    X509_gmtime_adj(X509_getm_notBefore(cert.get()), -86400L);
    X509_gmtime_adj(X509_getm_notAfter(cert.get()), 3650L * 86400L);
    X509_NAME *subject = X509_get_subject_name(cert.get());
    const QByteArray commonName = QStringLiteral("LinkDrop %1").arg(uuid).toUtf8();
    X509_NAME_add_entry_by_txt(subject, "CN", MBSTRING_UTF8,
                               reinterpret_cast<const unsigned char *>(commonName.constData()),
                               commonName.size(), -1, 0);
    X509_set_issuer_name(cert.get(), subject);
    if (X509_set_pubkey(cert.get(), key.get()) != 1)
        throw IdentityError("cannot set TLS public key");
    if (X509_sign(cert.get(), key.get(), EVP_sha256()) <= 0)
        throw IdentityError("cannot sign TLS certificate");

    TlsMaterial material;
    material.keyPem = pemForPkey(key.get());
    material.certPem = pemForCert(cert.get());
    if (material.keyPem.isEmpty() || material.certPem.isEmpty())
        throw IdentityError("cannot encode TLS identity");
    material.combinedPem = material.keyPem + material.certPem;
    material.fingerprint = fingerprintOfCert(cert.get());
    return material;
}

QString normalizedName(const QString &requested)
{
    QString name = requested.trimmed();
    if (name.isEmpty())
        name = QHostInfo::localHostName();
    if (name.isEmpty())
        name = QStringLiteral("linux-pc");
    return name.left(80);
}

Identity buildIdentity(const QString &configDir, const QString &uuid, const QString &name,
                       qint64 createdAt, EVP_PKEY *edKey, const QByteArray &edPem,
                       const QByteArray &tlsPem, const QByteArray &tlsKeyPem,
                       const QByteArray &tlsCertPem, const QString &fingerprint,
                       const QString &btMac)
{
    Identity identity;
    identity.configDir = configDir;
    identity.uuid = uuid;
    identity.name = name;
    identity.createdAt = createdAt;
    identity.ed25519PrivatePem = edPem;
    identity.ed25519PublicRaw = rawEd25519Public(edKey);
    identity.ed25519PublicB64 =
        QString::fromLatin1(identity.ed25519PublicRaw.toBase64());
    identity.tlsFingerprint = fingerprint;
    identity.tlsPem = tlsPem;
    identity.tlsKeyPem = tlsKeyPem;
    identity.tlsCertPem = tlsCertPem;
    const QList<QSslCertificate> certs = QSslCertificate::fromData(tlsCertPem, QSsl::Pem);
    if (!certs.isEmpty())
        identity.tlsCertificate = certs.first();
    identity.tlsKey = QSslKey(tlsKeyPem, QSsl::Ec, QSsl::Pem, QSsl::PrivateKey);
    identity.btMac = btMac;
    return identity;
}

} // namespace

QString detectBluetoothMac()
{
    QDir dir(QStringLiteral("/sys/class/bluetooth"));
    const QStringList entries = dir.entryList({QStringLiteral("hci*")}, QDir::Dirs);
    for (const QString &entry : entries) {
        QFile file(dir.filePath(entry + QStringLiteral("/address")));
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const QString value = QString::fromLatin1(file.readAll()).trimmed().toUpper();
        if (!value.isEmpty() && value != QStringLiteral("00:00:00:00:00:00"))
            return value;
    }
    return {};
}

QJsonObject Identity::publicMetadata() const
{
    QJsonObject o;
    o.insert("protocol_version", kProtocolVersion);
    o.insert("uuid", uuid);
    o.insert("name", name);
    o.insert("created_at", static_cast<double>(createdAt));
    o.insert("ed25519_public", ed25519PublicB64);
    o.insert("tls_fingerprint", tlsFingerprint);
    o.insert("bt_mac", btMac.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(btMac));
    return o;
}

Identity Identity::create(const QString &configDir, const QString &name)
{
    QDir dir(configDir);
    if (!dir.mkpath(QStringLiteral(".")))
        throw IdentityError("cannot create config directory");
    QFile::setPermissions(configDir,
                          QFileDevice::ReadOwner | QFileDevice::WriteOwner
                              | QFileDevice::ExeOwner);

    const QString uuid =
        QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString displayName = normalizedName(name);
    const qint64 createdAt = QDateTime::currentSecsSinceEpoch();

    PkeyPtr edKey = generateEd25519();
    if (!edKey)
        throw IdentityError("cannot generate Ed25519 key");
    const QByteArray edPem = pemForPkey(edKey.get());
    if (edPem.isEmpty())
        throw IdentityError("cannot encode Ed25519 key");

    const TlsMaterial tls = generateTls(uuid);
    if (!atomicWriteFile(dir.filePath("identity_ed25519.pem"), edPem)
        || !atomicWriteFile(dir.filePath("identity_tls.pem"), tls.combinedPem))
        throw IdentityError("cannot write identity files");

    Identity identity = buildIdentity(configDir, uuid, displayName, createdAt, edKey.get(),
                                      edPem, tls.combinedPem, tls.keyPem, tls.certPem,
                                      tls.fingerprint, detectBluetoothMac());
    if (identity.ed25519PublicB64.isEmpty() || identity.tlsFingerprint.isEmpty()
        || identity.tlsCertificate.isNull() || identity.tlsKey.isNull())
        throw IdentityError("generated identity is incomplete");
    if (!atomicWriteFile(dir.filePath("identity.json"),
                         QJsonDocument(identity.publicMetadata()).toJson(QJsonDocument::Indented)))
        throw IdentityError("cannot write identity.json");
    return identity;
}

Identity Identity::load(const QString &configDir)
{
    const QDir dir(configDir);
    const QString metaPath = dir.filePath("identity.json");
    const QString edPath = dir.filePath("identity_ed25519.pem");
    const QString tlsPath = dir.filePath("identity_tls.pem");

    const bool metaExists = QFileInfo::exists(metaPath);
    const bool edExists = QFileInfo::exists(edPath);
    const bool tlsExists = QFileInfo::exists(tlsPath);
    if (!metaExists && !edExists && !tlsExists)
        throw std::runtime_error("no identity");

    QStringList missing;
    if (!metaExists)
        missing << "identity.json";
    if (!edExists)
        missing << "identity_ed25519.pem";
    if (!tlsExists)
        missing << "identity_tls.pem";
    if (!missing.isEmpty())
        throw IdentityError("identity is incomplete (missing: " + missing.join(", ")
                            + "). Refusing to generate a new identity implicitly.");

    QFile metaFile(metaPath);
    if (!metaFile.open(QIODevice::ReadOnly))
        throw IdentityError("cannot read identity.json");
    const QJsonDocument metaDoc = QJsonDocument::fromJson(metaFile.readAll());
    if (!metaDoc.isObject())
        throw IdentityError("cannot parse identity.json");
    const QJsonObject meta = metaDoc.object();
    if (meta.value("protocol_version").toInt() != kProtocolVersion)
        throw IdentityError("unsupported identity protocol version");

    QFile edFile(edPath);
    if (!edFile.open(QIODevice::ReadOnly))
        throw IdentityError("cannot read Ed25519 key");
    const QByteArray edPem = edFile.readAll();
    PkeyPtr edKey = readPrivateKey(edPem);
    if (!edKey || EVP_PKEY_id(edKey.get()) != EVP_PKEY_ED25519)
        throw IdentityError("identity_ed25519.pem is not an Ed25519 private key");
    const QByteArray rawPublic = rawEd25519Public(edKey.get());
    const QString publicB64 = QString::fromLatin1(rawPublic.toBase64());
    if (publicB64 != meta.value("ed25519_public").toString())
        throw IdentityError("Ed25519 private key does not match identity.json");

    QFile tlsFile(tlsPath);
    if (!tlsFile.open(QIODevice::ReadOnly))
        throw IdentityError("cannot read TLS identity");
    const QByteArray tlsPem = tlsFile.readAll();
    const QByteArray keyPem = extractPemBlock(tlsPem, "PRIVATE KEY");
    const QByteArray certPem = extractPemBlock(tlsPem, "CERTIFICATE");
    if (keyPem.isEmpty() || certPem.isEmpty())
        throw IdentityError("identity_tls.pem is missing its key or certificate");
    PkeyPtr tlsKey = readPrivateKey(keyPem);
    X509Ptr cert = readCertificate(certPem);
    if (!tlsKey || !cert)
        throw IdentityError("cannot load TLS identity");
    const QString fingerprint = fingerprintOfCert(cert.get());
    if (fingerprint != meta.value("tls_fingerprint").toString())
        throw IdentityError("TLS certificate does not match identity.json");

    Identity identity = buildIdentity(
        configDir, meta.value("uuid").toString(), meta.value("name").toString(),
        static_cast<qint64>(meta.value("created_at").toDouble()), edKey.get(), edPem,
        tlsPem, keyPem, certPem, fingerprint, detectBluetoothMac());
    if (identity.tlsCertificate.isNull() || identity.tlsKey.isNull())
        throw IdentityError("cannot initialize TLS identity");
    return identity;
}

Identity Identity::loadOrCreate(const QString &configDir, const QString &name)
{
    try {
        return load(configDir);
    } catch (const std::runtime_error &error) {
        if (QString::fromUtf8(error.what()) != QStringLiteral("no identity"))
            throw;
        return create(configDir, name);
    }
}

Identity Identity::reset(const QString &configDir, const QString &name)
{
    const QStringList files{"identity.json", "identity_ed25519.pem", "identity_tls.pem"};
    for (const QString &file : files)
        QFile::remove(QDir(configDir).filePath(file));
    return create(configDir, name);
}

} // namespace linkdrop

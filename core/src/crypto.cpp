#include "linkdrop/crypto.h"

#include <QCryptographicHash>
#include <QSslCertificate>
#include <QSslSocket>

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include <algorithm>
#include <memory>

namespace linkdrop {
namespace {

QByteArray digest(const QByteArray &data)
{
    return QCryptographicHash::hash(data, QCryptographicHash::Sha256);
}

QByteArray signBytes(const Identity &identity, const QByteArray &message)
{
    BIO *bio = BIO_new_mem_buf(identity.ed25519PrivatePem.constData(),
                               identity.ed25519PrivatePem.size());
    if (!bio)
        return {};
    EVP_PKEY *key = PEM_read_bio_PrivateKey(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
    if (!key)
        return {};
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    if (!ctx) {
        EVP_PKEY_free(key);
        return {};
    }
    QByteArray signature;
    if (EVP_DigestSignInit(ctx, nullptr, nullptr, nullptr, key) == 1) {
        size_t length = 0;
        if (EVP_DigestSign(ctx, nullptr, &length,
                           reinterpret_cast<const unsigned char *>(message.constData()),
                           static_cast<size_t>(message.size()))
                == 1
            && length > 0) {
            signature.resize(static_cast<int>(length));
            if (EVP_DigestSign(ctx, reinterpret_cast<unsigned char *>(signature.data()),
                               &length,
                               reinterpret_cast<const unsigned char *>(message.constData()),
                               static_cast<size_t>(message.size()))
                != 1) {
                signature.clear();
            } else {
                signature.resize(static_cast<int>(length));
            }
        }
    }
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(key);
    return signature;
}

bool verifyBytes(const QString &publicB64, const QByteArray &message,
                 const QString &signatureB64)
{
    const QByteArray publicRaw = QByteArray::fromBase64(publicB64.toLatin1());
    const QByteArray signature = QByteArray::fromBase64(signatureB64.toLatin1());
    if (publicRaw.size() != 32 || signature.isEmpty())
        return false;
    EVP_PKEY *key = EVP_PKEY_new_raw_public_key(
        EVP_PKEY_ED25519, nullptr,
        reinterpret_cast<const unsigned char *>(publicRaw.constData()), publicRaw.size());
    if (!key)
        return false;
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    bool ok = false;
    if (ctx && EVP_DigestVerifyInit(ctx, nullptr, nullptr, nullptr, key) == 1) {
        ok = EVP_DigestVerify(
                 ctx, reinterpret_cast<const unsigned char *>(signature.constData()),
                 static_cast<size_t>(signature.size()),
                 reinterpret_cast<const unsigned char *>(message.constData()),
                 static_cast<size_t>(message.size()))
            == 1;
    }
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(key);
    return ok;
}

} // namespace

QString b64e(const QByteArray &data)
{
    return QString::fromLatin1(data.toBase64());
}

QByteArray b64d(const QString &text)
{
    return QByteArray::fromBase64(text.toLatin1());
}

QString sha256Hex(const QByteArray &data)
{
    return QString::fromLatin1(digest(data).toHex());
}

QString sortedPairMaterial(const QString &uuidA, const QString &pubA, const QString &fpA,
                           const QString &uuidB, const QString &pubB, const QString &fpB)
{
    QStringList entries{uuidA + ":" + pubA + ":" + fpA, uuidB + ":" + pubB + ":" + fpB};
    std::sort(entries.begin(), entries.end());
    return entries.join('|');
}

QString derivePairCode(const QString &uuidA, const QString &pubA, const QString &fpA,
                       const QString &uuidB, const QString &pubB, const QString &fpB)
{
    const QByteArray material =
        ("linkdrop-pair-v1|" + sortedPairMaterial(uuidA, pubA, fpA, uuidB, pubB, fpB))
            .toUtf8();
    const QByteArray hash = digest(material);
    quint64 value = 0;
    for (int i = 0; i < 8; ++i)
        value = (value << 8) | static_cast<unsigned char>(hash.at(i));
    return QStringLiteral("%1").arg(value % 1000000ULL, 6, 10, QLatin1Char('0'));
}

QByteArray sessionTranscript(const QString &clientUuid, const QString &serverUuid,
                             const QByteArray &clientNonce, const QByteArray &serverNonce,
                             const QString &clientFingerprint,
                             const QString &serverFingerprint)
{
    const QString material = QStringList{QStringLiteral("linkdrop-auth-v1"), clientUuid,
                                         serverUuid, b64e(clientNonce), b64e(serverNonce),
                                         clientFingerprint, serverFingerprint}
                                 .join('|');
    return digest(material.toUtf8());
}

QString signAuth(const Identity &identity, const QByteArray &transcript)
{
    return b64e(signBytes(identity,
                          ("linkdrop-auth-v1|" + QString::fromLatin1(transcript.toHex()))
                              .toUtf8()));
}

bool verifyAuth(const QString &publicB64, const QByteArray &transcript,
                const QString &signatureB64)
{
    return verifyBytes(publicB64,
                       ("linkdrop-auth-v1|" + QString::fromLatin1(transcript.toHex()))
                           .toUtf8(),
                       signatureB64);
}

QString signPairConfirm(const Identity &identity, const QByteArray &transcript,
                        const QString &code)
{
    return b64e(signBytes(
        identity, ("linkdrop-pair-confirm-v1|"
                   + QString::fromLatin1(transcript.toHex()) + "|" + code)
                      .toUtf8()));
}

bool verifyPairConfirm(const QString &publicB64, const QByteArray &transcript,
                       const QString &code, const QString &signatureB64)
{
    return verifyBytes(publicB64,
                       ("linkdrop-pair-confirm-v1|"
                        + QString::fromLatin1(transcript.toHex()) + "|" + code)
                           .toUtf8(),
                       signatureB64);
}

QSslConfiguration makeClientSslConfiguration(const Identity &identity)
{
    QSslConfiguration config = QSslConfiguration::defaultConfiguration();
    config.setPeerVerifyMode(QSslSocket::VerifyNone);
    config.setProtocol(QSsl::TlsV1_2OrLater);
    config.setLocalCertificate(identity.tlsCertificate);
    config.setLocalCertificateChain({identity.tlsCertificate});
    config.setPrivateKey(identity.tlsKey);
    config.setCaCertificates({});
    return config;
}

QSslConfiguration makeServerSslConfiguration(const Identity &identity)
{
    QSslConfiguration config = QSslConfiguration::defaultConfiguration();
    config.setPeerVerifyMode(QSslSocket::VerifyNone);
    config.setProtocol(QSsl::TlsV1_2OrLater);
    config.setLocalCertificate(identity.tlsCertificate);
    config.setLocalCertificateChain({identity.tlsCertificate});
    config.setPrivateKey(identity.tlsKey);
    config.setCaCertificates({});
    return config;
}

QString peerCertificateFingerprint(QSslSocket *socket)
{
    if (!socket)
        return {};
    const QSslCertificate certificate = socket->peerCertificate();
    if (certificate.isNull())
        return {};
    return QString::fromLatin1(certificate.digest(QCryptographicHash::Sha256).toHex());
}

} // namespace linkdrop

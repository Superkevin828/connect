#pragma once

#include "linkdrop/identity.h"

#include <QByteArray>
#include <QString>
#include <QSslConfiguration>

class QSslSocket;

namespace linkdrop {

QString b64e(const QByteArray &data);
QByteArray b64d(const QString &text);
QString sha256Hex(const QByteArray &data);

QString sortedPairMaterial(const QString &uuidA, const QString &pubA, const QString &fpA,
                           const QString &uuidB, const QString &pubB, const QString &fpB);
QString derivePairCode(const QString &uuidA, const QString &pubA, const QString &fpA,
                       const QString &uuidB, const QString &pubB, const QString &fpB);

QByteArray sessionTranscript(const QString &clientUuid, const QString &serverUuid,
                             const QByteArray &clientNonce, const QByteArray &serverNonce,
                             const QString &clientFingerprint,
                             const QString &serverFingerprint);

QString signAuth(const Identity &identity, const QByteArray &transcript);
bool verifyAuth(const QString &publicB64, const QByteArray &transcript,
                const QString &signatureB64);
QString signPairConfirm(const Identity &identity, const QByteArray &transcript,
                        const QString &code);
bool verifyPairConfirm(const QString &publicB64, const QByteArray &transcript,
                       const QString &code, const QString &signatureB64);

QSslConfiguration makeClientSslConfiguration(const Identity &identity);
QSslConfiguration makeServerSslConfiguration(const Identity &identity);
QString peerCertificateFingerprint(QSslSocket *socket);

} // namespace linkdrop

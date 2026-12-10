#pragma once

#include "linkdrop/settings.h"

#include <QPair>
#include <QString>
#include <QStringList>

#include <optional>

namespace linkdrop {

struct Endpoint {
    QString host;
    quint16 port = 0;
};

QString defaultGateway();
QStringList localIpv4Addresses();
QString primaryLocalIp();
QPair<QStringList, QString> networkSignature();
bool isHotspotIp(const QString &ip, const QStringList &extra = {});
bool isInHotspotRange(const QString &ip);
QString classifyLink(const QString &peerIp, const QString &gateway,
                     const QStringList &hotspotIps = {});
QStringList gatewayCandidates(const Settings &settings);
QString formatEndpoint(const QString &host, quint16 port);
std::optional<Endpoint> parseEndpoint(const QString &value);

} // namespace linkdrop

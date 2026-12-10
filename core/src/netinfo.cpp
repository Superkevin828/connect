#include "linkdrop/netinfo.h"

#include <QFile>
#include <QHostAddress>
#include <QNetworkInterface>

#include <algorithm>

namespace linkdrop {
namespace {

QString ipv4FromProcHex(const QString &hex)
{
    bool ok = false;
    const quint32 value = hex.toUInt(&ok, 16);
    if (!ok)
        return {};
    const quint32 a = value & 0xff;
    const quint32 b = (value >> 8) & 0xff;
    const quint32 c = (value >> 16) & 0xff;
    const quint32 d = (value >> 24) & 0xff;
    return QStringLiteral("%1.%2.%3.%4").arg(a).arg(b).arg(c).arg(d);
}

quint32 ipv4Value(const QString &ip)
{
    QHostAddress address(ip);
    if (address.protocol() != QAbstractSocket::IPv4Protocol)
        return 0;
    return address.toIPv4Address();
}

bool inCidr(quint32 ip, quint32 network, int prefix)
{
    const quint32 mask = prefix == 0 ? 0 : (0xffffffffu << (32 - prefix));
    return (ip & mask) == (network & mask);
}

} // namespace

QString defaultGateway()
{
    QFile file(QStringLiteral("/proc/net/route"));
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const QList<QByteArray> lines = file.readAll().split('\n');
    bool found = false;
    int bestMetric = 0;
    QString best;
    for (int i = 1; i < lines.size(); ++i) {
        const QList<QByteArray> parts = lines.at(i).simplified().split(' ');
        if (parts.size() < 8)
            continue;
        if (parts.at(1) != "00000000")
            continue;
        bool flagsOk = false;
        const int flags = parts.at(3).toInt(&flagsOk, 16);
        if (!flagsOk || !(flags & 0x2))
            continue;
        const QString gateway = ipv4FromProcHex(QString::fromLatin1(parts.at(2)));
        if (gateway.isEmpty() || gateway.startsWith(QStringLiteral("0.")))
            continue;
        bool metricOk = false;
        const int metric = parts.at(6).toInt(&metricOk);
        if (!found || (metricOk && metric < bestMetric)) {
            found = true;
            bestMetric = metricOk ? metric : 0;
            best = gateway;
        }
    }
    return best;
}

QStringList localIpv4Addresses()
{
    QStringList addresses;
    for (const QHostAddress &address : QNetworkInterface::allAddresses()) {
        if (address.protocol() != QAbstractSocket::IPv4Protocol)
            continue;
        const QString ip = address.toString();
        if (ip.startsWith(QStringLiteral("169.254.")))
            continue;
        if (!addresses.contains(ip))
            addresses.append(ip);
    }
    if (addresses.isEmpty())
        addresses.append(QStringLiteral("127.0.0.1"));
    std::sort(addresses.begin(), addresses.end());
    return addresses;
}

QString primaryLocalIp()
{
    const QStringList addresses = localIpv4Addresses();
    for (const QString &ip : addresses) {
        if (!ip.startsWith(QStringLiteral("127.")))
            return ip;
    }
    return addresses.isEmpty() ? QString() : addresses.first();
}

QPair<QStringList, QString> networkSignature()
{
    return {localIpv4Addresses(), defaultGateway()};
}

bool isHotspotIp(const QString &ip, const QStringList &extra)
{
    if (ip.isEmpty())
        return false;
    if (extra.contains(ip))
        return true;
    return ip.startsWith(QStringLiteral("192.168.43."))
        || ip.startsWith(QStringLiteral("192.168.137."))
        || ip.startsWith(QStringLiteral("10.42."))
        || ip.startsWith(QStringLiteral("172.20.10."));
}

bool isInHotspotRange(const QString &ip)
{
    const quint32 value = ipv4Value(ip);
    if (value == 0)
        return false;
    return inCidr(value, ipv4Value(QStringLiteral("192.168.43.0")), 24)
        || inCidr(value, ipv4Value(QStringLiteral("192.168.137.0")), 24)
        || inCidr(value, ipv4Value(QStringLiteral("10.42.0.0")), 24)
        || inCidr(value, ipv4Value(QStringLiteral("172.20.10.0")), 28);
}

QString classifyLink(const QString &peerIp, const QString &gateway,
                     const QStringList &hotspotIps)
{
    if (peerIp.isEmpty())
        return QStringLiteral("wifi");
    QHostAddress address(peerIp);
    if (address.isLoopback())
        return QStringLiteral("wifi");
    if (!gateway.isEmpty() && peerIp == gateway)
        return QStringLiteral("hotspot");
    if (isHotspotIp(peerIp, hotspotIps))
        return QStringLiteral("hotspot");
    if (isInHotspotRange(peerIp))
        return QStringLiteral("hotspot");
    for (const QString &own : localIpv4Addresses()) {
        if (isInHotspotRange(own))
            return QStringLiteral("hotspot");
    }
    return QStringLiteral("wifi");
}

QStringList gatewayCandidates(const Settings &settings)
{
    QStringList candidates;
    if (settings.boolean("known_gateway_probe", true)) {
        const QString gateway = defaultGateway();
        if (!gateway.isEmpty())
            candidates.append(gateway);
    }
    for (const QString &ip : settings.stringList("hotspot_ips")) {
        if (!candidates.contains(ip))
            candidates.append(ip);
    }
    for (const QString &ip : settings.stringList("extra_probe_hosts")) {
        if (!candidates.contains(ip))
            candidates.append(ip);
    }
    return candidates;
}

QString formatEndpoint(const QString &host, quint16 port)
{
    if (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('[')))
        return QStringLiteral("[%1]:%2").arg(host).arg(port);
    return QStringLiteral("%1:%2").arg(host).arg(port);
}

std::optional<Endpoint> parseEndpoint(const QString &value)
{
    const QString text = value.trimmed();
    if (text.isEmpty())
        return std::nullopt;
    if (text.startsWith(QLatin1Char('['))) {
        const int close = text.indexOf(QLatin1Char(']'));
        if (close < 0 || close + 1 >= text.size() || text.at(close + 1) != QLatin1Char(':'))
            return std::nullopt;
        bool ok = false;
        const int port = text.mid(close + 2).toInt(&ok);
        if (!ok || port <= 0 || port > 65535)
            return std::nullopt;
        return Endpoint{text.mid(1, close - 1), static_cast<quint16>(port)};
    }
    const int colon = text.lastIndexOf(QLatin1Char(':'));
    if (colon <= 0)
        return std::nullopt;
    bool ok = false;
    const int port = text.mid(colon + 1).toInt(&ok);
    if (!ok || port <= 0 || port > 65535)
        return std::nullopt;
    return Endpoint{text.left(colon), static_cast<quint16>(port)};
}

} // namespace linkdrop

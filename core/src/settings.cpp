#include "linkdrop/settings.h"

#include "linkdrop/constants.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>

#include <cstdlib>

namespace linkdrop {
namespace {

QJsonObject defaultSettings()
{
    QJsonObject o;
    o.insert("port", kAppPort);
    o.insert("discovery_port", kDiscoveryPort);
    o.insert("bind_host", "0.0.0.0");
    o.insert("device_name", "");
    o.insert("enable_udp", true);
    o.insert("enable_mdns", true);
    o.insert("enable_bt", true);
    o.insert("bt_channel", kBtChannel);
    o.insert("extra_probe_hosts", QJsonArray());
    o.insert("extra_probe_endpoints", QJsonArray());
    o.insert("hotspot_ips", QJsonArray{"192.168.43.1", "192.168.137.1", "10.42.0.1", "172.20.10.1"});
    o.insert("clipboard_auto_send", false);
    o.insert("sync_passwords", false);
    o.insert("downloads_dir", "");
    o.insert("auto_accept_files", true);
    o.insert("notify_desktop", true);
    o.insert("notify_sound", true);
    o.insert("ring_duration", 120);
    o.insert("close_to_tray", true);
    o.insert("start_minimized", false);
    o.insert("log_level", "INFO");
    o.insert("reconnect_interval", 8.0);
    o.insert("network_poll_interval", 3.0);
    o.insert("known_gateway_probe", true);
    return o;
}

} // namespace

QString defaultConfigDir()
{
    const QByteArray env = qgetenv("LINKDROP_CONFIG_DIR");
    if (!env.isEmpty())
        return QDir::cleanPath(QString::fromLocal8Bit(env));
    const QString xdg = qEnvironmentVariable("XDG_CONFIG_HOME");
    const QString base = xdg.isEmpty() ? QDir::homePath() + "/.config" : xdg;
    return QDir(base).filePath("linkdrop");
}

QString defaultDownloadsDir()
{
    const QByteArray env = qgetenv("LINKDROP_DOWNLOAD_DIR");
    if (!env.isEmpty())
        return QDir::cleanPath(QString::fromLocal8Bit(env));
    const QString downloads = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    if (!downloads.isEmpty())
        return downloads;
    return QDir::homePath();
}

bool atomicWriteFile(const QString &path, const QByteArray &data, int mode)
{
    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath()))
        return false;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    if (file.write(data) != data.size()) {
        file.cancelWriting();
        return false;
    }
    file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                        | (mode == 0644 ? QFileDevice::ReadGroup | QFileDevice::ReadOther
                                        : QFileDevice::Permissions()));
    if (!file.commit())
        return false;
    QFile::setPermissions(path, static_cast<QFileDevice::Permissions>(
        mode == 0644 ? (QFileDevice::ReadOwner | QFileDevice::WriteOwner
                        | QFileDevice::ReadGroup | QFileDevice::ReadOther)
                     : (QFileDevice::ReadOwner | QFileDevice::WriteOwner)));
    return true;
}

Settings::Settings()
    : values_(defaultSettings())
{
    if (string("downloads_dir").isEmpty())
        values_.insert("downloads_dir", defaultDownloadsDir());
}

Settings::Settings(const QJsonObject &values, QString path)
    : values_(defaultSettings())
    , path_(std::move(path))
{
    for (auto it = values.begin(); it != values.end(); ++it)
        values_.insert(it.key(), it.value());
    if (string("downloads_dir").isEmpty())
        values_.insert("downloads_dir", defaultDownloadsDir());
}

Settings Settings::load(const QString &path)
{
    QJsonObject values;
    QFile file(path);
    if (file.open(QIODevice::ReadOnly)) {
        const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
        if (doc.isObject())
            values = doc.object();
    }
    return Settings(values, path);
}

QJsonValue Settings::raw(const QString &key) const
{
    return values_.value(key);
}

QString Settings::string(const QString &key, const QString &fallback) const
{
    const QJsonValue v = values_.value(key);
    return v.isString() ? v.toString() : fallback;
}

int Settings::integer(const QString &key, int fallback) const
{
    const QJsonValue v = values_.value(key);
    return v.isDouble() ? v.toInt() : fallback;
}

qint64 Settings::integer64(const QString &key, qint64 fallback) const
{
    const QJsonValue v = values_.value(key);
    return v.isDouble() ? static_cast<qint64>(v.toDouble()) : fallback;
}

bool Settings::boolean(const QString &key, bool fallback) const
{
    const QJsonValue v = values_.value(key);
    return v.isBool() ? v.toBool() : fallback;
}

double Settings::number(const QString &key, double fallback) const
{
    const QJsonValue v = values_.value(key);
    return v.isDouble() ? v.toDouble() : fallback;
}

QStringList Settings::stringList(const QString &key) const
{
    QStringList out;
    const QJsonArray a = values_.value(key).toArray();
    for (const QJsonValue &v : a) {
        if (v.isString())
            out.append(v.toString());
    }
    return out;
}

void Settings::set(const QString &key, const QJsonValue &value, bool saveNow)
{
    values_.insert(key, value);
    if (saveNow)
        save();
}

void Settings::save() const
{
    if (path_.isEmpty())
        return;
    atomicWriteFile(path_,
                    QJsonDocument(values_).toJson(QJsonDocument::Indented));
}

QString Settings::downloadsPath() const
{
    QString path = string("downloads_dir");
    if (path.isEmpty())
        path = defaultDownloadsDir();
    if (path == QStringLiteral("~") || path.startsWith(QStringLiteral("~/")))
        path = QDir::home().absoluteFilePath(path.mid(2));
    else if (!QDir::isAbsolutePath(path))
        path = QDir::home().absoluteFilePath(path);
    path = QDir::cleanPath(path);
    QDir().mkpath(path);
    return path;
}

} // namespace linkdrop

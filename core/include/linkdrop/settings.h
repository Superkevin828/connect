#pragma once

#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QStringList>

namespace linkdrop {

QString defaultConfigDir();
QString defaultDownloadsDir();
bool atomicWriteFile(const QString &path, const QByteArray &data, int mode = 0600);

class Settings {
public:
    Settings();
    explicit Settings(const QJsonObject &values, QString path = {});

    static Settings load(const QString &path);

    QJsonValue raw(const QString &key) const;
    QString string(const QString &key, const QString &fallback = {}) const;
    int integer(const QString &key, int fallback = 0) const;
    qint64 integer64(const QString &key, qint64 fallback = 0) const;
    bool boolean(const QString &key, bool fallback = false) const;
    double number(const QString &key, double fallback = 0.0) const;
    QStringList stringList(const QString &key) const;

    void set(const QString &key, const QJsonValue &value, bool save = true);
    void save() const;

    QString path() const { return path_; }
    QString downloadsPath() const;
    QJsonObject values() const { return values_; }

private:
    QJsonObject values_;
    QString path_;
};

} // namespace linkdrop

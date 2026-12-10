#pragma once

#include <QJsonObject>
#include <QObject>
#include <QString>

namespace linkdrop {

struct Identity;

class AvahiDiscovery : public QObject {
    Q_OBJECT
public:
    explicit AvahiDiscovery(QObject *parent = nullptr);
    ~AvahiDiscovery() override;

    bool start(const Identity &identity, quint16 port, QString *error = nullptr);
    void stop();
    bool isRunning() const;

signals:
    void serviceResolved(const QJsonObject &info);
    void errorOccurred(const QString &message);

private:
    class Worker;
    Worker *worker_ = nullptr;
};

} // namespace linkdrop

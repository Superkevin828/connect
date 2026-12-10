#include "linkdrop/avahi_discovery.h"

#include "linkdrop/constants.h"
#include "linkdrop/identity.h"

#include <QByteArray>
#include <QJsonArray>
#include <QMap>
#include <QThread>

#include <avahi-client/client.h>
#include <avahi-client/lookup.h>
#include <avahi-client/publish.h>
#include <avahi-common/address.h>
#include <avahi-common/error.h>
#include <avahi-common/malloc.h>
#include <avahi-common/simple-watch.h>
#include <avahi-common/strlst.h>

#include <atomic>

namespace linkdrop {

class AvahiDiscovery::Worker : public QThread {
    Q_OBJECT
public:
    Worker(QString uuid, QString name, QString pub, QString fingerprint, quint16 port)
        : uuid_(std::move(uuid))
        , name_(std::move(name))
        , pub_(std::move(pub))
        , fingerprint_(std::move(fingerprint))
        , port_(port)
    {
    }

    ~Worker() override
    {
        requestStop();
        wait(3000);
    }

    void requestStop()
    {
        stopping_.store(true);
        AvahiSimplePoll *poll = poll_.load();
        if (poll) {
            avahi_simple_poll_quit(poll);
            avahi_simple_poll_wakeup(poll);
        }
    }

signals:
    void resolved(const QJsonObject &info);
    void failed(const QString &message);

protected:
    void run() override
    {
        AvahiSimplePoll *poll = avahi_simple_poll_new();
        if (!poll) {
            emit failed(QStringLiteral("mDNS failed to create Avahi poll"));
            return;
        }
        poll_.store(poll);
        int error = 0;
        client_ = avahi_client_new(avahi_simple_poll_get(poll), AVAHI_CLIENT_NO_FAIL,
                                   &Worker::clientCallback, this, &error);
        if (!client_) {
            emit failed(QStringLiteral("mDNS failed to start Avahi: %1")
                            .arg(QString::fromUtf8(avahi_strerror(error))));
        } else {
            avahi_simple_poll_loop(poll);
        }
        if (group_) {
            avahi_entry_group_free(group_);
            group_ = nullptr;
        }
        if (browser_) {
            avahi_service_browser_free(browser_);
            browser_ = nullptr;
        }
        if (client_) {
            avahi_client_free(client_);
            client_ = nullptr;
        }
        poll_.store(nullptr);
        avahi_simple_poll_free(poll);
    }

private:
    static void clientCallback(AvahiClient *client, AvahiClientState state, void *userdata)
    {
        auto *worker = static_cast<Worker *>(userdata);
        if (state == AVAHI_CLIENT_FAILURE) {
            emit worker->failed(QStringLiteral("mDNS Avahi client failure: %1")
                                    .arg(QString::fromUtf8(
                                        avahi_strerror(avahi_client_errno(client)))));
            return;
        }
        if (state == AVAHI_CLIENT_S_RUNNING && !worker->group_)
            worker->publish(client);
    }

    static void entryGroupCallback(AvahiEntryGroup *, AvahiEntryGroupState state,
                                   void *userdata)
    {
        auto *worker = static_cast<Worker *>(userdata);
        if (state == AVAHI_ENTRY_GROUP_FAILURE)
            emit worker->failed(QStringLiteral("mDNS registration failed"));
        Q_UNUSED(worker);
    }

    void publish(AvahiClient *client)
    {
        group_ = avahi_entry_group_new(client, &Worker::entryGroupCallback, this);
        if (!group_) {
            emit failed(QStringLiteral("mDNS cannot create service group"));
            return;
        }
        QString shortUuid = uuid_;
        shortUuid.remove('-');
        shortUuid = shortUuid.left(8);
        const QString instance = QStringLiteral("LinkDrop-%1").arg(shortUuid);
        AvahiStringList *txt = nullptr;
        const QList<QPair<QString, QString>> values{
            {"uuid", uuid_},
            {"name", name_},
            {"pub", pub_},
            {"fp", fingerprint_},
            {"v", QString::number(kProtocolVersion)},
            {"port", QString::number(port_)},
        };
        for (const auto &pair : values) {
            const QByteArray key = pair.first.toUtf8();
            const QByteArray value = pair.second.toUtf8();
            txt = avahi_string_list_add_pair(txt, key.constData(), value.constData());
        }
        const QByteArray instanceUtf8 = instance.toUtf8();
        const QByteArray typeUtf8 = kServiceType.toUtf8();
        int error = avahi_entry_group_add_service_strlst(
            group_, AVAHI_IF_UNSPEC, AVAHI_PROTO_UNSPEC, static_cast<AvahiPublishFlags>(0),
            instanceUtf8.constData(), typeUtf8.constData(), nullptr, nullptr, port_, txt);
        if (txt)
            avahi_string_list_free(txt);
        if (error < 0) {
            emit failed(QStringLiteral("mDNS registration failed: %1")
                            .arg(QString::fromUtf8(avahi_strerror(error))));
            avahi_entry_group_free(group_);
            group_ = nullptr;
            return;
        }
        error = avahi_entry_group_commit(group_);
        if (error < 0)
            emit failed(QStringLiteral("mDNS commit failed: %1")
                            .arg(QString::fromUtf8(avahi_strerror(error))));

        browser_ = avahi_service_browser_new(
            client, AVAHI_IF_UNSPEC, AVAHI_PROTO_UNSPEC, typeUtf8.constData(), nullptr,
            static_cast<AvahiLookupFlags>(0), &Worker::browseCallback, this);
        if (!browser_)
            emit failed(QStringLiteral("mDNS browse failed"));
    }

    static void browseCallback(AvahiServiceBrowser *, AvahiIfIndex interface,
                               AvahiProtocol protocol, AvahiBrowserEvent event,
                               const char *name, const char *type, const char *domain,
                               AvahiLookupResultFlags, void *userdata)
    {
        auto *worker = static_cast<Worker *>(userdata);
        if (event == AVAHI_BROWSER_NEW) {
            avahi_service_resolver_new(worker->client_, interface, protocol, name, type,
                                       domain, AVAHI_PROTO_UNSPEC,
                                       static_cast<AvahiLookupFlags>(0),
                                       &Worker::resolveCallback, worker);
        } else if (event == AVAHI_BROWSER_FAILURE) {
            emit worker->failed(QStringLiteral("mDNS browse failure"));
        }
    }

    static void resolveCallback(AvahiServiceResolver *resolver, AvahiIfIndex,
                                AvahiProtocol, AvahiResolverEvent event, const char *name,
                                const char *, const char *, const char *hostName,
                                const AvahiAddress *address, uint16_t port,
                                AvahiStringList *txt, AvahiLookupResultFlags,
                                void *userdata)
    {
        auto *worker = static_cast<Worker *>(userdata);
        if (event != AVAHI_RESOLVER_FOUND) {
            avahi_service_resolver_free(resolver);
            return;
        }
        QMap<QString, QString> properties;
        for (AvahiStringList *item = txt; item; item = item->next) {
            const QByteArray pair(reinterpret_cast<const char *>(item->text),
                                  static_cast<int>(item->size));
            const int equals = pair.indexOf('=');
            if (equals <= 0)
                continue;
            properties.insert(QString::fromUtf8(pair.left(equals)),
                              QString::fromUtf8(pair.mid(equals + 1)));
        }
        const QString uuid = properties.value(QStringLiteral("uuid"));
        if (!uuid.isEmpty() && uuid != worker->uuid_) {
            char addressText[AVAHI_ADDRESS_STR_MAX] = {};
            avahi_address_snprint(addressText, sizeof(addressText), address);
            QJsonObject info;
            info.insert("uuid", uuid);
            info.insert("name", properties.value(QStringLiteral("name"),
                                                 QString::fromUtf8(name)));
            info.insert("pub", properties.value(QStringLiteral("pub")));
            info.insert("fp", properties.value(QStringLiteral("fp")));
            info.insert("port", static_cast<int>(port));
            info.insert("addresses",
                        QJsonArray{QString::fromUtf8(addressText)});
            info.insert("host", QString::fromUtf8(hostName));
            info.insert("source", QStringLiteral("mdns"));
            emit worker->resolved(info);
        }
        avahi_service_resolver_free(resolver);
    }

    QString uuid_;
    QString name_;
    QString pub_;
    QString fingerprint_;
    quint16 port_ = 0;
    std::atomic_bool stopping_{false};
    std::atomic<AvahiSimplePoll *> poll_{nullptr};
    AvahiClient *client_ = nullptr;
    AvahiEntryGroup *group_ = nullptr;
    AvahiServiceBrowser *browser_ = nullptr;
};

AvahiDiscovery::AvahiDiscovery(QObject *parent)
    : QObject(parent)
{
}

AvahiDiscovery::~AvahiDiscovery()
{
    stop();
}

bool AvahiDiscovery::start(const Identity &identity, quint16 port, QString *error)
{
    stop();
    worker_ = new Worker(identity.uuid, identity.name, identity.ed25519PublicB64,
                         identity.tlsFingerprint, port);
    connect(worker_, &Worker::resolved, this, &AvahiDiscovery::serviceResolved);
    connect(worker_, &Worker::failed, this, &AvahiDiscovery::errorOccurred);
    worker_->start();
    if (error)
        error->clear();
    return true;
}

void AvahiDiscovery::stop()
{
    if (!worker_)
        return;
    worker_->requestStop();
    worker_->wait(3000);
    worker_->deleteLater();
    worker_ = nullptr;
}

bool AvahiDiscovery::isRunning() const
{
    return worker_ != nullptr;
}

} // namespace linkdrop

#include "avahi_discovery.moc"

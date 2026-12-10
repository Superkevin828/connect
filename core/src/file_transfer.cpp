#include "linkdrop/file_transfer.h"

#include "linkdrop/constants.h"
#include "linkdrop/crypto.h"
#include "linkdrop/peer_session.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTimer>
#include <QRandomGenerator>

namespace linkdrop {
namespace {

constexpr qint64 kMaxFileSize = 200LL * 1024 * 1024 * 1024;

QString safeName(const QString &requested)
{
    QString normalized = requested;
    normalized.replace(QLatin1Char('\\'), QLatin1Char('/'));
    const QString base = QFileInfo(normalized).fileName().trimmed();
    if (base.isEmpty() || base == QStringLiteral(".") || base == QStringLiteral("..")
        || base.size() > 255)
        return {};
    return base;
}

bool validTransferId(const QString &tid)
{
    if (tid.isEmpty() || tid.size() > 80)
        return false;
    for (QChar c : tid) {
        if (!c.isLetterOrNumber() && c != QLatin1Char('-') && c != QLatin1Char('_'))
            return false;
    }
    return true;
}

} // namespace

FileTransferManager::FileTransferManager(DownloadPathCallback downloads,
                                         EventCallback emitCallback, QObject *parent)
    : QObject(parent)
    , downloads_(std::move(downloads))
    , emit_(std::move(emitCallback))
{
}

FileTransferManager::~FileTransferManager()
{
    cancelAll();
}

void FileTransferManager::setTcpSessionLookup(TcpSessionLookup lookup)
{
    tcpLookup_ = std::move(lookup);
}

QString FileTransferManager::partsDir() const
{
    const QString path = QDir(downloads_()).filePath(QStringLiteral(".parts"));
    QDir().mkpath(path);
    return path;
}

QString FileTransferManager::uniquePath(const QString &path) const
{
    if (!QFileInfo::exists(path))
        return path;
    const QFileInfo info(path);
    const QString dir = info.absolutePath();
    const QString stem = info.completeBaseName();
    const QString suffix = info.suffix().isEmpty() ? QString()
                                                    : QStringLiteral(".") + info.suffix();
    for (int i = 1; i < 1000; ++i) {
        const QString candidate =
            QDir(dir).filePath(QStringLiteral("%1 (%2)%3").arg(stem).arg(i).arg(suffix));
        if (!QFileInfo::exists(candidate))
            return candidate;
    }
    return QDir(dir).filePath(
        QStringLiteral("%1-%2%3")
            .arg(stem)
            .arg(QRandomGenerator::global()->generate(), 8, 16, QLatin1Char('0'))
            .arg(suffix));
}

QString FileTransferManager::transferIdFor(const QString &name, qint64 size) const
{
    const QByteArray material =
        (name + QLatin1Char('|') + QString::number(size)).toUtf8();
    return QString::fromLatin1(
               QCryptographicHash::hash(material, QCryptographicHash::Sha256).toHex())
        .left(32);
}

QString FileTransferManager::hashFile(const QString &path) const
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&file))
        return {};
    return QString::fromLatin1(hash.result().toHex());
}

bool FileTransferManager::sendFile(PeerSession *session, const QString &path)
{
    if (!session || !session->isOpen() || !session->trusted())
        return false;
    const QFileInfo info(path);
    if (!info.isFile())
        return false;
    const QString name = safeName(info.fileName());
    if (name.isEmpty())
        return false;
    const qint64 size = info.size();
    if (size < 0 || size > kMaxFileSize)
        return false;
    const QString sha = hashFile(info.absoluteFilePath());
    if (sha.isEmpty())
        return false;

    QString tid = transferIdFor(name, size);
    if (outgoing_.contains(tid)) {
        tid += QStringLiteral("-")
            + QString::number(QRandomGenerator::global()->generate(), 16).right(6);
    }
    auto out = std::make_shared<Outgoing>();
    out->transferId = tid;
    out->name = name;
    out->path = info.absoluteFilePath();
    out->sha256 = sha;
    out->size = size;
    out->startedAt = QDateTime::currentMSecsSinceEpoch();
    out->file = std::make_unique<QFile>(out->path);
    if (!out->file->open(QIODevice::ReadOnly)) {
        emitEvent(QStringLiteral("file_error"),
                  {{"transfer_id", tid}, {"direction", "send"},
                   {"error", "cannot_open_file"}});
        return false;
    }
    outgoing_.insert(tid, out);
    if (!startOutgoing(out, session)) {
        outgoing_.remove(tid);
        return false;
    }
    return true;
}

bool FileTransferManager::startOutgoing(const std::shared_ptr<Outgoing> &out,
                                        PeerSession *session)
{
    if (out->sessionClosed)
        QObject::disconnect(out->sessionClosed);
    out->session = session;
    out->peerUuid = session ? session->uuid() : QString();
    out->awaitingResume = true;
    out->awaitingResult = false;
    QJsonObject header{
        {"type", "file_start"},
        {"v", 1},
        {"transfer_id", out->transferId},
        {"name", out->name},
        {"size", static_cast<double>(out->size)},
        {"mime", "application/octet-stream"},
        {"sha256", out->sha256},
    };
    if (!session->send(header)) {
        failOutgoing(out->transferId, QStringLiteral("not_connected"));
        return false;
    }
    const QString tid = out->transferId;
    out->sessionClosed = connect(
        session, &PeerSession::closed, this, [this, tid, session](PeerSession *) {
            auto it = outgoing_.find(tid);
            if (it != outgoing_.end() && it.value()->session == session)
                failOutgoing(tid, QStringLiteral("connection_lost"));
        });
    QTimer::singleShot(60000, this, [this, tid] {
        auto it = outgoing_.find(tid);
        if (it != outgoing_.end() && it.value()->awaitingResume)
            failOutgoing(tid, QStringLiteral("receiver did not answer file_start"));
    });
    return true;
}

void FileTransferManager::restartOnTcp(const QString &transferId)
{
    auto it = outgoing_.find(transferId);
    if (it == outgoing_.end())
        return;
    const auto out = it.value();
    if (out->upgrading)
        return;
    PeerSession *tcp = tcpLookup_ ? tcpLookup_(out->peerUuid) : nullptr;
    if (!tcp || tcp == out->session)
        return;
    out->upgrading = true;
    out->file->seek(0);
    startOutgoing(out, tcp);
}

void FileTransferManager::sendNextChunk(const QString &transferId)
{
    auto it = outgoing_.find(transferId);
    if (it == outgoing_.end())
        return;
    const auto out = it.value();
    if (!out->session || !out->session->isOpen()) {
        failOutgoing(transferId, QStringLiteral("connection_lost"));
        return;
    }

    if (out->size > kLargeFileThreshold && out->session->transport() == "bluetooth"
        && !out->upgrading) {
        restartOnTcp(transferId);
        return;
    }

    if (out->sent >= out->size) {
        if (!out->session->send({{"type", "file_end"},
                                 {"v", 1},
                                 {"transfer_id", transferId},
                                 {"sha256", out->sha256}})) {
            failOutgoing(transferId, QStringLiteral("connection_lost"));
            return;
        }
        out->awaitingResult = true;
        QTimer::singleShot(120000, this, [this, transferId] {
            auto pending = outgoing_.find(transferId);
            if (pending != outgoing_.end() && pending.value()->awaitingResult) {
                emitEvent(QStringLiteral("file_complete"),
                          {{"transfer_id", transferId},
                           {"direction", "send"},
                           {"name", pending.value()->name},
                           {"size", static_cast<double>(pending.value()->size)},
                           {"peer", pending.value()->peerUuid},
                           {"note", "sent; no receiver confirmation"}});
                outgoing_.remove(transferId);
            }
        });
        return;
    }

    if (!out->file->seek(out->sent)) {
        failOutgoing(transferId, QStringLiteral("seek_failed"));
        return;
    }
    const QByteArray chunk = out->file->read(kFileChunk);
    if (chunk.isEmpty()) {
        failOutgoing(transferId, QStringLiteral("file_changed"));
        return;
    }
    if (!out->session->send({{"type", "file_chunk"},
                             {"v", 1},
                             {"transfer_id", transferId},
                             {"offset", static_cast<double>(out->sent)}},
                            chunk)) {
        failOutgoing(transferId, QStringLiteral("connection_lost"));
        return;
    }
    out->sent += chunk.size();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - out->lastProgress > 200 || out->sent >= out->size) {
        out->lastProgress = now;
        emitEvent(QStringLiteral("file_progress"),
                  {{"transfer_id", transferId},
                   {"direction", "send"},
                   {"name", out->name},
                   {"bytes", static_cast<double>(out->sent)},
                   {"total", static_cast<double>(out->size)},
                   {"peer", out->peerUuid},
                   {"transport", out->session->transport()}});
    }
    QTimer::singleShot(0, this, [this, transferId] { sendNextChunk(transferId); });
}

void FileTransferManager::finishOutgoing(const QString &transferId,
                                         const QJsonObject &result)
{
    auto it = outgoing_.find(transferId);
    if (it == outgoing_.end())
        return;
    const auto out = it.value();
    if (result.value("ok").toBool()) {
        emitEvent(QStringLiteral("file_complete"),
                  {{"transfer_id", transferId},
                   {"direction", "send"},
                   {"name", out->name},
                   {"path", result.value("path").toString()},
                   {"size", static_cast<double>(out->size)},
                   {"peer", out->peerUuid}});
    } else {
        emitEvent(QStringLiteral("file_error"),
                  {{"transfer_id", transferId},
                   {"direction", "send"},
                   {"name", out->name},
                   {"error", result.value("error").toString()},
                   {"peer", out->peerUuid}});
    }
    outgoing_.remove(transferId);
}

void FileTransferManager::failOutgoing(const QString &transferId, const QString &error)
{
    auto it = outgoing_.find(transferId);
    if (it == outgoing_.end())
        return;
    const auto out = it.value();
    emitEvent(QStringLiteral("file_error"),
              {{"transfer_id", transferId},
               {"direction", "send"},
               {"name", out->name},
               {"error", error},
               {"peer", out->peerUuid}});
    if (out->session && out->session->isOpen())
        out->session->send({{"type", "file_cancel"},
                            {"v", kProtocolVersion},
                            {"transfer_id", transferId},
                            {"reason", error}});
    outgoing_.remove(transferId);
}

void FileTransferManager::handleMessage(PeerSession *session, const QString &type,
                                        const QJsonObject &header,
                                        const QByteArray &payload)
{
    if (type == QStringLiteral("file_start")) {
        handleStart(session, header);
    } else if (type == QStringLiteral("file_resume")) {
        handleResume(header);
    } else if (type == QStringLiteral("file_chunk")) {
        handleChunk(session, header, payload);
    } else if (type == QStringLiteral("file_end")) {
        handleEnd(session, header);
    } else if (type == QStringLiteral("file_cancel")) {
        handleCancel(header);
    } else if (type == QStringLiteral("file_result")) {
        handleResult(header);
    }
}

void FileTransferManager::handleStart(PeerSession *session, const QJsonObject &header)
{
    const QString name = safeName(header.value("name").toString());
    const qint64 size = static_cast<qint64>(header.value("size").toDouble(-1));
    QString tid = header.value("transfer_id").toString();
    if (tid.isEmpty())
        tid = transferIdFor(name, size);
    const QString error = name.isEmpty() ? QStringLiteral("invalid file name")
        : (size < 0 || size > kMaxFileSize)
        ? QStringLiteral("invalid size")
        : (!validTransferId(tid) ? QStringLiteral("invalid transfer id") : QString());
    if (!error.isEmpty()) {
        if (session)
            session->send({{"type", "file_result"},
                           {"v", 1},
                           {"transfer_id", tid},
                           {"ok", false},
                           {"error", error}});
        return;
    }

    QDir().mkpath(downloads_());
    const QString finalPath = uniquePath(QDir(downloads_()).filePath(name));
    const QString partPath = QDir(partsDir()).filePath(tid + QStringLiteral(".part"));
    if (size == 0) {
        QFile::remove(partPath);
        QFile emptyPart(partPath);
        if (emptyPart.open(QIODevice::WriteOnly))
            emptyPart.close();
    }
    qint64 offset = 0;
    const QFileInfo partInfo(partPath);
    if (partInfo.exists())
        offset = qMin(partInfo.size(), size);

    Incoming incoming;
    incoming.transferId = tid;
    incoming.name = name;
    incoming.partPath = partPath;
    incoming.finalPath = finalPath;
    incoming.size = size;
    incoming.received = offset;
    incoming.senderUuid = session ? session->uuid() : QString();
    incoming.startedAt = QDateTime::currentMSecsSinceEpoch();
    incoming_.insert(tid, incoming);

    if (session) {
        session->send({{"type", "file_resume"},
                       {"v", 1},
                       {"transfer_id", tid},
                       {"offset", static_cast<double>(offset)}});
    }
    emitEvent(QStringLiteral("file_start"),
              {{"transfer_id", tid},
               {"direction", "receive"},
               {"name", name},
               {"size", static_cast<double>(size)},
               {"offset", static_cast<double>(offset)},
               {"peer", session ? session->uuid() : QString()}});
}

void FileTransferManager::handleResume(const QJsonObject &header)
{
    const QString tid = header.value("transfer_id").toString();
    auto it = outgoing_.find(tid);
    if (it == outgoing_.end())
        return;
    const auto out = it.value();
    qint64 offset = static_cast<qint64>(header.value("offset").toDouble(-1));
    if (offset < 0 || offset > out->size) {
        failOutgoing(tid, QStringLiteral("invalid offset"));
        return;
    }
    out->awaitingResume = false;
    out->sent = offset;
    if (!out->file->seek(offset)) {
        failOutgoing(tid, QStringLiteral("seek_failed"));
        return;
    }
    emitEvent(QStringLiteral("file_progress"),
              {{"transfer_id", tid},
               {"direction", "send"},
               {"name", out->name},
               {"bytes", static_cast<double>(offset)},
               {"total", static_cast<double>(out->size)},
               {"peer", out->peerUuid},
               {"transport", out->session ? out->session->transport() : QString()}});
    QTimer::singleShot(0, this, [this, tid] { sendNextChunk(tid); });
}

void FileTransferManager::handleChunk(PeerSession *session, const QJsonObject &header,
                                      const QByteArray &payload)
{
    const QString tid = header.value("transfer_id").toString();
    auto it = incoming_.find(tid);
    if (it == incoming_.end())
        return;
    const qint64 offset = static_cast<qint64>(header.value("offset").toDouble(-1));
    if (offset < 0 || offset != it.value().received
        || static_cast<qint64>(payload.size()) > it.value().size - it.value().received) {
        const QString tidCopy = tid;
        const QString partPath = it.value().partPath;
        incoming_.erase(it);
        QFile::remove(partPath);
        if (session)
            session->send({{"type", "file_cancel"},
                           {"v", 1},
                           {"transfer_id", tidCopy},
                           {"reason", "offset_mismatch"}});
        return;
    }
    const QString partPath = it.value().partPath;
    QFile part(partPath);
    if (!part.open(QIODevice::ReadWrite)
        || !part.seek(offset) || part.write(payload) != payload.size()) {
        incoming_.erase(it);
        QFile::remove(partPath);
        if (session)
            session->send({{"type", "file_cancel"},
                           {"v", 1},
                           {"transfer_id", tid},
                           {"reason", "write_failed"}});
        return;
    }
    part.flush();
    Incoming &incoming = it.value();
    incoming.received += payload.size();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - incoming.lastProgress > 200 || incoming.received >= incoming.size) {
        incoming.lastProgress = now;
        emitEvent(QStringLiteral("file_progress"),
                  {{"transfer_id", tid},
                   {"direction", "receive"},
                   {"name", incoming.name},
                   {"bytes", static_cast<double>(incoming.received)},
                   {"total", static_cast<double>(incoming.size)},
                   {"peer", session ? session->uuid() : QString()}});
    }
}

void FileTransferManager::handleEnd(PeerSession *session, const QJsonObject &header)
{
    const QString tid = header.value("transfer_id").toString();
    auto it = incoming_.find(tid);
    if (it == incoming_.end())
        return;
    const Incoming incoming = it.value();
    incoming_.erase(it);

    const QString expected = header.value("sha256").toString();
    const QString actual = hashFile(incoming.partPath);
    if (actual.isEmpty() || incoming.received != incoming.size
        || (!expected.isEmpty() && expected != actual)) {
        QFile::remove(incoming.partPath);
        const QString error =
            expected.isEmpty() || actual == expected ? QStringLiteral("size_mismatch")
                                                     : QStringLiteral("hash_mismatch");
        if (session)
            session->send({{"type", "file_result"},
                           {"v", 1},
                           {"transfer_id", tid},
                           {"ok", false},
                           {"error", error}});
        emitEvent(QStringLiteral("file_error"),
                  {{"transfer_id", tid},
                   {"direction", "receive"},
                   {"error", error}});
        return;
    }

    const QString finalPath = uniquePath(incoming.finalPath);
    if (!QFile::rename(incoming.partPath, finalPath)) {
        if (session)
            session->send({{"type", "file_result"},
                           {"v", 1},
                           {"transfer_id", tid},
                           {"ok", false},
                           {"error", "publish_failed"}});
        emitEvent(QStringLiteral("file_error"),
                  {{"transfer_id", tid},
                   {"direction", "receive"},
                   {"error", "publish_failed"}});
        return;
    }
    QFile::setPermissions(finalPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    if (session) {
        session->send({{"type", "file_result"},
                       {"v", 1},
                       {"transfer_id", tid},
                       {"ok", true},
                       {"path", finalPath},
                       {"error", QJsonValue(QJsonValue::Null)}});
    }
    emitEvent(QStringLiteral("file_complete"),
              {{"transfer_id", tid},
               {"direction", "receive"},
               {"name", incoming.name},
               {"path", finalPath},
               {"size", static_cast<double>(incoming.size)},
               {"peer", session ? session->uuid() : QString()}});
}

void FileTransferManager::handleCancel(const QJsonObject &header)
{
    const QString tid = header.value("transfer_id").toString();
    auto incoming = incoming_.find(tid);
    if (incoming != incoming_.end()) {
        QFile::remove(incoming.value().partPath);
        incoming_.erase(incoming);
    }
    auto outgoing = outgoing_.find(tid);
    if (outgoing != outgoing_.end()) {
        emitEvent(QStringLiteral("file_error"),
                  {{"transfer_id", tid},
                   {"direction", "send"},
                   {"error", "cancelled_by_peer"}});
        outgoing_.erase(outgoing);
    }
}

void FileTransferManager::handleResult(const QJsonObject &header)
{
    const QString tid = header.value("transfer_id").toString();
    auto it = outgoing_.find(tid);
    if (it == outgoing_.end())
        return;
    finishOutgoing(tid, header);
}

void FileTransferManager::cancelAll()
{
    outgoing_.clear();
    incoming_.clear();
}

void FileTransferManager::emitEvent(const QString &name, const QJsonObject &data)
{
    if (emit_)
        emit_(name, data);
}

} // namespace linkdrop

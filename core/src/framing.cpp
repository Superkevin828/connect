#include "linkdrop/framing.h"

#include "linkdrop/constants.h"

#include <QJsonDocument>
#include <QJsonValue>

namespace linkdrop {
namespace {

quint32 readBigEndian32(const char *data)
{
    const auto *bytes = reinterpret_cast<const unsigned char *>(data);
    return (static_cast<quint32>(bytes[0]) << 24)
        | (static_cast<quint32>(bytes[1]) << 16)
        | (static_cast<quint32>(bytes[2]) << 8) | static_cast<quint32>(bytes[3]);
}

} // namespace

void FrameReader::feed(const QByteArray &data)
{
    buffer_.append(data);
}

FrameReader::Result FrameReader::next(Frame *frame, QString *error)
{
    if (buffer_.size() < 4)
        return Result::NeedMore;
    const quint32 headerSize = readBigEndian32(buffer_.constData());
    if (headerSize == 0 || headerSize > static_cast<quint32>(kMaxHeader)) {
        if (error)
            *error = QStringLiteral("invalid frame header length: %1").arg(headerSize);
        return Result::Error;
    }
    if (static_cast<quint32>(buffer_.size()) < 4 + headerSize)
        return Result::NeedMore;
    const QByteArray raw = buffer_.mid(4, static_cast<int>(headerSize));
    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error)
            *error = QStringLiteral("invalid JSON header");
        return Result::Error;
    }
    const QJsonObject header = doc.object();
    if (!header.value("type").isString()) {
        if (error)
            *error = QStringLiteral("frame header must contain a string type");
        return Result::Error;
    }
    const QJsonValue payloadValue = header.value("payload");
    if (!payloadValue.isDouble() && !payloadValue.isUndefined() && !payloadValue.isNull()) {
        if (error)
            *error = QStringLiteral("invalid payload length");
        return Result::Error;
    }
    const qint64 payloadLength =
        payloadValue.isDouble() ? static_cast<qint64>(payloadValue.toDouble()) : 0;
    if (payloadLength < 0 || payloadLength > kMaxPayload) {
        if (error)
            *error = QStringLiteral("invalid payload length");
        return Result::Error;
    }
    const qint64 total = 4 + static_cast<qint64>(headerSize) + payloadLength;
    if (buffer_.size() < total)
        return Result::NeedMore;
    if (!frame)
        return Result::Error;
    frame->header = header;
    frame->payload = buffer_.mid(4 + static_cast<int>(headerSize),
                                 static_cast<int>(payloadLength));
    buffer_.remove(0, static_cast<int>(total));
    return Result::Ready;
}

void FrameReader::clear()
{
    buffer_.clear();
}

QByteArray FrameReader::takeBuffer()
{
    QByteArray out;
    out.swap(buffer_);
    return out;
}

QByteArray encodeFrame(const QJsonObject &header, const QByteArray &payload, QString *error)
{
    if (!header.value("type").isString()) {
        if (error)
            *error = QStringLiteral("frame header requires a string type");
        return {};
    }
    if (payload.size() > kMaxPayload) {
        if (error)
            *error = QStringLiteral("payload too large");
        return {};
    }
    QJsonObject copy = header;
    copy.insert("payload", payload.size());
    const QByteArray raw = QJsonDocument(copy).toJson(QJsonDocument::Compact);
    if (raw.size() > kMaxHeader) {
        if (error)
            *error = QStringLiteral("frame header too large");
        return {};
    }
    QByteArray out;
    out.reserve(4 + raw.size() + payload.size());
    const quint32 size = static_cast<quint32>(raw.size());
    out.append(static_cast<char>((size >> 24) & 0xff));
    out.append(static_cast<char>((size >> 16) & 0xff));
    out.append(static_cast<char>((size >> 8) & 0xff));
    out.append(static_cast<char>(size & 0xff));
    out.append(raw);
    out.append(payload);
    return out;
}

} // namespace linkdrop

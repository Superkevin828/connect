#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>

namespace linkdrop {

struct Frame {
    QJsonObject header;
    QByteArray payload;
};

class FrameReader {
public:
    enum class Result { NeedMore, Ready, Error };

    void feed(const QByteArray &data);
    Result next(Frame *frame, QString *error = nullptr);
    void clear();
    QByteArray takeBuffer();

private:
    QByteArray buffer_;
};

QByteArray encodeFrame(const QJsonObject &header, const QByteArray &payload = {},
                       QString *error = nullptr);

} // namespace linkdrop

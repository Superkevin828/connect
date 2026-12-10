#pragma once

#include <QString>

namespace linkdrop {

inline constexpr int kProtocolVersion = 1;
inline constexpr quint16 kAppPort = 47391;
inline constexpr quint16 kDiscoveryPort = 47392;
inline constexpr quint16 kBtChannel = 3;
inline constexpr qint64 kLargeFileThreshold = 5LL * 1024 * 1024;
inline constexpr qint64 kFileChunk = 256LL * 1024;
inline constexpr int kMaxHeader = 1024 * 1024;
inline constexpr int kMaxPayload = 8 * 1024 * 1024;

inline const QString kServiceType = QStringLiteral("_linkdrop._tcp");
inline const QString kMulticastGroup = QStringLiteral("239.255.42.99");
inline const QString kBtSppUuid = QStringLiteral("6b9c7f52-6f4f-4b3a-9d9f-6c6f6f6c64726f70");

} // namespace linkdrop

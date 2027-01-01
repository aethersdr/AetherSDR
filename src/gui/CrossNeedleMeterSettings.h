#pragma once

#include <QByteArray>
#include <QString>

namespace AetherSDR::CrossNeedleMeterSettingsCodec {

inline constexpr int kVersion = 2;
inline const QString kSettingsKey = QStringLiteral("CrossNeedleMeter");
// Nobody has picked a face, so it follows the app theme.
inline const QString kAetherTheme = QStringLiteral("aether-default");
inline const QString kClassicTheme = QStringLiteral("classic-warm");
inline const QString kUplightTheme = QStringLiteral("dark-room-uplight");
inline const QString kDarkTheme = QStringLiteral("graphite-dark");
inline const QString kCanonLightTheme = QStringLiteral("canon-light");

struct Snapshot {
    QString faceTheme{kAetherTheme};
    bool showRange{true};
};

QString normalizeTheme(const QString& theme);
QString encode(const Snapshot& settings);
Snapshot decode(const QByteArray& encoded, QString* error = nullptr);
Snapshot migrateLegacyTheme(const QString& theme);

} // namespace AetherSDR::CrossNeedleMeterSettingsCodec

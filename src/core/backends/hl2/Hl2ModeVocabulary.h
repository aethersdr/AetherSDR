#pragma once

#include <QString>
#include <QStringList>

namespace AetherSDR::hl2 {

inline const QStringList& knownModeStrings() noexcept
{
    static const QStringList kKnown = {
        QStringLiteral("LSB"), QStringLiteral("USB"), QStringLiteral("DSB"),
        QStringLiteral("CWL"), QStringLiteral("CWU"), QStringLiteral("CW"),
        QStringLiteral("FM"),  QStringLiteral("NFM"), QStringLiteral("AM"),
        QStringLiteral("DIGU"), QStringLiteral("DIGL"), QStringLiteral("SAM"),
        QStringLiteral("DRM"), QStringLiteral("WBFM"), QStringLiteral("WFM"),
        QStringLiteral("RTTY"),
    };
    return kKnown;
}

inline bool isKnownModeString(const QString& mode) noexcept
{
    return knownModeStrings().contains(mode.toUpper());
}

inline const QStringList& publishedModeStrings() noexcept
{
    static const QStringList kPublished = {
        QStringLiteral("LSB"), QStringLiteral("USB"), QStringLiteral("DSB"),
        QStringLiteral("CWL"), QStringLiteral("CW"),  QStringLiteral("FM"),
        QStringLiteral("AM"),  QStringLiteral("SAM"),
        QStringLiteral("DIGU"), QStringLiteral("DIGL"), QStringLiteral("RTTY"),
    };
    return kPublished;
}

// RTTY is receive-only: the transmit chain has no mark offset (#8169).
inline const QStringList& txReceiveOnlyModeStrings()
{
    static const QStringList kReceiveOnly = {QStringLiteral("SAM"), QStringLiteral("WBFM"),
                                             QStringLiteral("WFM"), QStringLiteral("DRM"),
                                             QStringLiteral("RTTY")};
    return kReceiveOnly;
}

inline QString canonicalOfferedMode(const QString& mode) noexcept
{
    const QString u = mode.toUpper();
    if (u == QLatin1String("NFM")) return QStringLiteral("FM");
    if (u == QLatin1String("CWU")) return QStringLiteral("CW");
    if (u == QLatin1String("WFM")) return QStringLiteral("WBFM");
    return u;
}

}

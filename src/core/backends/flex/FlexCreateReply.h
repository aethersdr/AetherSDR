#pragma once

#include "CommandParser.h"
#include "models/RadioStatusOwnership.h"

#include <QMap>
#include <QString>
#include <QStringList>

namespace AetherSDR::FlexCreateReply {

inline QString parsePanafallCreatePanId(const QString& body)
{
    const QMap<QString, QString> kvs = CommandParser::parseKVs(body);
    if (kvs.contains(QStringLiteral("pan"))) {
        return RadioStatusOwnership::normalizedFlexId(kvs.value(QStringLiteral("pan")));
    }
    if (kvs.contains(QStringLiteral("id"))) {
        return RadioStatusOwnership::normalizedFlexId(kvs.value(QStringLiteral("id")));
    }

    const QStringList parts = body.trimmed().split(QLatin1Char(','));
    return parts.isEmpty() ? QString() : RadioStatusOwnership::normalizedFlexId(parts.constFirst());
}

// Create replies use hexadecimal even for a bare, digits-only stream ID.
inline quint32 parseCreateResponseStreamId(const QString& body)
{
    const auto parseStreamId = [](QString text) -> quint32 {
        text = text.trimmed();
        if (text.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive)) {
            text = text.mid(2);
        }

        bool ok = false;
        const quint32 value = text.toUInt(&ok, 16);
        return ok ? value : 0;
    };

    const QMap<QString, QString> kvs = CommandParser::parseKVs(body);
    if (kvs.contains(QStringLiteral("stream"))) {
        return parseStreamId(kvs.value(QStringLiteral("stream")));
    }
    if (kvs.contains(QStringLiteral("id"))) {
        return parseStreamId(kvs.value(QStringLiteral("id")));
    }
    return parseStreamId(body);
}

} // namespace AetherSDR::FlexCreateReply

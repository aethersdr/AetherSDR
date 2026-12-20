#pragma once

#include <QString>
#include <QStringList>

// Every connected radio offers active_slice, so it rides in each extension
// list. Tests that compare another group's exact lines leave it out;
// tci_extension_set_test covers the group itself.
namespace TciExtensionTestSupport {

inline QStringList withoutActiveSliceToken(QStringList tokens)
{
    tokens.removeAll(QStringLiteral("active_slice"));
    return tokens;
}

inline QStringList withoutActiveSlice(const QStringList& lines)
{
    const QLatin1String list("aethersdr_ext:");
    QStringList out;
    for (const QString& line : lines) {
        if (line.startsWith(QLatin1String("aethersdr_active_slice:"))) {
            continue;
        }
        if (line.startsWith(list) && line.endsWith(QLatin1Char(';'))) {
            const QString items = line.mid(list.size(), line.size() - list.size() - 1);
            out << list + withoutActiveSliceToken(items.split(QLatin1Char(','))).join(QLatin1Char(','))
                    + QLatin1Char(';');
            continue;
        }
        out << line;
    }
    return out;
}

} // namespace TciExtensionTestSupport

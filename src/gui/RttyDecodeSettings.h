#pragma once

#include "RttyDecoderSensitivity.h"
#include "core/AppSettings.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QVariantMap>

namespace AetherSDR {

// RTTY decoder settings (#5353): one nested JSON blob under
// AppSettings["RttyDecoder"], written whole in one setValue()+save() so no
// reader sees half an update. Baud is still the flat key RttyDecoderBaud.
// `enabled` is the operator's "I want this pane", separate from mode
// availability (otherwise any slice switch, pan change or rtty_mark echo would
// reopen a dismissed pane). Defaults to True.
class RttyDecodeSettings {
public:
    static bool enabled() { return readObj().value("enabled").toString("True") == "True"; }

    static void setEnabled(bool on)
    {
        QJsonObject o = readObj();
        o["enabled"] = on ? QStringLiteral("True") : QStringLiteral("False");
        write(o);
    }

    // Decoded-character confidence filter, 0..100 (see RttyDecoderSensitivity.h
    // for the slider→threshold mapping).  Lives in the same object so a
    // sensitivity edit and an enable/disable never clobber each other.
    static int sensitivity()
    {
        const int v = readObj().value("sensitivity").toInt(kRttySensitivityDefault);
        return v < 0 ? 0 : (v > 100 ? 100 : v);
    }

    static void setSensitivity(int v)
    {
        QJsonObject o = readObj();
        o["sensitivity"] = v;
        write(o);
    }

    // REV: swap mark and space. The flat key RttyDecoderReverse is deliberately
    // not read: it moved the space filter, so a stored value has no equivalent here (#7408).
    static bool reverse() { return readObj().value("reverse").toString("False") == "True"; }

    static void setReverse(bool on)
    {
        QJsonObject o = readObj();
        o["reverse"] = on ? QStringLiteral("True") : QStringLiteral("False");
        write(o);
    }

    // The pane's receive decoder: an RttyRxModel backend key.
    static QString backend()
    {
        return readObj().value("backend").toString(QStringLiteral("aethersdr"));
    }

    static void setBackend(const QString& key)
    {
        QJsonObject o = readObj();
        o["backend"] = key;
        write(o);
    }

    // Sens of one decoder: each decoder's confidence is on its own scale. The in-tree
    // decoder ("aethersdr") keeps the "sensitivity" field; the others are keyed in
    // "sensitivityByBackend".
    static int sensitivity(const QString& backend)
    {
        if (backend == QLatin1String("aethersdr")) return sensitivity();
        const QJsonValue v = readObj().value("sensitivityByBackend").toObject().value(backend);
        const int s = v.isDouble() ? v.toInt() : kRttySensitivityDefault;
        return s < 0 ? 0 : (s > 100 ? 100 : s);
    }

    static void setSensitivity(const QString& backend, int v)
    {
        if (backend == QLatin1String("aethersdr")) {
            setSensitivity(v);
            return;
        }
        QJsonObject o = readObj();
        QJsonObject perBackend = o.value("sensitivityByBackend").toObject();
        perBackend[backend] = v;
        o["sensitivityByBackend"] = perBackend;
        write(o);
    }

    // A decoder's own settings (the pane's gear menu), as saved; keys are the decoder's.
    static QVariantMap options(const QString& backend)
    {
        return readObj().value("optionsByBackend").toObject().value(backend).toObject().toVariantMap();
    }

    // Saves only the settings that differ from `defaults`, so a later change to a default still
    // reaches an operator who changed some other setting.
    static void setOptions(const QString& backend, const QVariantMap& options,
                           const QVariantMap& defaults = {})
    {
        QVariantMap changed;
        for (auto it = options.cbegin(); it != options.cend(); ++it) {
            const auto d = defaults.constFind(it.key());
            if (d == defaults.cend() || !(d.value() == it.value())) { changed.insert(it.key(), it.value()); }
        }
        QJsonObject o = readObj();
        QJsonObject perBackend = o.value("optionsByBackend").toObject();
        if (changed.isEmpty()) {
            perBackend.remove(backend);
        } else {
            perBackend[backend] = QJsonObject::fromVariantMap(changed);
        }
        if (perBackend.isEmpty()) {
            o.remove("optionsByBackend");
        } else {
            o["optionsByBackend"] = perBackend;
        }
        write(o);
    }

private:
    static QJsonObject readObj()
    {
        const QString json =
            AppSettings::instance().value("RttyDecoder", QString{}).toString();
        if (json.isEmpty()) return {};
        return QJsonDocument::fromJson(json.toUtf8()).object();
    }
    static void write(const QJsonObject& o)
    {
        auto& s = AppSettings::instance();
        s.setValue("RttyDecoder",
                   QString::fromUtf8(
                       QJsonDocument(o).toJson(QJsonDocument::Compact)));
        s.save();
    }
};

} // namespace AetherSDR

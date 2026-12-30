#pragma once

#include "core/AppSettings.h"

#include <QDebug>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QPointer>
#include <QString>

#include <functional>
#include <utility>

namespace AetherSDR {

// The TGXL applet's forward power scale: automatic, or fixed at 600 W. It is
// AetherSDR's own setting, chosen in TGXL Setup and shown by the applet.
class TunerPowerRange {
public:
    static bool isFixed()
    {
        const QJsonValue range = document().value(QStringLiteral("powerRange"));
        if (!range.isUndefined() && range != QJsonValue(QStringLiteral("auto"))
            && range != QJsonValue(QStringLiteral("fixed600"))) {
            qWarning() << "TunerApplet: invalid powerRange setting" << range;
        }
        return range == QJsonValue(QStringLiteral("fixed600"));
    }

    // False when it could not be saved; nothing changes then.
    static bool setFixed(bool fixed)
    {
        return store(QStringLiteral("powerRange"),
                     fixed ? QStringLiteral("fixed600") : QStringLiteral("auto"), fixed, s_observers);
    }

    // Called on each change until `context` is destroyed. GUI thread only.
    static void observe(QObject* context, std::function<void(bool)> changed)
    {
        s_observers.removeIf([](const Observer& observer) { return !observer.context; });
        s_observers.append({context, std::move(changed)});
    }

private:
    friend class TunerTuneCarrier; // same document, same rules

    static constexpr const char* kKey = "TunerApplet";
    struct Observer {
        QPointer<QObject> context;
        std::function<void(bool)> changed;
    };

    static bool store(const QString& name, const QJsonValue& value, bool state,
                      const QList<Observer>& registered)
    {
        AppSettings& settings = AppSettings::instance();
        if (!settings.storeWritable()) {
            qWarning() << "TunerApplet: cannot save" << name << "; settings store is not writable";
            return false;
        }
        QJsonObject values = document();
        values.insert(name, value);
        settings.setValue(QLatin1String(kKey),
                          QString::fromUtf8(QJsonDocument(values).toJson(QJsonDocument::Compact)));
        settings.save();
        const QList<Observer> observers = registered;
        for (const Observer& observer : observers) {
            if (observer.context) {
                observer.changed(state);
            }
        }
        return true;
    }

    static QJsonObject document()
    {
        const QString json = AppSettings::instance().value(QLatin1String(kKey), QString()).toString();
        if (json.isEmpty()) {
            return {};
        }
        QJsonParseError error;
        const QJsonDocument parsed = QJsonDocument::fromJson(json.toUtf8(), &error);
        if (error.error != QJsonParseError::NoError || !parsed.isObject()) {
            qWarning() << "TunerApplet: invalid settings document" << error.errorString();
            return {};
        }
        return parsed.object();
    }

    inline static QList<Observer> s_observers;
};

// Whether TUNE starts the radio's own tune carrier before the tuner's autotune,
// for a radio the tuner cannot key itself. Off by default. Chosen in TGXL Setup.
class TunerTuneCarrier {
public:
    static bool isSupplied()
    {
        const QJsonValue supply = TunerPowerRange::document().value(QStringLiteral("supplyTuneCarrier"));
        if (!supply.isUndefined() && !supply.isBool()) {
            qWarning() << "TunerApplet: invalid supplyTuneCarrier setting" << supply;
        }
        return supply.toBool(false);
    }

    // False when it could not be saved; nothing changes then.
    static bool setSupplied(bool on)
    {
        return TunerPowerRange::store(QStringLiteral("supplyTuneCarrier"), on, on, s_observers);
    }

    // Called on each change until `context` is destroyed. GUI thread only.
    static void observe(QObject* context, std::function<void(bool)> changed)
    {
        s_observers.removeIf([](const auto& observer) { return !observer.context; });
        s_observers.append({context, std::move(changed)});
    }

private:
    inline static QList<TunerPowerRange::Observer> s_observers;
};

} // namespace AetherSDR

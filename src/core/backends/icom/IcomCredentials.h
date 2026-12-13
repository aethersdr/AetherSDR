#pragma once

#include <QObject>
#include <QString>

#include <functional>

namespace AetherSDR {

class IcomCredentials {
public:
    static void load(QObject* context, std::function<void(const QString&)> callback);

    static void save(const QString& password);
    static void loadForConnection(const QString& id, QObject* context,
                                  std::function<void(const QString&)> callback);
    static void saveForConnection(const QString& id, const QString& password);

    [[nodiscard]] static QString cachedSessionPassword();

    [[nodiscard]] static QString sessionPassword();

    [[nodiscard]] static QString environmentPassword();

    static void setSessionPassword(const QString& password);

    static void clearSession();

    [[nodiscard]] static bool persistentStoreAvailable();
};

}

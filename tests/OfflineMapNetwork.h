#pragma once

#include <QGeoView/QGVGlobal.h>

#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QUrl>

// Keeps a test's map off the network: every request, a basemap tile for one, is answered here with nothing.
// Construct it after the QApplication and before the first map (QGeoView's manager is process-wide).
class OfflineMapNetwork final : public QNetworkAccessManager {
public:
    OfflineMapNetwork() { QGV::setNetworkManager(this); }
    ~OfflineMapNetwork() override { QGV::setNetworkManager(nullptr); }

protected:
    QNetworkReply* createRequest(Operation, const QNetworkRequest&, QIODevice*) override
    {
        return QNetworkAccessManager::createRequest(GetOperation, QNetworkRequest(QUrl(QStringLiteral("data:,"))));
    }
};

#include "RtlSdrDiscovery.h"
#include "LogManager.h"
#include "ShutdownTrace.h"

#include <QtConcurrent/QtConcurrentRun>
#include <QtGlobal>
#include <QSet>
#include <QThreadPool>
#include <QTimer>

#include <utility>

#ifdef AETHER_BACKEND_RTL
#include <rtl-sdr.h>
#endif

namespace AetherSDR {

// ---------------------------------------------------------------------------
// RtlSdrDiscovery  —  pattern-matches Hl2Discovery for ConnectionPanel
// ---------------------------------------------------------------------------

RtlSdrDiscovery::RtlSdrDiscovery(QObject* parent)
    : QObject(parent)
    , m_timer(new QTimer(this))
    , m_scanPool(std::make_unique<QThreadPool>())
{
    m_scanPool->setMaxThreadCount(1);
    connect(m_timer, &QTimer::timeout, this, &RtlSdrDiscovery::onScanTimer);
    connect(&m_watcher, &QFutureWatcher<QVector<RadioInfo>>::finished,
            this, &RtlSdrDiscovery::onScanFinished);
}

RtlSdrDiscovery::~RtlSdrDiscovery()
{
    stop();
    // libusb enumeration can deadlock. Both the global pool and a pool
    // destructor wait indefinitely, so retire this private pool only once
    // its self-contained scan returns, even if that is after discovery dies.
    constexpr int kShutdownTimeoutMs = 1000;
    ShutdownTrace trace("rtl.discovery.join");
    if (!m_scanPool->waitForDone(kShutdownTimeoutMs)) {
        trace.fail("timeout");
        qCWarning(lcDiscovery) << "RTL-SDR USB scan still blocked at shutdown";
        QThreadPool* pool = m_scanPool.release();
        m_watcher.future().then(pool, [pool](const QVector<RadioInfo>&) {
            pool->deleteLater();
        });
    }
}

bool RtlSdrDiscovery::isRunning() const noexcept
{
    return m_timer->isActive() || m_scanning;
}

bool RtlSdrDiscovery::isAvailable()
{
#ifdef AETHER_BACKEND_RTL
    return true;
#else
    return false;
#endif
}

void RtlSdrDiscovery::start(int intervalMs)
{
    if (!isAvailable()) {
        return;
    }
    m_timer->start(intervalMs);
    onScanTimer(); // immediate first scan
}

void RtlSdrDiscovery::stop()
{
    m_timer->stop();
}

// ---------------------------------------------------------------------------
// Scan logic: enumerate USB devices in a background worker thread via QtConcurrent
// ---------------------------------------------------------------------------

void RtlSdrDiscovery::onScanTimer()
{
    if (!isAvailable()) {
        return;
    }
    if (m_scanning) {
        constexpr int kSlowScanMs = 30'000;
        if (m_scanAge.isValid() && m_scanAge.hasExpired(kSlowScanMs) && m_watcher.isRunning()) {
            qCWarning(lcDiscovery) << "RTL-SDR USB scan still running after 30 seconds";
            m_scanAge.invalidate(); // Warn only once per scan.
        }
        return;
    }

    submitScan([]() -> QVector<RadioInfo> {
        QVector<RadioInfo> current;

#ifdef AETHER_BACKEND_RTL
        QSet<QString> usedSerials;
        int count = rtlsdr_get_device_count();
        for (int i = 0; i < count; ++i) {
            char manufactBuf[256] = {0};
            char productBuf[256] = {0};
            char serialBuf[256] = {0};
            const bool stringsRead =
                rtlsdr_get_device_usb_strings(i, manufactBuf, productBuf, serialBuf) == 0;

            RadioInfo info;
            info.family = QStringLiteral("rtl");

            const QString usbSerial = stringsRead
                ? QString::fromUtf8(serialBuf).trimmed() : QString();
            info.serialIdentity.reportedSerial = usbSerial;
            if (!usbSerial.isEmpty() && !usedSerials.contains(usbSerial)) {
                info.serial = usbSerial;
            } else {
                info.serial = QStringLiteral("rtl:%1").arg(i);
                info.serialIdentity.indexLocator = true;
            }
            usedSerials.insert(info.serial);

            QString vendor = QString::fromUtf8(manufactBuf).trimmed();
            QString product = QString::fromUtf8(productBuf).trimmed();

            info.name = vendor.isEmpty()
                           ? product
                           : QStringLiteral("%1 %2").arg(vendor, product);
            if (info.name.trimmed().isEmpty()) {
                info.name = QStringLiteral("RTL-SDR");
            }

            info.model = product.isEmpty() ? QStringLiteral("RTL2832U") : product;
            info.status = QStringLiteral("Available");
            info.inUse = false;

            current.append(info);
        }
#endif
        return current;
    });
}

void RtlSdrDiscovery::submitScan(std::function<QVector<RadioInfo>()> scan)
{
    m_scanning = true;
    m_scanAge.start();
    m_watcher.setFuture(QtConcurrent::run(m_scanPool.get(), std::move(scan)));
}

void RtlSdrDiscovery::onScanFinished()
{
    m_scanning = false;
    const QVector<RadioInfo> current = m_watcher.result();

    if (!m_timer->isActive()) {
        return;
    }

    // Track which devices are still present; report lost ones
    QStringList lostSerials;
    for (auto it = m_seen.begin(); it != m_seen.end(); ++it) {
        const QString& serial = it.key();
        bool found = false;
        for (const auto& cur : current) {
            if (cur.serial == serial) {
                found = true;
                it.value().missedScans = 0;
                break;
            }
        }
        if (!found) {
            ++it.value().missedScans;
            if (it.value().missedScans >= kMissedScansBeforeLost) {
                lostSerials.append(serial);
            }
        }
    }

    // Remove lost entries
    for (const auto& serial : lostSerials) {
        emit radioLost(serial);
        m_seen.remove(serial);
    }

    // Report newly discovered or updated devices
    for (const auto& info : current) {
        if (!m_seen.contains(info.serial)) {
            m_seen[info.serial] = Seen{info, 0};
            emit radioDiscovered(info);
        } else {
            // Check if anything changed (name, model, etc.)
            if (m_seen[info.serial].info.name != info.name ||
                m_seen[info.serial].info.model != info.model ||
                m_seen[info.serial].info.serialIdentity.reportedSerial
                    != info.serialIdentity.reportedSerial ||
                m_seen[info.serial].info.serialIdentity.indexLocator
                    != info.serialIdentity.indexLocator) {
                m_seen[info.serial].info = info;
                emit radioUpdated(info);
            }
        }
    }
}

}  // namespace AetherSDR

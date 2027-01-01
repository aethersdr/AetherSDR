// Net Reminder Scheduler wiring for MainWindow (#3351-style sibling TU).
//
// Owns the operator's saved net schedule: loads/persists it as client-side JSON
// (NOT radio memory slots — nets are operator-scoped per Constitution XIII and
// must work with no radio connected), drives the single recompute-and-rearm
// reminder timer, and surfaces reminders through an in-app actionable banner
// plus a best-effort OS tray notification. "Tune Now" uses typed slice
// corrections without assigning the net a radio memory slot.

#include "MainWindow.h"
#include "MainWindowHelpers.h"

#include "NetReminderBanner.h"
#include "NetSchedulerDialog.h"
#include "WindowShowState.h"

#include "core/AppSettings.h"
#include "core/LogManager.h"
#include "core/NetScheduleStore.h"
#include "core/NetScheduler.h"
#include "core/NetScheduleService.h"
#include "core/NetRecurrence.h"
#include "models/BandSettings.h"
#include "models/NetEntry.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/XvtrPolicy.h"

#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QPointer>
#include <QStatusBar>
#include <QString>
#include <QSystemTrayIcon>
#include <QTimer>

namespace AetherSDR {

QString MainWindow::netScheduleFilePath() const
{
    const QString settingsPath = AppSettings::instance().filePath();
    const QString dir = QFileInfo(settingsPath).absolutePath();
    return QDir(dir).filePath(QStringLiteral("NetSchedule.json"));
}

void MainWindow::initNetScheduler()
{
    m_netScheduler = new NetScheduler(this);
    connect(m_netScheduler, &NetScheduler::reminderDue, this, &MainWindow::onNetReminderDue);

    m_netService = new NetScheduleService(netScheduleFilePath(), this);
    const auto refresh = [this] {
        m_netScheduler->setEntries(m_netService->entries());
    };
    connect(m_netService, &NetScheduleService::changed, this, refresh);
    refresh();
}

void MainWindow::showNetSchedulerDialog()
{
    const bool wasFresh = showOrRaiseCanon(m_netSchedulerDialog, [this] {
        NetSchedulerDialog::CaptureFn capture = [this]() { return captureCurrentNetPreset(); };
        return new NetSchedulerDialog(*m_netService, capture, this);
    });
    if (wasFresh) {
        connect(m_netSchedulerDialog.data(), &NetSchedulerDialog::tuneRequested, this,
                [this](const NetEntry& entry) { tuneToNet(entry); });
    }
}

QJsonObject MainWindow::handleNetReminder(const QString& action, const QJsonObject& params)
{
    if (!m_netService)
        return {{"ok", false}, {"outcome", "refused"}, {"reason", "no_gui"}};
    if (action != "open")
        return m_netService->execute(action, params);
    QJsonObject lookup = params;
    const QJsonValue occurrence = lookup.take("occurrenceUtc");
    const QJsonObject result = m_netService->execute("get", lookup);
    if (!result.value("ok").toBool())
        return result;
    QDateTime instant;
    if (params.contains("occurrenceUtc")) {
        instant = QDateTime::fromString(occurrence.toString(), Qt::ISODate);
        const NetEntry entry = NetScheduleStore::entryFromJson(result["entry"].toObject());
        if (!instant.isValid() || instant.timeSpec() == Qt::LocalTime
            || NetRecurrence::nextOccurrence(entry, instant.addSecs(-1)) != instant) {
            return {{"ok", false}, {"outcome", "refused"}, {"reason", "invalid_field"}, {"error", "occurrenceUtc"}};
        }
    }
    showNetSchedulerDialog();
    m_netSchedulerDialog->selectReminder(lookup["id"].toString(), instant);
    return result;
}

MemoryEntry MainWindow::captureCurrentNetPreset() const
{
    MemoryEntry preset;  // freq defaults to 0.0 → "nothing to capture"
    SliceModel* slice = preferredMemorySlice({});
    if (!slice)
        return preset;
    preset.freq = slice->frequency();
    preset.mode = slice->mode();
    preset.rxFilterLow = slice->filterLow();
    preset.rxFilterHigh = slice->filterHigh();
    return preset;
}

void MainWindow::tuneToNet(const NetEntry& entry)
{
    SliceModel* slice = preferredMemorySlice({});
    if (!slice) {
        statusBar()->showMessage(QStringLiteral("Open a slice before tuning to a net."), 3000);
        return;
    }
    if (slice->isLocked()) {
        slice->notifyTuneBlockedByLock();
        statusBar()->showMessage(QStringLiteral("Unlock the slice to tune to a net."), 3000);
        return;
    }

    const int sliceId = slice->sliceId();
    if (!activeSlice() || activeSlice()->sliceId() != sliceId)
        setActiveSlice(sliceId);
    slice = m_radioModel.slice(sliceId);
    if (!slice)
        return;

    const double freqMhz = entry.preset.freq;

    // Nets can sit on transverter-only bands. applyTuneRequest() runs the
    // band-stack preselect (home of the XVTR support check and its "band isn't
    // available" feedback) only for CommandedTargetCenter, so an AbsoluteJump
    // net tune would silently move the slice onto a band this radio can't
    // reach (#3930). Mirror the preselectBandStackForTune() guard here and
    // refuse before touching the radio.
    if (freqMhz > 54.0 || slice->frequency() > 54.0) {
        const QString targetBand = BandSettings::bandForFrequency(freqMhz);
        const QString currentBand = BandSettings::bandForFrequency(slice->frequency());
        if (targetBand != currentBand) {
            const auto xvtrs = xvtrPolicyBandsFrom(m_radioModel.xvtrList());
            const RadioCapabilities backendCaps = m_radioModel.backendCapabilities();
            const auto admissibility = XvtrPolicy::evaluateBandTune(
                backendCaps.radioBandStack.has_value(), targetBand, freqMhz,
                backendCaps.tuningMinHz, backendCaps.tuningMaxHz, xvtrs,
                m_radioModel.capabilities());
            if (!admissibility.supported) {
                const QString reason =
                    bandTuneRefusalText(admissibility, targetBand);
                qCWarning(lcProtocol).noquote().nospace()
                    << "MainWindow: net tune cannot preselect band stack"
                    << " source=net-tune net=" << entry.name
                    << " from_band=" << currentBand
                    << " to_band=" << targetBand
                    << " freq_mhz=" << QString::number(freqMhz, 'f', 6)
                    << " reason=" << reason
                    << " available_xvtrs=" << xvtrListSummary(xvtrs);
                statusBar()->showMessage(
                    QString("Can't tune %1 — %2").arg(entry.name, reason), 5000);
                return;
            }
        }
    }

    // Tune through applyTuneRequest (AbsoluteJump), the same path as DX-cluster
    // spots: `slice tune` (echoed, so the VFO tracks) plus pan recenter across
    // bands. Do not send `display pan set band=` first: it reloads the band
    // stack and the following retune gets no status echo (#3918).
    const QPointer<MainWindow> alive(this);
    const QPointer<SliceModel> original(slice);
    const RadioControlSession session = m_radioModel.controlSession();
    const auto current = [alive, original, session, sliceId] {
        return alive && original && alive->m_radioModel.controlSessionCurrent(session)
            && alive->m_radioModel.slice(sliceId) == original;
    };
    if (freqMhz > 0.0) {
        applyTuneRequest(slice, freqMhz, TuneIntent::AbsoluteJump, "net-tune");
    }
    if (!current()) { return; }

    // Net-specific slice settings the tune policy doesn't cover (a net has no
    // radio-side memory slot to "memory apply").
    if (!entry.preset.mode.isEmpty()) {
        slice->setMode(entry.preset.mode);
    }
    if (!current()) { return; }
    // Through SliceModel, so the filter reaches every backend, not only a
    // command plane.
    if (entry.preset.rxFilterLow != entry.preset.rxFilterHigh) {
        slice->setFilterWidth(entry.preset.rxFilterLow, entry.preset.rxFilterHigh);
    }
    if (!current()) { return; }
    // The step is the radio's where there is a command plane, the client's
    // where there is not (RadioModel::applyClientOwnedSliceStep).
    if (entry.preset.step > 0) {
        SlicePresetRequest request;
        request.stepHz = entry.preset.step;
        m_radioModel.requestSlicePreset(slice, request);
    }
    if (!current()) { return; }
    const SlicePresetRequest fixup = SlicePresetRequest::repeaterFixup(entry.preset);
    if (!fixup.empty()) { m_radioModel.requestSlicePreset(slice, fixup); }
    if (!current()) { return; }

    statusBar()->showMessage(QString("Tuned to %1").arg(entry.name), 3000);
}

void MainWindow::onNetReminderDue(const NetEntry& entry, const QDateTime& occurrenceUtc)
{
    const qint64 minutes = QDateTime::currentDateTimeUtc().secsTo(occurrenceUtc) / 60;
    QString headline;
    if (minutes > 1)
        headline = QString("%1 starts in %2 min").arg(entry.name).arg(minutes);
    else if (minutes >= 0)
        headline = QString("%1 is starting now").arg(entry.name);
    else
        headline = QString("%1 is on the air").arg(entry.name);

    const QString detail = QString("%1 MHz · %2")
                               .arg(entry.preset.freq, 0, 'f', 4)
                               .arg(entry.preset.mode.isEmpty() ? QStringLiteral("—")
                                                                : entry.preset.mode);

    const bool canTune = preferredMemorySlice({}) != nullptr;

    // In-app banner — the guaranteed actionable path (created once).
    if (!m_netReminderBanner) {
        m_netReminderBanner = new NetReminderBanner(this);
        connect(m_netReminderBanner, &NetReminderBanner::tuneRequested, this,
                [this](const QString& netId) {
                    if (!m_netScheduler)
                        return;
                    for (const NetEntry& e : m_netScheduler->entries()) {
                        if (e.id == netId) {
                            tuneToNet(e);
                            break;
                        }
                    }
                    // Bring the window forward without disturbing its
                    // Maximized/FullScreen state (#3918).
                    showAndRaiseWindow(this);
                });
    }
    m_netReminderBanner->showReminder(entry.id, headline, detail, canTune);

    // Best-effort OS notification (attention-getter). Created lazily so users
    // with no scheduled nets never get a persistent tray icon. Click raises the
    // window; the actionable button lives in the in-app banner above because
    // QSystemTrayIcon::showMessage() cannot carry one.
    if (!m_trayIcon && QSystemTrayIcon::isSystemTrayAvailable()) {
        m_trayIcon = new QSystemTrayIcon(windowIcon(), this);
        m_trayIcon->setToolTip(QStringLiteral("AetherSDR"));
        m_trayIcon->show();
        connect(m_trayIcon, &QSystemTrayIcon::messageClicked, this, [this] {
            // Raise without un-maximizing the window (#3918).
            showAndRaiseWindow(this);
        });
    }
    if (m_trayIcon) {
        m_trayIcon->showMessage(entry.name, headline + '\n' + detail,
                                QSystemTrayIcon::Information, 15000);
    }
}

} // namespace AetherSDR

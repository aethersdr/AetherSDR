#ifdef HAVE_WEBSOCKETS
#include "TciServer.h"
#include "core/backends/RadioCapabilities.h"
#include "AppActivity.h"
#include "TciProtocol.h"
#include "TciHl2Extension.h"
#include "TciTxPassbandExtension.h"
#include "TciRxGainExtension.h"
#include "core/backends/AutoRfGainControl.h"
#include "TciAntennaExtension.h"
#include "TciSpanExtension.h"
#include "core/backends/IRadioBackend.h"
#include "TciTxPowerExtension.h"
#include "StreamStatus.h"
#include "AudioEngine.h"
#include "AppSettings.h"
#include "DigitalVoiceModeRegistry.h"
#include <QScopeGuard>
#include <QMutexLocker>
#include "LogManager.h"
#include "TciPeerProcess.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/PanadapterModel.h"
#include "models/DaxIqModel.h"
#include "models/MeterModel.h"
#include "models/ModeVocabulary.h"
#include "models/TransmitModel.h"
#include "models/SpotModel.h"

#include "TciIoWorker.h"
#include "TciClient.h"
#include <QAbstractSocket>
#include <QDeadlineTimer>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QList>
#include <QStringList>
#include <QTimer>
#include <QPointer>
#include <QThread>
#include <QMetaObject>
#include <QFutureWatcher>
#include <QtConcurrent/QtConcurrentRun>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <utility>

namespace AetherSDR {

namespace {
// Grace period before tearing down DAX RX after the last audio client drops.
// A TCP drop is frequently transient (WSJT-X throws on a CAT timeout — e.g. a
// vfo: echo delayed by an ATU tune — then reconnects). Deferring the teardown
// lets the stream survive the blip so audio resumes with no recreate; a
// reconnecting client cancels it. (#3363/#3476 + Tune/ATU)
// Measured drop→audio_start gaps in the field repros: 2.1s / 3.3s / 3.5s —
// and WSJT-X is slowest to reconnect mid-FT8-decode, exactly when these
// throws happen. 10s gives ~3x margin; the cost of lingering after a genuine
// quit is just an unconsumed stream + dax flag for a few extra seconds.
constexpr int    kDaxReleaseGraceMs = 10000;


}


namespace {

// Minimum gap between drive:/tune_drive: sends (#4161). Measured on a
// FLEX-6600 over SmartLink: one RF-power slider drag emitted 40 `drive:`
// broadcasts in ~900 ms — without this, every one of those reaches every
// client. With it, the same drag settles to ~20 over 2.8 s.
constexpr int kPowerRateLimitMs = 100;
// How long a dispatched aethersdr_rx_span set waits for its pan's report before
// the span in force is sent as the answer (an HL2 rate change rebuilds every
// receive chain first).
constexpr int kSpanAnswerTimeoutMs = 2000;

// The live IC-7300MK2 capture showed the radio-authoritative CI-V unkey edge
// settling in 149 ms while an optimistic local edge arrived immediately. Keep
// the TCI presentation monotonic across one CI-V timeout-sized interval, but
// resume publishing conservative keyed state well inside the existing 1250 ms
// PTT contract if an accepted CI-V PTT-off readback never arrives.
constexpr int kIcomTciUnkeySettleMs = 500;

// How long a key-up held during its owner's unkey waits for the radio to
// report receive before it is refused, so that a transmitter kept keyed by
// something else (operator MOX) cannot pick it up much later.
constexpr int kTciPttReleaseHoldMs = 1250;
constexpr const char* kHeldKeyUpTimedOut = "the radio did not finish the previous unkey in time";

// A Flex band change drops TX for up to ~340 ms (observed, not specified), so
// the GUI split state is published once this has passed. If a slow machine
// exceeds it, a spurious split_enable:false can go out; the next TX edge
// publishes the settled state again.
constexpr int kSplitSettleMs = 450;

void writeRecordingSetting(const QString& key, const QJsonValue& value)
{
    auto& settings = AppSettings::instance();
    QJsonObject recording = QJsonDocument::fromJson(
        settings.value("TciRecording", "{}").toString().toUtf8()).object();
    recording.insert(key, value);
    settings.setValue("TciRecording", QString::fromUtf8(
        QJsonDocument(recording).toJson(QJsonDocument::Compact)));
    settings.save();
}

// The extension set's operator settings, one object (TciExtensions).
constexpr const char* kExtensionSettingsKey = "TciExtensions";
constexpr const char* kAllowHl2HardwareChanges = "allowHl2HardwareChanges";

QJsonObject extensionSettings()
{
    return QJsonDocument::fromJson(AppSettings::instance()
        .value(kExtensionSettingsKey, "{}").toString().toUtf8()).object();
}

void writeExtensionSetting(const QString& key, const QJsonValue& value)
{
    auto& settings = AppSettings::instance();
    QJsonObject extensions = extensionSettings();
    extensions.insert(key, value);
    settings.setValue(kExtensionSettingsKey, QString::fromUtf8(
        QJsonDocument(extensions).toJson(QJsonDocument::Compact)));
    settings.save();
}

QString hl2ChangesOffRefusal()
{
    return QStringLiteral("TCI: a client's HL2 hardware change was refused; "
                          "Allow TCI clients to change HL2 hardware is off.");
}

QString tciCommandName(const QString& message)
{
    const QString trimmed = message.trimmed().toLower();
    const int colon = trimmed.indexOf(QLatin1Char(':'));
    const int semicolon = trimmed.indexOf(QLatin1Char(';'));
    int end = trimmed.size();
    if (colon >= 0) {
        end = std::min(end, colon);
    }
    if (semicolon >= 0) {
        end = std::min(end, semicolon);
    }

    QString command;
    command.reserve(std::min(end, 48));
    for (const QChar ch : trimmed.left(end)) {
        if (!(ch.isLetterOrNumber() || ch == QLatin1Char('_'))) {
            break;
        }
        command.append(ch);
        if (command.size() == 48) {
            break;
        }
    }
    return command;
}

// parseStatusHandle / streamStatusBelongsToUs  → StreamStatus.h
// trx↔slice mapping                            → TciTrxMap (m_trxMap, #4567)

// txTrxIndex / trxHasLiveSlice (#4161) moved onto TciTrxMap (#4567) — the
// TX-trx scan and the close-vs-recreate discrimination both need the stable
// sliceId→trx bindings, which only the server's map instance holds. The -1
// "no TX slice" sentinel semantics are unchanged (see the broadcastPower
// call site): -1, not 0, because trx 0 is a legitimate TX slice.

// One spelling per client. An Any-bound listener reports a loopback IPv4
// client as ::ffff:127.0.0.1 and a ::1 client as ::1; the Network
// Diagnostics table collapses both to 127.0.0.1 so the saved alias key is
// stable, and the identity log line uses the same form so a bundle line and
// a dialog screenshot name one client one way (#5087).
QHostAddress normalisedPeerAddress(QHostAddress ha)
{
    bool isV4 = false;
    const quint32 v4 = ha.toIPv4Address(&isV4);
    if (isV4)
        ha = QHostAddress(v4);
    else if (ha.isLoopback())
        ha = QHostAddress(QHostAddress::LocalHost);
    return ha;
}

// A process name is text the client chose (/proc/<pid>/comm via
// prctl(PR_SET_NAME), proc_name on macOS), and the identity line is emitted
// .noquote() so its key="value" grammar survives the log sanitizer. Escape
// the characters that could forge a record — a quote, a backslash, a line
// break — so a name can never close the field or start a new line (#5087).
QString logFieldValue(const QString& raw)
{
    QString out;
    out.reserve(raw.size());
    for (const QChar c : raw) {
        if (c == QLatin1Char('"') || c == QLatin1Char('\\')) {
            out += QLatin1Char('\\');
            out += c;
        } else if (c.unicode() < 0x20 || c.unicode() == 0x7F) {
            out += QStringLiteral("\\x%1").arg(static_cast<int>(c.unicode()), 2, 16,
                                               QLatin1Char('0'));
        } else {
            out += c;
        }
    }
    return out;
}

} // namespace

TciServer::TciServer(RadioModel* model, QObject* parent)
    : QObject(parent)
    , m_model(model)
{
    const QJsonObject recording = QJsonDocument::fromJson(
        AppSettings::instance().value("TciRecording", "{}").toString().toUtf8())
        .object();
    m_lineOutIncludeTx = recording.value("lineOutIncludeTx").toBool(false);
    m_lineOutPcAudioOffConsent = recording.value("lineOutPcAudioOffConsent").toBool(false);
    m_hl2HardwareChangesAllowed
        = extensionSettings().value(QLatin1String(kAllowHl2HardwareChanges)).toBool(false);
    if (m_model) { m_model->setLineOutPcAudioOffConsent(m_lineOutPcAudioOffConsent); }
    m_io = std::make_unique<TciIoWorker>();
    if (m_model) {
        m_io->setCwCounters(m_model->cwxModel().clearCounter(), m_model->transmitStopCounter());
    }
    m_io->setLineOutIncludeTx(m_lineOutIncludeTx);
    m_pcmIngress->worker = m_io.get();
    if (m_model) {
        connect(m_model, &RadioModel::daxReceiveChanged, this, &TciServer::bindDaxReceive);
        connect(m_model, &RadioModel::daxStreamRetired, this, &TciServer::onDaxStreamUnregistered);
        bindDaxReceive();
    }
    connect(m_io.get(), &TciIoWorker::rxLevel, this, [this](int channel, float rms) {
        m_io->post([io = m_io.get(), channel] { io->acknowledgeLevel(channel); });
        emit rxLevel(channel, rms);
    });
    connect(m_io.get(), &TciIoWorker::txLevel, this, [this](float rms) {
        m_io->post([io = m_io.get()] { io->acknowledgeLevel(0); });
        emit txLevel(rms);
    });
    connect(m_io.get(), &TciIoWorker::audioStopped, this, [this](quint64 id, quint64 generation) {
        if (ClientState* client = clientStateFor(clientById(id)); client && client->rxGeneration == generation) {
            client->audioEnabled = false;
            ++client->rxGeneration;
            emit clientsChanged();
        }
    });
    connect(m_io.get(), &TciIoWorker::clientOpened, this, &TciServer::onClientOpened);
    connect(m_io.get(), &TciIoWorker::lineOutStopped, this, [this](quint64 id, quint64 generation) {
        if (ClientState* client = clientStateFor(clientById(id)); client && client->lineOutGeneration == generation) {
            client->lineOutReceivers.clear();
            ++client->lineOutGeneration;
            updateLineOutCapture();
            emit clientsChanged();
        }
    });
    connect(m_io.get(), &TciIoWorker::textReceived, this,
            [this](quint64 id, const QString& text, const TxCoordinator::Request& input,
                   const DaxTxAudioPermit& daxPermit, TciCwIngress cwIngress) {
        QPointer<TciServer> self(this);
        QPointer<TciClient> client = clientById(id);
        if (client && client->live()) {
            client->ingressRequest = input;
            client->cwIngress = cwIngress;
            if (ClientState* state = clientStateFor(client)) { state->ingressDaxPermit = daxPermit; }
            emit client->textMessageReceived(text);
            if (!self) { return; }
            if (client) {
                client->ingressRequest.reset();
                client->cwIngress = {};
                if (ClientState* state = clientStateFor(client)) {
                    state->ingressDaxPermit.reset();
                    syncClient(*state);
                }
            }
        }
        m_io->post([io = m_io.get(), id] { io->acknowledgeText(id); });
    });
    connect(m_io.get(), &TciIoWorker::clientClosed, this,
            [this](quint64 id, int code, int error, const QString& text) {
        QPointer<TciServer> self(this);
        if (TciClient* client = clientById(id)) {
            client->lastClose = static_cast<QWebSocketProtocol::CloseCode>(code);
            client->lastError = text;
            if (error >= 0) { noteClientSocketError(client, error); }
            emit client->disconnected();
        }
        if (!self) { return; }
        m_io->post([io = m_io.get(), id] { io->removeClient(id); });
    });
    m_tciPttTelemetryClock.start();

    // Load per-channel RX gains from persistence (decoupled from DaxRxGain<n>, #1627).
    // Migrate DaxRxGain<n> → TciRxGain<n> on first read so existing users keep
    // their current balance when the applets split.
    {
        auto& s = AppSettings::instance();
        for (int ch = 1; ch <= 8; ++ch) {
            const QString key = QStringLiteral("TciRxGain%1").arg(ch);
            if (!s.contains(key)) {
                const QString legacy = s.value(QStringLiteral("DaxRxGain%1").arg(ch), "0.5").toString();
                s.setValue(key, legacy);
            }
            const float saved = s.value(key, "0.5").toString().toFloat();
            m_rxChannelGain[ch - 1] = std::isfinite(saved)
                ? std::clamp(saved, 0.0f, 1.0f) : 0.5f;
        }
        s.save();
    }

    if (m_model) {
        m_io->setDaxTxAudioPermit(m_model->daxTxAudioPermit());
        connect(m_model, &RadioModel::daxTxAudioRouteChanged, m_io.get(),
            [io = m_io.get()](quint32, const DaxTxAudioPermit& permit) {
                io->setDaxTxAudioPermit(permit);
            });
        // This per-slice tap bypasses speaker gain/mute and remains bound across
        // backend replacement. Flex supplies its separate typed DAX route.
        connect(m_model, &RadioModel::backendSliceAudioFrameReady,
                this, &TciServer::onSlicePcmReady);
        connect(m_model, &RadioModel::backendSliceIqFrameReady,
                this, &TciServer::onSliceIqReady);
        connect(m_model, &RadioModel::backendRebuilt, this, &TciServer::retireAllRxRoutes);
        // A new backend holds no taps; reconcileIqStreams() re-arms them when
        // its slices arrive.
        connect(m_model, &RadioModel::backendRebuilt, this, [this] {
            m_hostIqSlices.clear();
            m_hostIqRate = 0;
            m_hostIqDecimators.clear();
        });
    }

    // Cache S-meter values for periodic broadcast (avoid flooding clients)
    if (m_model) {
        connect(&m_model->meterModel(), &MeterModel::sLevelChanged,
                this, [this](int sliceIndex, float dbm) {
            if (sliceIndex >= 0 && sliceIndex < 8)
                m_cachedSLevel[sliceIndex] = dbm;
        });
    }

    // Cache TX meter values
    if (m_model) {
        m_lastRadioTx = m_model->isRadioTransmitting();
        connect(m_model, &RadioModel::radioTransmittingChanged, this,
            &TciServer::onRadioTransmittingChanged);
        connect(m_model, &RadioModel::radioTransmitConfirmed, this,
            &TciServer::onRadioTransmitConfirmed);
        m_txSwrClock.start();
        connect(&m_model->meterModel(), &MeterModel::txMetersChanged,
                this, [this](float fwd, float swr, bool swrValid) {
            m_cachedFwdPower = fwd;
            // TCI's wire format has no absent marker; 1.0 is what this cache
            // held before any SWR arrived, so absence maps back to it rather
            // than to 0.0 (which is out of the meter's domain).
            // The raw ratio is only a measurement while carrier is present.
            // Gate it on instantaneous forward power with the same validity
            // filter the S-meter uses, so a reading taken without measurable
            // carrier holds the last trusted value instead of reaching TCI
            // clients as a fresh SWR.
            const RadioSwrValidityFilter::Result gated = m_txSwrFilter.update(
                m_model->meterModel().fwdPowerInstant(),
                swrValid ? swr : 1.0f,
                m_txSwrClock.elapsed(), kTciMaximumSwr);
            m_cachedSwr = gated.hasReading ? gated.displayedSwr : 1.0f;
        });
        // tx_sensors' mic field is the same "transmit level" the S-meter's
        // Level face shows: MICPEAK where the radio publishes no MIC (HL2).
        connect(&m_model->meterModel(), &MeterModel::micMetersChanged,
                this, [this](float micLevel, float, float micPeak, float) {
            m_cachedMicLevel =
                m_model->meterModel().transmitLevelFaceValue(micLevel, micPeak);
        });
        connect(&m_model->meterModel(), &MeterModel::swAlcChanged,
                this, [this](float dbfs) {
            m_cachedAlc = dbfs;
        });

        // RF/tune power → `drive:` / `tune_drive:` broadcast (#4161). Without
        // this, power was announced only in the init burst and as an echo to
        // the client that set it: a GUI change or the radio's own per-band
        // power restore on QSY stayed invisible to every TCI client until
        // reconnect, leaving control-surface dials showing a stale figure
        // while the operator keyed an amplifier against it (#4310).
        connect(&m_model->transmitModel(), &TransmitModel::rfPowerChanged,
                this, [this](int) { m_drivePending = true; queuePowerBroadcast(); });
        connect(&m_model->transmitModel(), &TransmitModel::tunePowerChanged,
                this, [this](int) { m_tuneDrivePending = true; queuePowerBroadcast(); });

        // `tune:` follows the model whatever started the tune: the TX applet,
        // a TCI client, or the radio's own status (#3327).
        m_lastTuneSent = m_model->transmitModel().isTuning();
        connect(&m_model->transmitModel(), &TransmitModel::tuneChanged,
                this, &TciServer::scheduleTuneBroadcast);
    }

    if (m_model) {
        // The backend owns DAX registration and recovery. TCI keeps its
        // channel-to-receiver cache in sync through the model's retirement signal.
        // Re-run DAX setup on (re)connect or slice add: a client that requested audio
        // before the radio was connected or had slices got a silent no-op from
        // ensureDaxForTci() and would otherwise never get an RX stream (#3270).
        connect(m_model, &RadioModel::connectionStateChanged,
                this, [this](bool connected) {
            updateLineOutCapture();
            if (!connected) {
                // A backend may retain its capabilities while disconnected.
                // Tell clients that every receiver is unavailable before the
                // reconnect teardown clears the stable receiver map.
                broadcastTxPermissions();
                // Radio dropped: RadioModel resets the DAX channel manager
                // (the radio reaps our streams server-side, #3305). Drop the
                // routing cache and the slice-assignment bookkeeping: slices
                // are being destroyed with the connection, and a
                // releaseDaxForTci() that runs later (e.g. the debounced grace
                // timer firing after a quick radio reconnect) must not
                // setDaxChannel(0) on the RECREATED slices — that would strip
                // a profile-restored DAX assignment from a slice we no longer
                // manage.
                retireAllRxRoutes();
                m_channelTrx.clear();
                m_channelSlice.clear();
                m_tciDaxSlices.clear();
                // The radio's streams and pan bindings died with the
                // connection; only the logical subscriptions survive, and
                // reconcileIqStreams() re-arms them when slices return.
                resetIqStreamBookkeeping();
                m_trxMap.clear();  // #4567: slices die with the connection
                m_lastDdsCenterHz.clear();
                m_routingState.reset();
                scheduleClientSplitSync();
                m_createdVfoBSlices.clear();
                m_createdVfoBPans.clear();
                dropOwedRoute();
                m_pendingVfoBCreate.reset();
                // A key-up waiting here, held for the unkey or queued behind a
                // route change, cannot be carried out on a radio that is gone:
                // refuse it rather than drop it unanswered.
                if (m_pendingTrxRequest) {
                    const QPointer<TciServer> self(this);
                    declinePendingKeyUp("the radio disconnected");
                    if (!self) { return; }
                }
                m_pendingTrxRequest.reset();
                m_pendingRouteCommands.clear();
                m_routeTransitionInFlight = false;
                ++m_routeTransitionGeneration;
                // A key-up the radio accepted but never confirmed is answered:
                // its confirmation timer stands down once this state is cleared.
                if (m_tciPttRequestedOn && !m_tciPttConfirmedOn && m_tciPttClient) {
                    const QPointer<TciServer> self(this);
                    replyText(m_tciPttClient, QStringLiteral("trx:%1,false;").arg(m_tciPttTrx));
                    if (!self) { return; }
                }
                m_tciPttRequestedOn = false;
                m_tciPttConfirmedOn = false;
                m_tciPttCancelPending = false;
                m_tciPttWantsAudio = false;
                // The Icom unkey barrier ends with the connection. Left running,
                // it would republish keyed and refuse key-ups after a reconnect
                // until a later CI-V readback cleared it. If it already timed out
                // and republished keyed, report the unkey that readback would
                // have reported: the radio is gone.
                if (m_icomUnkeySettle.isAwaitingConfirmation()
                    && !m_icomUnkeySettle.isSettling()) {
                    broadcastActualTxState(false);
                }
                m_icomUnkeySettle.cancel();
                m_tciPttUnkeyReported = false;
                clearTciPttClient();
                stopTxChrono();
                // No message can be built while disconnected: park the
                // hw_sensors timer; the connect below re-arms it.
                m_hwSensorsTimer->stop();
                return;
            }
            // Wake hw_sensors: due times kept while parked are in the past.
            if (m_running.load(std::memory_order_acquire)) {
                for (const auto& cs : m_clients) {
                    if (cs.hwSensorsEnabled) {
                        m_hwSensorsTimer->start(0);
                        break;
                    }
                }
            }
            for (const auto& cs : m_clients) {
                if (cs.audioEnabled) {
                    qCInfo(lcCat) << "TCI: radio reconnected — re-arming DAX"
                                  << "for pending audio client (#3270)";
                    ensureDaxForTci();
                    break;
                }
            }
            reconcileIqStreams();
        });
        connect(m_model, &RadioModel::sliceAdded,
                this, [this](SliceModel* s) {
            // Bind receiver numbers first, before anything derives a trx (#4567). Walk
            // every live slice in list order, not just the new one: after a reconnect the
            // status replay reclaims slices without sliceAdded while the map was cleared.
            // acquire() is idempotent (a recreate reuses its binding, new slices get the
            // lowest free number) and on an empty map reproduces positional numbering.
            // The added slice is already in the list here.
            if (s) {
                // Only newly acquired bindings are announced: a recreate inside
                // the settle window still holds its binding and stays silent (#6352).
                QList<int> acquired;
                for (SliceModel* live : m_model->slices()) {
                    if (!live)
                        continue;
                    const bool wasBound = m_trxMap.trxForSliceId(live->sliceId()) >= 0;
                    const int trx = m_trxMap.acquire(live->sliceId());
                    if (!wasBound)
                        acquired.append(trx);
                }
                for (int trx : acquired)
                    broadcast(QStringLiteral("rx_enable:%1,true;").arg(trx));
                // Bind every live slice before advertising permissions so a
                // reconnect or multi-slice add keeps the stable trx map.
                broadcastTxPermissions();
            }
            for (const auto& cs : m_clients) {
                if (cs.audioEnabled) {
                    qCInfo(lcCat) << "TCI: slice added — re-arming DAX"
                                  << "for active audio client (#3270)";
                    ensureDaxForTci();
                    break;
                }
            }
            // IQ subscriptions survive a radio reconnect and the 500 ms
            // stable-receiver slice recreation window. Reconcile after the
            // trx map has been rebound so every stream returns to the same
            // receiver/pan instead of silently following list position.
            reconcileIqStreams();
        });
        // A slice taken back after a reconnect emits no sliceAdded, only this edge.
        // Bind it quietly: the client already knows it, but its close needs a trx (#6352).
        connect(m_model, &RadioModel::slotOccupancyChanged, this, [this](int sliceId) {
            bool bindingsChanged = false;
            for (SliceModel* live : m_model->slices()) {
                if (live && m_trxMap.trxForSliceId(live->sliceId()) < 0) {
                    m_trxMap.acquire(live->sliceId());
                    bindingsChanged = true;
                }
            }
            // Reclaim binds slices without sliceAdded; owner confirmation can
            // also settle an already-bound early slice. Publish only after
            // every receiver binding is complete.
            if (bindingsChanged) {
                broadcastTxPermissions();
            } else if (SliceModel* slice = m_model->slice(sliceId)) {
                broadcastTxPermission(slice);
            }
            if (m_model->isSlotForeign(sliceId)) {
                const int trx = m_trxMap.trxForSliceId(sliceId);
                if (trx >= 0) {
                    broadcast(QStringLiteral("tx_enable:%1,false;").arg(trx));
                }
            }
        });
        // A removed slice never fires daxChannelChanged, so without this the
        // Tci hold on its channel stays set forever and the dax_rx stream
        // lingers until the TCI client disconnects (pre-existing orphan,
        // closed alongside #3305 per PR #4017 review item 4). Release any
        // Tci-held channel that no remaining slice carries; the sliceAdded
        // re-arm above re-acquires when a replacement slice appears.
        connect(m_model, &RadioModel::sliceRemoved,
                this, [this](int sliceId) {
            m_createdVfoBSlices.remove(sliceId);
            m_createdVfoBPans.remove(sliceId);
            retireSliceRx(sliceId);
            if (!m_hostIqSlices.isEmpty()) {
                reconcileHostIqTaps();
            }
            const bool removedTxRoute = sliceId == m_routingState.txSliceId();
            m_routingState.removeSlice(sliceId);
            scheduleClientSplitSync();
            if (m_owedRouteFinish && (sliceId == m_owedRouteFinish->rxSliceId
                                      || sliceId == m_owedRouteFinish->createdSliceId)) {
                giveUpOwedRoute();   // the route is gone; a held confirmation is now true
            }
            if (removedTxRoute && (m_tciPttRequestedOn || m_tciPttConfirmedOn)) {
                abortTciPtt();
            }
            m_tciDaxSlices.remove(sliceId);
            // Closing the TX slice ends a GUI split without a txSliceChanged edge.
            QTimer::singleShot(kSplitSettleMs, this, [this] { publishMainSplit(); });

            // Under the #4567 sticky map a removal does NOT renumber the
            // survivors (that renumbering was #4160's original concern) —
            // publishActiveTrx() still runs because the removed slice may
            // have been the focused one, and the active-trx broadcast must
            // move off the dead index.
            publishActiveTrx();

            // m_lastTxTrx survives the band-change recreate gap so drive:/tune_drive: stay
            // labelled. Defer past the ~340 ms settle: a band change re-adds the same
            // slice id in time (no-op); a genuine close leaves the trx dead and the cache
            // resets to the burst default.
            if (!m_trxMap.trxHasLiveSlice(m_model, m_lastTxTrx)) {
                QTimer::singleShot(500, this, [this]() {
                    if (m_model && !m_trxMap.trxHasLiveSlice(m_model, m_lastTxTrx)) {
                        m_lastTxTrx = 0;
                        if (m_txPowerMaxNotice) {
                            m_txPowerMaxNotice->queue();  // its line names this trx
                        }
                    }
                });
            }

            // #4567: release the removed slice's receiver binding only if
            // this is a genuine close. Same settle-window shape as the
            // m_lastTxTrx cache above: a band-change recreate re-adds the
            // same Flex slice id well within 500 ms and reclaims its number
            // via acquire() (so surviving slices never renumber); a genuine
            // close leaves the id dead and frees the number for reuse.
            // The timer also fires during teardown after m_trxMap.clear() —
            // intentional no-op: release() of an absent key does nothing and
            // the liveness guard holds. The close is announced here, not
            // synchronously, so a recreate never reports the receiver gone;
            // the trx is read while the binding is still held (#6352).
            const quint64 generation = ++m_closeGeneration[sliceId];
            QTimer::singleShot(500, this, [this, sliceId, generation]() {
                // A later removal of this id started its own window; this one
                // would end inside it and report a live recreate as a close.
                if (m_closeGeneration.value(sliceId) != generation)
                    return;
                m_closeGeneration.remove(sliceId);
                if (m_model && !m_model->slice(sliceId)) {
                    const int trx = m_trxMap.trxForSliceId(sliceId);
                    if (trx >= 0 && !m_trxMap.trxHasLiveSlice(m_model, trx)) {
                        broadcast(QStringLiteral("tx_enable:%1,false;").arg(trx));
                        broadcast(QStringLiteral("rx_enable:%1,false;").arg(trx));
                    }
                    m_trxMap.release(sliceId);
                }
            });

            auto* ps = m_model ? m_model->daxReceive() : nullptr;
            if (!ps) return;
            for (int ch = 1; ch <= 8; ++ch) {
                if (!ps->daxChannelHeldBy(ch, DaxConsumer::Tci))
                    continue;
                bool stillWanted = false;
                for (auto* s : m_model->slices()) {
                    if (s && s->daxChannel() == ch) { stillWanted = true; break; }
                }
                if (!stillWanted) {
                    qCInfo(lcCat) << "TCI: releasing DAX channel" << ch
                                  << "after slice" << sliceId << "removal (#3305)";
                    ps->releaseDaxChannel(ch, DaxConsumer::Tci, this);
                    m_channelTrx.remove(ch);
                    m_channelSlice.remove(ch);
                }
            }
        });

        connect(m_model, &RadioModel::panadapterRemoved, this,
                [this](const QString& panId) {
            m_lastDdsCenterHz.remove(panId);
        });

        connect(m_model, &RadioModel::panTransmitInhibitChanged, this,
                [this](const QString& panId) {
            if (!m_model) {
                return;
            }
            for (SliceModel* slice : m_model->slices()) {
                if (slice && slice->panId() == panId) {
                    broadcastTxPermission(slice);
                }
            }
        });

        connect(m_model, &RadioModel::capabilitiesChanged, this,
                [this](bool, const RadioCapabilities&) {
            updateLineOutCapture();
            broadcastTxPermissions();
            announceEffectiveIqSampleRate();
            reconcileIqStreams();
            announceExtensionSet();
        });

        // Panadapter recenter → dds: broadcast. The DAX IQ stream a skimmer
        // (CW Skimmer / SDC) decodes is centered on the panadapter, not the
        // slice (FlexLib: DAXIQChannel is a Panadapter property). When a pan
        // scrolls/recenters, every slice on that pan shares the new IQ center,
        // so emit dds:<trx>,<panCenterHz>; for each — mirroring the vfo:
        // broadcast in wireSlice(). Without it a skimmer's spots drift as the
        // pan moves. (#3910)
        auto wirePan = [this](PanadapterModel* pan) {
            if (!pan) {
                return;
            }
            if (pan->centerKnown()) {
                m_lastDdsCenterHz.insert(
                    pan->panId(), TciProtocol::mhzToHz(pan->centerMhz()));
            }
            connect(pan, &PanadapterModel::infoChanged, this,
                    [this, pan](double centerMhz, double /*bwMhz*/) {
                if (!m_model) {
                    return;
                }
                const long long hz = TciProtocol::mhzToHz(centerMhz);
                // infoChanged also fires on bandwidth-only (zoom) changes, so
                // gate on an actual IQ-center move. Update the gate even with
                // no clients so it cannot drift from model state (#3910,
                // #3913 review).
                if (m_lastDdsCenterHz.value(pan->panId(), -1) == hz) {
                    return;
                }
                m_lastDdsCenterHz.insert(pan->panId(), hz);
                if (m_clients.isEmpty()) {
                    return;
                }
                for (auto* s : m_model->slices()) {
                    if (s && s->panId() == pan->panId()) {
                        broadcastSliceFrequencies(s);
                    }
                }
            });
        };
        connect(m_model, &RadioModel::panadapterAdded, this, wirePan);
        for (auto* pan : m_model->panadapters()) {
            wirePan(pan);
        }

    }

    // Periodic status broadcast (200ms — S-meter, TX sensors, TX state)
    m_meterTimer = new QTimer(this);
    m_meterTimer->setInterval(200);
    connect(m_meterTimer, &QTimer::timeout, this, &TciServer::broadcastStatus);
    m_hwSensorsTimer = new QTimer(this);
    m_hwSensorsTimer->setSingleShot(true);
    // A coarse timer may fire up to 5% early, miss the due time and re-arm.
    m_hwSensorsTimer->setTimerType(Qt::PreciseTimer);
    connect(m_hwSensorsTimer, &QTimer::timeout, this, &TciServer::serviceHwSensors);

    // Rate limiter for drive:/tune_drive: — see queuePowerBroadcast().
    m_powerRateTimer = new QTimer(this);
    m_powerRateTimer->setSingleShot(true);
    m_powerRateTimer->setInterval(kPowerRateLimitMs);
    connect(m_powerRateTimer, &QTimer::timeout, this, [this]() {
        if (!m_drivePending && !m_tuneDrivePending) {
            return;  // no trailing change; let the timer lapse so the next
                     // change gets a fresh leading edge
        }
        broadcastPower();
        m_powerRateTimer->start();
    });

    registerTxPassbandGroup();

    // Extension set, HL2 group: the same limiter for the filter board notice.
    m_hl2FilterNotice = std::make_unique<TciExtensionNotice>(
        this, kPowerRateLimitMs, [this] { return broadcastHl2FilterBoard(); });
    m_hl2SetRateTimer = new QTimer(this);
    m_hl2SetRateTimer->setSingleShot(true);
    m_hl2SetRateTimer->setInterval(kPowerRateLimitMs);
    connect(m_hl2SetRateTimer, &QTimer::timeout, this, &TciServer::flushHl2Set);
    if (m_model) {
        TransmitModel* tx = &m_model->transmitModel();
        connect(tx, &TransmitModel::moxChanged, this, &TciServer::onHl2TransmitStateChanged);
        connect(tx, &TransmitModel::transmittingChanged, this,
                &TciServer::onHl2TransmitStateChanged);
        connect(tx, &TransmitModel::tuneChanged, this, &TciServer::onHl2TransmitStateChanged);
        connect(m_model, &RadioModel::radioTransmittingChanged, this,
                &TciServer::onHl2TransmitStateChanged);
    }
    registerHl2Group();
    registerAntennaGroups();

    // Extension set, span: the same limiter as drive: for its notification,
    // and a bound on how long each dispatched set waits for the radio's report.
    m_spanNotice = std::make_unique<TciExtensionNotice>(
        this, kPowerRateLimitMs, [this] { return broadcastSpan(); });
    m_spanAnswerTimer = new QTimer(this);
    m_spanAnswerTimer->setSingleShot(true);
    m_spanAnswerTimer->setTimerType(Qt::PreciseTimer);
    connect(m_spanAnswerTimer, &QTimer::timeout, this, [this]() { queueSpanNotice(); });
    registerSpanGroup();

    // Debounced DAX RX teardown — see scheduleDaxRelease(). Single-shot; a
    // reconnecting audio client cancels it before it fires.
    m_daxReleaseTimer = new QTimer(this);
    m_daxReleaseTimer->setSingleShot(true);
    connect(m_daxReleaseTimer, &QTimer::timeout, this, [this]() {
        bool anyAudio = false;
        for (const auto& cs : m_clients)
            if (cs.audioEnabled) { anyAudio = true; break; }
        if (anyAudio) {
            qCWarning(lcCat) << "TCI: DAX release grace expired but an audio client is active — keeping DAX RX";
            return;
        }
        qCWarning(lcCat) << "TCI: DAX release grace expired, no audio client returned — releasing DAX RX now";
        releaseDaxForTci();
    });

    if (m_model) {
        const auto bindSlice = [this](SliceModel* slice) {
            connect(slice, &SliceModel::daxChannelChanged, this,
                    [this] { refreshRxBindings(); });
            refreshRxBindings();
        };
        connect(m_model, &RadioModel::sliceAdded, this, bindSlice);
        connect(m_model, &RadioModel::sliceRemoved, this,
                [this] { refreshRxBindings(); });
        // A session can create TCI after the backend restored its slices.
        // Seed the sticky map before publishing any audio bindings; positional
        // fallback would silently renumber survivors on the first removal.
        for (SliceModel* slice : m_model->slices()) {
            m_trxMap.acquire(slice->sliceId());
        }
        for (SliceModel* slice : m_model->slices()) { bindSlice(slice); }
    }
    for (int ch = 1; ch <= 8; ++ch) { m_io->setRxGain(ch, m_rxChannelGain[ch - 1]); }
    // After the trx map is seeded and wired, which the gain lines name.
    registerRxGainGroups();
    registerTxPowerMaxGroup();
    registerActiveSliceGroup();
}

TciServer::~TciServer()
{
    {
        QMutexLocker lock(&m_pcmIngress->mutex);
        m_pcmIngress->worker = nullptr;
    }
    stop();
    if (m_model) { m_model->clearClientSplit(this); }
}

bool TciServer::start(quint16 requestedPort)
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (isRunning()) { return true; }
    m_ioThread = std::make_unique<QThread>();
    m_ioThread->setObjectName(QStringLiteral("TciIo"));
    m_io->moveToThread(m_ioThread.get());
    AetherSDR::startStreamThread(m_ioThread.get());   // High QoS; see AppActivity.h
    bool started = false;
    quint16 bound = 0;
    QMetaObject::invokeMethod(m_io.get(), [&] {
        started = m_io->start(requestedPort);
        bound = m_io->port();
    }, Qt::BlockingQueuedConnection);
    m_running.store(started, std::memory_order_release);
    m_boundPort.store(bound, std::memory_order_release);
    if (started) { m_meterTimer->start(); }
    else { stopIo(); }
    return started;
}

void TciServer::stopIo()
{
    m_meterTimer->stop();
    m_hwSensorsTimer->stop();
    m_daxReleaseTimer->stop();
    m_powerRateTimer->stop();
    m_pendingTrxRequest.reset();
    m_pendingRouteCommands.clear();
    m_routeTransitionInFlight = false;
    ++m_routeTransitionGeneration;
    for (ClientState& client : m_clients) {
        releaseTciKeyer(client);
        client.txProducer.invalidate();
        abortTciCwText(client);
        if (client.socket) {
            client.socket->lifetime->live.store(false, std::memory_order_release);
            client.socket->disconnect(this);
            if (client.socket->parent() == this) { client.socket->deleteLater(); }
        }
        delete client.protocol;
    }
    m_clients.clear();
    if (m_ioThread && m_ioThread->isRunning()) {
        // One-way barrier only: the worker never waits on this thread.
        QThread* owner = thread();
        QMetaObject::invokeMethod(m_io.get(), [this, owner] {
            m_io->stop();
            m_io->moveToThread(owner);
        }, Qt::BlockingQueuedConnection);
        m_ioThread->quit();
        if (!m_ioThread->wait(3000)) {
            // The worker and its children are already back on this thread;
            // only the empty event-loop thread remains. Never destroy a live
            // QThread or abort the application because its join timed out.
            qCWarning(lcCat) << "TCI: I/O thread join timed out; deferring thread deletion";
            QThread* retiring = m_ioThread.release();
            connect(retiring, &QThread::finished, retiring, &QObject::deleteLater);
            if (!retiring->isRunning()) { retiring->deleteLater(); }
        }
    } else { m_io->stop(); }
    m_running.store(false, std::memory_order_release);
    m_boundPort.store(0, std::memory_order_release);
    m_clientCount.store(0, std::memory_order_release);
    emit clientCountChanged(0);
    emit clientsChanged();
}

void TciServer::stop()
{
    Q_ASSERT(QThread::currentThread() == thread());
    const bool hadResources = isRunning() || !m_clients.isEmpty() || !m_tciDaxSlices.isEmpty();
    abortTciPtt();
    stopTciOwnedTune();
    m_pendingRouteCommands.clear();
    m_pendingTrxRequest.reset();
    teardownTciRoute();
    releaseAllIqStreams();
    stopIo();
    updateLineOutCapture();
    if (hadResources) { releaseDaxForTci(); }
}

bool TciServer::isRunning() const
{
    return m_running.load(std::memory_order_acquire);
}

quint16 TciServer::port() const
{
    return m_boundPort.load(std::memory_order_acquire);
}

void TciServer::broadcastMasterVolume(int pct)
{

    if (pct < 0)   pct = 0;
    if (pct > 100) pct = 100;
    // Wire scale is dB (-60..0) per the TCI spec; pct is the internal
    // 0-100 amplitude from the title bar slider / applyMasterVolume.
    broadcast(QStringLiteral("volume:%1;")
                  .arg(TciProtocol::volumeDbFromPercent(pct)));
}

// Rate-limited entry point for TransmitModel's power signals (#4161).
//
// Leading edge sends immediately, so a client's own SET still echoes in a few
// ms and a band change announces the new per-band power without added latency.
// Anything arriving inside the window is collapsed: one trailing send carries
// whatever the latest value turned out to be. A power-slider drag steps ~40
// times a second (each step is its own `transmit set rfpower=` to the radio),
// and relaying every one floods clients that are often on the far side of a
// SmartLink hop.
void TciServer::queuePowerBroadcast()
{
    // The pending flag for the field that changed is set by the caller. Inside
    // the rate window we do nothing more — the trailing flush picks it up.
    if (m_powerRateTimer->isActive()) {
        return;
    }
    broadcastPower();
    m_powerRateTimer->start();
}

void TciServer::broadcastPower()
{
    if (m_clients.isEmpty() || !m_model) {
        m_drivePending = false;
        m_tuneDrivePending = false;
        // Forget what was last sent. The de-dup below means "the clients
        // already have this value", which is worthless with none attached:
        // power moves while disconnected, a reconnecting client is seeded
        // from the init burst, and a surviving cache would then suppress the
        // next genuine change back to the remembered value — dial stuck on
        // the old figure while the radio keys at the new one (#4161).
        m_lastDriveSent = -1;
        m_lastTuneDriveSent = -1;
        return;
    }
    auto& tx = m_model->transmitModel();
    // Resolve the TX trx, falling back to the last known one when a slice
    // recreation has momentarily cleared every TX flag (#4161). Refresh the
    // cache whenever a real TX slice is found.
    int trx = m_trxMap.txSliceTrxOrNone(m_model);
    if (trx < 0) {
        trx = m_lastTxTrx;
    } else {
        m_lastTxTrx = trx;
    }

    // Only the field that actually changed is sent — sending drive must not
    // drag tune_drive onto the wire (and vice versa). Value de-dup still
    // guards a change that lands back on the last-sent value inside a window.
    if (m_drivePending) {
        m_drivePending = false;
        if (tx.rfPower() != m_lastDriveSent) {
            m_lastDriveSent = tx.rfPower();
            broadcast(QStringLiteral("drive:%1,%2;").arg(trx).arg(m_lastDriveSent));
        }
    }
    if (m_tuneDrivePending) {
        m_tuneDrivePending = false;
        if (tx.tunePower() != m_lastTuneDriveSent) {
            m_lastTuneDriveSent = tx.tunePower();
            broadcast(QStringLiteral("tune_drive:%1,%2;")
                          .arg(trx).arg(m_lastTuneDriveSent));
        }
    }
}

// Recompute the focused TRX and tell clients if it moved (#4160). Also called
// on slice removal: trx is positional, so removal renumbers later slices
// without the focused slice emitting anything, and nothing else would
// self-correct. Runs with no clients too, since m_activeTrx seeds each new
// client's init burst.
void TciServer::publishActiveTrx()
{
    int trx = -1;
    QString letter;
    // Resolved from the remembered slice rather than a scan: during a focus
    // switch SliceModel::setActive() sets the incoming slice optimistically
    // while the outgoing one keeps its flag until the radio echoes active=0,
    // so a scan can transiently see two active slices (#3854 review).
    if (m_activeSlice && m_model && m_model->slices().contains(m_activeSlice)) {
        trx = m_trxMap.trxForSlice(m_model, m_activeSlice);
        letter = TciProtocol::sanitizeSliceLetter(m_activeSlice->letter());
    }

    // Letter is part of the dedupe: the radio can relabel a slice without
    // focus moving (MultiFlex reassignment, #2606), and a controller showing
    // "Slice A" must not keep showing it after the radio calls it B.
    if (trx == m_activeTrx && letter == m_activeLetter) return;
    m_activeTrx = trx;
    m_activeLetter = letter;
    for (auto& c : m_clients) {
        if (c.protocol) c.protocol->setActiveSlice(trx, letter);
    }
    if (!m_clients.isEmpty()) {
        if (const QString line = activeSliceStateLine(); !line.isEmpty()) {
            broadcastExtension(line);
        }
    }
}

QString TciServer::activeSliceStateLine() const
{
    if (!m_model || !m_model->isConnected() || m_activeTrx < 0) {
        return {};
    }
    return QStringLiteral("aethersdr_active_slice:%1,%2;").arg(m_activeTrx).arg(m_activeLetter);
}

void TciServer::registerActiveSliceGroup()
{
    TciExtensionSet::Group group;
    group.token = QStringLiteral("active_slice");
    group.commands = {QStringLiteral("aethersdr_active_slice")};
    group.offered = [this] { return m_model && m_model->isConnected(); };
    group.stateLines = [this] {
        const QString line = activeSliceStateLine();
        return line.isEmpty() ? QStringList{} : QStringList{line};
    };
    group.handle = [this](const QString&, const QStringList& args) {
        TciExtensionSet::Result result;
        if (args.isEmpty()) {
            result.reply = activeSliceStateLine();
        }
        return result;
    };
    registerExtensionGroup(std::move(group));
}

void TciServer::setTxGain(float gain)
{
    const float clamped = std::clamp(gain, 0.0f, 1.0f);
    if (m_txGain == clamped) return;
    m_txGain = clamped;
    m_io->post([io = m_io.get(), gain = m_txGain, mode = overflowMode()] { io->setTxGain(gain, mode); });
    auto& s = AppSettings::instance();
    s.setValue("TciTxGain", QString::number(clamped, 'f', 2));
    s.save();
}

void TciServer::setOverflowMode(int mode)
{
    if (mode < 0 || mode > 2) return;
    auto next = static_cast<OverflowMode>(mode);
    if (m_overflowMode == next) return;
    m_overflowMode = next;
    m_io->post([io = m_io.get(), gain = m_txGain, mode] { io->setTxGain(gain, mode); });
    auto& s = AppSettings::instance();
    s.setValue("TciTxOverflowMode", QString::number(mode));
    s.save();
}

void TciServer::setRxChannelGain(int channel, float gain)
{
    if (channel < 1 || channel > 8) return;
    if (!std::isfinite(gain)) return;
    const float clamped = std::clamp(gain, 0.0f, 1.0f);
    if (m_rxChannelGain[channel - 1] == clamped) return;
    m_rxChannelGain[channel - 1] = clamped;
    m_io->post([io = m_io.get(), channel, clamped] { io->setRxGain(channel, clamped); });
    auto& s = AppSettings::instance();
    s.setValue(QStringLiteral("TciRxGain%1").arg(channel),
               QString::number(clamped, 'f', 2));
    s.save();
}

float TciServer::rxChannelGain(int channel) const
{
    if (channel < 1 || channel > 8) return 1.0f;
    return m_rxChannelGain[channel - 1];
}

void TciServer::onClientOpened(std::shared_ptr<TciClientLifetime> lifetime,
                               QHostAddress address, quint16 endpointPort)
{
    if (!isRunning() || !lifetime->live.load(std::memory_order_acquire)) { return; }
    auto* ws = new TciClient(this);
    ws->lifetime = std::move(lifetime);
    ws->address = address;
    ws->endpointPort = endpointPort;
    TciIoWorker* io = m_io.get();
    const quint64 id = ws->id();
    ws->textSink = [io, id](const QString& text) -> qint64 {
        return io->post([io, id, text] { io->sendText(id, text); }, text.size() * 2)
            ? text.size() : -1;
    };
    ws->binarySink = [io, id](const QByteArray& data) -> qint64 {
        return io->post([io, id, data] { io->sendBinary(id, data); }, data.size())
            ? data.size() : -1;
    };
    ws->streamSink = [io, id](const QByteArray& data) -> qint64 {
        // A refused frame is dropped (0), as when the socket is behind.
        return io->postStream([io, id, data] { io->sendStreamFrame(id, data); }, data.size())
            ? data.size() : 0;
    };
    ws->closeSink = [io, id](QWebSocketProtocol::CloseCode code, const QString& reason) {
        io->post([io, id, code, reason] { io->closeClient(id, code, reason); });
    };
    qCInfo(lcCat) << "TciServer: client connected from"
              << ws->peerAddress().toString();
    resolvePeerProcess(ws);
    addClient(ws);
    ClientState* added = clientStateFor(ws);
    if (!added) { return; }
    const TxCoordinator::Producer producer = added->txProducer;
    io->post([io, id, producer] { io->activate(id, producer); });
}

void TciServer::addClient(TciClient* ws)
{
    auto* protocol = new TciProtocol(m_model, &m_routingState, &m_trxMap);
    // Seed the legacy `active_slice` GET from the current GUI focus.
    protocol->setActiveSlice(m_activeTrx, m_activeLetter);
    // The IQ rate is shared across clients; a client joining after another
    // has moved it must not be told the 48000 default in its init burst.
    protocol->setIqSampleRate(achievedIqSampleRate());
    protocol->setCenterLockQuery(m_centerLockQuery);
    protocol->setMainSplitQuery([this] { return mainSplitActive(); });
    protocol->setOnAirTrxQuery([this] { return onAirTrx(); });

    ClientState cs;
    cs.txProducer = ([model = m_model, ws]() {
        return model->registerTxProducer(ws);
    })();
    if (!cs.txProducer.valid()) {
        qCWarning(lcCat) << "TciServer: TX producer registration failed for"
                 << ws->peerAddress().toString()
                 << "— TCI PTT will be refused";
    }
    cs.socket = ws;
    cs.protocol = protocol;
    cs.connectedAtMs = m_tciPttTelemetryClock.elapsed();
    // RX converters are created lazily per attributed stream.
    m_clients.append(cs);

    connect(ws, &TciClient::textMessageReceived,
        this, &TciServer::onTextMessage);
    connect(ws, &TciClient::binaryMessageReceived,
        this, &TciServer::onBinaryMessage);
    connect(ws, &TciClient::disconnected,
        this, &TciServer::onClientDisconnected);
    connect(ws, &TciClient::errorOccurred, this,
        [this, ws](QAbstractSocket::SocketError error) {
            noteClientSocketError(ws, static_cast<int>(error));
        });

    m_clientCount.store(m_clients.size(), std::memory_order_release);
    emit clientCountChanged(m_clients.size());
    emit clientsChanged();

    sendInitBurst(ws);
    syncClient(m_clients.last());
}


// An in-process client (RFC #7720): the sinks feed this object instead of a
// WebSocket, and its text enters exactly where a network client's does.
class TciServer::LocalClient final : public TciLocalClient {
public:
    LocalClient(TciServer* server, TciClient* client)
        : m_server(server), m_client(client)
    {
        // stop() deletes its clients without a disconnect signal.
        connect(client, &QObject::destroyed, this,
                [this] { end(TciServer::tr("The TCI server stopped")); });
    }

    ~LocalClient() override
    {
        // The normal disconnect path: it releases any key this client holds
        // and drops its subscriptions, as for a network client that drops.
        if (!m_detached && m_server && m_client) {
            m_detached = true;
            emit m_client->disconnected();
        }
    }

    void start() override
    {
        if (m_started) {
            return;
        }
        m_started = true;
        const QPointer<LocalClient> self(this);
        const QStringList held = std::exchange(m_held, {});
        for (const QString& text : held) {
            emit textReceived(text);
            if (!self || m_detached) {
                return;
            }
        }
    }

    // From the server's text sink.
    void fromServer(const QString& text)
    {
        if (m_started) {
            emit textReceived(text);
        } else {
            m_held.append(text);
        }
    }

    bool sendText(const QString& text) override
    {
        if (m_detached || !m_server || !m_client || !m_client->live()) {
            return false;
        }
        m_server->deliverLocalText(m_client, text);
        return true;
    }

    // The server closed this client; a network client's transport would now
    // report the disconnect, so this one does too.
    void serverClosed(const QString& reason)
    {
        if (!m_detached && m_server && m_client) {
            m_detached = true;
            emit m_client->disconnected();
        }
        end(reason.isEmpty() ? TciServer::tr("The TCI server closed the session") : reason);
    }

private:
    void end(const QString& reason)
    {
        m_detached = true;
        if (!m_closedSignaled) {
            m_closedSignaled = true;
            emit closed(reason);
        }
    }

    QPointer<TciServer> m_server;
    QPointer<TciClient> m_client;
    QStringList m_held;  // until start()
    bool m_started{false};
    bool m_detached{false};
    bool m_closedSignaled{false};
};

TciLocalClient* TciServer::attachLocalClient(const QString& label, QString* whyNot)
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (!isRunning()) {
        if (whyNot) {
            *whyNot = tr("Turn on the TCI server (the Enabled button in the TCI Server applet)");
        }
        return nullptr;
    }
    auto* ws = new TciClient(this);
    ws->inProcess = true;
    ws->localLabel = label;
    auto* local = new LocalClient(this, ws);
    const QPointer<LocalClient> target(local);
    ws->textSink = [target](const QString& text) -> qint64 {
        if (!target) { return -1; }
        target->fromServer(text);
        return text.size();
    };
    // No binary route: audio, IQ and line-out frames are dropped and counted.
    ws->binarySink = [target](const QByteArray& data) -> qint64 {
        if (target) { emit target->binaryDropped(data.size()); }
        return data.size();
    };
    ws->streamSink = [target](const QByteArray& data) -> qint64 {
        if (target) { emit target->binaryDropped(data.size()); }
        return 0;
    };
    ws->closeSink = [target](QWebSocketProtocol::CloseCode, const QString& reason) {
        // Never re-enter the server from inside its own close().
        QTimer::singleShot(0, target, [target, reason] {
            if (target) { target->serverClosed(reason); }
        });
    };
    qCInfo(lcCat).noquote() << "TciServer: in-process client attached:" << logFieldValue(label);
    addClient(ws);
    return local;
}

void TciServer::deliverLocalText(TciClient* ws, const QString& text)
{
    const QPointer<TciServer> self(this);
    const QPointer<TciClient> client(ws);
    emit ws->textMessageReceived(text);
    if (!self || !client) { return; }
    if (ClientState* state = clientStateFor(client)) { syncClient(*state); }
}

void TciServer::resolvePeerProcess(TciClient* ws)
{
    // Best-effort identity of the local program that connected (#5087).
    // TCI carries no client-id message and the WebSocket handshake is a
    // bare upgrade, so the OS socket→pid map is the only source.  Resolved
    // off-thread: the per-process descriptor sweep is unbounded and must
    // not delay sendInitBurst().  A remote peer stays anonymous — say so
    // once so the missing field is self-explaining in a support bundle.
    const QHostAddress peerAddr = ws->peerAddress();
    const quint16      peerPort = ws->peerPort();
    if (!peerAddr.isLoopback()) {
        qCDebug(lcCat) << "TciServer: peer" << peerAddr.toString()
                       << "is not loopback, process identity unavailable";
        return;
    }
    QPointer<TciClient> guard(ws);
    auto* watcher = new QFutureWatcher<TciPeerProcessInfo>(this);
    connect(watcher, &QFutureWatcherBase::finished, this,
            [this, watcher, guard, peerAddr, peerPort] {
        const TciPeerProcessInfo info = watcher->result();
        watcher->deleteLater();
        if (!guard || !info.resolved) return;   // decoration, never a gate
        ClientState* cs = clientStateFor(guard); // socket may have gone
        if (!cs) return;
        cs->processName    = info.name;
        cs->processExe     = info.exePath;
        cs->processVersion = info.version;
        // Name and version only. The executable path stays in memory for
        // the Network Diagnostics tooltip but is never logged: a per-user
        // install path carries the OS account name into a support bundle,
        // and the path adds nothing to "which client, which version"
        // (maintainer ruling on #5130). The version field is spelled
        // version="…" on purpose: the log sanitizer's IPv4 rule exempts
        // exactly that prefix, so a 4-part authored version ("2.2.159.0")
        // reaches the bundle intact instead of as "*.*.*. 0".
        qCInfo(lcCat).noquote().nospace()
            << "TciServer: client " << normalisedPeerAddress(peerAddr).toString()
            << ':' << peerPort
            << " process=\"" << logFieldValue(info.name) << "\""
            << (info.version.isEmpty()
                    ? QString()
                    : QStringLiteral(" version=\"%1\"")
                          .arg(logFieldValue(info.version)));
        emit clientsChanged();
    });
    watcher->setFuture(QtConcurrent::run(resolveLoopbackPeerProcess,
                                         peerAddr, peerPort));
}

void TciServer::onClientDisconnected()
{
    auto* ws = qobject_cast<TciClient*>(sender());
    if (!ws) return;
    ws->lifetime->live.store(false, std::memory_order_release);
    m_io->post([io = m_io.get(), id = ws->id()] { io->removeClient(id); });

    for (int i = 0; i < m_clients.size(); ++i) {
        if (m_clients[i].socket == ws) {
            // A key this client holds is released with its own request while
            // that request is still valid (#5873).
            releaseTciKeyer(m_clients[i]);
            // Invalidate at disconnect, before cleanup can reenter and before
            // deleteLater destroys the socket; queued media must stop now.
            m_clients[i].txProducer.invalidate();
            // A client that is gone cannot stop its own CW text, and a stop it
            // sent just before closing may never have been dispatched (#6187).
            abortTciCwText(m_clients[i]);
            m_lastDisconnect = disconnectSnapshot(m_clients[i], ws);
            m_lastDisconnectAtMs = m_tciPttTelemetryClock.elapsed();
            if (m_pendingTrxRequest && m_pendingTrxRequest->client == ws) {
                m_pendingTrxRequest.reset();
            }
            for (int pendingIndex = m_pendingRouteCommands.size() - 1;
                 pendingIndex >= 0; --pendingIndex) {
                if (m_pendingRouteCommands[pendingIndex].client == ws) {
                    m_pendingRouteCommands.removeAt(pendingIndex);
                }
            }
            // If this client owned TCI PTT/TX audio, fail closed.
            if (ws == m_tciPttClient || ws == m_txChronoClient) {
                abortTciPtt();
            }
            if (ws == m_tuneClient) {
                stopTciOwnedTune();
            }
            // Drop every receiver this client subscribed, independently. The
            // stream survives when another client still consumes that receiver.
            // Clearing the set BEFORE the release loop is load-bearing: it is
            // what stops iqChannelInUse() from seeing the departing client and
            // refusing to release the channel it was the last consumer of.
            const QSet<int> iqReceivers = m_clients[i].iqReceivers;
            m_clients[i].iqReceivers.clear();
            for (int trx : iqReceivers) {
                releaseIqStreamIfUnused(trx);
            }
            m_clients[i].lineOutReceivers.clear();
            delete m_clients[i].protocol;
            resetClientRx(m_clients[i]);
            const bool releasesSplit = releaseSplitRequestOf(ws);
            if (m_clients[i].audioReceiver >= 0 || releasesSplit) {
                // Its receiver may now be trx 0's VFO B (see mainVfoB()), and a
                // released request no longer holds trx 0 silent.
                QTimer::singleShot(kSplitSettleMs, this, [this] { publishMainSplit(); });
            }
            m_clients.removeAt(i);
            updateLineOutCapture();

            // Release DAX if no remaining clients want audio (#1331)
            bool anyAudio = false;
            for (const auto& cs : m_clients) {
                if (cs.audioEnabled) { anyAudio = true; break; }
            }
            if (!anyAudio) scheduleDaxRelease();  // debounce: survive transient WSJT-X reconnects
            break;
        }
    }

    ws->deleteLater();
    // DIAG: qCWarning — a TCP-level client drop (WSJT-X threw a rig-control
    // error in do_stop()) is the trigger for the DAX RX teardown above. Always
    // log it so the cause of mid-session RX loss is visible.
    m_clientCount.store(m_clients.size(), std::memory_order_release);
    if (ws->inProcess) {
        qCWarning(lcCat).noquote().nospace() << "TciServer: in-process client detached: "
                                             << logFieldValue(ws->localLabel) << ", "
                                             << m_clients.size() << " remaining";
    } else {
        qCWarning(lcCat) << "TciServer: client disconnected (TCP drop),"
                         << m_clients.size() << "remaining";
    }
    if (!m_lastDisconnect.isEmpty()) {
        qCWarning(lcCat).noquote()
            << "TCI disconnect incident"
            << QJsonDocument(m_lastDisconnect).toJson(QJsonDocument::Compact);
    }
    emit clientCountChanged(m_clients.size());
    emit clientsChanged();
    if (m_clients.isEmpty()) {
        m_pendingTrxRequest.reset();
        m_pendingRouteCommands.clear();
        m_routeTransitionInFlight = false;
        ++m_routeTransitionGeneration;
        teardownTciRoute();
    } else {
        drainDeferredRoutingAndPtt();
    }
}

QVector<TciClientInfo> TciServer::connectedClients() const
{


    QVector<TciClientInfo> out;
    out.reserve(m_clients.size());
    for (const auto& cs : m_clients) {
        if (!cs.socket)
            continue;
        TciClientInfo info;
        // Normalise the peer address so it is both readable and a STABLE
        // alias key: collapse IPv4-mapped IPv6 (::ffff:a.b.c.d) to plain
        // IPv4, and IPv6 loopback (::1) to 127.0.0.1. Otherwise the same
        // physical client could key its saved Name under two spellings.
        info.peerAddress  = normalisedPeerAddress(cs.socket->peerAddress()).toString();
        info.peerPort     = cs.socket->peerPort();
        info.processName  = cs.processName;
        info.processExe   = cs.processExe;
        info.processVersion = cs.processVersion;
        info.audio        = cs.audioEnabled;
        info.audioReceiver= cs.audioReceiver;
        info.iq           = !cs.iqReceivers.isEmpty();
        info.rxSensors    = cs.rxSensorsEnabled;
        info.txSensors    = cs.txSensorsEnabled;
        info.hwSensors    = cs.hwSensorsEnabled;
        info.localLabel   = cs.socket->localLabel;
        out.append(info);
    }
    return out;
}

TciServer::ClientState* TciServer::clientStateFor(TciClient* socket)
{
    for (ClientState& client : m_clients) {
        if (client.socket == socket) {
            return &client;
        }
    }
    return nullptr;
}

void TciServer::noteClientTextTx(TciClient* socket, const QString& message)
{
    ClientState* client = clientStateFor(socket);
    if (!client) {
        return;
    }
    client->lastTextTxAtMs = m_tciPttTelemetryClock.elapsed();
    client->lastTxCommand = tciCommandName(message);
}

void TciServer::sendClientText(TciClient* socket, const QString& message)
{
    if (!socket) {
        return;
    }
    noteClientTextTx(socket, message);
    socket->sendTextMessage(message);
}

void TciServer::noteClientSocketError(TciClient* socket, int error)
{
    ClientState* client = clientStateFor(socket);
    if (!client) {
        return;
    }
    client->lastSocketError = error;
    client->lastSocketErrorAtMs = m_tciPttTelemetryClock.elapsed();
    client->lastSocketErrorString = socket
        ? socket->errorString().simplified().left(160) : QString();
}

QJsonObject TciServer::disconnectSnapshot(
    const ClientState& client, const TciClient* socket) const
{
    const qint64 now = m_tciPttTelemetryClock.elapsed();
    const auto age = [now](qint64 atMs) {
        return atMs >= 0 ? std::max<qint64>(0, now - atMs) : -1;
    };
    const bool socketErrorObserved = client.lastSocketErrorAtMs >= 0;

    return QJsonObject{
        {QStringLiteral("contractVersion"), 1},
        {QStringLiteral("closeCode"), socket
            ? static_cast<int>(socket->closeCode()) : -1},
        {QStringLiteral("socketState"), socket
            ? static_cast<int>(socket->state()) : -1},
        {QStringLiteral("socketError"), socketErrorObserved
            ? client.lastSocketError : -1},
        {QStringLiteral("socketErrorString"), socketErrorObserved
            ? client.lastSocketErrorString : QString()},
        {QStringLiteral("connectionAgeMs"), age(client.connectedAtMs)},
        {QStringLiteral("lastTextRxAgeMs"), age(client.lastTextRxAtMs)},
        {QStringLiteral("lastTextTxAgeMs"), age(client.lastTextTxAtMs)},
        {QStringLiteral("lastSocketErrorAgeMs"), age(client.lastSocketErrorAtMs)},
        {QStringLiteral("lastRxCommand"), client.lastRxCommand},
        {QStringLiteral("lastTxCommand"), client.lastTxCommand},
        // Which program went away (#5087); empty when never resolved. The
        // executable path is deliberately absent — see resolvePeerProcess().
        {QStringLiteral("processName"), client.processName},
        {QStringLiteral("processVersion"), client.processVersion},
        {QStringLiteral("ptt"), QJsonObject{
            {QStringLiteral("owned"), client.socket == m_tciPttClient},
            {QStringLiteral("requestedOn"), m_tciPttRequestedOn},
            {QStringLiteral("confirmedOn"), m_tciPttConfirmedOn},
            {QStringLiteral("unkeySettling"), m_icomUnkeySettle.isSettling()},
            {QStringLiteral("generation"),
                static_cast<qint64>(m_tciPttGeneration)},
            {QStringLiteral("lastOutcome"), m_tciPttLastOutcome},
        }},
    };
}

QJsonObject TciServer::routingSnapshot() const
{


    const qint64 telemetryNow = m_tciPttTelemetryClock.isValid()
        ? m_tciPttTelemetryClock.elapsed() : -1;
    const auto age = [telemetryNow](qint64 atMs) {
        return telemetryNow >= 0 && atMs >= 0
            ? std::max<qint64>(0, telemetryNow - atMs) : -1;
    };
    const auto ownerName = [this]() {
        switch (m_routingState.owner()) {
        case TciRoutingState::TxRouteOwner::External:
            return QStringLiteral("external");
        case TciRoutingState::TxRouteOwner::TciCreated:
            return QStringLiteral("tci-created");
        case TciRoutingState::TxRouteOwner::None:
            return QStringLiteral("none");
        }
        return QStringLiteral("none");
    };

    QJsonArray endpoints;
    if (m_model) {
        for (const SliceModel* slice : m_model->slices()) {
            if (!slice) {
                continue;
            }
            endpoints.append(QJsonObject{
                {QStringLiteral("trx"), m_trxMap.trxForSlice(m_model, slice)},
                {QStringLiteral("sliceId"), slice->sliceId()},
                {QStringLiteral("panId"), slice->panId()},
                {QStringLiteral("frequencyHz"),
                    static_cast<qint64>(TciProtocol::mhzToHz(slice->frequency()))},
                {QStringLiteral("tx"), slice->isTxSlice()},
            });
        }
    }

    QJsonArray pendingRoutes;
    for (const PendingRouteCommand& pending : m_pendingRouteCommands) {
        QJsonObject item{
            {QStringLiteral("clientConnected"), !pending.client.isNull()},
            {QStringLiteral("kind"),
                pending.kind == PendingRouteCommand::Kind::Vfo
                    ? QStringLiteral("vfo")
                    : QStringLiteral("split")},
        };
        if (pending.kind == PendingRouteCommand::Kind::Vfo) {
            item[QStringLiteral("trx")] = pending.vfo.trx;
            item[QStringLiteral("channel")] = pending.vfo.channel;
            item[QStringLiteral("frequencyHz")]
                = static_cast<qint64>(pending.vfo.frequencyHz);
        } else {
            item[QStringLiteral("trx")] = pending.split.trx;
            item[QStringLiteral("enabled")] = pending.split.enabled;
        }
        pendingRoutes.append(item);
    }

    QJsonObject ptt{
        {QStringLiteral("owned"), !m_tciPttClient.isNull()},
        {QStringLiteral("trx"), m_tciPttTrx},
        {QStringLiteral("wantsAudio"), m_tciPttWantsAudio},
        {QStringLiteral("requestedOn"), m_tciPttRequestedOn},
        {QStringLiteral("confirmedOn"), m_tciPttConfirmedOn},
        {QStringLiteral("cancelPending"), m_tciPttCancelPending},
        {QStringLiteral("unkeySettling"), m_icomUnkeySettle.isSettling()},
        {QStringLiteral("generation"), static_cast<qint64>(m_tciPttGeneration)},
        {QStringLiteral("requestCount"), static_cast<qint64>(m_tciPttRequestCount)},
        {QStringLiteral("onRequestCount"), static_cast<qint64>(m_tciPttOnRequestCount)},
        {QStringLiteral("offRequestCount"), static_cast<qint64>(m_tciPttOffRequestCount)},
        {QStringLiteral("acceptedOnCount"), static_cast<qint64>(m_tciPttAcceptedOnCount)},
        {QStringLiteral("confirmedOnCount"), static_cast<qint64>(m_tciPttConfirmedOnCount)},
        {QStringLiteral("confirmationTimeoutCount"),
            static_cast<qint64>(m_tciPttConfirmationTimeoutCount)},
        {QStringLiteral("unkeySettleCount"),
            static_cast<qint64>(m_tciPttUnkeySettleCount)},
        {QStringLiteral("suppressedRekeyCount"),
            static_cast<qint64>(m_tciPttSuppressedRekeyCount)},
        {QStringLiteral("unkeySettleTimeoutCount"),
            static_cast<qint64>(m_tciPttUnkeySettleTimeoutCount)},
        {QStringLiteral("lastRequestedOn"), m_tciPttLastRequestedOn},
        {QStringLiteral("lastRequestAgeMs"), age(m_tciPttLastRequestAtMs)},
        {QStringLiteral("lastAcceptedAgeMs"), age(m_tciPttLastAcceptedAtMs)},
        {QStringLiteral("lastConfirmedAgeMs"), age(m_tciPttLastConfirmedAtMs)},
        {QStringLiteral("lastOutcome"), m_tciPttLastOutcome},
        {QStringLiteral("lastOutcomeAgeMs"), age(m_tciPttLastOutcomeAtMs)},
    };

    QJsonObject lastDisconnect = m_lastDisconnect;
    if (!lastDisconnect.isEmpty()) {
        lastDisconnect.insert(QStringLiteral("ageMs"), age(m_lastDisconnectAtMs));
    }

    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("contractVersion"), 1},
        {QStringLiteral("serverRunning"), isRunning()},
        {QStringLiteral("port"), static_cast<int>(port())},
        {QStringLiteral("clientCount"), m_clients.size()},
        {QStringLiteral("radioConnected"), m_model && m_model->isConnected()},
        {QStringLiteral("radioTransmitting"), m_model && m_model->isRadioTransmitting()},
        {QStringLiteral("splitRequested"), m_routingState.splitRequested()},
        {QStringLiteral("rxSliceId"), m_routingState.rxSliceId()},
        {QStringLiteral("txSliceId"), m_routingState.txSliceId()},
        {QStringLiteral("routeOwner"), ownerName()},
        {QStringLiteral("ownsRoute"), m_routingState.ownsRoute()},
        {QStringLiteral("routeTransitionInFlight"), m_routeTransitionInFlight},
        {QStringLiteral("routeTransitionGeneration"),
            static_cast<qint64>(m_routeTransitionGeneration)},
        {QStringLiteral("pendingVfoBCreate"), m_pendingVfoBCreate.has_value()},
        {QStringLiteral("pendingTrx"), m_pendingTrxRequest.has_value()},
        {QStringLiteral("pendingRoutes"), pendingRoutes},
        {QStringLiteral("lastRouteError"), m_lastRouteError},
        {QStringLiteral("ptt"), ptt},
        {QStringLiteral("lastDisconnect"), lastDisconnect},
        {QStringLiteral("endpoints"), endpoints},
        {QStringLiteral("chrono"), txChronoStallSnapshot()},
        {QStringLiteral("txAudio"), m_io->txAudioSnapshot()},
    };
}

void TciServer::onTextMessage(const QString& msg)
{
    const QPointer<TciServer> self(this);
    const QPointer<TciClient> socket(qobject_cast<TciClient*>(sender()));
    TciClient* ws = socket;
    if (!ws || !ws->live() || !clientStateFor(ws)) {
        return;
    }

    // Raw inbound log — helps diagnose TCI-variant dialects where WSJT-X
    // forks (Improved, Improved Plus, KN4CRD fork…) send commands our
    // parser doesn't match.  Truncate long ones to keep logs readable.
    qCDebug(lcCat) << "TCI rx:" << msg.left(256);
    emit tciMessage(QStringLiteral("rx"), msg);

    // TCI messages are semicolon-terminated; may contain multiple commands
    const QStringList cmds = msg.split(';', Qt::SkipEmptyParts);
    for (const auto& cmd : cmds) {
        // Monitor/subscription callbacks can synchronously remove a client or
        // grow QList storage. Never retain a ClientState reference across commands.
        if (!self || !socket || !socket->live()) {
            return;
        }
        ClientState* current = clientStateFor(socket);
        if (!current) {
            return;
        }
        ClientState& client = *current;
        QString trimmed = cmd.trimmed().toLower();
        client.lastTextRxAtMs = m_tciPttTelemetryClock.elapsed();
        client.lastRxCommand = tciCommandName(trimmed);

        // Handle audio start/stop at server level (affects per-client state)
        if (trimmed.startsWith("audio_start")) {
            int requestedReceiver = -1;
            const int colonIdx2 = trimmed.indexOf(':');
            if (colonIdx2 >= 0) {
                const QString receiverText = trimmed.mid(colonIdx2 + 1)
                                                 .section(QLatin1Char(','), 0, 0)
                                                 .trimmed();
                bool ok = false;
                const int parsedReceiver = receiverText.toInt(&ok);
                if (ok)
                    requestedReceiver = parsedReceiver;
            }
            resetClientRx(client);
            client.audioEnabled = true;
            if (client.audioReceiver != requestedReceiver) {
                // mainVfoB() depends on the declared receivers.
                QTimer::singleShot(kSplitSettleMs, this, [this] { publishMainSplit(); });
            }
            client.audioReceiver = requestedReceiver;
            qCDebug(lcCat) << "TCI: audio started"
                           << "receiver=" << client.audioReceiver
                           << "rate=" << client.audioSampleRate
                           << "channels=" << client.audioChannels
                           << "format=" << client.audioFormat
                           << "peer=" << ws->peerAddress().toString();
            qCInfo(lcCat) << "TCI: audio started for client"
                          << ws->peerAddress().toString()
                          << "rate=" << client.audioSampleRate
                          << "ch=" << client.audioChannels
                          << "fmt=" << client.audioFormat;
            cancelDaxRelease(); // preserve the existing DAX release debounce
            ensureDaxForTci();
            if (!self || !socket || !socket->live() || !clientStateFor(socket)) {
                return;
            }
            replyText(socket, cmd.trimmed() + ";");
            if (!self || !socket || !socket->live()) {
                return;
            }
            emit clientsChanged();
            continue;
        }
        if (trimmed.startsWith("audio_stop")) {
            resetClientRx(client);
            client.audioEnabled = false;
            if (client.audioReceiver >= 0) {
                QTimer::singleShot(kSplitSettleMs, this, [this] { publishMainSplit(); });
            }
            client.audioReceiver = -1;
            // Release DAX if no other clients still want audio
            bool anyAudio = false;
            for (const auto& cs : m_clients) {
                if (cs.audioEnabled) { anyAudio = true; break; }
            }
            if (!anyAudio) scheduleDaxRelease();  // debounce: audio_stop is often followed by a quick audio_start
            qCWarning(lcCat) << "TCI: audio_stop from client"
                             << ws->peerAddress().toString()
                             << "(anyAudio=" << anyAudio << ")";
            replyText(socket, cmd.trimmed() + ";");
            if (!self || !socket || !socket->live()) {
                return;
            }
            emit clientsChanged();
            continue;
        }

        // Audio format negotiation
        if (trimmed.startsWith("audio_samplerate:")) {
            int colonIdx2 = trimmed.indexOf(':');
            int rate = trimmed.mid(colonIdx2 + 1).toInt();
            if (rate == 8000 || rate == 12000 || rate == 24000 || rate == 48000) {
                client.audioSampleRate = rate;
                resetClientRx(client);
                qCInfo(lcCat) << "TCI: audio sample rate set to" << rate
                              << "for" << ws->peerAddress().toString();
            }
            replyText(ws,QStringLiteral("audio_samplerate:%1;")
                                    .arg(client.audioSampleRate));
            continue;
        }
        // TCI 2.1: the format is set and replied by name, in lower case; an
        // unknown or unsupported format is ignored and the current one is
        // replied. The older numeric form (0 = int16, 3 = float32) is still
        // taken, but never answered.
        if (trimmed == QLatin1String("audio_stream_sample_type")
            || trimmed.startsWith("audio_stream_sample_type:")) {
            const int colonIdx2 = trimmed.indexOf(':');
            if (colonIdx2 > 0) {
                const QString fmtStr = trimmed.mid(colonIdx2 + 1).trimmed();
                int fmt = -1;
                if (fmtStr == "float32" || fmtStr == "3")
                    fmt = 3;
                else if (fmtStr == "int16" || fmtStr == "0")
                    fmt = 0;
                if (fmt >= 0) {
                    resetClientRx(client);
                    client.audioFormat = fmt;
                }
            }
            replyText(ws,QStringLiteral("audio_stream_sample_type:%1;")
                                    .arg(client.audioFormat == 0 ? "int16" : "float32"));
            continue;
        }
        // Sensor enable/disable
        if (trimmed.startsWith("rx_sensors_enable:")) {
            int colonIdx2 = trimmed.indexOf(':');
            QString val = trimmed.mid(colonIdx2 + 1).split(',').first();
            client.rxSensorsEnabled = (val == "true");
            replyText(ws,QStringLiteral("rx_sensors_enable:%1;")
                                    .arg(client.rxSensorsEnabled ? "true" : "false"));
            qCInfo(lcCat) << "TCI: rx_sensors" << (client.rxSensorsEnabled ? "enabled" : "disabled");
            emit clientsChanged();
            continue;
        }
        if (trimmed.startsWith("tx_sensors_enable:")) {
            int colonIdx2 = trimmed.indexOf(':');
            QString val = trimmed.mid(colonIdx2 + 1).split(',').first();
            client.txSensorsEnabled = (val == "true");
            replyText(ws,QStringLiteral("tx_sensors_enable:%1;")
                                    .arg(client.txSensorsEnabled ? "true" : "false"));
            qCInfo(lcCat) << "TCI: tx_sensors" << (client.txSensorsEnabled ? "enabled" : "disabled");
            emit clientsChanged();
            continue;
        }
        // §HW_SENSORS_ENABLE is unidirectional: no reply is defined.
        if (trimmed.startsWith("hw_sensors_enable:")) {
            const std::optional<TciProtocol::HwSensorsEnable> request =
                TciProtocol::parseHwSensorsEnable(trimmed.mid(trimmed.indexOf(':') + 1));
            if (request) {
                client.hwSensorsEnabled = request->enabled;
                client.hwSensorsIntervalMs = request->intervalMs;
                client.hwSensorsDueAtMs = m_tciPttTelemetryClock.elapsed();
                qCInfo(lcCat) << "TCI: hw_sensors"
                              << (request->enabled ? "enabled" : "disabled")
                              << request->intervalMs << "ms";
                m_hwSensorsTimer->start(0);
                emit clientsChanged();
            }
            continue;
        }
        if (trimmed == QLatin1String("aethersdr_ext_enable")
            || trimmed.startsWith(QLatin1String("aethersdr_ext_enable:"))) {
            handleExtensionEnable(socket, cmd.trimmed());
            continue;
        }
        // The extension set never reaches TciProtocol: unless this client
        // enabled it and the command is offered, it is ignored like an unknown one.
        if (TciExtensionSet::isExtensionCommand(tciCommandName(trimmed))) {
            handleExtensionCommand(socket, cmd.trimmed());
            continue;
        }

        // IQ sample rate is one achieved setting shared by the four physical
        // DAX IQ streams. Apply it to every active receiver and remember it for
        // streams started later. A valid SET is still announced to peers, as
        // established by #3913; a rejected SET answers only the requester.
        if (trimmed == QLatin1String("iq_samplerate")
            || trimmed.startsWith(QLatin1String("iq_samplerate:"))) {
            const int colonIdx2 = trimmed.indexOf(QLatin1Char(':'));
            const QString value = colonIdx2 >= 0
                ? trimmed.mid(colonIdx2 + 1).section(QLatin1Char(','), 0, 0).trimmed()
                : QString();
            // A GET and a rejected SET both report the rate actually in force
            // on a live stream, not the last value TCI was asked for — a
            // skimmer that reads back its own unapplied request learns nothing.
            if (value.isEmpty()) {
                replyText(ws, QStringLiteral("iq_samplerate:%1;")
                                  .arg(achievedIqSampleRate()));
                continue;
            }
            // Host IQ runs at the radio's own rate, which is also its pan's
            // span. TCI cannot change that, but it is decimated to the rate
            // asked for, so the DAX model's rate list does not apply.
            const bool hostIq = m_model && !m_model->backendCapabilities().hasDaxStreams;
            bool ok = false;
            const int rate = value.toInt(&ok);
            const QList<int> modelRates = m_model && !hostIq
                ? m_model->daxIqModel().supportedSampleRates() : QList<int>{};
            // Clients can negotiate once before the radio identifies its model.
            // Retain that preference; stream creation still requires known rates.
            const bool supported = ok
                && (rate == 24000 || rate == 48000
                    || rate == 96000 || rate == 192000)
                && (modelRates.isEmpty() || modelRates.contains(rate));
            if (!supported) {
                replyText(ws, QStringLiteral("iq_samplerate:%1;")
                                  .arg(achievedIqSampleRate()));
                continue;
            }
            m_iqSampleRate = rate;
            const int effectiveRate = hostIq ? 0 : effectiveIqSampleRate();
            // A live host stream answers with the rate its frames will carry:
            // below the radio's rate as asked, never above it.
            const int announcedRate = m_hostIqRate > 0 ? hostIqOutputRate()
                                    : effectiveRate != 0 ? effectiveRate : rate;
            m_announcedIqSampleRate = announcedRate;
            if (m_model && effectiveRate != 0) {
                for (int channel : std::as_const(m_tciIqChannels)) {
                    if (ownsIqChannel(channel)) { m_model->daxIqModel().setSampleRate(channel, effectiveRate); }
                }
            }
            // Seed later clients with the effective rate, or the deferred
            // preference while no model has been identified.
            for (ClientState& cs : m_clients) {
                if (cs.protocol) {
                    cs.protocol->setIqSampleRate(announcedRate);
                }
            }
            // #3913: the requester and every peer each get exactly one copy.
            // Routed through sendClientText() so the peer sends stay in the
            // outbound accounting and the `TCI tx→client:` diagnostic log.
            const QString response = QStringLiteral("iq_samplerate:%1;").arg(announcedRate);
            replyText(ws, response);
            for (ClientState& cs : m_clients) {
                if (cs.socket != ws) {
                    sendClientText(cs.socket, response);
                }
            }
            continue;
        }

        // IQ start/stop — subscriptions are sets, so one SDC connection can
        // keep skimmers open on four receiver/pan pairs at once.
        if (trimmed.startsWith("iq_start:")) {
            const int colonIdx2 = trimmed.indexOf(QLatin1Char(':'));
            bool ok = false;
            const int trx = trimmed.mid(colonIdx2 + 1)
                                .section(QLatin1Char(','), 0, 0)
                                .trimmed().toInt(&ok);
            if (!ok || trx < 0 || trx >= DaxIqModel::NUM_CHANNELS) {
                // Nothing addressable to answer — there is no receiver here.
                qCWarning(lcCat) << "TCI: refusing IQ start for unknown receiver"
                                 << trimmed.mid(colonIdx2 + 1).left(32);
                continue;
            }
            // A refusal ANSWERS. #3913 established that a skimmer (CW Skimmer /
            // SDC) blocks on the confirmation, so silence hangs it — and a
            // client that raced the trx map at connect has no way to learn it
            // should retry. `iq_stop:<trx>;` is the truthful state echo.
            if (!startIqForClient(client, trx)) {
                qCWarning(lcCat) << "TCI: IQ start refused for client"
                                 << ws->peerAddress().toString()
                                 << "trx=" << trx;
                replyText(ws, QStringLiteral("iq_stop:%1;").arg(trx));
                continue;
            }
            qCInfo(lcCat) << "TCI: IQ started for client"
                          << ws->peerAddress().toString()
                          << "trx=" << trx
                          << "channel=" << iqChannelForTrx(trx);
            replyText(ws, QStringLiteral("iq_start:%1;").arg(trx));
            emit clientsChanged();
            continue;
        }
        if (trimmed.startsWith("iq_stop:")) {
            const int colonIdx2 = trimmed.indexOf(QLatin1Char(':'));
            bool ok = false;
            const int trx = trimmed.mid(colonIdx2 + 1)
                                .section(QLatin1Char(','), 0, 0)
                                .trimmed().toInt(&ok);
            if (!ok || trx < 0 || trx >= DaxIqModel::NUM_CHANNELS) {
                qCWarning(lcCat) << "TCI: refusing IQ stop for invalid receiver"
                                 << trimmed.mid(colonIdx2 + 1).left(32);
                continue;
            }
            stopIqForClient(client, trx);
            qCInfo(lcCat) << "TCI: IQ stopped for client"
                          << ws->peerAddress().toString()
                          << "trx=" << trx;
            replyText(ws, QStringLiteral("iq_stop:%1;").arg(trx));
            emit clientsChanged();
            continue;
        }

        // Spectrum event subscribe/unsubscribe — enables waterfall row forwarding
        if (trimmed == "spectrum_event:on") {
            client.spectrumEnabled = true;
            qCInfo(lcCat) << "TCI: spectrum_event enabled for client"
                          << ws->peerAddress().toString();
            continue;
        }
        if (trimmed == "spectrum_event:off") {
            client.spectrumEnabled = false;
            qCInfo(lcCat) << "TCI: spectrum_event disabled for client"
                          << ws->peerAddress().toString();
            continue;
        }

        if (trimmed.startsWith("audio_stream_samples:")) {
            // Samples per audio packet — acknowledge but we use fixed packet sizes
            replyText(ws,cmd.trimmed() + ";");
            continue;
        }
        if (trimmed.startsWith("tx_stream_audio_buffering:")) {
            // TX audio buffering in ms — acknowledge
            replyText(ws,cmd.trimmed() + ";");
            continue;
        }
        if (trimmed.startsWith("line_out_start:") || trimmed.startsWith("line_out_stop:")) {
            const bool starting = trimmed.startsWith("line_out_start:");
            bool valid = false;
            const int receiver = trimmed.section(QLatin1Char(':'), 1).toInt(&valid);
            if (!valid || receiver < 0 || receiver >= 8
                || (starting && (!m_model || receiver >= m_trxMap.trxCount(m_model)))) {
                qCWarning(lcCat) << "TCI: invalid Line Out receiver";
                continue;
            }
            const bool changed = starting ? !client.lineOutReceivers.contains(receiver)
                                          : client.lineOutReceivers.contains(receiver);
            if (changed) {
                const bool noAudioWithoutConsent = starting
                    && client.lineOutReceivers.isEmpty()
                    && AppSettings::instance().value("PcAudioEnabled", "True").toString() != "True"
                    && !m_lineOutPcAudioOffConsent;
                if (starting) { client.lineOutReceivers.insert(receiver); }
                else { client.lineOutReceivers.remove(receiver); }
                ++client.lineOutGeneration;
                syncLineOutClient(client);
                if (noAudioWithoutConsent) {
                    qCInfo(lcCat) << "TCI: Line Out subscription accepted without audio frames;"
                                     " PC Audio is disabled and PC Audio-off Line Out consent is off";
                }
            }
            replyText(socket, cmd.trimmed() + ";");
            if (!self || !socket || !socket->live()) { return; }
            emit clientsChanged();
            continue;
        }
        if (trimmed.startsWith("line_out_recorder")) {
            replyText(ws,cmd.trimmed() + ";");
            continue;
        }
        if (trimmed.startsWith("audio_stream_channels:")) {
            int colonIdx2 = trimmed.indexOf(':');
            int ch = trimmed.mid(colonIdx2 + 1).toInt();
            if (ch == 1 || ch == 2) {
                resetClientRx(client);
                client.audioChannels = ch;
            }
            replyText(ws,QStringLiteral("audio_stream_channels:%1;")
                                    .arg(client.audioChannels));
            continue;
        }

        QString response = client.protocol->handleCommand(cmd.trimmed());
        if (!response.isEmpty()) {
            replyText(ws,response);
            qCDebug(lcCat) << "TCI cmd:" << cmd.trimmed()
                           << "-> resp:" << response.left(80).trimmed();
        }

        if (const auto request = client.protocol->takeVfoRequest()) {
            handleVfoRequest(ws, *request);
        }
        if (const auto request = client.protocol->takeSplitRequest()) {
            handleSplitRequest(ws, *request);
        }
        if (const auto request = client.protocol->takeTrxRequest()) {
            notePttRequest(*request);
            handleTrxRequest(ws, *request);
        }
        if (const auto request = client.protocol->takeTuneRequest()) {
            handleTuneRequest(ws, *request);
        }
        if (client.protocol->takeCwMacrosStop()) {
            noteCwMacrosStop(ws);
        }
        if (const auto request = client.protocol->takeCwTextSend()) {
            handleCwTextSend(ws, *request);
        }
        if (const auto request = client.protocol->takeCenterLockRequest()) {
            if (m_centerLockSet) m_centerLockSet(request->sliceId, request->locked);
        }
        if (const auto request = client.protocol->takeKeyerRequest()) {
            handleKeyerRequest(ws, *request);
        }

        // A SET that changed state is confirmed to every client, the sender
        // included (docs/architecture/tci-routing-ordering.md).
        const QString notification = client.protocol->pendingNotification();
        if (!notification.isEmpty()) {
            broadcast(notification);
            noteRecordPlayAnnounced(notification);
        }
        // The power echo carries the client's TRX and the requested value, so
        // it says nothing about what the TX TRX was last told. Forget that, and
        // the relay reports where the power settled, even the previous value.
        if (client.protocol->pendingDrive() >= 0) {
            m_lastDriveSent = -1;
        }
        if (client.protocol->pendingTuneDrive() >= 0) {
            m_lastTuneDriveSent = -1;
        }

        // Master volume SET — TciProtocol owns only RadioModel, so it can't
        // touch AudioEngine directly. It stashes the requested level and we
        // forward to MainWindow via signal, mirroring the title bar slider's
        // signal path. `volume:N;` goes to every client from there, through
        // broadcastMasterVolume().
        int mvol = client.protocol->pendingMasterVolume();
        if (mvol >= 0) emit masterVolumeRequested(mvol);

        // tx_gain SET — same pattern: TciProtocol can't reach TciServer, so it
        // stashes the 0-100 value and we apply it here via setTxGain().
        int txg = client.protocol->pendingTxGain();
        if (txg >= 0) setTxGain(txg / 100.0f);
    }
}

void TciServer::setCenterLockHandlers(std::function<void(int, bool)> set,
                                      std::function<bool(int)> query)
{
    m_centerLockSet = std::move(set);
    m_centerLockQuery = std::move(query);
    for (auto& cs : m_clients) {
        if (cs.protocol) cs.protocol->setCenterLockQuery(m_centerLockQuery);
    }
}

void TciServer::setGuiSplitPairQuery(std::function<bool(int, int)> query)
{
    m_guiSplitPairQuery = std::move(query);
}

SliceModel* TciServer::sliceForTrx(int trx) const
{
    return m_trxMap.sliceForTrx(m_model, trx);
}

SliceModel* TciServer::sliceForTrxStrict(int trx) const
{
    // Goes through the SAME trx map as sliceForTrx() above (#4567), not
    // TciProtocol's positional statics. If PTT resolved positionally while
    // every other command followed the stable binding, a band-stack recreate
    // would key whichever slice happened to sit at the requested index — on
    // the one path where being wrong puts RF on the wrong band and antenna.
    return m_trxMap.sliceForTrxStrict(m_model, trx);
}

int TciServer::effectiveTrx(TciClient* client, int requestedTrx) const
{
    // Every WSJT-X instance addresses trx 0, so two instances on two slices are
    // indistinguishable on the wire (#4547). A client's `audio_start:<n>` receiver
    // is used as its identity, as Thetis scopes RX audio per client. Only trx 0 is
    // redirected: a non-zero trx is a deliberate address and must not be
    // overridden. Replies still echo the trx the client sent.
    for (const auto& cs : m_clients) {
        if (cs.socket == client) {
            if (cs.audioReceiver < 0 || requestedTrx != 0) {
                return requestedTrx;
            }
            // Log only the divergence. Agreement is the common case and would
            // be one line per key; a redirect is the whole mechanism, and it is
            // otherwise invisible — the reply still echoes the requested trx, so
            // a session transcript cannot show which slice was really addressed.
            if (cs.audioReceiver != requestedTrx) {
                qCDebug(lcCat) << "TCI: PTT bound to declared receiver"
                               << cs.audioReceiver << "over requested trx"
                               << requestedTrx
                               << "peer=" << (cs.socket
                                     ? cs.socket->peerAddress().toString()
                                     : QStringLiteral("<gone>"));
            }
            return cs.audioReceiver;
        }
    }
    return requestedTrx;
}

int TciServer::onAirTrx() const
{
    if (!m_model || !m_model->isRadioTransmitting()) {
        return -1;
    }
    return m_announcedTrx >= 0 ? m_announcedTrx : txStateTrx();
}

int TciServer::txStateTrx() const
{
    return m_tciPttClient ? m_tciPttTrx : m_trxMap.trxForSlice(m_model, m_model->txSlice());
}

const char* TciServer::txRouteOwnerName(TciRoutingState::TxRouteOwner owner)
{
    switch (owner) {
    case TciRoutingState::TxRouteOwner::None:
        return "none";
    case TciRoutingState::TxRouteOwner::External:
        return "external";
    case TciRoutingState::TxRouteOwner::TciCreated:
        return "tci-created";
    }
    return "unknown";
}

QString TciServer::sliceTag(int sliceId) const
{
    // Everything a TCI client sees on the wire is a receiver number: trx:,
    // tx_enable:, lock: and rx_filter_band: all carry m_trxMap.trxForSlice().
    // The routing state speaks raw Flex slice ids instead, and since #4567
    // pinned receiver numbers across a slice recreate the two genuinely
    // diverge. A diagnostic that prints one and is read against the other
    // manufactures agreements and disagreements that are not there, so print
    // both wherever a slice id appears.
    if (sliceId < 0) {
        return QStringLiteral("none");
    }
    SliceModel* slice = m_model ? m_model->slice(sliceId) : nullptr;
    if (!slice) {
        // A cached route can outlive its slice; that is a finding, not a gap.
        return QStringLiteral("%1(gone)").arg(sliceId);
    }
    return QStringLiteral("%1(trx%2)").arg(sliceId).arg(m_trxMap.trxForSlice(m_model, slice));
}

QVector<TciSliceEndpoint> TciServer::routingEndpoints(const TciClient* requester) const
{
    QVector<TciSliceEndpoint> endpoints;
    if (!m_model) {
        return endpoints;
    }
    const QList<SliceModel*> slices = m_model->slices();
    endpoints.reserve(slices.size());
    for (SliceModel* slice : slices) {
        if (slice) {
            endpoints.append({ slice->sliceId(), slice->isTxSlice() });
        }
    }
    if (!requester) {
        return endpoints;
    }
    // Every WSJT-X instance addresses trx 0 on the wire; the declared
    // audio_start receiver is the one per-client signal that says which slice
    // an instance actually operates (#4547). A slice some other client
    // operates that way is that client's receiver, not a spare TX slice for
    // the requester's VFO B (#5193).
    for (const ClientState& cs : m_clients) {
        if (!cs.socket || cs.socket == requester || cs.audioReceiver < 0) {
            continue;
        }
        // Strict resolver: a declared receiver that no longer maps to a live
        // slice claims nothing. The loose resolver's first-slice fallback
        // would flag slice 0 on a stale declaration and, if slice 0 holds TX,
        // silence every other client's VFO B (#4547 rule: decisions that gate
        // a write never use the read-path guess).
        const SliceModel* operated = sliceForTrxStrict(cs.audioReceiver);
        if (!operated) {
            continue;
        }
        for (TciSliceEndpoint& endpoint : endpoints) {
            if (endpoint.sliceId == operated->sliceId()) {
                endpoint.operatedByAnotherClient = true;
            }
        }
    }
    return endpoints;
}

void TciServer::tuneSliceAndConfirm(
    TciClient* client, int trx, int channel, int sliceId, long long frequencyHz)
{
    if (!client || !client->live() || !m_model || frequencyHz <= 0) {
        return;
    }
    SliceModel* slice = m_model->slice(sliceId);
    if (!slice) {
        return;
    }

    const long long beforeHz = TciProtocol::mhzToHz(slice->frequency());
    const double mhz = static_cast<double>(frequencyHz) / 1.0e6;
    // The in-span test is shared with the CAT/rigctld planes (#4497):
    // PanadapterModel::spanContainsMhz is the single definition, so the three
    // command planes cannot drift apart on what "in span" means. This used to be
    // open-coded here and in RigctlProtocol; the copies were identical until the
    // predicate grew a centerKnown term, which is exactly the drift the shared
    // definition prevents. Behaviour change from the dedupe: before the radio has
    // reported a real centre, PanadapterModel::centerMhz is a placeholder, so a
    // TCI retune in that window now recenters instead of trusting it — the safe
    // direction, and it establishes the centre.
    bool inSpan = false;
    if (const PanadapterModel* pan = m_model->panadapter(slice->panId())) {
        inSpan = pan->spanContainsMhz(mhz);
    }

    // Tune through SliceModel on every command plane (#4500, #4493). A Flex does
    // not answer `slice tune` with an RF_frequency status, so the model's
    // optimistic update is what lets TCI clients (WSJT-X do_frequency() waits on
    // the echo) converge. setFrequency() sends the same "slice tune <id> <mhz>
    // autopan=0", honours locks and emits frequencyChanged; no double tune.
    if (inSpan)
        slice->setFrequency(mhz);
    else
        slice->tuneAndRecenter(mhz);

    // Confirm what the model accepted, not what was asked (locked slice or no-op
    // leaves it unchanged). If the frequency moved, frequencyChanged already sent
    // channel 0's vfo: synchronously, so skip the duplicate (#5086). A no-op emits
    // nothing, so channel 0 still needs this or the client waits out its timeout.
    // Channel 1 always confirms: the automatic path covers it only when routing
    // tracks this slice as TX.
    const long long acceptedHz = TciProtocol::mhzToHz(slice->frequency());
    const bool channelZeroAlreadyBroadcast = (channel == 0 && acceptedHz != beforeHz);
    if (acceptedHz > 0 && !channelZeroAlreadyBroadcast) {
        broadcast(QStringLiteral("vfo:%1,%2,%3;").arg(trx).arg(channel).arg(acceptedHz));
    }
}

void TciServer::promoteTxSliceAndContinue(int sliceId, std::function<void(bool)> continuation)
{
    promoteTxSliceWithReply(sliceId,
        [continuation = std::move(continuation)](bool selected, const RadioControlReply&) {
            continuation(selected);
        });
}

void TciServer::promoteTxSliceWithReply(int sliceId,
    std::function<void(bool, const RadioControlReply&)> continuation)
{
    const RadioControlReply localRefusal{RadioControlReply::Kind::Refused, -1,
                                         QStringLiteral("TX-slice selection refused")};
    if (!m_model) {
        continuation(false, localRefusal);
        return;
    }
    SliceModel* slice = m_model->slice(sliceId);
    if (!slice || !m_model->sliceOwnedByUs(sliceId)
        || modeIsReceiveOnly(m_model->backendCapabilities(), slice->mode())
        || !m_model->panTransmitInhibitReason(slice->panId()).isEmpty()) {
        continuation(false, localRefusal);
        return;
    }
    if (slice->isTxSlice()) {
        continuation(true, {RadioControlReply::Kind::Accepted, 0, {}});
        return;
    }

    QPointer<TciServer> self(this);
    const QPointer<SliceModel> original(slice);
    const RadioControlSession session = m_model->controlSession();
    m_model->requestTxSlice(slice, true, this,
        [self, original, session, continuation = std::move(continuation)](
            const RadioControlReply& result) mutable {
            if (!self) {
                return;
            }
            if (result.kind != RadioControlReply::Kind::Accepted) {
                qCWarning(lcCat) << "TCI: TX-slice selection rejected"
                                 << result.message;
                continuation(false, result);
                return;
            }
            continuation(self->m_model && original
                && self->m_model->controlSessionCurrent(session)
                && self->m_model->slice(original->sliceId()) == original
                && TciProtocol::transmitPermitted(self->m_model, original), result);
        }, session);
}

void TciServer::createTxSliceForVfoB(TciClient* client,
    const TciProtocol::VfoRequest& request,
    SliceModel* rxSlice,
    const QString& routeConfirmation,
    bool splitOnly)
{
    if (!client || !client->live() || !m_model || !rxSlice) {
        return;
    }

    // Paired receiver/pan topologies create their receiver through the native
    // pan lifecycle. Independent creation uses the answered slice contract.
    if (!m_model->backendCapabilities().canCreateSlices) {
        // VFO B is a transmit route. On a radio that cannot transmit its TX
        // selection is always refused, so no receiver is opened for it only to
        // be closed again: the operator's receivers stay as they are.
        if (!m_model->backendCanTransmit()) {
            reportVfoBRouteFailure(client, request,
                QStringLiteral("cannot create VFO B: this radio cannot transmit"),
                !routeConfirmation.isEmpty());
            return;
        }
        if (m_model->slices().size() >= m_model->maxSlices()) {
            reportVfoBRouteFailure(client, request,
                QStringLiteral("cannot create VFO B: receiver capacity reached"),
                !routeConfirmation.isEmpty());
            return;
        }

        // Which slice is new is found by DIFFING, not by predicting an id. The
        // backend numbers its slices and is free to skip a retired number after
        // a close, so guessing "the next one" would address the wrong receiver.
        QSet<int> before;
        for (SliceModel* s : m_model->slices())
            if (s) before.insert(s->sliceId());

        const quint64 transitionGeneration = beginRouteTransition();
        m_model->createPanadapter();

        int createdId = -1;
        for (SliceModel* s : m_model->slices()) {
            if (s && !before.contains(s->sliceId())) {
                createdId = s->sliceId();
                break;
            }
        }
        if (createdId < 0) {
            reportVfoBRouteFailure(client, request,
                QStringLiteral("VFO-B receiver could not be created"),
                !routeConfirmation.isEmpty());
            finishRouteTransition(transitionGeneration);
            return;
        }

        if (SliceModel* created = m_model->slice(createdId)) {
            m_createdVfoBPans.insert(createdId,
                {created, m_model->panadapter(created->panId()), m_model->controlSession()});
        }

        const auto tearDown = [this, createdId] {
            reapCreatedVfoBSlice(createdId);
        };

        if (splitOnly && !m_routingState.splitRequested()) {
            tearDown();
            finishRouteTransition(transitionGeneration);
            return;
        }

        m_routingState.bindCreatedRoute(rxSlice->sliceId(), createdId);
        QPointer<TciServer> self(this);
        promoteTxSliceAndContinue(createdId,
            [self, client, request, routeConfirmation, createdId, tearDown,
             transitionGeneration](bool selected) {
            if (!self)
                return;
            if (transitionGeneration != self->m_routeTransitionGeneration) { return; }
            if (!client || !client->live() || !selected) {
                tearDown();
                self->m_routingState.clearTciRoute();
                self->reportVfoBRouteFailure(client, request,
                    QStringLiteral("created VFO-B slice could not be selected for TX"),
                    !routeConfirmation.isEmpty());
                self->finishRouteTransition(transitionGeneration);
                return;
            }
            if (!routeConfirmation.isEmpty() && self->m_routingState.splitRequested())
                self->broadcast(routeConfirmation);
            self->tuneSliceAndConfirm(client, request.trx, request.channel,
                                      createdId, request.frequencyHz);
            self->finishRouteTransition(transitionGeneration);
        });
        return;
    }

    if (m_model->slices().size() >= m_model->maxSlices()) {
        reportVfoBRouteFailure(client, request,
            QStringLiteral("cannot create VFO B: radio slice capacity reached"),
            !routeConfirmation.isEmpty());
        return;
    }

    if (m_pendingVfoBCreate) {
        if (m_pendingVfoBCreate->rxIdentity == rxSlice) {
            m_pendingVfoBCreate->client = client;
            m_pendingVfoBCreate->request = request;
            if (!routeConfirmation.isEmpty()) {
                m_pendingVfoBCreate->routeConfirmation = routeConfirmation;
            }
            m_pendingVfoBCreate->splitOnly =
                m_pendingVfoBCreate->splitOnly && splitOnly;
        }
        return;
    }

    const quint64 transitionGeneration = beginRouteTransition();
    m_pendingVfoBCreate = PendingVfoBCreate {
        client, request, rxSlice->sliceId(), routeConfirmation, splitOnly,
        transitionGeneration, 0, rxSlice, m_model->controlSession()
    };
    QPointer<TciServer> self(this);
    const quint64 ticket = m_model->createSlice(
        {rxSlice->panId(), static_cast<double>(request.frequencyHz), {}, {}}, this,
        [self, transitionGeneration](const SliceCreationResult& result) {
        if (!self) { return; }
        if (!self->m_pendingVfoBCreate
            || self->m_pendingVfoBCreate->transitionGeneration != transitionGeneration) {
            if (self->m_model && result.created.valid()) {
                self->m_model->removeCreatedSlice(result.created);
            }
            return;
        }
        const PendingVfoBCreate pending = *self->m_pendingVfoBCreate;
        self->m_pendingVfoBCreate.reset();
        if (result.result.kind != RadioControlReply::Kind::Accepted || !result.created.valid()) {
            self->reportVfoBRouteFailure(pending.client, pending.request,
                QStringLiteral("VFO-B slice create rejected: %1").arg(result.result.message),
                !pending.routeConfirmation.isEmpty());
            self->finishRouteTransition(pending.transitionGeneration);
            return;
        }
        const int sliceId = result.created.sliceId();
        self->m_createdVfoBSlices.insert(sliceId, result.created);

        const bool clientStillConnected = pending.client
            && std::any_of(self->m_clients.cbegin(), self->m_clients.cend(),
                [&pending](const ClientState& state) {
                    return state.socket == pending.client;
                });
        if (!clientStillConnected || !pending.rxIdentity || !self->m_model
            || !self->m_model->controlSessionCurrent(pending.session)
            || self->m_model->slice(pending.rxSliceId) != pending.rxIdentity) {
            // The asynchronous create completed after its requester left.
            // Reap only the slice created by this reply; never leave an
            // unowned TX route behind.
            self->reapCreatedVfoBSlice(sliceId);
            if (!pending.routeConfirmation.isEmpty()) {
                self->m_routingState.setSplitRequested(false);
            }
            self->finishRouteTransition(pending.transitionGeneration);
            return;
        }
        if (pending.splitOnly && !self->m_routingState.splitRequested()) {
            self->reapCreatedVfoBSlice(sliceId);
            self->finishRouteTransition(pending.transitionGeneration);
            return;
        }

        self->m_routingState.bindCreatedRoute(pending.rxSliceId, sliceId);
        self->promoteTxSliceAndContinue(sliceId, [self, pending, sliceId](bool selected) {
            if (!self) {
                return;
            }
            if (pending.transitionGeneration != self->m_routeTransitionGeneration) { return; }
            const bool originalRoute = self->m_model && pending.rxIdentity
                && self->m_model->controlSessionCurrent(pending.session)
                && self->m_model->slice(pending.rxSliceId) == pending.rxIdentity
                && self->m_routingState.rxSliceId() == pending.rxSliceId
                && self->m_routingState.txSliceId() == sliceId;
            if (!pending.client || !pending.client->live() || !selected || !originalRoute) {
                if (self->m_model) {
                    self->reapCreatedVfoBSlice(sliceId);
                }
                self->m_routingState.clearTciRoute();
                self->reportVfoBRouteFailure(pending.client, pending.request,
                    QStringLiteral("created VFO-B slice could not be selected for TX"),
                    !pending.routeConfirmation.isEmpty());
                self->finishRouteTransition(pending.transitionGeneration);
                return;
            }
            if (!pending.routeConfirmation.isEmpty()
                && self->m_routingState.splitRequested()) {
                self->broadcast(pending.routeConfirmation);
            }
            self->tuneSliceAndConfirm(pending.client, pending.request.trx, pending.request.channel,
                sliceId, pending.request.frequencyHz);
            self->finishRouteTransition(pending.transitionGeneration);
        });
    }, true);
    if (self && m_pendingVfoBCreate
        && m_pendingVfoBCreate->transitionGeneration == transitionGeneration) {
        m_pendingVfoBCreate->ticket = ticket;
    }
}

void TciServer::reapCreatedVfoBSlice(int sliceId)
{
    if (!m_model) { return; }
    if (m_createdVfoBSlices.contains(sliceId)) {
        m_model->removeCreatedSlice(m_createdVfoBSlices.take(sliceId));
        return;
    }
    // The entry goes whether or not the pan closes. A keyed close of the TX
    // pan is refused (#7553): that pan then stays open for the operator to
    // close; TCI does not retry it. Asked first, so TCI's own reap raises no
    // operator Notice for a close the operator did not ask for.
    const CreatedVfoBPan created = m_createdVfoBPans.take(sliceId);
    if (created.slice && created.pan && m_model->controlSessionCurrent(created.session)
        && m_model->slice(sliceId) == created.slice
        && m_model->panadapter(created.pan->panId()) == created.pan
        && m_model->sliceOwnedByUs(sliceId)
        && !m_model->keyedTxPanCloseRefused(created.pan->panId())) {
        m_model->removePanadapter(created.pan->panId());
    }
}

namespace {
bool refusedWhileKeyed(const RadioControlReply& reply)
{
    return reply.kind == RadioControlReply::Kind::Refused
        && reply.code == RadioControlReply::kRefusedWhileKeyed;
}
constexpr int kOwedRouteRetryMs = 100;
constexpr int kOwedRouteRetryLimit = 20;
} // namespace

void TciServer::oweRouteFinish(const OwedRouteFinish& owed)
{
    m_owedRouteFinish = owed;
    // Kept until the finish has run: a trx:true meanwhile keys with a route
    // that owns VFO B, not on an orphaned slice (#7589 note 2).
    m_routingState.bindCreatedRoute(owed.rxSliceId, owed.createdSliceId);
    if (!m_model || m_model->isRadioTransmitting()) {
        m_owedRouteRetries = 0;   // the unkey edge's drain runs it
        return;
    }
    // Refused as keyed while the model already reads unkeyed: no edge is coming
    // to run it, so retry on a short timer, bounded (#7589 notes 3 and 4).
    if (m_owedRouteRetries++ >= kOwedRouteRetryLimit) {
        giveUpOwedRoute();
        return;
    }
    if (!m_owedRouteRetryTimer) {
        m_owedRouteRetryTimer = new QTimer(this);
        m_owedRouteRetryTimer->setSingleShot(true);
        connect(m_owedRouteRetryTimer, &QTimer::timeout, this, &TciServer::drainDeferredRoutingAndPtt);
    }
    m_owedRouteRetryTimer->start(kOwedRouteRetryMs);
}

void TciServer::startOwedRouteFinish()
{
    const OwedRouteFinish owed = *m_owedRouteFinish;
    if (!m_model || !m_model->controlSessionCurrent(owed.session) || !owed.rx || !owed.created
        || m_model->slice(owed.rxSliceId) != owed.rx || m_model->slice(owed.createdSliceId) != owed.created
        || !m_routingState.ownsRoute() || m_routingState.rxSliceId() != owed.rxSliceId
        || m_routingState.txSliceId() != owed.createdSliceId) {
        giveUpOwedRoute();
        return;
    }
    const quint64 transitionGeneration = beginRouteTransition();
    QPointer<TciServer> self(this);
    promoteTxSliceWithReply(owed.rxSliceId,
        [self, owed, transitionGeneration](bool selected, const RadioControlReply& reply) {
            if (!self || transitionGeneration != self->m_routeTransitionGeneration) {
                return;
            }
            if (selected) {
                self->dropOwedRoute();
                if (self->m_model && self->m_model->slice(owed.createdSliceId) == owed.created) {
                    self->reapCreatedVfoBSlice(owed.createdSliceId);
                }
                self->m_routingState.clearTciRoute();
                if (owed.confirmation) {
                    self->broadcast(*owed.confirmation);
                }
            } else if (refusedWhileKeyed(reply)) {
                self->oweRouteFinish(owed);
            } else {
                self->giveUpOwedRoute();
            }
            self->finishRouteTransition(transitionGeneration);
        });
}

void TciServer::dropOwedRoute()
{
    m_owedRouteFinish.reset();
    m_owedRouteRetries = 0;
    if (m_owedRouteRetryTimer) {
        m_owedRouteRetryTimer->stop();
    }
}

void TciServer::giveUpOwedRoute()
{
    if (!m_owedRouteFinish) {
        return;
    }
    const OwedRouteFinish owed = *m_owedRouteFinish;
    dropOwedRoute();
    scheduleClientSplitSync();
    const bool routeKept = m_routingState.ownsRoute() && m_routingState.txSliceId() == owed.createdSliceId;
    qCWarning(lcCat) << "TCI: owed VFO-B teardown not finished; its pan is left for the operator";
    if (!owed.confirmation) {
        if (routeKept) {
            m_routingState.reset();   // a teardown ends its route, as a refused one always has
        }
        return;
    }
    // Never strand a held split:false (#7589 note 5): send it when it is now
    // true, else the corrected state, TX still being on VFO B.
    const bool stillSplit = routeKept && m_model && owed.created
        && m_model->slice(owed.createdSliceId) == owed.created && owed.created->isTxSlice();
    if (stillSplit) {
        // No live client asked for this one; the last client's departure ends it.
        m_routingState.setSplitRequested(true, owed.rxSliceId);
        m_splitRequestClient = nullptr;
        broadcast(QStringLiteral("split_enable:%1,true;").arg(owed.trx));
    } else {
        broadcast(*owed.confirmation);
    }
}

void TciServer::claimOwedRoute(int txSliceId, bool reassertsSplit)
{
    // A live client used the kept route during the over: it is in use, not
    // owed. The route stays TciCreated, so its own end still reaps the pan
    // (#7589 note 7). A held split:false is claimed only by a newer split:true:
    // any other use of the route leaves that client's "end the route" standing.
    if (m_owedRouteFinish && (!m_owedRouteFinish->confirmation || reassertsSplit)
        && m_owedRouteFinish->createdSliceId == txSliceId) {
        dropOwedRoute();
    }
}

void TciServer::reportVfoBRouteFailure(TciClient* client,
    const TciProtocol::VfoRequest& request,
    const QString& reason,
    bool rejectSplit)
{
    m_lastRouteError = reason;
    qCWarning(lcCat).noquote() << "TCI:" << reason;

    if (rejectSplit) {
        m_routingState.setSplitRequested(false);
        scheduleClientSplitSync();
        broadcast(QStringLiteral("split_enable:%1,false;").arg(request.trx));
    }

    // TCI has no standard error frame. Return the authoritative channel-1
    // projection so clients stop waiting for an acknowledgement and can detect
    // that the requested frequency was not accepted.
    if (client) {
        if (SliceModel* fallback = sliceForTrx(request.trx)) {
            replyText(client,
                QStringLiteral("vfo:%1,1,%2;")
                    .arg(request.trx)
                    .arg(TciProtocol::mhzToHz(fallback->frequency())));
        }
    }
}

void TciServer::handleVfoRequest(TciClient* client, const TciProtocol::VfoRequest& request)
{
    const bool pttBlocksRouteChange = [&] {
        if (!m_model || !m_model->isRadioTransmitting() || request.channel != 1) {
            return false;
        }
        SliceModel* rxSlice = sliceForTrx(request.trx);
        SliceModel* txSlice = m_model->txSlice();
        return !rxSlice || !txSlice || txSlice == rxSlice;
    }();
    if (client && request.channel == 1
        && (m_routeTransitionInFlight || m_tciPttCancelPending || pttBlocksRouteChange)) {
        if (!m_pendingRouteCommands.isEmpty()) {
            PendingRouteCommand& last = m_pendingRouteCommands.last();
            if (last.kind == PendingRouteCommand::Kind::Vfo
                && last.client == client
                && last.vfo.trx == request.trx
                && last.vfo.channel == request.channel) {
                last.vfo = request;
                return;
            }
        }
        PendingRouteCommand pending;
        pending.kind = PendingRouteCommand::Kind::Vfo;
        pending.client = client;
        pending.vfo = request;
        m_pendingRouteCommands.append(pending);
        return;
    }

    SliceModel* rxSlice = sliceForTrx(request.trx);
    if (!client || !rxSlice) {
        return;
    }
    if (request.channel == 0) {
        tuneSliceAndConfirm(client, request.trx, 0, rxSlice->sliceId(), request.frequencyHz);
        return;
    }

    const bool vfoBEqualsRx
        = request.frequencyHz == TciProtocol::mhzToHz(rxSlice->frequency());
    const TciRoutingState::RouteDecision route
        = m_routingState.resolveVfoB(rxSlice->sliceId(), routingEndpoints(client), vfoBEqualsRx);
    if (route.action == TciRoutingState::RouteAction::EchoOnly) {
        // No split was requested and this receiver has no VFO B to tune: the
        // only TX slice is another client's receiver (#5193), or VFO B is the
        // RX frequency itself. TCI has no error frame, so answer with the
        // channel-1 projection of the RX slice — channel 0 has normally just
        // been set to the same value, so the client's rig-control wait is
        // satisfied without touching or creating any other slice.
        qCDebug(lcCat).noquote()
            << QStringLiteral("TCI: vfo:%1,1 echoed without tuning - no split and no VFO B"
                              " of its own")
                   .arg(request.trx);
        replyText(client,
            QStringLiteral("vfo:%1,1,%2;")
                .arg(request.trx)
                .arg(TciProtocol::mhzToHz(rxSlice->frequency())));
        return;
    }
    if (route.action == TciRoutingState::RouteAction::UseExisting) {
        claimOwedRoute(route.txSliceId);
        tuneSliceAndConfirm(client, request.trx, 1, route.txSliceId, request.frequencyHz);
        return;
    }
    if (route.action == TciRoutingState::RouteAction::PromoteExisting) {
        const quint64 transitionGeneration = beginRouteTransition();
        QPointer<TciServer> self(this);
        QPointer<TciClient> socket(client);
        promoteTxSliceAndContinue(route.txSliceId,
            [self, socket, request, route, transitionGeneration](bool selected) {
                if (!self) {
                    return;
                }
                if (transitionGeneration != self->m_routeTransitionGeneration) { return; }
                if (socket && socket->live() && selected) {
                    self->tuneSliceAndConfirm(
                        socket, request.trx, 1, route.txSliceId, request.frequencyHz);
                }
                self->finishRouteTransition(transitionGeneration);
            });
        return;
    }
    if (route.action == TciRoutingState::RouteAction::Create) {
        createTxSliceForVfoB(client, request, rxSlice);
    }
}

void TciServer::handleSplitRequest(TciClient* client, const TciProtocol::SplitRequest& request)
{
    if (!client) {
        return;
    }
    if (m_routeTransitionInFlight || m_tciPttClient || m_tciPttCancelPending
        || (m_model && m_model->isRadioTransmitting())) {
        if (!m_pendingRouteCommands.isEmpty()) {
            PendingRouteCommand& last = m_pendingRouteCommands.last();
            if (last.kind == PendingRouteCommand::Kind::Split
                && last.client == client
                && last.split.trx == request.trx) {
                last.split = request;
                return;
            }
        }
        PendingRouteCommand pending;
        pending.kind = PendingRouteCommand::Kind::Split;
        pending.client = client;
        pending.split = request;
        m_pendingRouteCommands.append(pending);
        return;
    }

    const SliceModel* requester = request.enabled ? sliceForTrx(request.trx) : nullptr;
    const bool changed = m_routingState.setSplitRequested(
        request.enabled, requester ? requester->sliceId() : -1);
    m_splitRequestClient = request.enabled ? client : nullptr;
    scheduleClientSplitSync();
    const QString confirmation = QStringLiteral("split_enable:%1,%2;")
                                     .arg(request.trx)
                                     .arg(request.enabled ? "true" : "false");

    if (request.enabled) {
        SliceModel* rxSlice = sliceForTrx(request.trx);
        if (!rxSlice) {
            m_routingState.setSplitRequested(false);
            return;
        }

        // vfoBEqualsRx is false on purpose: split is already latched above,
        // so the simplex-restate gate in resolveVfoB() cannot apply here.
        const TciRoutingState::RouteDecision route = m_routingState.resolveVfoB(
            rxSlice->sliceId(), routingEndpoints(client), /*vfoBEqualsRx=*/false);
        if (route.action == TciRoutingState::RouteAction::UseExisting) {
            claimOwedRoute(route.txSliceId, /*reassertsSplit=*/true);
            broadcast(confirmation);
            return;
        }
        if (route.action == TciRoutingState::RouteAction::PromoteExisting) {
            const quint64 transitionGeneration = beginRouteTransition();
            QPointer<TciServer> self(this);
            promoteTxSliceAndContinue(route.txSliceId,
                [self, confirmation, transitionGeneration](bool selected) {
                    if (!self) {
                        return;
                    }
                    if (transitionGeneration != self->m_routeTransitionGeneration) { return; }
                    if (!selected) {
                        self->m_routingState.setSplitRequested(false);
                        self->finishRouteTransition(transitionGeneration);
                        return;
                    }
                    if (self->m_routingState.splitRequested()) {
                        self->broadcast(confirmation);
                    }
                    self->finishRouteTransition(transitionGeneration);
                });
            return;
        }
        if (route.action == TciRoutingState::RouteAction::Create) {
            const TciProtocol::VfoRequest initialTxVfo {
                request.trx, 1, TciProtocol::mhzToHz(rxSlice->frequency())
            };
            createTxSliceForVfoB(
                client, initialTxVfo, rxSlice, confirmation, true);
            return;
        }
        m_routingState.setSplitRequested(false);
        return;
    }

    if (changed) {
        // publishMainSplit() is silent while another receiver's request is
        // held, so catch up on trx 0 once the request ends.
        QTimer::singleShot(kSplitSettleMs, this, [this] { publishMainSplit(); });
    }

    // A steady false is WSJT-X's compatibility sequence. It must not discard
    // or retarget VFO B. External TX routes are also never reclaimed here.
    if (!changed || !m_routingState.ownsRoute()) {
        broadcast(confirmation);
        return;
    }

    SliceModel* rxSlice = sliceForTrx(request.trx);
    const int createdSliceId = m_routingState.owner() == TciRoutingState::TxRouteOwner::TciCreated
        ? m_routingState.txSliceId()
        : -1;
    if (!rxSlice) {
        return;
    }

    OwedRouteFinish owed{rxSlice->sliceId(), createdSliceId, rxSlice,
                         createdSliceId >= 0 ? m_model->slice(createdSliceId) : nullptr,
                         m_model->controlSession(), request.trx, confirmation};
    // Deferred above while the model reads keyed, so no pre-check here: a
    // backend still keyed says so in its refusal, and the finish is owed then.
    QPointer<TciServer> self(this);
    const quint64 transitionGeneration = beginRouteTransition();
    promoteTxSliceWithReply(
        rxSlice->sliceId(),
        [self, confirmation, createdSliceId, owed, transitionGeneration](
            bool selected, const RadioControlReply& reply) {
            if (!self) {
                return;
            }
            if (transitionGeneration != self->m_routeTransitionGeneration) { return; }
            if (selected) {
                if (createdSliceId >= 0 && self->m_model) {
                    self->reapCreatedVfoBSlice(createdSliceId);
                }
                self->m_routingState.clearTciRoute();
                self->broadcast(confirmation);
            } else if (owed.created && refusedWhileKeyed(reply) && self->m_routingState.ownsRoute()
                       && self->m_routingState.txSliceId() == createdSliceId) {
                // Refused because the radio is keyed, whatever the model reads:
                // finished after unkey, confirmation held until then (#7589).
                self->oweRouteFinish(owed);
            }
            self->finishRouteTransition(transitionGeneration);
        });
}

quint64 TciServer::beginRouteTransition()
{
    m_routeTransitionInFlight = true;
    return ++m_routeTransitionGeneration;
}

void TciServer::finishRouteTransition(quint64 generation)
{
    if (!m_routeTransitionInFlight || generation != m_routeTransitionGeneration) {
        return;
    }
    m_routeTransitionInFlight = false;
    scheduleClientSplitSync();
    drainDeferredRoutingAndPtt();
}

void TciServer::drainDeferredRoutingAndPtt()
{
    const auto radioIsTransmitting = [this] {
        return m_model && m_model->isRadioTransmitting();
    };
    if (m_routeTransitionInFlight || m_tciPttClient || m_tciPttCancelPending
        || radioIsTransmitting()) {
        return;
    }
    // An owed teardown finishes before any deferred command is replayed, so a
    // replayed route is never moved back to VFO A after it (#7589 note 1).
    if (m_owedRouteFinish) {
        if (!(m_owedRouteRetryTimer && m_owedRouteRetryTimer->isActive())) {
            startOwedRouteFinish();
        }
        if (m_owedRouteFinish || m_routeTransitionInFlight) {
            return;
        }
    }

    while (!m_routeTransitionInFlight && !m_tciPttClient && !m_tciPttCancelPending
        && !radioIsTransmitting()
        && !m_pendingRouteCommands.isEmpty()) {
        const PendingRouteCommand pending = m_pendingRouteCommands.takeFirst();
        if (!pending.client || !pending.client->live()) {
            continue;
        }
        if (pending.kind == PendingRouteCommand::Kind::Vfo) {
            handleVfoRequest(pending.client, pending.vfo);
        } else {
            handleSplitRequest(pending.client, pending.split);
        }
    }
    if (m_routeTransitionInFlight || m_tciPttClient || m_tciPttCancelPending
        || radioIsTransmitting()) {
        return;
    }

    if (!m_pendingTrxRequest) {
        return;
    }
    if (m_pendingTrxRequest->waitingForDax) { return; }
    // Transmit admission is closed while the radio's session ends, and
    // RadioModel reports receive before it reports the disconnect. Refuse the
    // key-up here rather than replay it into a session that cannot key.
    if (m_model && m_model->isTxSessionClosing()) {
        declinePendingKeyUp("the radio's session is ending");
        return;
    }
    // A delayed event loop can deliver a readback before an overdue timer.
    if (m_pendingTrxRequest->heldForRelease && m_pendingTrxRequest->releaseDeadline.hasExpired()) {
        declinePendingKeyUp(kHeldKeyUpTimedOut);
        return;
    }

    const PendingTrxRequest pending = *m_pendingTrxRequest;
    m_pendingTrxRequest.reset();
    if (pending.client && pending.client->live()) {
        handleTrxRequest(pending.client, pending.request, pending.txRequest,
                         pending.wantsAudio, pending.daxPermit);
    }
}

const SliceModel* TciServer::pttSliceSnapshot(TciClient* client, int trx) const
{
    const SliceModel* rxSlice = m_model ? sliceForTrxStrict(effectiveTrx(client, trx)) : nullptr;
    if (!rxSlice) {
        return nullptr;
    }
    // Resolve a copy so this snapshot does not change the live routing cache.
    TciRoutingState route = m_routingState;
    return m_model->slice(route.resolvePttSlice(rxSlice->sliceId(), routingEndpoints(client)));
}

bool TciServer::trxWantsAudio(TciClient* client, const TciProtocol::TrxRequest& request) const
{
    if (request.source == QStringLiteral("dax") || request.source == QStringLiteral("tci")) {
        return true;
    }
    if (!request.source.isEmpty()) {
        return false;
    }
    // Classification belongs to the original input, before a route can wait.
    const SliceModel* txSlice = pttSliceSnapshot(client, request.trx);
    if (!txSlice) {
        return false;
    }
    const QString mode = txSlice->mode().trimmed().toUpper();
    // RAD2 is left out on purpose: it sends the PC microphone, not a client's
    // audio, so its trx is a plain key. A trx that names its own audio as the
    // source is refused instead (see handleTrxRequest()).
    return mode == QStringLiteral("DIGU") || mode == QStringLiteral("DIGL")
        || isRttyMode(mode) || mode == QStringLiteral("DAM") || mode == QStringLiteral("FDV")
        || mode == QStringLiteral("FDVU") || mode == QStringLiteral("FDVL");
}

void TciServer::retireTrxRequest(TciClient* client, const TxCoordinator::Request& request)
{
    ClientState* state = client ? clientStateFor(client) : nullptr;
    if (!state || !state->pttRequest.sameRequest(request)) {
        return;
    }
    const bool wantsAudio = state->pttWantsAudio;
    if (m_pendingTrxRequest && m_pendingTrxRequest->txRequest.sameRequest(request)) {
        m_pendingTrxRequest.reset();
    }
    // Retire before replying: a fresh or reentrant input must not inherit
    // a refused request's source classification or DAX grant.
    state->pttRequest = {};
    state->pttDaxPermit = DaxTxAudioPermit::blocked();
    state->pttWantsAudio = false;
    if (m_model) {
        // Not a release of the time-out latch: a trx true captured before a
        // time-out stop is refused here and must not reopen it. Callers retire
        // a trx true that did not key, any request of a client no longer live
        // (an off released in handleTrxRequest()), or, in the Icom unkey
        // settle, the holder's own repeat, held only until the next unkey.
        m_model->noteTxKeyDownRefused(request);
        const TransmitModel::PttSource source = wantsAudio
            ? TransmitModel::PttSource::Dax : TransmitModel::PttSource::TciHardware;
        if (client->live()) {
            m_model->requestProducerPttOff(request, source);
        } else {
            // A keyed client's repeated trx true can reach here after its socket
            // closed, naming the key it holds. Losing the client is an abort, as
            // in abortTciPtt(): no outro or end-of-over may delay the unkey.
            m_model->abortProducerPtt(request, source);
        }
    }
}

void TciServer::queuePendingTrxRequest(PendingTrxRequest next)
{
    // One slot: a different client's queued key-up is refused, not dropped
    // without a reply, before the new request takes its place.
    if (m_pendingTrxRequest && m_pendingTrxRequest->client
        && m_pendingTrxRequest->client != next.client) {
        const PendingTrxRequest displaced = *m_pendingTrxRequest;
        m_pendingTrxRequest.reset();
        qCInfo(lcCat) << "TCI PTT: trx" << displaced.request.trx
                      << "declined - another client's key-up took its place in the queue";
        retireTrxRequest(displaced.client, displaced.txRequest);
        if (displaced.client && displaced.client->live()) {
            replyText(displaced.client,
                      QStringLiteral("trx:%1,false;").arg(displaced.request.trx));
        }
    }
    m_pendingTrxRequest = std::move(next);
}

void TciServer::holdKeyUpForRelease(TciClient* client, const TciProtocol::TrxRequest& request,
                                    const TxCoordinator::Request& txRequest, bool wantsAudio,
                                    const DaxTxAudioPermit& daxPermit)
{
    // A repeat keeps the first deadline; a trx:false clears the held request.
    if (m_pendingTrxRequest && m_pendingTrxRequest->heldForRelease
        && m_pendingTrxRequest->client == client) {
        // A key-up for another receiver refuses both. Neither the receiver the
        // client moved away from nor the new one, whose request and audio
        // source were taken for the first, is keyed.
        if (request.trx != m_pendingTrxRequest->request.trx) {
            const QPointer<TciServer> self(this);
            const QPointer<TciClient> requester(client);
            declinePendingKeyUp("the client asked for another receiver while it was held");
            if (!self || !requester) { return; }
            retireTrxRequest(requester, txRequest);
            if (self && requester && requester->live()) {
                replyText(requester, QStringLiteral("trx:%1,false;").arg(request.trx));
            }
        }
        return;
    }
    // Replayed by drainDeferredRoutingAndPtt() once the unkey has cleared the
    // owner; until then the radio is still keyed from the released over, and
    // answering trx:true from that state would report a key-up never made.
    queuePendingTrxRequest(PendingTrxRequest { client, request, txRequest, wantsAudio, daxPermit,
                                               false, true, QDeadlineTimer(kTciPttReleaseHoldMs, Qt::PreciseTimer) });
    qCDebug(lcCat) << "TCI PTT: trx" << request.trx
                   << "held - the previous over is still unkeying; replayed once it ends,"
                   << "declined after" << kTciPttReleaseHoldMs << "ms";
    const quint64 generation = ++m_heldKeyUpGeneration;
    QTimer::singleShot(kTciPttReleaseHoldMs, Qt::PreciseTimer, this, [this, generation] {
        if (generation == m_heldKeyUpGeneration && m_pendingTrxRequest
            && m_pendingTrxRequest->heldForRelease) {
            declinePendingKeyUp(kHeldKeyUpTimedOut);
        }
    });
}

void TciServer::declinePendingKeyUp(const char* reason)
{
    const PendingTrxRequest pending = *m_pendingTrxRequest;
    m_pendingTrxRequest.reset();
    qCWarning(lcCat) << "TCI PTT: trx" << pending.request.trx << "declined -" << reason;
    if (pending.client) {
        const QPointer<TciServer> self(this);
        retireTrxRequest(pending.client, pending.txRequest);
        if (self && pending.client && pending.client->live()) {
            replyText(pending.client, QStringLiteral("trx:%1,false;").arg(pending.request.trx));
        }
    }
}

void TciServer::handleTrxRequest(TciClient* client, const TciProtocol::TrxRequest& request)
{
    ClientState* state = clientStateFor(client);
    TxCoordinator::Request txRequest;
    DaxTxAudioPermit daxPermit = DaxTxAudioPermit::blocked();
    bool wantsAudio = false;
    if (state) {
        if (request.transmitting && !state->pttRequest.valid()) {
            state->pttRequest = client->ingressRequest ? *client->ingressRequest : state->txProducer.request();
            state->pttDaxPermit = client->ingressRequest
                ? state->ingressDaxPermit.value_or(DaxTxAudioPermit::blocked())
                : (m_model ? m_model->daxTxAudioPermit() : DaxTxAudioPermit::blocked());
            state->pttWantsAudio = trxWantsAudio(client, request);
        }
        txRequest = state->pttRequest;
        daxPermit = state->pttDaxPermit;
        wantsAudio = state->pttWantsAudio;
        if (!request.transmitting && m_model) {
            // The client's explicit off is its release of the time-out latch,
            // whatever became of its request: refused, retired or deferred.
            // TciIoWorker::captureTextInputs() captures no request for an off.
            m_model->noteTxInputReleased(state->txProducer.request());
        }
        if (!request.transmitting) {
            state->pttRequest = {};
            state->pttDaxPermit = DaxTxAudioPermit::blocked();
            state->pttWantsAudio = false;
        }
    } else {
        wantsAudio = trxWantsAudio(client, request);
        if (m_model) { daxPermit = m_model->daxTxAudioPermit(); }
    }
    // Capture the accepted session before route selection can queue work.
    handleTrxRequest(client, request, txRequest, wantsAudio, daxPermit);
}

void TciServer::handleTrxRequest(TciClient* client, const TciProtocol::TrxRequest& request,
                                const TxCoordinator::Request& txRequest, bool wantsAudio,
                                const DaxTxAudioPermit& daxPermit)
{
    if (!client || !client->live() || !m_model) {
        retireTrxRequest(client, txRequest);
        return;
    }
    const QPointer<TciServer> receiver(this);
    const QPointer<TciClient> requester(client);
    const auto refuse = [receiver, requester, txRequest, trx = request.trx] {
        if (!receiver || !requester) { return; }
        receiver->retireTrxRequest(requester, txRequest);
        if (receiver && requester) {
            receiver->replyText(requester, QStringLiteral("trx:%1,false;").arg(trx));
        }
    };
    if (request.transmitting && m_pendingTrxRequest && m_pendingTrxRequest->waitingForDax
        && !m_pendingTrxRequest->txRequest.sameRequest(txRequest)) {
        refuse();
        return;
    }
    // The client's audio cannot be sent here, and it would hold the microphone
    // off: an over with no speech. Keying with the microphone instead would put
    // the room on the air for a client that asked for its own audio. Before the
    // DAX stream below, which a refused key must not create. A client that holds
    // TCI PTT is answered below: refusing its repeat here would end its over.
    if (request.transmitting && wantsAudio && m_tciPttClient != client) {
        const SliceModel* txSlice = pttSliceSnapshot(client, request.trx);
        if (txSlice
            && DigitalVoiceModeRegistry::instance().sendsOnlyPcMicrophone(txSlice->mode())) {
            const QString mode = txSlice->mode();
            const QString name = clientDisplayName(client);
            qCWarning(lcCat).noquote() << "TCI PTT: trx" << request.trx << "declined -" << mode
                                       << "sends the PC microphone, and the client asked to send its own audio"
                                       << QStringLiteral("peer=\"%1\"").arg(logFieldValue(name));
            if (m_pendingTrxRequest && m_pendingTrxRequest->client == client) {
                m_pendingTrxRequest.reset();
            }
            // As below for a radio keyed by something else: the reply states
            // whether this receiver is on the air, not whether the key was taken.
            const bool onAir = onAirTrx() == request.trx;
            retireTrxRequest(client, txRequest);
            if (receiver && requester) {
                replyText(requester, QStringLiteral("trx:%1,%2;")
                                         .arg(request.trx)
                                         .arg(onAir ? "true" : "false"));
            }
            if (receiver) { emit clientAudioRefusedForMode(name, mode); }
            return;
        }
    }
    if (request.transmitting && wantsAudio) {
        if (m_model->backendCapabilities().hasDaxStreams && !daxPermit.permits()) {
            if (m_pendingTrxRequest && m_pendingTrxRequest->waitingForDax
                && m_pendingTrxRequest->txRequest.sameRequest(txRequest)) {
                return;
            }
            const QPointer<SliceModel> rxIdentity = sliceForTrxStrict(effectiveTrx(client, request.trx));
            if (daxPermit.allowsStreamCreation() && txRequest.valid() && rxIdentity && !m_tciPttClient
                && !m_pendingTrxRequest) {
                m_pendingTrxRequest = PendingTrxRequest{
                    client, request, txRequest, wantsAudio, daxPermit, true};
                const bool preparing = m_model->prepareTciDaxTxStream(txRequest, daxPermit,
                    [receiver, requester, txRequest, rxIdentity, trx = request.trx, refuse](
                            const DaxTxAudioPermit& permit) {
                        if (!receiver || !requester || !receiver->m_pendingTrxRequest
                            || !receiver->m_pendingTrxRequest->txRequest.sameRequest(txRequest)) { return; }
                        ClientState* state = receiver->clientStateFor(requester);
                        if (!state || !state->pttRequest.sameRequest(txRequest)
                            || !txRequest.valid() || !permit.permits() || !rxIdentity
                            || receiver->sliceForTrxStrict(receiver->effectiveTrx(requester, trx)) != rxIdentity) {
                            if (receiver->m_model) {
                                (void)receiver->m_model->noticeDaxTxKeyRefused(QStringLiteral("TCI"), true);
                            }
                            refuse();
                            return;
                        }
                        state->pttDaxPermit = permit;
                        receiver->m_pendingTrxRequest->daxPermit = permit;
                        receiver->m_pendingTrxRequest->waitingForDax = false;
                        receiver->drainDeferredRoutingAndPtt();
                    });
                if (preparing) { return; }
            }
            // The client only gets trx:<n>,false. Tell the operator why when
            // the cause is a deselected stream (#4640).
            (void)m_model->noticeDaxTxKeyRefused(QStringLiteral("TCI"));
            refuse();
            return;
        }
        m_model->noteDaxTxInput(txRequest);
    }
    // The 500 ms presentation window can expire long before CI-V reports RX.
    // Keep a press made inside it on the original release deadline, including
    // repeats after the window. A fresh press after expiry stays refused.
    if (request.transmitting && m_icomUnkeySettle.isAwaitingConfirmation()) {
        if (m_icomUnkeySettle.isSettling()
            || (m_pendingTrxRequest && m_pendingTrxRequest->heldForRelease
                && m_pendingTrxRequest->client == client)) {
            holdKeyUpForRelease(client, request, txRequest, wantsAudio, daxPermit);
            return;
        }
        // The timeout republished keyed for one receiver until CI-V confirms RX.
        const bool transmitting = m_tciPttClient == client && m_announcedTrx == request.trx;
        retireTrxRequest(client, txRequest);
        if (receiver && requester) {
            receiver->replyText(requester, QStringLiteral("trx:%1,%2;")
                                              .arg(request.trx)
                                              .arg(transmitting ? "true" : "false"));
        }
        return;
    }
    if (request.transmitting && (m_routeTransitionInFlight || m_tciPttCancelPending)) {
        queuePendingTrxRequest(
            PendingTrxRequest { client, request, txRequest, wantsAudio, daxPermit });
        return;
    }
    if (request.transmitting && m_tciPttReleasing && m_tciPttClient == client) {
        holdKeyUpForRelease(client, request, txRequest, wantsAudio, daxPermit);
        return;
    }
    if (!request.transmitting) {
        if (m_pendingTrxRequest && m_pendingTrxRequest->client == client) {
            m_pendingTrxRequest.reset();
        }
        for (int i = m_pendingRouteCommands.size() - 1; i >= 0; --i) {
            if (m_pendingRouteCommands.at(i).client == client) {
                m_pendingRouteCommands.removeAt(i);
            }
        }
        // A client may only release a transmit session it owns. In particular,
        // never let a TCI "trx:false" unkey an operator, VOX, or another client.
        if (!m_tciPttClient || m_tciPttClient != client) {
            // Close even an unbound request: a pending promote callback must
            // not key after this release merely because the socket survives.
            ([model = m_model, txRequest]() {
                model->setProducerTransmit(txRequest, false,
                                           TransmitModel::PttSource::TciHardware);
            })();
            if (receiver && requester) {
                replyText(requester, QStringLiteral("trx:%1,%2;")
                                         .arg(request.trx)
                                         .arg(onAirTrx() == request.trx ? "true" : "false"));
            }
            return;
        }
        if (m_tciPttRequestedOn && !m_tciPttConfirmedOn) {
            // The radio may still accept the queued key-up after this release.
            // Keep a short fail-closed barrier so that late edge is unkeyed
            // rather than exposed as a new external transmit session.
            broadcastActualTxState(false);
            abortTciPtt();
            return;
        }
        const bool boundedIcomSettle = m_tciPttConfirmedOn
            && m_model->family() == QLatin1String("icom");
        if (boundedIcomSettle) {
            beginIcomUnkeySettle();
        }
        ++m_tciPttGeneration;
        m_tciPttRequestedOn = false;
        m_tciPttReleasing = true;
        requestTciPttOff();
        if (m_icomUnkeySettle.isSettling()) {
            // RadioModel and IcomCivBackend publish an optimistic local false
            // synchronously. If that edge did not arrive, acknowledge the
            // release here; either way the settle barrier retains ownership
            // until delayed CI-V readback has had one bounded chance to land.
            if (!m_tciPttUnkeyReported) {
                broadcastActualTxState(false);
                m_tciPttUnkeyReported = true;
            }
            stopTxChrono();
            return;
        }
        if (!m_model->isRadioTransmitting()) {
            broadcastActualTxState(false);
            stopTxChrono();
            m_tciPttConfirmedOn = false;
            m_tciPttWantsAudio = false;
            clearTciPttClient();
            drainDeferredRoutingAndPtt();
        }
        return;
    }

    // The release that held this client's earlier key-up has ended, so this
    // key-up starts a new over and takes that entry's place: dropped before the
    // asynchronous promote, so the hold timer cannot decline, nor a drain held
    // back by an owed route (#7589) replay, the request this over keys with. A
    // key-up for another receiver refuses both, as it does during the release.
    if (m_pendingTrxRequest && m_pendingTrxRequest->heldForRelease
        && m_pendingTrxRequest->client == client) {
        if (m_pendingTrxRequest->request.trx != request.trx) {
            const QPointer<TciServer> self(this);
            declinePendingKeyUp("the client asked for another receiver while it was held");
            if (self) { refuse(); }
            return;
        }
        qCDebug(lcCat) << "TCI PTT: trx" << request.trx
                       << "starts a new over - the key-up held during the last unkey is dropped";
        m_pendingTrxRequest.reset();
    }

    if (m_tciPttClient && m_tciPttClient != client) {
        // #4547 fix list item 4. TCI PTT has one global owner, so a second
        // client's key is refused while the first holds it — and refusing it
        // in silence is what WSJT-X surfaces as "TCI failed to set ptt" with
        // no cause. Report the actual false state, like every other refusal
        // path below. This gets more reachable with the routing fix, not less:
        // binding each client to its own slice is precisely what lets two of
        // them genuinely contend, where before both were routed onto one slice.
        qCWarning(lcCat) << "TCI PTT: trx" << request.trx
                         << "declined - another client holds TCI PTT"
                         << "peer=" << client->peerAddress().toString();
        refuse();
        return;
    }
    if (m_tciPttClient == client && m_tciPttRequestedOn) {
        return;
    }
    if (m_model->isRadioTransmitting()) {
        if (m_tciPttClient == client) {
            replyText(client, QStringLiteral("trx:%1,%2;")
                                  .arg(request.trx)
                                  .arg(onAirTrx() == request.trx ? "true" : "false"));
        } else {
            // Keyed by something other than this client's TCI PTT: operator
            // MOX, VOX, tune, hardware PTT or another station. TCI does not
            // take over that over, so the key-up is not carried out (#7970).
            // TCI has no refusal reply: a trx line from the server states a
            // transceiver's state (TCI 2.1 §3.1, §4.7 note 6). So answer with
            // this receiver's actual state, as the keyed-edge broadcast named
            // it: true when it is the receiver on the air, false otherwise.
            const bool onAir = onAirTrx() == request.trx;
            qCWarning(lcCat) << "TCI PTT: trx" << request.trx
                             << "not carried out - the radio is already transmitting and TCI PTT is not keying it"
                             << "peer=" << client->peerAddress().toString();
            retireTrxRequest(client, txRequest);
            if (receiver && requester) {
                replyText(requester, QStringLiteral("trx:%1,%2;")
                                         .arg(request.trx)
                                         .arg(onAir ? "true" : "false"));
            }
        }
        return;
    }

    // Strict resolution: this path keys the radio, so an unresolvable receiver
    // must decline rather than fall back to slices[0] and transmit on a slice
    // the client never addressed (#4547). Report the actual false state — the
    // PTT-rejection invariant — so the client gets a cause instead of the
    // silence WSJT-X surfaces as "TCI failed to set ptt".
    const int boundTrx = effectiveTrx(client, request.trx);
    SliceModel* rxSlice = sliceForTrxStrict(boundTrx);
    if (!rxSlice) {
        // Two very different situations reach here and they want different
        // operator responses. TciTrxMap holds a receiver's binding across a
        // band-change recreate and answers null rather than re-pointing it at
        // whichever slice now sits at that index (#4577) — transient, and the
        // next request succeeds. With no slices at all the session cannot key
        // anything. Naming them apart is the whole point of logging this.
        const bool haveSlices = m_model->isConnected() && !m_model->slices().isEmpty();
        qCWarning(lcCat) << "TCI PTT: receiver" << boundTrx
                         << "(requested trx" << request.trx << ")"
                         << (haveSlices
                                    ? "maps to no live slice (unknown receiver, or its slice is"
                                      " mid-recreate) - request declined"
                                    : "cannot be resolved - radio not connected, or no slices"
                                      " - request declined");
        refuse();
        return;
    }
    if (!m_model->sliceOwnedByUs(rxSlice->sliceId())) {
        refuse();
        return;
    }
    // With the requester: a TX slice another client operates as its receiver
    // is never this client's PTT target, even through a route cached before
    // that client declared it (#5193, the PTT twin of the VFO-B rule above).
    const QVector<TciSliceEndpoint> endpoints = routingEndpoints(client);
    const int liveTx = TciRoutingState::currentTxSlice(endpoints);
    // Sample the cached route BEFORE resolving. resolvePttSlice() writes the
    // live TX assignment through to the cache on the external-TX branch, so
    // reading these afterwards would always show the cache agreeing with
    // liveTx - erasing exactly the disagreement this line exists to catch.
    const int cachedTx = m_routingState.txSliceId();
    const int cachedRx = m_routingState.rxSliceId();
    const char* const cachedOwner = txRouteOwnerName(m_routingState.owner());
    const int txSliceId = m_routingState.resolvePttSlice(rxSlice->sliceId(), endpoints);

    // Log the whole PTT routing decision (request, live state, cached route,
    // result) so routing faults can be diagnosed from a log. source= is
    // client-supplied, so it goes last and is simplified() to strip newlines that
    // could forge a "TCI PTT route:" line under .noquote().
    qCInfo(lcCat).nospace().noquote()
        << "TCI PTT route: trx=" << request.trx
        << (m_trxMap.trxForSlice(m_model, rxSlice) == request.trx ? "" : " [trx fallback]")
        << " rxSlice=" << sliceTag(rxSlice->sliceId())
        << " -> txSlice=" << sliceTag(txSliceId)
        << (txSliceId == rxSlice->sliceId() ? " (the requested slice)"
                                            : " (NOT the requested slice)")
        << " | liveTx=" << sliceTag(liveTx)
        << " cachedTx=" << sliceTag(cachedTx)
        << " cachedRx=" << sliceTag(cachedRx)
        << " owner=" << cachedOwner
        << " split=" << (m_routingState.splitRequested() ? "true" : "false")
        << " source="
        << (request.source.isEmpty() ? QStringLiteral("(none)")
                                     : request.source.simplified().left(32));

    SliceModel* txSlice = m_model->slice(txSliceId);
    if (!txSlice) {
        qCWarning(lcCat).noquote() << "TCI PTT: resolved tx slice" << sliceTag(txSliceId)
                                   << "does not exist - request declined";
        refuse();
        return;
    }
    const QString inhibitReason = m_model->panTransmitInhibitReason(txSlice->panId());
    if (!inhibitReason.isEmpty()) {
        // simplified() for the same reason as source= above, and because a
        // reason that is one grep-able line is worth more in a bug report
        // than one that wraps: this is a translated sentence, not a token.
        qCWarning(lcCat).noquote() << "TCI PTT: slice" << sliceTag(txSliceId)
                                   << "is transmit-inhibited -" << inhibitReason.simplified();
        refuse();
        return;
    }

    // Stated as intent, and only once the drop paths above are behind us: the
    // promote below is asynchronous and can still come back unselected, so
    // this is the request that survived every guard, not a completed move.
    if (liveTx >= 0 && txSliceId != liveTx) {
        qCInfo(lcCat).noquote() << "TCI PTT: transmit will move from slice" << sliceTag(liveTx)
                                << "to slice" << sliceTag(txSliceId);
    }

    const quint64 transitionGeneration = beginRouteTransition();
    QPointer<TciServer> self(this);
    QPointer<TciClient> socket(client);
    promoteTxSliceAndContinue(txSliceId,
        [self, socket, request, txRequest, wantsAudio, daxPermit, transitionGeneration, refuse,
            txSliceId](bool selected) {
        if (!self) {
            return;
        }
        if (transitionGeneration != self->m_routeTransitionGeneration) { return; }
        if (!socket || !socket->live() || !selected || !self->m_model || !txRequest.valid()
            || (wantsAudio && self->m_model->backendCapabilities().hasDaxStreams && !daxPermit.permits())) {
            // A refused promote used to be near-unreachable: resolvePttSlice()
            // returned the slice that already held TX, so promoteTxSlice took
            // its isTxSlice() early return. Honouring the requested slice
            // (#4547) means real promotions are now attempted, so this path is
            // live on both planes — a Flex `slice set N tx=1` rejection, and an
            // HL2 transmitter move the backend declines. Report the actual
            // false state rather than going silent; silence is what WSJT-X
            // surfaces as "TCI failed to set ptt" with no cause.
            if (!txRequest.valid()) {
                qCWarning(lcCat) << "TCI PTT: trx" << request.trx
                                 << "declined - TX producer request is invalid";
            }
            refuse();
            if (self) { self->finishRouteTransition(transitionGeneration); }
            return;
        }
        self->m_tciPttClient = socket;
        self->endTciPttRefusalRuns();
        self->m_tciPttRequest = txRequest;
        self->m_tciPttTrx = request.trx;
        self->m_tciPttWantsAudio = wantsAudio;
        self->m_tciPttRequestedOn = true;
        self->m_tciPttConfirmedOn = false;
        ++self->m_tciPttAcceptedOnCount;
        self->m_tciPttLastAcceptedAtMs = self->m_tciPttTelemetryClock.elapsed();
        self->notePttOutcome(QStringLiteral("key-on-pending"));
        const quint64 generation = ++self->m_tciPttGeneration;

        bool admitted = false;
        TxCoordinator::Context media;
        ([self, wantsAudio, txRequest, daxPermit, &admitted, &media]() {
            if (wantsAudio) {
                self->prepareTxAudio();
                if (!self || !self->m_model || !txRequest.valid()
                    || (self->m_model->backendCapabilities().hasDaxStreams && !daxPermit.permits())) {
                    return;
                }
                admitted = self->m_model->setProducerTransmit(
                    txRequest, true, TransmitModel::PttSource::Dax);
            } else {
                // Hardware-style TCI PTT shares the same preflight and Quindar
                // coordinator as local controls. This remains a single xmit path:
                // TciProtocol no longer keys independently.
                admitted = self->m_model->requestProducerPttOn(
                    txRequest, TransmitModel::PttSource::TciHardware);
            }
            if (admitted && self && self->m_model) {
                media = wantsAudio ? self->m_model->captureDaxTxMedia(txRequest)
                                   : self->m_model->captureTxMedia(txRequest);
                if (wantsAudio && self->m_model->backendCapabilities().hasDaxStreams) {
                    media = media.withMediaPermit([daxPermit] { return daxPermit.permits(); });
                }
            }
        })();
        if (!self) { return; }
        if (!admitted) {
            self->abortTciPtt();
            if (!self) { return; }
            refuse();
            if (self) { self->finishRouteTransition(transitionGeneration); }
            return;
        }
        // Only an admitted key uses the kept route; a refused one leaves it owed.
        self->claimOwedRoute(txSliceId);
        self->m_tciTxContext = std::move(media);
        if (self->m_tciPttConfirmedOn && wantsAudio) {
            self->startTxChrono(socket, request.trx);
        }

        QTimer::singleShot(1250, self, [self, socket, generation, request]() {
            if (!self || generation != self->m_tciPttGeneration || !self->m_tciPttRequestedOn
                || self->m_tciPttConfirmedOn) {
                return;
            }
            ++self->m_tciPttConfirmationTimeoutCount;
            self->notePttOutcome(QStringLiteral("confirmation-timeout"));
            qCWarning(lcCat)
                << "TCI PTT confirmation timeout: radio never reported keyed"
                << "trx" << request.trx
                << "generation" << generation;
            self->abortTciPtt();
            if (socket) {
                self->replyText(socket, QStringLiteral("trx:%1,false;").arg(request.trx));
            }
        });
        self->finishRouteTransition(transitionGeneration);
    });
}

void TciServer::notePttRequest(const TciProtocol::TrxRequest& request)
{
    ++m_tciPttRequestCount;
    if (request.transmitting) {
        ++m_tciPttOnRequestCount;
    } else {
        ++m_tciPttOffRequestCount;
    }
    m_tciPttLastRequestedOn = request.transmitting;
    m_tciPttLastRequestAtMs = m_tciPttTelemetryClock.elapsed();
}

void TciServer::notePttOutcome(const QString& outcome)
{
    m_tciPttLastOutcome = outcome;
    m_tciPttLastOutcomeAtMs = m_tciPttTelemetryClock.elapsed();
}

void TciServer::beginIcomUnkeySettle()
{
    if (!m_model || m_model->family() != QLatin1String("icom")) {
        return;
    }

    m_tciPttUnkeyReported = false;
    ++m_tciPttUnkeySettleCount;
    const quint64 generation = m_icomUnkeySettle.begin();
    notePttOutcome(QStringLiteral("icom-unkey-settling"));

    QPointer<TciServer> self(this);
    QTimer::singleShot(kIcomTciUnkeySettleMs, this, [self, generation]() {
        if (self) {
            self->finishIcomUnkeySettle(generation);
        }
    });
}

void TciServer::finishIcomUnkeySettle(quint64 generation)
{
    const IcomTciUnkeySettle::Expiry expiry =
        m_icomUnkeySettle.expire(generation);
    if (expiry == IcomTciUnkeySettle::Expiry::Stale) {
        return;
    }

    m_tciPttUnkeyReported = false;
    if (expiry == IcomTciUnkeySettle::Expiry::TimedOut) {
        ++m_tciPttUnkeySettleTimeoutCount;
        notePttOutcome(QStringLiteral("icom-unkey-not-confirmed"));
        qCWarning(lcCat)
            << "TCI Icom unkey settle expired without authoritative CI-V confirmation"
            << "generation" << generation;
        broadcastActualTxState(true);
        return;
    }

    notePttOutcome(QStringLiteral("radio-confirmed-unkeyed"));
    ++m_tciPttGeneration;
    clearTciPttClient();
    m_tciPttConfirmedOn = false;
    m_tciPttWantsAudio = false;
    drainDeferredRoutingAndPtt();
}

// ── Binary message handler (TX audio from TCI client) ───────────────────

void TciServer::onBinaryMessage(const QByteArray& data)
{
    TciClient* client = qobject_cast<TciClient*>(sender());
    if (!client || !client->live()) { return; }
    const quint64 id = client->id();
    m_io->post([io = m_io.get(), id, data] { io->receiveBinary(id, data); }, data.size());
}

// ── RX audio from DAX pipeline → TCI binary frames ─────────────────────

TciClient* TciServer::clientById(quint64 id) const
{
    for (const ClientState& client : m_clients) {
        if (client.socket && client.socket->id() == id) { return client.socket; }
    }
    return nullptr;
}

void TciServer::setAudioEngine(AudioEngine* audio)
{
    if (m_audio) {
        disconnect(m_io.get(), nullptr, m_audio, nullptr);
        disconnect(m_audio, nullptr, this, nullptr);
        QMetaObject::invokeMethod(m_audio, [previous = m_audio] { previous->setLineOutCaptureEnabled(false); }, Qt::AutoConnection);
    }
    m_audio = audio;
    m_lineOutCaptureWanted = false;
    if (audio) {
        // One diagnostics read then covers both layers (#4640).
        audio->setTciTxAudioCounters(m_io->txAudioCounters());
        connect(m_io.get(), &TciIoWorker::txPcmReady, audio,
                &AudioEngine::feedTciTxAudio, Qt::QueuedConnection);
        connect(audio, &QObject::destroyed, this, [this] {
            m_audio = nullptr;
            m_lineOutCaptureWanted = false;
            updateLineOutCapture();
        });
        connect(audio, &AudioEngine::lineOutPcmReady, this,
            [ingress = m_pcmIngress](const PcmFrame& frame, bool transmitting) {
                QMutexLocker lock(&ingress->mutex);
                TciIoWorker* io = ingress->worker;
                if (!io || !frame.current()) { return; }
                io->post([io, frame, transmitting] { io->receiveLineOutPcm(frame, transmitting); },
                         frame.samples().size() * sizeof(float));
            }, Qt::DirectConnection);
    }
    updateLineOutCapture();
}

void TciServer::setLineOutIncludeTx(bool enabled)
{
    if (m_lineOutIncludeTx == enabled) { return; }
    m_lineOutIncludeTx = enabled;
    writeRecordingSetting(QStringLiteral("lineOutIncludeTx"), enabled);
    m_io->post([io = m_io.get(), enabled] { io->setLineOutIncludeTx(enabled); });
    emit lineOutIncludeTxChanged(enabled);
}

void TciServer::setLineOutPcAudioOffConsent(bool enabled)
{
    if (m_lineOutPcAudioOffConsent == enabled) { return; }
    m_lineOutPcAudioOffConsent = enabled;
    writeRecordingSetting(QStringLiteral("lineOutPcAudioOffConsent"), enabled);
    if (m_model) { m_model->setLineOutPcAudioOffConsent(enabled); }
    updateLineOutCapture();
    emit lineOutPcAudioOffConsentChanged(enabled);
}

void TciServer::setHl2HardwareChangesAllowed(bool allowed)
{
    if (m_hl2HardwareChangesAllowed == allowed) { return; }
    m_hl2HardwareChangesAllowed = allowed;
    writeExtensionSetting(QString::fromLatin1(kAllowHl2HardwareChanges), allowed);
    qCInfo(lcCat) << "TCI: HL2 hardware changes from clients" << (allowed ? "allowed" : "refused");
    emit hl2HardwareChangesAllowedChanged(allowed);
}

void TciServer::syncLineOutClient(const ClientState& client)
{
    const TciLineOutConfig config{client.socket->lifetime, client.lineOutReceivers, client.lineOutGeneration};
    m_io->post([io = m_io.get(), config] { io->configureLineOut(config); });
    updateLineOutCapture();
}

void TciServer::updateLineOutCapture()
{
    bool wanted = false;
    for (const ClientState& client : m_clients) { wanted |= !client.lineOutReceivers.isEmpty(); }
    wanted = wanted && m_audio && isRunning() && m_model && m_model->isConnected();
    if (m_model) { m_model->setLineOutAudioRequested(wanted); }
    const bool pcAudio = AppSettings::instance().value("PcAudioEnabled", "True").toString() == "True";
    const bool captureWanted = wanted && (pcAudio || m_lineOutPcAudioOffConsent);
    if (!m_audio || captureWanted == m_lineOutCaptureWanted) { return; }
    m_lineOutCaptureWanted = captureWanted;
    QMetaObject::invokeMethod(m_audio, [audio = m_audio, captureWanted] {
        audio->setLineOutCaptureEnabled(captureWanted);
    }, Qt::AutoConnection);
}

void TciServer::syncClient(const ClientState& client)
{
    const TciStreamConfig config{client.socket->lifetime, client.audioEnabled,
        client.audioReceiver, client.audioSampleRate, client.audioChannels,
        client.audioFormat, client.rxGeneration};
    m_io->post([io = m_io.get(), config] { io->configureClient(config); });
    syncLineOutClient(client);
}

void TciServer::resetClientRx(ClientState& client)
{
    ++client.rxGeneration;
    syncClient(client);
}

TciRxBinding TciServer::sliceRxBinding(int sliceId) const
{
    const quint64 key = TciIoWorker::rxRouteKey(false,sliceId);
    const TciRxBinding binding = m_rxBindings.value(key);
    const QPointer<SliceModel> owner = m_rxBindingOwners.value(key);
    if (!m_model || !owner || m_model->slice(sliceId) != owner || !binding.current()) { return {}; }
    return binding;
}

int TciServer::daxAudioReceiverForSlice(const SliceModel* slice) const
{
    if (!slice || slice->daxChannel() < 1) {
        return -1;
    }
    const quint64 key = TciIoWorker::rxRouteKey(true, slice->daxChannel());
    const TciRxBinding binding = m_rxBindings.value(key);
    if (m_rxBindingOwners.value(key) != slice || !binding.current()) {
        return -1;
    }
    return binding.trx;
}

void TciServer::refreshRxBindings()
{
    QHash<quint64, TciRxBinding> next;
    QHash<quint64, QPointer<SliceModel>> owners;
    const auto bind = [&](bool dax, int id, SliceModel* slice, int gain) {
        if (!slice || !m_model || m_model->slice(slice->sliceId()) != slice) { return; }
        const int trx = m_trxMap.trxForSlice(m_model, slice);
        if (trx < 0) { return; }
        const quint64 key = TciIoWorker::rxRouteKey(dax, id);
        TciRxBinding binding = m_rxBindings.value(key);
        if (m_rxBindingOwners.value(key) != slice || binding.trx != trx || !binding.current()) {
            if (binding.alive) { binding.alive->store(false, std::memory_order_release); }
            binding = {key, slice->sliceId(), trx, gain, std::make_shared<std::atomic<bool>>(true)};
        }
        next.insert(key, binding);
        owners.insert(key, slice);
    };
    if (m_model) {
        for (SliceModel* slice : m_model->slices()) {
            bind(false, slice->sliceId(), slice, m_trxMap.trxForSlice(m_model, slice) + 1);
        }
        for (int channel = 1; channel <= 8; ++channel) {
            SliceModel* owner = nullptr;
            for (SliceModel* slice : m_model->slices()) {
                if (slice->daxChannel() == channel) { owner = slice; break; }
            }
            if (!owner) { owner = m_channelSlice.value(channel); }
            if (owner && m_model->slice(owner->sliceId()) == owner) {
                m_channelSlice[channel] = owner;
                m_channelTrx[channel] = m_trxMap.trxForSlice(m_model, owner);
                bind(true, channel, owner, channel);
            }
        }
    }
    for (const TciRxBinding& binding : m_rxBindings) {
        if (!next.contains(binding.key) && binding.alive) {
            binding.alive->store(false, std::memory_order_release);
        }
    }
    m_rxBindings = next;
    m_rxBindingOwners = owners;
    m_io->post([io = m_io.get(), next] { io->setRxBindings(next); });
    emit rxBindingsChanged();
}

void TciServer::retireAllRxRoutes()
{
    for (const TciRxBinding& binding : m_rxBindings) {
        if (binding.alive) { binding.alive->store(false, std::memory_order_release); }
    }
    const QList<quint64> keys = m_rxBindings.keys();
    m_io->post([io = m_io.get(), keys] {
        for (quint64 key : keys) { io->retireRxRoute(key); }
    });
    m_rxBindings.clear();
    m_rxBindingOwners.clear();
    m_channelSlice.clear();
    m_channelTrx.clear();
    refreshRxBindings();
}

void TciServer::retireSliceRx(int sliceId)
{
    for (const TciRxBinding& binding : m_rxBindings) {
        if (binding.sliceId == sliceId && binding.alive) {
            binding.alive->store(false, std::memory_order_release);
        }
    }
    for (auto it = m_channelSlice.begin(); it != m_channelSlice.end();) {
        if (!it.value() || it.value()->sliceId() == sliceId) {
            m_channelTrx.remove(it.key());
            it = m_channelSlice.erase(it);
        } else { ++it; }
    }
}

void TciServer::onSlicePcmReady(int sliceId, const PcmFrame& frame)
{
    const quint64 key = TciIoWorker::rxRouteKey(false, sliceId);
    m_io->post([io = m_io.get(), key, frame] { io->receivePcm(key, frame); },
               frame.samples().size() * sizeof(float));
}

std::function<void(int, const PcmFrame&)> TciServer::daxPcmSink() const
{
    return [ingress = m_pcmIngress](int channel, const PcmFrame& frame) {
        QMutexLocker lock(&ingress->mutex);
        TciIoWorker* io = ingress->worker;
        if (!io) { return; }
        const quint64 key = TciIoWorker::rxRouteKey(true, channel);
        io->post([io, key, frame] { io->receivePcm(key, frame); },
                 frame.samples().size() * sizeof(float));
    };
}

void TciServer::onDaxPcmReady(int channel, const PcmFrame& frame)
{
    const quint64 key = TciIoWorker::rxRouteKey(true, channel);
    m_io->post([io = m_io.get(), key, frame] { io->receivePcm(key, frame); },
               frame.samples().size() * sizeof(float));
}

QByteArray TciServer::buildAudioFrame(int receiver, int type,
                                      int sampleRate, int channels,
                                      const float* samples, int sampleCount)
{
    // sampleCount = number of frames (samples per channel)
    int totalFloats = sampleCount * channels;
    int payloadBytes = totalFloats * static_cast<int>(sizeof(float));

    QByteArray frame(sizeof(TciAudioHeader) + payloadBytes, Qt::Uninitialized);

    // Fill header — length = samples per channel (frames), per TCI v2.0 spec
    TciAudioHeader hdr{};
    hdr.receiver   = static_cast<quint32>(receiver);
    hdr.sampleRate = static_cast<quint32>(sampleRate);
    hdr.format     = 3;  // float32
    hdr.codec      = 0;
    hdr.crc        = 0;
    // length = total number of floats in the data field (not frames).
    // WSJT-X divides this by bytesPerFrame(2) to get stereo frame count.
    hdr.length     = static_cast<quint32>(sampleCount * channels);
    hdr.type       = static_cast<quint32>(type);
    hdr.channels   = static_cast<quint32>(channels);
    std::memset(hdr.reserved, 0, sizeof(hdr.reserved));

    std::memcpy(frame.data(), &hdr, sizeof(hdr));
    std::memcpy(frame.data() + sizeof(hdr), samples, payloadBytes);

    return frame;
}

// ── Wire slice signals for state change broadcasts ──────────────────────

void TciServer::broadcastSliceFrequencies(SliceModel* slice)
{
    if (!slice || !m_model || m_clients.isEmpty()) {
        return;
    }

    const long long vfoHz = TciProtocol::mhzToHz(slice->frequency());
    if (vfoHz <= 0) {
        return;
    }

    const int trx = m_trxMap.trxForSlice(m_model, slice);
    const long long ddsHz = TciProtocol::ddsCenterHz(m_model, slice);
    broadcast(QStringLiteral("vfo:%1,0,%2;").arg(trx).arg(vfoHz));
    broadcast(QStringLiteral("dds:%1,%2;").arg(trx).arg(ddsHz));

    if (slice->sliceId() == m_routingState.txSliceId()) {
        SliceModel* rxSlice = m_model->slice(m_routingState.rxSliceId());
        // A route cached from an earlier vfo:<trx>,1 without a split request
        // does not survive another client declaring its TX slice as their
        // receiver: that slice is now an independent receiver, not VFO B.
        if (rxSlice && (m_routingState.splitRequested() || !sliceClaimedAsReceiver(slice))) {
            const int rxTrx = m_trxMap.trxForSlice(m_model, rxSlice);
            broadcast(QStringLiteral("vfo:%1,1,%2;").arg(rxTrx).arg(vfoHz));
        }
    } else if (!mainSplitHeld() && slice == mainVfoB()) {
        broadcast(QStringLiteral("vfo:0,1,%1;").arg(vfoHz));
    }
}

bool TciServer::sliceClaimedAsReceiver(const SliceModel* slice) const
{
    if (!slice) {
        return false;
    }
    for (const ClientState& cs : m_clients) {
        if (cs.socket && cs.audioReceiver >= 0
            && sliceForTrxStrict(cs.audioReceiver) == slice) {
            return true;
        }
    }
    return false;
}

bool TciServer::releaseSplitRequestOf(const TciClient* client)
{
    if (!client || client != m_splitRequestClient) {
        return false;
    }
    m_splitRequestClient = nullptr;
    scheduleClientSplitSync();
    if (!m_routingState.splitRequested()) {
        return false;
    }
    // Only the request goes. TX and a VFO B slice TCI created stay until the
    // last client leaves (teardownTciRoute()); a client that reconnects
    // restates its split.
    m_routingState.setSplitRequested(false);
    return true;
}

bool TciServer::mainSplitHeld() const
{
    return m_routingState.splitRequested() && !splitRequestedForMain();
}

bool TciServer::splitRequestedForMain() const
{
    const SliceModel* main = sliceForTrx(0);
    return main && m_routingState.splitRequested()
        && m_routingState.splitRequesterRxSliceId() == main->sliceId();
}

SliceModel* TciServer::mainVfoB() const
{
    SliceModel* main = sliceForTrx(0);
    SliceModel* tx = m_model ? m_model->txSlice() : nullptr;
    if (!main || !tx || tx == main) {
        return nullptr;
    }
    const bool requested = splitRequestedForMain();
    if (requested && tx->sliceId() == m_routingState.txSliceId()) {
        return tx;
    }
    // A slice some client declared as its receiver is that client's, not VFO B.
    if (sliceClaimedAsReceiver(tx)) {
        return nullptr;
    }
    if (requested) {
        return tx;
    }
    if (m_guiSplitPairQuery) {
        return m_guiSplitPairQuery(main->sliceId(), tx->sliceId()) ? tx : nullptr;
    }
    const bool samePan = !main->panId().isEmpty() && main->panId() == tx->panId();
    return samePan && !(main->diversity() && main->isDiversityChild()) ? tx : nullptr;
}

bool TciServer::mainSplitActive() const
{
    return splitRequestedForMain() || mainVfoB();
}

void TciServer::scheduleClientSplitSync()
{
    if (m_clientSplitSyncQueued) { return; }
    m_clientSplitSyncQueued = true;
    QTimer::singleShot(0, this, [this] {
        m_clientSplitSyncQueued = false;
        syncClientSplit();
    });
}

void TciServer::syncClientSplit()
{
    if (!m_model) { return; }
    // A TX slice TCI created for a client's VFO B is a split even without
    // split_enable (WSJT-X sets VFO B with split off).
    if (!m_routingState.splitRequested() && !m_routingState.ownsRoute()) {
        m_model->clearClientSplit(this);
        return;
    }
    const int requester = m_routingState.splitRequested()
        ? m_routingState.splitRequesterRxSliceId() : -1;
    m_model->setClientSplit(this,
        m_model->slice(requester >= 0 ? requester : m_routingState.rxSliceId()),
        m_model->slice(m_routingState.txSliceId()));
}

void TciServer::publishMainSplit()
{
    if (!m_model) {
        return;
    }
    // The routing state holds one split request. While another receiver's is
    // in it, a request trx 0 made earlier may have been displaced, so say
    // nothing about trx 0 rather than announce a false its client did not ask for.
    if (mainSplitHeld()) {
        return;
    }
    const bool split = mainSplitActive();
    // Tracked with no clients too, so the init burst and this baseline agree.
    const int v = split ? 1 : 0;
    if (m_announcedSplit == v) {
        return;
    }
    m_announcedSplit = v;
    if (m_clients.isEmpty()) {
        return;
    }
    broadcast(QStringLiteral("split_enable:0,%1;").arg(split ? "true" : "false"));
    if (const SliceModel* tx = mainVfoB()) {
        const long long txHz = TciProtocol::mhzToHz(tx->frequency());
        if (txHz > 0) {
            broadcast(QStringLiteral("vfo:0,1,%1;").arg(txHz));
        }
    }
}

void TciServer::broadcastTxPermission(SliceModel* slice)
{
    if (!slice || m_clients.isEmpty()) {
        return;
    }
    const int trx = m_trxMap.trxForSlice(m_model, slice);
    broadcast(QStringLiteral("tx_enable:%1,%2;")
                  .arg(trx)
                  .arg(TciProtocol::transmitPermitted(m_model, slice) ? "true" : "false"));
}

void TciServer::broadcastTxPermissions()
{
    if (!m_model || m_clients.isEmpty()) {
        return;
    }
    for (SliceModel* slice : m_model->slices()) {
        broadcastTxPermission(slice);
    }
}

bool TciServer::noteRecordPlayAnnounced(const QString& line)
{
    if (!line.startsWith(QLatin1String("rx_record:"))
        && !line.startsWith(QLatin1String("rx_play:"))) {
        return false;
    }
    const QString key = line.section(QLatin1Char(','), 0, 0);
    const bool on = line.endsWith(QLatin1String("true;"));
    const auto last = m_announcedRecordPlay.constFind(key);
    if (last != m_announcedRecordPlay.constEnd() && *last == on) {
        return false;
    }
    // A SET is echoed under whatever TRX number the client sent. The relay only
    // uses numbers that have a slice, so keep no entry for any other.
    const int trx = key.section(QLatin1Char(':'), 1).toInt();
    if (m_trxMap.trxHasLiveSlice(m_model, trx)) {
        m_announcedRecordPlay.insert(key, on);
    }
    return true;
}

void TciServer::wireSlice(int trx, SliceModel* slice)
{
    if (!slice) return;

    // The argument is the slice's list position. Everything sent to clients
    // uses the m_trxMap number, which differs once an earlier slice is closed.
    Q_UNUSED(trx);

    wireSliceAntennas(slice);

    connect(slice, &SliceModel::frequencyChanged, this, [this, slice](double) {
        broadcastSliceFrequencies(slice);
    });

    connect(slice, &SliceModel::panIdChanged, this, [this, slice](const QString&) {
        broadcastSliceFrequencies(slice);
        broadcastTxPermission(slice);
        // Moving a slice between pans can start or end a same-pan split.
        QTimer::singleShot(kSplitSettleMs, this, [this] { publishMainSplit(); });
    });

    connect(slice, &SliceModel::modeChanged, this, [this, slice](const QString& mode) {
        if (m_clients.isEmpty()) return;
        const int trx = m_trxMap.trxForSlice(m_model,slice);
        broadcast(QStringLiteral("modulation:%1,%2;")
                      .arg(trx).arg(TciProtocol::smartsdrToTci(mode)));
        broadcastTxPermission(slice);
    });

    // The init burst covers late joiners. Keep the first report after an
    // operator edit even when the radio clamps it back to the same edges.
    struct FilterReport {
        int trx;
        int low;
        int high;
        quint64 epoch;
        bool operator==(const FilterReport&) const = default;
    };
    std::optional<FilterReport> initialFilter;
    if (m_clients.isEmpty()) {
        initialFilter = FilterReport{m_trxMap.trxForSlice(m_model, slice), slice->filterLow(),
                                     slice->filterHigh(), slice->userFilterEpoch()};
    }
    connect(slice, &SliceModel::filterChanged, this,
            [this, slice, last = initialFilter](int lo, int hi) mutable {
        const FilterReport current{m_trxMap.trxForSlice(m_model, slice), lo, hi, slice->userFilterEpoch()};
        // Only radio-owned filter presets (Icom FIL slots) repeat on mode
        // polls. Continuous filters such as Flex keep every confirmation.
        if (last == current && m_model
            && !m_model->radioFilterControl(slice->sliceId()).presets.isEmpty()) {
            return;
        }
        last = current;
        if (m_clients.isEmpty()) {
            return;
        }
        broadcast(QStringLiteral("rx_filter_band:%1,%2,%3;")
                      .arg(current.trx).arg(lo).arg(hi));
    });

    connect(slice, &SliceModel::txSliceChanged, this, [this, slice](bool tx) {
        const int trx = m_trxMap.trxForSlice(m_model,slice);
        // Keep the drive:/tune_drive: label cache truthful even with no
        // clients attached, so a later power change resolves the right trx
        // (#4161). Only a slice *gaining* TX updates it; the losing edge
        // leaves the cache pointing at the outgoing slice for the brief
        // band-change gap, which is the value drive should still use.
        if (tx) m_lastTxTrx = trx;
        scheduleClientSplitSync();
        // The TX passband line names the TX trx, so a move re-sends it to
        // enabled clients. Either edge can be the last one applied; the
        // posted, rate-limited send reads the TX trx when it runs.
        queueTxPassbandNotice();
        // Both edges of a TX move fire here, and a band change drops TX for
        // ~340 ms; publish once it has settled.
        QTimer::singleShot(kSplitSettleMs, this, [this] { publishMainSplit(); });
    });

    // Seed the TX-trx cache from current state — txSliceChanged only fires on
    // a change, so a slice that is already TX at wire time would never set it.
    if (slice->isTxSlice()) {
        m_lastTxTrx = m_trxMap.trxForSlice(m_model, slice);
    }

    connect(slice, &SliceModel::lockedChanged, this, [this, slice](bool locked) {
        if (m_clients.isEmpty()) return;
        const int trx = m_trxMap.trxForSlice(m_model,slice);
        broadcast(QStringLiteral("lock:%1,%2;")
                      .arg(trx).arg(locked ? "true" : "false"));
    });

    // Control surfaces follow GUI focus through the opt-in extension. Only
    // the gaining slice's edge is authoritative, and the sticky map converts
    // its identity to a TCI receiver number.
    connect(slice, &SliceModel::activeChanged, this, [this, slice](bool active) {
        if (!active) return;
        m_activeSlice = slice;
        publishActiveTrx();
    });

    // The radio can relabel a slice without focus moving (MultiFlex
    // reassignment, #2606). Re-announce so a controller showing "Slice A"
    // does not keep showing it after the radio calls it something else.
    connect(slice, &SliceModel::letterChanged, this, [this, slice](const QString&) {
        if (slice != m_activeSlice) return;
        publishActiveTrx();
    });

    // Seed from current state — the activeChanged edge above is not enough.
    // RadioModel decodes the radio's slice status (applying active=1, which
    // emits activeChanged) BEFORE it emits sliceAdded, and sliceAdded is what
    // triggers this wiring. So for every newly added slice the focus edge has
    // already fired by the time we connect, and nothing re-fires it: adding a
    // slice made it active in the GUI while TCI kept reporting the old one.
    if (slice->isActive()) {
        m_activeSlice = slice;
        publishActiveTrx();
    }

    // Per-slice audioGain → `rx_volume:trx,0,dB;` broadcast. Without this,
    // a GUI change to a slice's audio level was invisible to TCI clients;
    // remote controllers would drift out of sync. Part of issue #1764 fix.
    // Same spec form and dB scale as the cmdRxVolume echo.
    connect(slice, &SliceModel::audioGainChanged, this, [this, slice](float gain) {
        if (m_clients.isEmpty()) return;
        const int trx = m_trxMap.trxForSlice(m_model, slice);
        broadcast(QStringLiteral("rx_volume:%1,0,%2;")
                      .arg(trx).arg(TciProtocol::volumeDbFromPercent(qRound(gain))));
    });

    // Squelch level → `sql_level:trx,dB;`, since the sql_enable relay below
    // carries only the flag. De-duped in dB:
    // the radio re-sends squelch on every status refresh. Both squelch signals
    // feed it, since an external receive source reports on its own one, and
    // receiveSquelchLevel() reads whichever is active. Seeded like the flag
    // relays below: deferred past the band-change recreate settle (#2824),
    // QPointer-guarded, sharing the de-dup baseline.
    auto lastSqlDb = std::make_shared<int>(1);  // above 0 dB: nothing announced yet
    auto relaySqlLevel = [this, lastSqlDb](SliceModel* s) {
        const int db = TciProtocol::squelchLevelDb(m_model, s, s->receiveSquelchLevel());
        if (*lastSqlDb == db) {
            return;
        }
        *lastSqlDb = db;
        if (m_clients.isEmpty()) {
            return;
        }
        broadcast(QStringLiteral("sql_level:%1,%2;")
                      .arg(m_trxMap.trxForSlice(m_model, s)).arg(db));
    };
    connect(slice, &SliceModel::squelchChanged, this,
            [slice, relaySqlLevel](bool, int) { relaySqlLevel(slice); });
    connect(slice, &SliceModel::externalReceiveSquelchChanged, this,
            [slice, relaySqlLevel](bool, int) { relaySqlLevel(slice); });
    {
        QPointer<SliceModel> guard(slice);
        QTimer::singleShot(400, this, [this, guard, relaySqlLevel]() {
            if (!guard || m_clients.isEmpty()) {
                return;
            }
            relaySqlLevel(guard);
        });
    }

    // DSP / squelch / RIT / XIT *_enable flags → per-slice broadcasts (#4161),
    // so a change from the GUI or the radio reaches every client.
    // Each relay de-dups against a shared `last` baseline, because SliceModel
    // re-emits nb/nr/anf/squelch/rit/xit on every status refresh and
    // squelch/rit/xitChanged carry (flag, value); the value arg is dropped.
    // The seed is deferred ~400 ms past the Flex band-change recreate settle
    // (~250-340 ms), so only the settled value is announced (cf. #2824). It
    // no-ops with no clients (the init burst covers late joiners); QPointer guards
    // a slice destroyed before the timer fires.
    auto emitFlag = [this](SliceModel* s, const char* cmd, bool on) {
        if (m_clients.isEmpty()) {
            return;
        }
        const int trx = m_trxMap.trxForSlice(m_model, s);
        broadcast(QStringLiteral("%1:%2,%3;")
                      .arg(QLatin1String(cmd)).arg(trx)
                      .arg(on ? "true" : "false"));
    };

    auto wireFlag = [this, slice, emitFlag](auto signal, const char* cmd,
                                            std::function<bool()> read) {
        auto last = std::make_shared<int>(-1);  // -1 = nothing announced yet
        // Change handler. A 1-arg slot binds both bool and (bool,int) signals.
        connect(slice, signal, this, [slice, cmd, emitFlag, last](bool on) {
            const int v = on ? 1 : 0;
            if (*last == v) {
                return;
            }
            *last = v;
            emitFlag(slice, cmd, on);
        });
        // Deferred settled seed, sharing `last` so it can't double-announce.
        QPointer<SliceModel> guard(slice);
        QTimer::singleShot(400, this, [this, guard, cmd, emitFlag, last, read]() {
            if (!guard || m_clients.isEmpty()) {
                return;
            }
            const bool on = read();
            const int v = on ? 1 : 0;
            if (*last == v) {
                return;
            }
            *last = v;
            emitFlag(guard, cmd, on);
        });
    };

    wireFlag(&SliceModel::nbChanged,        "rx_nb_enable",  [slice]{ return slice->nbOn(); });
    wireFlag(&SliceModel::nrChanged,        "rx_nr_enable",  [slice]{ return slice->nrOn(); });
    wireFlag(&SliceModel::anfChanged,       "rx_anf_enable", [slice]{ return slice->anfOn(); });
    wireFlag(&SliceModel::apfChanged,       "rx_apf_enable", [slice]{ return slice->apfOn(); });
    wireFlag(&SliceModel::audioMuteChanged, "mute",          [slice]{ return slice->audioMute(); });

    // Known KiwiSDR quirk: with m_externalReceiveAudioReplacement set, the burst
    // and seed report receiveSquelchOn() while squelchChanged carries squelchOn(),
    // so one spurious sql_enable edge can appear on connect. Fixing it means
    // aligning all three sources, verifiable only with a KiwiSDR RX source.
    wireFlag(&SliceModel::squelchChanged, "sql_enable", [slice]{ return slice->receiveSquelchOn(); });
    wireFlag(&SliceModel::ritChanged,     "rit_enable", [slice]{ return slice->ritOn(); });
    wireFlag(&SliceModel::xitChanged,     "xit_enable", [slice]{ return slice->xitOn(); });

    // Quick record/playback: relayed on change only, with no settled seed, so
    // a new slice adds no lines. Playback also ends on its own. A change that
    // only confirms what a SET's echo already announced is not sent again.
    const int announcedTrx = m_trxMap.trxForSlice(m_model, slice);
    m_announcedRecordPlay.remove(QStringLiteral("rx_record:%1").arg(announcedTrx));
    m_announcedRecordPlay.remove(QStringLiteral("rx_play:%1").arg(announcedTrx));
    auto relayRecordPlay = [this, emitFlag](SliceModel* s, const char* cmd, bool on) {
        const QString line = QStringLiteral("%1:%2,%3;")
                                 .arg(QLatin1String(cmd))
                                 .arg(m_trxMap.trxForSlice(m_model, s))
                                 .arg(on ? "true" : "false");
        if (noteRecordPlayAnnounced(line)) {
            emitFlag(s, cmd, on);
        }
    };
    connect(slice, &SliceModel::recordOnChanged, this, [slice, relayRecordPlay](bool on) {
        relayRecordPlay(slice, "rx_record", on);
    });
    connect(slice, &SliceModel::playOnChanged, this, [slice, relayRecordPlay](bool on) {
        relayRecordPlay(slice, "rx_play", on);
    });

    // RIT/XIT offsets and AGC mode/gain from the GUI reached no client: the
    // offsets ride the same (on, hz) signals whose hz the flag relay drops,
    // and AGC was never relayed. Same shape as wireFlag: a change handler and
    // a deferred settled seed sharing one baseline, so a band-change recreate
    // that restores a value without a signal (#2824) is still announced once,
    // and status refreshes that re-emit an unchanged value are de-duped. AGC
    // is read the way the GET reads (an external receive source can replace
    // the slice's own).
    auto wireValue = [this, slice](auto signal, const char* cmd,
                                   std::function<QString()> read) {
        auto last = std::make_shared<QString>();  // nothing announced yet
        auto announce = [this, cmd, last, read](SliceModel* s) {
            const QString v = read();
            if (*last == v) {
                return;
            }
            *last = v;
            if (m_clients.isEmpty()) {
                return;
            }
            broadcast(QStringLiteral("%1:%2,%3;")
                          .arg(QLatin1String(cmd))
                          .arg(m_trxMap.trxForSlice(m_model, s))
                          .arg(v));
        };
        connect(slice, signal, this, [slice, announce] { announce(slice); });
        QPointer<SliceModel> guard(slice);
        QTimer::singleShot(400, this, [this, guard, announce] {
            if (!guard || m_clients.isEmpty()) {
                return;
            }
            announce(guard);
        });
        return announce;
    };
    wireValue(&SliceModel::ritChanged, "rit_offset",
              [slice] { return QString::number(slice->ritFreq()); });
    wireValue(&SliceModel::xitChanged, "xit_offset",
              [slice] { return QString::number(slice->xitFreq()); });
    wireValue(&SliceModel::agcModeChanged, "agc_mode",
              [slice] { return TciProtocol::tciAgcMode(slice->receiveAgcMode()); });
    const auto announceAgcGain = wireValue(&SliceModel::agcThresholdChanged, "agc_gain",
        [slice] { return QString::number(TciProtocol::agcGainDb(slice)); });
    connect(slice, &SliceModel::externalReceiveAgcThresholdChanged, this,
            [slice, announceAgcGain] { announceAgcGain(slice); });

    // Deferred state sync on (re)wire: a Flex band change recreates the slice, and
    // if the restored frequency equals the init value no frequencyChanged fires,
    // so vfo: would never be announced (#2824). Push ~400 ms later, after the
    // ~250-340 ms settle, so each band announces one correct vfo:. QPointer guards
    // rapid band changes (the new slice schedules its own push).
    QPointer<SliceModel> guard(slice);
    QTimer::singleShot(400, this, [this, guard]() {
        if (!guard || m_clients.isEmpty()) return;
        SliceModel* s = guard;
        broadcastSliceFrequencies(s);
    });
}

// ── Wire spot click notifications ───────────────────────────────────────

SliceModel* TciServer::sliceForPanId(const QString& panId) const
{
    if (!m_model || panId.isEmpty())
        return nullptr;

    for (auto* slice : m_model->slices()) {
        if (slice && slice->panId() == panId)
            return slice;
    }

    return nullptr;
}

void TciServer::broadcastSpotClicked(const QString& callsign, long long frequencyHz,
                                     int trx, int channel)
{
    if (m_clients.isEmpty())
        return;

    const QString call = callsign.trimmed();
    if (call.isEmpty() || frequencyHz <= 0)
        return;

    const int safeTrx = std::max(0, trx);
    const int safeChannel = std::max(0, channel);

    // TCI v2 clients may listen for the receiver-qualified form; older
    // Log4OM-style clients commonly use the original two-field message.
    broadcast(QStringLiteral("clicked_on_spot:%1,%2;")
                  .arg(call)
                  .arg(frequencyHz));
    broadcast(QStringLiteral("rx_clicked_on_spot:%1,%2,%3,%4;")
                  .arg(safeTrx)
                  .arg(safeChannel)
                  .arg(call)
                  .arg(frequencyHz));
}

void TciServer::notifySpotClicked(int spotIndex, SliceModel* slice)
{

    if (!m_model)
        return;

    const auto& spots = m_model->spotModel().spots();
    auto it = spots.find(spotIndex);
    if (it == spots.end())
        return;

    SliceModel* resolvedSlice = slice;
    if (!resolvedSlice) {
        // The MainWindow caller always passes a non-null slice; the only path
        // that reaches the fallback is wireSpotModel's sliceForPanId(panId)
        // lookup returning nullptr. In a multi-pan setup that mis-attributes
        // the rx_clicked_on_spot: trx field to slice index 0 — exactly the
        // kind of bug invisible in single-slice testing (#3152).
        const auto slices = m_model->slices();
        if (!slices.isEmpty()) {
            resolvedSlice = slices.first();
            qCWarning(lcCat) << "TciServer::notifySpotClicked falling back to "
                                "first slice; panId lookup failed for spot"
                             << spotIndex;
        }
    }

    const int trx = m_trxMap.trxForSlice(m_model, resolvedSlice);
    const long long hz = static_cast<long long>(std::round(it->rxFreqMhz * 1e6));
    broadcastSpotClicked(it->callsign, hz, trx, 0);
}

void TciServer::wireSpotModel()
{

    if (!m_model) return;
    connect(&m_model->spotModel(), &SpotModel::spotTriggered,
            this, [this](int index, const QString& panId) {
        notifySpotClicked(index, sliceForPanId(panId));
    });
}

void TciServer::sendInitBurst(TciClient* client)
{
    if (!client || !m_model) return;

    // Find protocol for this client to generate init burst
    TciProtocol* protocol = nullptr;
    for (auto& cs : m_clients) {
        if (cs.socket == client) { protocol = cs.protocol; break; }
    }
    if (!protocol) return;

    QStringList receiverMap;
    const auto slices = m_model->slices();
    for (auto* s : slices) {
        receiverMap << QStringLiteral("trx%1=slice%2/dax%3")
                           .arg(m_trxMap.trxForSlice(m_model,s))
                           .arg(s->sliceId())
                           .arg(s->daxChannel());
    }
    qCDebug(lcCat).noquote()
        << "TCI: receiver map"
        << (receiverMap.isEmpty() ? QStringLiteral("(none)") : receiverMap.join(QLatin1Char(' ')));

    // Preserve one command per WebSocket message, but admit the bounded init
    // snapshot as one worker job. Eight receivers times eight simultaneous
    // clients otherwise exceed the 256-job mailbox during their handshakes.
    const QString burst = protocol->generateInitBurst();
    const QStringList commands = burst.split(';', Qt::SkipEmptyParts);
    QStringList messages;
    qsizetype bytes = 0;
    for (const QString& cmd : commands) {
        // DIAG: log each init-burst command — the startup vfo:/dds: here is what
        // WSJT-X reconciles against on connect; a wrong/late one explains the
        // "TCI failed set rxfreq" some users hit right at WSJT-X startup.
        qCDebug(lcCat).noquote() << "TCI tx→init:" << (cmd + QLatin1Char(';'));
        const QString message = cmd + QLatin1Char(';');
        noteClientTextTx(client, message);
        messages.append(message);
        bytes += message.size() * sizeof(QChar);
    }
    if (client->inProcess) {
        // No worker entry to post to: its text sink, one message at a time.
        for (const QString& message : std::as_const(messages)) {
            client->sendTextMessage(message);
        }
        qCDebug(lcCat) << "TCI: sent init burst," << commands.size() << "commands";
        return;
    }
    TciIoWorker* io = m_io.get();
    const quint64 id = client->id();
    io->post([io, id, messages = std::move(messages)] {
        for (const QString& message : messages) {
            // sendText rechecks client lifetime and socket backlog each time.
            io->sendText(id, message);
        }
    }, bytes);
    qCDebug(lcCat) << "TCI: sent init burst," << commands.size() << "commands";
}

void TciServer::replyText(TciClient* ws, const QString& msg)
{
    if (ClientState* client = clientStateFor(ws)) { syncClient(*client); }
    if (!ws) return;
    // DIAG: per-command echoes (audio_*, vfo:, etc.) bypass the dispatch log
    // at the top of onTextMessage via their early `continue`; log them here so
    // every command's response is visible when chasing CAT timeouts (#tci-diag).
    qCDebug(lcCat).noquote() << "TCI tx→client:" << msg.trimmed();
    sendClientText(ws, msg);
}

void TciServer::broadcast(const QString& msg)
{
    // DIAG: every async broadcast (vfo:/trx:/modulation:/lock:/rx_smeter:…).
    // The vfo: echo here is exactly what WSJT-X's do_frequency() waits ≤2s on
    // before it throws "TCI failed set rxfreq" and drops the socket.
    qCDebug(lcCat).noquote() << "TCI tx→all:" << msg.trimmed();
    for (auto& cs : m_clients) {
        sendClientText(cs.socket, msg);
    }
    emit tciMessage(QStringLiteral("tx"), msg);
}

bool TciServer::registerExtensionGroup(TciExtensionSet::Group group)
{
    const QString token = group.token;
    if (!m_extensions.registerGroup(std::move(group))) {
        qCWarning(lcCat) << "TCI: extension group refused:" << token;
        return false;
    }
    announceExtensionSet();
    return true;
}

void TciServer::sendExtensionText(ClientState& client, const QString& msg)
{
    if (!client.extensionsEnabled || msg.isEmpty()) {
        return;
    }
    qCDebug(lcCat).noquote() << "TCI tx→ext:" << msg.trimmed();
    sendClientText(client.socket, msg);
}

void TciServer::broadcastExtension(const QString& msg)
{
    bool sent = false;
    for (ClientState& client : m_clients) {
        sent = sent || client.extensionsEnabled;
        sendExtensionText(client, msg);
    }
    if (sent) {
        emit tciMessage(QStringLiteral("tx"), msg);
    }
}

void TciServer::advertiseExtensions(ClientState& client, bool onlyIfChanged)
{
    const QString line = m_extensions.advertisement();
    if (onlyIfChanged && line == client.extensionsAdvertised) {
        return;
    }
    sendExtensionText(client, line);
    if (!client.extensionsEnabled) {
        return;
    }
    client.extensionsAdvertised = line;
    for (const QString& state : m_extensions.stateLines()) {
        sendExtensionText(client, state);
    }
}

bool TciServer::announceExtensionSet()
{
    const QString line = m_extensions.advertisement();
    bool anyEnabled = false;
    bool allBehind = true;
    for (ClientState& client : m_clients) {
        if (client.extensionsEnabled) {
            anyEnabled = true;
            allBehind = allBehind && client.extensionsAdvertised != line;
        }
        advertiseExtensions(client, true);
    }
    const bool resent = anyEnabled && allBehind;
    if (resent) {
        m_extensions.notifyResent();
    }
    return resent;
}

void TciServer::handleExtensionEnable(TciClient* ws, const QString& cmd)
{
    ClientState* client = clientStateFor(ws);
    const int colon = cmd.indexOf(QLatin1Char(':'));
    const std::optional<bool> enable = colon < 0 ? std::nullopt
        : TciExtensionSet::parseBool(cmd.mid(colon + 1).section(QLatin1Char(','), 0, 0));
    if (!client || !enable) {
        return;
    }
    client->extensionsEnabled = *enable;
    client->extensionsAdvertised.clear();
    qCInfo(lcCat) << "TCI: extension set" << (*enable ? "enabled" : "disabled");
    if (*enable) {
        advertiseExtensions(*client, false);
    }
}

void TciServer::handleExtensionCommand(TciClient* ws, const QString& cmd)
{
    const ClientState* client = clientStateFor(ws);
    const int colon = cmd.indexOf(QLatin1Char(':'));
    const QString name = (colon < 0 ? cmd : cmd.left(colon)).trimmed().toLower();
    const TciExtensionSet::Group* group = m_extensions.offeredGroupFor(name);
    if (!client || !client->extensionsEnabled || !group) {
        qCDebug(lcCat) << "TCI: extension command ignored:" << name.left(48);
        return;
    }
    QStringList args;
    if (colon >= 0) {
        args = cmd.mid(colon + 1).split(QLatin1Char(','), Qt::KeepEmptyParts);
        for (QString& arg : args) {
            arg = arg.trimmed();
        }
    }
    const QPointer<TciClient> socket(ws);
    // Copied first: a handler that registers a group reallocates the registry
    // and would destroy itself mid-call. `group` is not used after this.
    const auto handle = group->handle;
    m_extensionRequester = socket;
    const TciExtensionSet::Result result = handle(name, args);
    m_extensionRequester.clear();
    if (ClientState* current = socket ? clientStateFor(socket) : nullptr) {
        sendExtensionText(*current, result.reply);
    }
    if (!result.broadcast.isEmpty()) {
        broadcastExtension(result.broadcast);
    }
}

namespace {

QPair<int, bool> hl2FilterOf(const QVariantMap& hw)
{
    return {hw.value(QStringLiteral("filterBoard")).toInt(),
            hw.value(QStringLiteral("n2adrHpf")).toBool()};
}

} // namespace

// The setup page's check: the backend declares the `hl2` namespace. No family
// name is compared.
bool TciServer::hl2Offered() const
{
    return m_model && m_model->isConnected()
        && m_model->backendDeclaresExtension(QString::fromLatin1(TciHl2Extension::kToken));
}

// The HL2 hardware group (RFC #7181). Everything goes through
// invokeBackendExtension("hl2", ...) or the health snapshot, as the Radio
// Setup page and the bridge do; nothing here keys the radio.
void TciServer::registerHl2Group()
{
    TciExtensionSet::Group group;
    group.token = QString::fromLatin1(TciHl2Extension::kToken);
    group.commands = QStringList{QString::fromLatin1(TciHl2Extension::kFilterBoardCommand),
                                 QString::fromLatin1(TciHl2Extension::kIoBoardCommand)};
    group.offered = [this] { return hl2Offered(); };
    group.stateLines = [this] { return hl2StateLines(); };
    group.handle = [this](const QString& name, const QStringList& args) {
        return handleHl2(name, args);
    };
    if (m_model) {
        // The backend is replaced with the radio; follow it whenever the
        // capabilities are published again.
        connect(m_model, &RadioModel::capabilitiesChanged, this,
                [this](bool, const RadioCapabilities&) { bindHl2Backend(); });
    }
    bindHl2Backend();
    registerExtensionGroup(std::move(group));
}

void TciServer::bindHl2Backend()
{
    IRadioBackend* backend = m_model ? m_model->backend() : nullptr;
    if (backend == m_hl2Backend.data() && (backend == nullptr || !m_hl2Connections.isEmpty())) {
        return;
    }
    for (const QMetaObject::Connection& c : std::as_const(m_hl2Connections)) {
        disconnect(c);
    }
    m_hl2Connections.clear();
    // A read the old backend never answered is answered here, as unanswerable.
    const auto pending = std::exchange(m_hl2IoBoardPending, {});
    for (const QPointer<TciClient>& socket : pending) {
        if (ClientState* client = socket ? clientStateFor(socket) : nullptr) {
            sendExtensionText(*client, TciHl2Extension::ioBoardNoneLine());
        }
    }
    m_hl2Backend = backend;
    if (!backend) {
        return;
    }
    m_hl2Connections << connect(backend, &IRadioBackend::extensionResult,
                                this, &TciServer::onHl2ExtensionResult);
    m_hl2Connections << connect(backend, &IRadioBackend::extensionError,
                                this, &TciServer::onHl2ExtensionError);
    m_hl2Connections << connect(backend, &IRadioBackend::extensionStatus,
                                this, &TciServer::onHl2ExtensionStatus);
}

std::optional<QVariantMap> TciServer::hl2Hardware()
{
    IRadioBackend* backend = m_model ? m_model->backend() : nullptr;
    if (!backend || !hl2Offered()) {
        return std::nullopt;
    }
    // hw.get completes locally and answers synchronously, so the handler is
    // armed before the invoke and dies with `guard` (SupportBundle's pattern).
    const quint64 id = m_hl2NextRequestId++;
    std::optional<QVariantMap> hw;
    QObject guard;
    connect(backend, &IRadioBackend::extensionResult, &guard,
            [&hw, id](quint64 requestId, const QVariant& result) {
                if (requestId == id) {
                    hw = result.toMap();
                }
            });
    m_model->invokeBackendExtension(QString::fromLatin1(TciHl2Extension::kToken),
                                    QStringLiteral("hw.get"), id);
    return hw;
}

QString TciServer::hl2FilterBoardLine()
{
    const std::optional<QVariantMap> hw = hl2Hardware();
    return hw ? TciHl2Extension::filterBoardLine(*hw) : QString();
}

QStringList TciServer::hl2StateLines()
{
    QStringList lines;
    // What an enabled client was sent is the baseline a later hw status is
    // compared against, so a change that leaves the board alone sends nothing.
    if (const std::optional<QVariantMap> hw = hl2Hardware()) {
        if (const QString filter = TciHl2Extension::filterBoardLine(*hw); !filter.isEmpty()) {
            lines << filter;
            m_hl2LastFilter = hl2FilterOf(*hw);
        }
    }
    return lines;
}

TciExtensionSet::Result TciServer::handleHl2(const QString& name, const QStringList& args)
{
    TciExtensionSet::Result result;
    if (!hl2Offered()) {
        return result;
    }
    const QString ns = QString::fromLatin1(TciHl2Extension::kToken);
    if (name == QLatin1String(TciHl2Extension::kIoBoardCommand)) {
        if (!args.isEmpty() || !m_extensionRequester) {
            return result;
        }
        // An I2C round trip: answered to this client alone when the board
        // replies, or with `none` on any error, the backend's own included.
        bindHl2Backend();
        const quint64 id = m_hl2NextRequestId++;
        m_hl2IoBoardPending.insert(id, m_extensionRequester);
        m_model->invokeBackendExtension(ns, QStringLiteral("ioboard.status"), id);
        return result;
    }
    if (name != QLatin1String(TciHl2Extension::kFilterBoardCommand)) {
        return result;
    }
    const std::optional<TciHl2Extension::FilterBoardRequest> request
        = TciHl2Extension::parseFilterBoard(args);
    const std::optional<QVariantMap> hw = request ? hl2Hardware() : std::nullopt;
    if (!request || !hw) {
        return result;
    }
    const QString current = TciHl2Extension::filterBoardLine(*hw);
    if (!request->isSet) {
        result.reply = current;
        return result;
    }
    // Every set needs the operator's setting, a set that changes nothing too;
    // reads do not. Refused like the keyed refusal below.
    if (!m_hl2HardwareChangesAllowed) {
        m_hl2SetPending.reset();
        warnHl2SetRefused(hl2ChangesOffRefusal());
        result.reply = current;
        return result;
    }
    const int boardNow = hw->value(QStringLiteral("filterBoard")).toInt();
    const bool hpfNow = hw->value(QStringLiteral("n2adrHpf")).toBool();
    // The HPF is the setup page's checkbox, which is enabled only for a
    // transmit-only board; with another board a set leaves it as it is.
    const bool hpfApplies = request->board == TciHl2Extension::kBoardTxOnly;
    const bool hpfWanted = hpfApplies ? request->hpf : hpfNow;
    const bool adoptedAsAsked = hpfWanted == request->hpf;
    // A board that is only the gateware's suggestion is not stored yet; a set
    // naming it stores it, as the setup page's choice does.
    const bool suggested = hw->value(QStringLiteral("filterBoardSuggested")).toBool();
    // A set equal to what stands also replaces one still held in the window:
    // the newest request is the one that counts.
    if (request->board == boardNow && hpfWanted == hpfNow && !suggested) {
        m_hl2SetPending.reset();
        if (!adoptedAsAsked) {
            result.reply = current;  // the HPF was not applied: say what stands
        }
        return result;
    }
    if (const QString refusal = hl2SetRefusal(); !refusal.isEmpty()) {
        m_hl2SetPending.reset();  // the newest request is refused, so none applies
        warnHl2SetRefused(refusal);
        result.reply = current;
        return result;
    }
    // hw.set with only these keys, partial by design, saved as from the page.
    // Coalesced through the notice's window: the newest set inside it is the
    // one applied, so a toggling client causes one save per window, not one
    // per command.
    QVariantMap fields{{QStringLiteral("filterBoard"), request->board}};
    if (hpfApplies) {
        fields.insert(QStringLiteral("n2adrHpf"), request->hpf);
    }
    m_hl2SetPending = fields;
    m_hl2SetRequester = m_extensionRequester;
    if (!m_hl2SetRateTimer->isActive()) {
        flushHl2Set();
    }
    return result;
}

int TciServer::extensionTxTrx() const
{
    const int trx = m_trxMap.txSliceTrxOrNone(m_model);
    return trx < 0 ? m_lastTxTrx : trx;
}

bool TciServer::txPassbandOffered() const
{
    return m_model
        && TciTxPassbandExtension::offered(m_model->isConnected(),
                                           m_model->backendCapabilities());
}

QString TciServer::txPassbandStateLine() const
{
    const TransmitModel& tx = m_model->transmitModel();
    return TciTxPassbandExtension::stateLine(extensionTxTrx(), tx.txFilterLow(), tx.txFilterHigh());
}

// The TX passband group (RFC #7181). A set goes through
// TransmitModel::setTxFilter(), the desktop control's path and clamps.
void TciServer::registerTxPassbandGroup()
{
    TciExtensionSet::Group group;
    group.token = QString::fromLatin1(TciTxPassbandExtension::kToken);
    group.commands = QStringList{QString::fromLatin1(TciTxPassbandExtension::kCommand)};
    group.offered = [this] { return txPassbandOffered(); };
    group.stateLines = [this] { return QStringList{txPassbandStateLine()}; };
    group.handle = [this](const QString&, const QStringList& args) {
        return handleTxPassband(args);
    };
    registerExtensionGroup(std::move(group));
    // Posted, so a ClientEq drag step (low, then high) goes out as one pair,
    // then rate-limited like drive:.
    m_txPassbandNotice = std::make_unique<TciExtensionNotice>(
        this, kPowerRateLimitMs, [this] { return broadcastTxPassband(); });
    if (m_model) {
        connect(&m_model->transmitModel(), &TransmitModel::txFilterCutoffChanged,
                this, [this](int, int) { queueTxPassbandNotice(); });
    }
}

TciExtensionSet::Result TciServer::handleTxPassband(const QStringList& args)
{
    const std::optional<TciTxPassbandExtension::Request> request
        = TciTxPassbandExtension::parse(args);
    if (!request || request->trx != extensionTxTrx() || !txPassbandOffered()) {
        return {};
    }
    TciExtensionSet::Result result;
    if (!request->isSet) {
        result.reply = txPassbandStateLine();
        return result;
    }
    TransmitModel& tx = m_model->transmitModel();
    const auto wanted = TciTxPassbandExtension::normalise(
        request->lowHz, request->highHz, m_model->backendCapabilities());
    const int lowBefore = tx.txFilterLow();
    const int highBefore = tx.txFilterHigh();
    tx.setTxFilter(wanted.lowHz, wanted.highHz);
    // A change is notified to every enabled client. A clamp that changed
    // nothing still tells the requester what was applied.
    const bool changed = tx.txFilterLow() != lowBefore || tx.txFilterHigh() != highBefore;
    const bool clamped = tx.txFilterLow() != request->lowHz || tx.txFilterHigh() != request->highHz;
    if (!changed && clamped) {
        result.reply = txPassbandStateLine();
    }
    return result;
}

// Why a filter board set cannot be applied now, or empty. Read again when a
// held set is applied, since the radio may have keyed in between.
QString TciServer::hl2SetRefusal() const
{
    if (!m_hl2HardwareChangesAllowed) {
        return hl2ChangesOffRefusal();  // turned off while a set was held
    }
    // Refused while keyed: the J16 outputs switch the filter relays, and the
    // transmit byte would change under the carrier. The setup page has no
    // such refusal; this one is the TCI set's own (RFC #7181 appendix). The
    // HL2 transmit tail, which none of these sources sees, is refused by the
    // backend (refuseWhileTransmitting, flushHl2Set()).
    if (extensionKeyed()) {
        return QStringLiteral("TCI: the HL2 filter board cannot change while transmitting; "
                              "it stays as set.");
    }
    if (m_model->settingsScope().radioId().isEmpty()) {
        // The setup page dims these controls without a radio identity, since
        // the setting is stored against it.
        return QStringLiteral("TCI: the HL2 filter board cannot change before the radio "
                              "has an identity to store it against.");
    }
    return {};
}

// Warned and shown to the operator once per transmit state, repeats logged at
// debug, so a client repeating a refused set neither floods the log nor keeps
// the status bar from clearing. The latch clears on any key or unkey
// (onHl2TransmitStateChanged) and on a set that is applied.
void TciServer::warnHl2SetRefused(const QString& refusal)
{
    if (m_hl2RefusalWarned.contains(refusal)) {
        qCDebug(lcCat).noquote() << refusal;
        return;
    }
    qCWarning(lcCat).noquote() << refusal;
    m_hl2RefusalWarned.insert(refusal);
    emit m_model->configurationWarning(refusal);
}

void TciServer::onHl2TransmitStateChanged()
{
    m_hl2RefusalWarned.clear();
}

void TciServer::flushHl2Set()
{
    if (!m_hl2SetPending) {
        return;
    }
    const QVariantMap fields = *std::exchange(m_hl2SetPending, std::nullopt);
    const QPointer<TciClient> requester = std::exchange(m_hl2SetRequester, nullptr);
    IRadioBackend* backend = m_model ? m_model->backend() : nullptr;
    if (!backend || !hl2Offered()) {
        return;
    }
    // The sender is answered with what stands, as for a refusal on arrival.
    const auto answerRefused = [this, &requester](const QString& why) {
        warnHl2SetRefused(why);
        if (ClientState* client = requester ? clientStateFor(requester) : nullptr) {
            sendExtensionText(*client, hl2FilterBoardLine());
        }
    };
    if (const QString refusal = hl2SetRefusal(); !refusal.isEmpty()) {
        answerRefused(refusal);
        return;
    }
    // The backend refuses it during the transmit tail too, the rule its
    // transmit output change follows. hw.set answers synchronously.
    QVariantMap request = fields;
    request.insert(QStringLiteral("refuseWhileTransmitting"), true);
    const quint64 id = m_hl2NextRequestId++;
    bool refused = false;
    {
        QObject guard;
        connect(backend, &IRadioBackend::extensionError, &guard,
                [&refused, id](quint64 requestId, const QString&) {
                    if (requestId == id) {
                        refused = true;
                    }
                });
        m_model->invokeBackendExtension(QString::fromLatin1(TciHl2Extension::kToken),
                                        QStringLiteral("hw.set"), id, request);
    }
    if (refused) {
        answerRefused(QStringLiteral("TCI: the HL2 filter board cannot change while the "
                                     "radio is transmitting or its transmit tail is still "
                                     "on the air; it stays as set."));
        return;
    }
    m_hl2RefusalWarned.clear();
    m_hl2SetRateTimer->start();
    // The answer is the notice, to every enabled client, with what the
    // backend adopted.
    queueHl2FilterNotice();
}

void TciServer::onHl2ExtensionResult(quint64 requestId, const QVariant& result)
{
    const auto it = m_hl2IoBoardPending.constFind(requestId);
    if (it == m_hl2IoBoardPending.constEnd()) {
        return;
    }
    const QPointer<TciClient> socket = it.value();
    m_hl2IoBoardPending.erase(it);
    if (ClientState* client = socket ? clientStateFor(socket) : nullptr) {
        sendExtensionText(*client, TciHl2Extension::ioBoardLine(result.toMap()));
    }
}

void TciServer::onHl2ExtensionError(quint64 requestId, const QString& reason)
{
    const auto it = m_hl2IoBoardPending.constFind(requestId);
    if (it == m_hl2IoBoardPending.constEnd()) {
        return;
    }
    const QPointer<TciClient> socket = it.value();
    m_hl2IoBoardPending.erase(it);
    qCDebug(lcCat).noquote() << "TCI: IO board status:" << reason;
    if (ClientState* client = socket ? clientStateFor(socket) : nullptr) {
        sendExtensionText(*client, TciHl2Extension::ioBoardNoneLine());
    }
}

// After any hw.set, from the setup page too: a moved board or HPF is notified.
void TciServer::onHl2ExtensionStatus(const QString& ns, const QString& kind,
                                     const QVariantMap& fields)
{
    if (ns != QLatin1String(TciHl2Extension::kToken) || kind != QLatin1String("hw")) {
        return;
    }
    const QPair<int, bool> filter = hl2FilterOf(fields);
    const bool moved = !m_hl2LastFilter || *m_hl2LastFilter != filter;
    m_hl2LastFilter = filter;
    if (moved && m_hl2SetPending) {
        // The board moved elsewhere (the setup page) after a TCI set was held:
        // the operator's change is newer, so the held set is dropped. The
        // notice below tells the client what stands. A TCI set's own status
        // finds nothing held: flushHl2Set() took the set before its hw.set.
        m_hl2SetPending.reset();
        m_hl2SetRequester = nullptr;
    }
    if (moved) {
        queueHl2FilterNotice();
    }
}

void TciServer::queueHl2FilterNotice()
{
    m_hl2FilterNotice->queue();
}

bool TciServer::broadcastHl2FilterBoard()
{
    if (!anyExtensionClient() || !hl2Offered()) {
        return false;
    }
    const QString line = hl2FilterBoardLine();
    if (line.isEmpty()) {
        return false;
    }
    broadcastExtension(line);
    return true;
}

void TciServer::queueTxPassbandNotice()
{
    m_txPassbandNotice->queue();
}

bool TciServer::broadcastTxPassband()
{
    const bool anyEnabled = std::any_of(m_clients.cbegin(), m_clients.cend(),
        [](const ClientState& client) { return client.extensionsEnabled; });
    if (!anyEnabled || !txPassbandOffered()) {
        return false;
    }
    broadcastExtension(txPassbandStateLine());
    return true;
}

bool TciServer::anyExtensionClient() const
{
    return std::any_of(m_clients.cbegin(), m_clients.cend(),
        [](const ClientState& client) { return client.extensionsEnabled; });
}

PanadapterModel* TciServer::rxGainPanForTrx(int trx) const
{
    SliceModel* slice = m_model ? sliceForTrxStrict(trx) : nullptr;
    PanadapterModel* pan = slice ? m_model->panadapter(slice->panId()) : nullptr;
    return pan && TciRxGainExtension::panRange(*pan) ? pan : nullptr;
}

// Every live trx whose pan has a range, ascending.
QList<int> TciServer::rxGainTrxs() const
{
    QList<int> trxs;
    if (!m_model) {
        return trxs;
    }
    for (SliceModel* slice : m_model->slices()) {
        const int trx = slice ? m_trxMap.trxForSlice(m_model, slice) : -1;
        if (trx >= 0 && !trxs.contains(trx) && rxGainPanForTrx(trx)) {
            trxs.append(trx);
        }
    }
    std::sort(trxs.begin(), trxs.end());
    return trxs;
}

bool TciServer::rxGainOffered() const
{
    return m_model
        && TciRxGainExtension::gainOffered(m_model->isConnected(), m_model->backendCapabilities(),
                                           !rxGainTrxs().isEmpty());
}

bool TciServer::rxAutoGainOffered() const
{
    return m_model && m_model->autoRfGain() != nullptr;
}

bool TciServer::rxOverloadOffered() const
{
    return m_model
        && TciRxGainExtension::overloadOffered(m_model->isConnected(),
                                               m_model->backendCapabilities());
}

QStringList TciServer::rxGainStateLines() const
{
    QStringList lines;
    for (const int trx : rxGainTrxs()) {
        const PanadapterModel* pan = rxGainPanForTrx(trx);
        lines << TciRxGainExtension::rangeLine(trx, *TciRxGainExtension::panRange(*pan))
              << TciRxGainExtension::gainLine(trx, pan->rfGain());
    }
    return lines;
}

// ── Extension set: antennas (RFC #7181) ─────────────────────────────────────
// A set goes through SliceModel::setRxAntenna()/setTxAntenna(), the path the
// RX applet's antenna menus take, so the backend's own refusals still apply.

bool TciServer::antennaOffered(bool tx) const
{
    if (!m_model) {
        return false;
    }
    // Through the trx map, as the state lines and sets resolve a receiver.
    bool anyList = false;
    const int count = m_trxMap.trxCount(m_model);
    for (int trx = 0; trx < count && !anyList; ++trx) {
        anyList = !antennaWireList(tx, sliceForTrxStrict(trx)).isEmpty();
    }
    return tx ? TciAntennaExtension::txOffered(m_model->isConnected(),
                                               m_model->backendCapabilities().canTransmit,
                                               anyList)
              : TciAntennaExtension::rxOffered(m_model->isConnected(), anyList);
}

QStringList TciServer::antennaWireList(bool tx, const SliceModel* slice) const
{
    if (!slice) {
        return {};
    }
    return TciAntennaExtension::wireNames(tx ? slice->txAntennaList() : slice->rxAntennaList());
}

QString TciServer::antennaLine(AntennaLine kind, int trx) const
{
    const bool tx = kind == AntennaLine::TxList || kind == AntennaLine::TxSelection;
    const SliceModel* slice = sliceForTrxStrict(trx);
    const QStringList wire = antennaWireList(tx, slice);
    if (wire.isEmpty()) {
        return {};
    }
    switch (kind) {
    case AntennaLine::RxList:
        return TciAntennaExtension::listLine(TciAntennaExtension::kRxListCommand, trx, wire);
    case AntennaLine::TxList:
        return TciAntennaExtension::listLine(TciAntennaExtension::kTxListCommand, trx, wire);
    case AntennaLine::RxSelection:
    case AntennaLine::TxSelection: {
        const QString current = (tx ? slice->txAntenna() : slice->rxAntenna()).trimmed();
        if (!TciAntennaExtension::representable(current)) {
            return {};
        }
        return TciAntennaExtension::selectionLine(
            tx ? TciAntennaExtension::kTxCommand : TciAntennaExtension::kRxCommand, trx, current);
    }
    }
    return {};
}

QStringList TciServer::antennaStateLines(bool tx) const
{
    QStringList lines;
    if (!m_model) {
        return lines;
    }
    const int count = m_trxMap.trxCount(m_model);
    const AntennaLine list = tx ? AntennaLine::TxList : AntennaLine::RxList;
    const AntennaLine selection = tx ? AntennaLine::TxSelection : AntennaLine::RxSelection;
    for (int trx = 0; trx < count; ++trx) {
        for (const AntennaLine kind : {list, selection}) {
            const QString line = antennaLine(kind, trx);
            if (!line.isEmpty()) {
                lines << line;
            }
        }
    }
    return lines;
}

// RFC #7181's receive gain and overload groups. Sets go through RadioModel,
// the desktop control's path; the backend is never called from here.
void TciServer::registerRxGainGroups()
{
    using namespace TciRxGainExtension;
    m_rxGainNotice = std::make_unique<TciExtensionNotice>(
        this, kPowerRateLimitMs, [this] { return broadcastRxGain(); });
    m_rxAutoGainNotice = std::make_unique<TciExtensionNotice>(
        this, kPowerRateLimitMs, [this] { return broadcastRxAutoGain(); });
    m_rxOverloadNotice = std::make_unique<TciExtensionNotice>(
        this, kPowerRateLimitMs, [this] { return broadcastRxOverload(); });

    TciExtensionSet::Group gain;
    gain.token = QString::fromLatin1(kGainToken);
    gain.commands = QStringList{QString::fromLatin1(kRangeCommand), QString::fromLatin1(kGainCommand)};
    gain.offered = [this] { return rxGainOffered(); };
    gain.stateLines = [this] { return rxGainStateLines(); };
    gain.handle = [this](const QString& name, const QStringList& args) {
        return handleRxGain(name, args);
    };
    registerExtensionGroup(std::move(gain));

    TciExtensionSet::Group autoGain;
    autoGain.token = QString::fromLatin1(kAutoToken);
    autoGain.commands = QStringList{QString::fromLatin1(kAutoCommand)};
    autoGain.offered = [this] { return rxAutoGainOffered(); };
    autoGain.stateLines = [this] {
        return QStringList{autoLine(m_model->autoRfGain()->isArmed())};
    };
    autoGain.handle = [this](const QString&, const QStringList& args) {
        return handleRxAutoGain(args);
    };
    registerExtensionGroup(std::move(autoGain));

    TciExtensionSet::Group overload;
    overload.token = QString::fromLatin1(kOverloadToken);
    overload.commands = QStringList{QString::fromLatin1(kOverloadCommand)};
    overload.offered = [this] { return rxOverloadOffered(); };
    overload.stateLines = [this] { return QStringList{overloadLine(m_model->frontEndOverload())}; };
    overload.handle = [this](const QString&, const QStringList& args) {
        TciExtensionSet::Result result;
        if (args.isEmpty() && rxOverloadOffered()) {
            result.reply = overloadLine(m_model->frontEndOverload());
        }
        return result;
    };
    registerExtensionGroup(std::move(overload));

    if (!m_model) {
        return;
    }
    connect(m_model, &RadioModel::autoRfGainArmSettled, this,
            [this](bool) { m_rxAutoGainNotice->queue(); });
    connect(m_model, &RadioModel::frontEndOverloadChanged, this,
            [this](const FrontEndOverload&) { m_rxOverloadNotice->queue(); });
    // The rx_rf_gain gate moves with pans, slices and ranges, none of which
    // emits capabilitiesChanged: each of those edges re-evaluates it.
    connect(m_model, &RadioModel::panadapterAdded, this, &TciServer::wireRxGainPan);
    connect(m_model, &RadioModel::panadapterRemoved, this,
            [this](const QString&) { m_rxGainNotice->queue(); });
    connect(m_model, &RadioModel::sliceAdded, this, &TciServer::wireRxGainSlice);
    connect(m_model, &RadioModel::sliceRemoved, this,
            [this](int) { m_rxGainNotice->queue(); });
    for (PanadapterModel* pan : m_model->panadapters()) {
        wireRxGainPan(pan);
    }
    for (SliceModel* slice : m_model->slices()) {
        wireRxGainSlice(slice);
    }
}

void TciServer::wireRxGainPan(PanadapterModel* pan)
{
    if (!pan) {
        return;
    }
    const QString panId = pan->panId();
    connect(pan, &PanadapterModel::rfGainInfoChanged, this,
            [this, panId](int, int, int, const QString&) { queueRxGainNotice(panId, true); });
    connect(pan, &PanadapterModel::rfGainChanged, this,
            [this, panId](int) { queueRxGainNotice(panId, false); });
}

void TciServer::wireRxGainSlice(SliceModel* slice)
{
    if (!slice) {
        return;
    }
    const QPointer<SliceModel> guard(slice);
    connect(slice, &SliceModel::panIdChanged, this, [this, guard](const QString&) {
        if (guard) {
            queueRxGainTrxNotice(m_trxMap.trxForSlice(m_model, guard));
        }
    });
    queueRxGainTrxNotice(m_trxMap.trxForSlice(m_model, slice));
}

// Every trx on the pan: on a radio-wide front end (the HL2's one LNA) the
// backend moves every pan, so every trx gets its line.
void TciServer::queueRxGainNotice(const QString& panId, bool range)
{
    if (m_model) {
        for (SliceModel* slice : m_model->slices()) {
            const int trx = slice && slice->panId() == panId ? m_trxMap.trxForSlice(m_model, slice) : -1;
            if (trx >= 0) {
                if (range) {
                    m_rxGainRangeDue.insert(trx);
                }
                m_rxGainDue.insert(trx);
            }
        }
    }
    m_rxGainNotice->queue();
}

// A trx that appeared or moved to another pan: both its lines describe it anew.
void TciServer::queueRxGainTrxNotice(int trx)
{
    if (trx >= 0) {
        m_rxGainRangeDue.insert(trx);
        m_rxGainDue.insert(trx);
    }
    m_rxGainNotice->queue();
}

bool TciServer::broadcastRxGain()
{
    const QSet<int> rangeDue = std::exchange(m_rxGainRangeDue, {});
    const QSet<int> gainDue = std::exchange(m_rxGainDue, {});
    if (!anyExtensionClient() || announceExtensionSet() || !rxGainOffered()) {
        return false;
    }
    QList<int> due(gainDue.cbegin(), gainDue.cend());
    std::sort(due.begin(), due.end());
    bool sent = false;
    for (const int trx : due) {
        const PanadapterModel* pan = rxGainPanForTrx(trx);
        if (!pan) {
            continue;
        }
        if (rangeDue.contains(trx)) {
            broadcastExtension(
                TciRxGainExtension::rangeLine(trx, *TciRxGainExtension::panRange(*pan)));
        }
        broadcastExtension(TciRxGainExtension::gainLine(trx, pan->rfGain()));
        sent = true;
    }
    return sent;
}

bool TciServer::broadcastRxAutoGain()
{
    if (!anyExtensionClient() || !rxAutoGainOffered()) {
        return false;
    }
    broadcastExtension(TciRxGainExtension::autoLine(m_model->autoRfGain()->isArmed()));
    return true;
}

bool TciServer::broadcastRxOverload()
{
    if (!anyExtensionClient() || !rxOverloadOffered()) {
        return false;
    }
    broadcastExtension(TciRxGainExtension::overloadLine(m_model->frontEndOverload()));
    return true;
}

TciExtensionSet::Result TciServer::handleRxGain(const QString& name, const QStringList& args)
{
    using namespace TciRxGainExtension;
    TciExtensionSet::Result result;
    const bool rangeCommand = name == QLatin1String(kRangeCommand);
    std::optional<GainRequest> request;
    if (!rangeCommand) {
        request = parseGain(args);
    } else if (const std::optional<int> trx = parseTrx(args)) {
        request = GainRequest{*trx, false, 0};
    }
    PanadapterModel* pan = request && rxGainOffered() ? rxGainPanForTrx(request->trx) : nullptr;
    if (!pan) {
        return result;
    }
    const GainRange range = *panRange(*pan);
    if (rangeCommand) {
        result.reply = rangeLine(request->trx, range);
        return result;
    }
    if (!request->isSet) {
        result.reply = gainLine(request->trx, pan->rfGain());
        return result;
    }
    // The backend's echo (rfGainChanged) notifies every enabled client. A set
    // the range or step moved onto the current value is answered to the sender.
    // The write is skipped only where the backend says a repeat is a no-op.
    const int wanted = snap(request->db, range);
    const bool unchanged = wanted == pan->rfGain();
    if (!rfGainRepeatIsNoop(m_model->backendCapabilities(), *pan, wanted)) {
        m_model->setPanRfGainFor(pan->panId(), wanted);
    }
    if (unchanged && wanted != request->db) {
        result.reply = gainLine(request->trx, wanted);
    }
    return result;
}

TciExtensionSet::Result TciServer::handleRxAutoGain(const QStringList& args)
{
    TciExtensionSet::Result result;
    IAutoRfGainControl* control = m_model ? m_model->autoRfGain() : nullptr;
    if (!control) {
        return result;
    }
    if (args.isEmpty()) {
        result.reply = TciRxGainExtension::autoLine(control->isArmed());
        return result;
    }
    const std::optional<bool> wanted
        = args.size() == 1 ? TciExtensionSet::parseBool(args.first()) : std::nullopt;
    // autoRfGainArmSettled follows every outcome, a refusal included, and is
    // what notifies; asking for the state it is already in asks nothing.
    if (wanted && *wanted != control->isArmed()) {
        control->setArmed(*wanted);
    }
    return result;
}

bool TciServer::extensionKeyed() const
{
    const TransmitModel& tx = m_model->transmitModel();
    // Not transmitOwnershipPending(): a Flex keeps a finished over's ownership
    // until stop evidence that may never come, which refused every set after it.
    return !m_model->transmitIdleForSelection() || m_model->isRadioTransmitting()
        || tx.isTransmitting() || tx.isMox() || tx.isTuning() || m_tciPttClient;
}

void TciServer::registerAntennaGroups()
{
    // The same limiter as drive:, one notice for all four line kinds.
    m_antennaNotice = std::make_unique<TciExtensionNotice>(
        this, kPowerRateLimitMs, [this] { return broadcastAntennas(); });
    for (const bool tx : {false, true}) {
        TciExtensionSet::Group group;
        group.token = QString::fromLatin1(tx ? TciAntennaExtension::kTxToken
                                             : TciAntennaExtension::kRxToken);
        group.commands = tx
            ? QStringList{QString::fromLatin1(TciAntennaExtension::kTxListCommand),
                          QString::fromLatin1(TciAntennaExtension::kTxCommand)}
            : QStringList{QString::fromLatin1(TciAntennaExtension::kRxListCommand),
                          QString::fromLatin1(TciAntennaExtension::kRxCommand)};
        group.offered = [this, tx] { return antennaOffered(tx); };
        group.stateLines = [this, tx] { return antennaStateLines(tx); };
        group.handle = [this, tx](const QString& name, const QStringList& args) {
            return handleAntenna(tx, name, args);
        };
        registerExtensionGroup(std::move(group));
    }
    if (m_model) {
        // The lists are per slice and move without capabilitiesChanged, so a
        // slice leaving can take the last list, and the item, with it.
        connect(m_model, &RadioModel::sliceRemoved, this, [this](int) {
            announceExtensionSet();
        });
        // Unkey ends the keyed period: the next refused TX set warns again.
        const auto unkeyed = [this] { rearmKeyedRefusals(); };
        TransmitModel* txModel = &m_model->transmitModel();
        connect(txModel, &TransmitModel::transmittingChanged, this, unkeyed);
        connect(txModel, &TransmitModel::moxChanged, this, unkeyed);
        connect(txModel, &TransmitModel::tuneChanged, this, unkeyed);
        connect(m_model, &RadioModel::radioTransmittingChanged, this, unkeyed);
        // A key-up still being delivered ends with no edge above.
        connect(m_model, &RadioModel::daxTxOwnershipChanged, this, unkeyed);
    }
}

void TciServer::rearmKeyedRefusals()
{
    if (m_model && !extensionKeyed()) {
        m_txAntennaRefusalWarned = false;
        m_spanRefusalWarned = false;
    }
}

void TciServer::endTciPttRefusalRuns()
{
    for (ClientState& state : m_clients) {
        state.keyerRefusalLogged = false;
        state.cwTextRefusalNoticed = false;
    }
}

void TciServer::clearTciPttClient()
{
    m_tciPttClient.clear();
    endTciPttRefusalRuns();
    m_tciPttReleasing = false;
    // A TCI key can end after the last TransmitModel/radio edge has fired.
    rearmKeyedRefusals();
}

void TciServer::wireSliceAntennas(SliceModel* slice)
{
    connect(slice, &SliceModel::rxAntennaListChanged, this, [this, slice](const QStringList&) {
        antennaListMoved(AntennaLine::RxList, slice);
    });
    connect(slice, &SliceModel::txAntennaListChanged, this, [this, slice](const QStringList&) {
        antennaListMoved(AntennaLine::TxList, slice);
    });
    connect(slice, &SliceModel::rxAntennaChanged, this, [this, slice](const QString&) {
        queueAntennaNotice(AntennaLine::RxSelection, m_trxMap.trxForSlice(m_model, slice));
    });
    connect(slice, &SliceModel::txAntennaChanged, this, [this, slice](const QString&) {
        queueAntennaNotice(AntennaLine::TxSelection, m_trxMap.trxForSlice(m_model, slice));
    });
    // What a line names can move without the value changing: the slice that
    // will transmit, or the panadapter (whose antenna a Flex slice receives on).
    connect(slice, &SliceModel::txSliceChanged, this, [this, slice](bool tx) {
        if (tx) {
            queueAntennaNotice(AntennaLine::TxSelection, m_trxMap.trxForSlice(m_model, slice));
        }
    });
    connect(slice, &SliceModel::panIdChanged, this, [this, slice](const QString&) {
        const int trx = m_trxMap.trxForSlice(m_model, slice);
        queueAntennaNotice(AntennaLine::RxSelection, trx);
        queueAntennaNotice(AntennaLine::TxSelection, trx);
    });
    // A new receiver brings its own lists.
    antennaListMoved(AntennaLine::RxList, slice);
    antennaListMoved(AntennaLine::TxList, slice);
    const int trx = m_trxMap.trxForSlice(m_model, slice);
    queueAntennaNotice(AntennaLine::RxSelection, trx);
    queueAntennaNotice(AntennaLine::TxSelection, trx);
}

void TciServer::antennaListMoved(AntennaLine kind, SliceModel* slice)
{
    // A resend to every enabled client carried this line already; otherwise a
    // client that held the list has not heard it, so it is queued.
    if (announceExtensionSet()) {
        return;
    }
    queueAntennaNotice(kind, m_trxMap.trxForSlice(m_model, slice));
}

TciExtensionSet::Result TciServer::handleAntenna(bool tx, const QString& name,
                                                 const QStringList& args)
{
    const bool listCommand = name == QLatin1String(TciAntennaExtension::kRxListCommand)
        || name == QLatin1String(TciAntennaExtension::kTxListCommand);
    const std::optional<TciAntennaExtension::Request> request
        = TciAntennaExtension::parse(args, !listCommand);
    if (!request || !antennaOffered(tx)) {
        return {};
    }
    SliceModel* slice = sliceForTrxStrict(request->trx);
    const QStringList wire = antennaWireList(tx, slice);
    if (wire.isEmpty()) {
        return {};
    }
    const AntennaLine selection = tx ? AntennaLine::TxSelection : AntennaLine::RxSelection;
    TciExtensionSet::Result result;
    if (!request->isSet) {
        result.reply = antennaLine(listCommand ? (tx ? AntennaLine::TxList : AntennaLine::RxList)
                                               : selection,
                                   request->trx);
        return result;
    }
    const QString wanted = TciAntennaExtension::listedName(wire, request->name);
    const QString current = (tx ? slice->txAntenna() : slice->rxAntenna()).trimmed();
    if (wanted.isEmpty() || m_model->isSlotForeign(slice->sliceId())) {
        return {};
    }
    if (!tx) {
        // As the RX menus do before setRxAntenna(), and for the port in use
        // too: a KiwiSDR virtual antenna leaves rxAntenna() on the real port.
        emit rxAntennaSetByTci(slice->sliceId());
    }
    if (wanted == current) {
        // Nothing to change, nothing refused: the sender hears what is in use.
        result.reply = antennaLine(selection, request->trx);
        return result;
    }
    if (tx && extensionKeyed()) {
        // Refused here, before any backend sees it; the HL2 would refuse again
        // (Hl2Backend::requestTxRoute). The operator gets the reason once per
        // keyed period, the client the antenna still in use every time.
        if (!m_txAntennaRefusalWarned) {
            m_txAntennaRefusalWarned = true;
            const QString why = QStringLiteral("TCI: the transmit antenna cannot change while "
                                               "transmitting; it stays %1.").arg(current);
            qCWarning(lcCat).noquote() << why;
            emit m_model->configurationWarning(why);
        }
        result.reply = antennaLine(selection, request->trx);
        return result;
    }
    if (tx) {
        slice->setTxAntenna(wanted);
    } else {
        slice->setRxAntenna(wanted);
    }
    // The answer is the antenna in use once the backend has replied, which is
    // what the notice reads when it runs.
    queueAntennaNotice(selection, request->trx);
    return result;
}

void TciServer::queueAntennaNotice(AntennaLine kind, int trx)
{
    if (trx < 0) {
        return;
    }
    m_antennaPending[static_cast<int>(kind)].insert(trx);
    m_antennaNotice->queue();
}

bool TciServer::broadcastAntennas()
{
    std::array<QList<int>, kAntennaLineKinds> pending;
    bool any = false;
    for (int kind = 0; kind < kAntennaLineKinds; ++kind) {
        pending[kind] = m_antennaPending[kind].values();
        std::sort(pending[kind].begin(), pending[kind].end());
        m_antennaPending[kind].clear();
        any = any || !pending[kind].isEmpty();
    }
    if (!any || !anyExtensionClient()) {
        return false;
    }
    bool sent = false;
    for (int kind = 0; kind < kAntennaLineKinds; ++kind) {
        const auto line = static_cast<AntennaLine>(kind);
        const bool tx = line == AntennaLine::TxList || line == AntennaLine::TxSelection;
        if (!antennaOffered(tx)) {
            continue;
        }
        for (const int trx : pending[kind]) {
            const QString text = antennaLine(line, trx);
            if (!text.isEmpty()) {
                broadcastExtension(text);
                sent = true;
            }
        }
    }
    return sent;
}

bool TciServer::spanOffered() const
{
    return m_model
        && TciSpanExtension::offered(m_model->isConnected(), m_model->backendCapabilities());
}

std::optional<qint64> TciServer::spanForTrx(int trx, qint64* minHz, qint64* maxHz) const
{
    const SliceModel* slice = sliceForTrxStrict(trx);
    const PanadapterModel* pan = slice ? m_model->panadapter(slice->panId()) : nullptr;
    if (!pan || !pan->centerKnown() || !(pan->bandwidthMhz() > 0.0)) {
        return std::nullopt;
    }
    if (minHz) {
        *minHz = pan->bandwidthLimitsKnown() ? qRound64(pan->minBandwidthMhz() * 1.0e6) : 0;
    }
    if (maxHz) {
        *maxHz = pan->bandwidthLimitsKnown() ? qRound64(pan->maxBandwidthMhz() * 1.0e6) : 0;
    }
    return qRound64(pan->bandwidthMhz() * 1.0e6);
}

QHash<int, qint64> TciServer::currentSpans() const
{
    QHash<int, qint64> spans;
    const int count = m_trxMap.trxCount(m_model);
    for (int trx = 0; trx < count; ++trx) {
        if (const std::optional<qint64> hz = spanForTrx(trx)) {
            spans.insert(trx, *hz);
        }
    }
    return spans;
}

// The rates a set can reach now: the declared ones, inside every reported
// pan limit (an HL2 lowers its widest as receivers open, and in low-bandwidth
// mode).
QString TciServer::spanRatesLine() const
{
    const TciSpanExtension::Model model
        = TciSpanExtension::model(m_model->backendCapabilities());
    qint64 minHz = 0;
    qint64 maxHz = 0;
    for (const PanadapterModel* pan : m_model->panadapters()) {
        if (!pan || !pan->bandwidthLimitsKnown()) {
            continue;
        }
        const qint64 low = qRound64(pan->minBandwidthMhz() * 1.0e6);
        const qint64 high = qRound64(pan->maxBandwidthMhz() * 1.0e6);
        minHz = std::max(minHz, low);
        maxHz = maxHz == 0 ? high : std::min(maxHz, high);
    }
    return TciSpanExtension::ratesLine(
        model, TciSpanExtension::reachableRates(model, minHz, maxHz));
}

QStringList TciServer::spanStateLines() const
{
    QStringList lines{spanRatesLine()};
    const QHash<int, qint64> spans = currentSpans();
    QList<int> trxs = spans.keys();
    std::sort(trxs.begin(), trxs.end());
    for (const int trx : std::as_const(trxs)) {
        lines << TciSpanExtension::spanLine(trx, spans.value(trx));
    }
    return lines;
}

// The span group (RFC #7181). A set goes through RadioModel::requestPanBandwidth(),
// the path of the desktop's span controls; the radio's report is the answer.
void TciServer::registerSpanGroup()
{
    TciExtensionSet::Group group;
    group.token = QString::fromLatin1(TciSpanExtension::kToken);
    group.commands = QStringList{QString::fromLatin1(TciSpanExtension::kRatesCommand),
                                 QString::fromLatin1(TciSpanExtension::kSpanCommand)};
    group.offered = [this] { return spanOffered(); };
    group.stateLines = [this] { return spanStateLines(); };
    group.handle = [this](const QString& name, const QStringList& args) {
        return handleSpan(name, args);
    };
    // Every enabled client has just been sent the state lines: take them as
    // sent, so the notice repeats none of them.
    group.resent = [this] {
        if (spanOffered()) {
            m_spanAnnounced = currentSpans();
            m_spanRatesAnnounced = spanRatesLine();
        } else {
            m_spanAnnounced.clear();
            m_spanRatesAnnounced.clear();
        }
    };
    registerExtensionGroup(std::move(group));
    if (!m_model) {
        return;
    }
    // Re-sent when the span moves and also when what a line describes moves: a
    // receiver appears, goes or changes pan, or the capability changes.
    connect(m_model, &RadioModel::capabilitiesChanged, this,
            [this](bool, const RadioCapabilities&) { queueSpanNotice(); });
    connect(m_model, &RadioModel::sliceAdded, this, [this](SliceModel* slice) {
        wireSpanSlice(slice);
        queueSpanNotice();
    });
    connect(m_model, &RadioModel::sliceRemoved, this, [this](int) { queueSpanNotice(); });
    connect(m_model, &RadioModel::slotOccupancyChanged, this, [this](int) { queueSpanNotice(); });
    connect(m_model, &RadioModel::panadapterAdded, this, [this](PanadapterModel* pan) {
        wireSpanPan(pan);
        queueSpanNotice();
    });
    connect(m_model, &RadioModel::panadapterRemoved, this,
            [this](const QString&) { queueSpanNotice(); });
    for (SliceModel* slice : m_model->slices()) {
        wireSpanSlice(slice);
    }
    for (PanadapterModel* pan : m_model->panadapters()) {
        wireSpanPan(pan);
    }
}

void TciServer::wireSpanSlice(SliceModel* slice)
{
    if (slice) {
        connect(slice, &SliceModel::panIdChanged, this, [this](const QString&) { queueSpanNotice(); });
    }
}

void TciServer::wireSpanPan(PanadapterModel* pan)
{
    if (!pan) {
        return;
    }
    // Every report, changed or not: a radio that kept its span (a snap to the
    // current rate, an HL2 link-budget refusal) re-asserts it here, and that
    // is the answer a dispatched set is waiting for. A report that only moved
    // the centre (a tune during the rebuild) is not; a re-assert keeps it.
    const QPointer<PanadapterModel> reporter(pan);
    connect(pan, &PanadapterModel::infoChanged, this,
            [this, reporter](double centerMhz, double bandwidthMhz) {
        if (reporter) {
            const QString panId = reporter->panId();
            const qint64 spanHz = qRound64(bandwidthMhz * 1.0e6);
            for (SpanAnswer& owed : m_spanAnswerOwed) {
                if (owed.panId != panId || owed.reported) {
                    continue;
                }
                if (spanHz != owed.spanHz || centerMhz == owed.centerMhz) {
                    owed.reported = true;
                } else {
                    owed.centerMhz = centerMhz;
                }
            }
        }
        queueSpanNotice();
    });
    connect(pan, &PanadapterModel::bandwidthLimitsChanged, this,
            [this](double, double) { queueSpanNotice(); });
}

TciExtensionSet::Result TciServer::handleSpan(const QString& name, const QStringList& args)
{
    TciExtensionSet::Result result;
    if (!spanOffered()) {
        return result;
    }
    if (name == QLatin1String(TciSpanExtension::kRatesCommand)) {
        if (args.isEmpty()) {
            result.reply = spanRatesLine();
        }
        return result;
    }
    const std::optional<TciSpanExtension::Request> request = TciSpanExtension::parseSpan(args);
    qint64 minHz = 0;
    qint64 maxHz = 0;
    const std::optional<qint64> current
        = request ? spanForTrx(request->trx, &minHz, &maxHz) : std::nullopt;
    if (!current) {
        return result;
    }
    const QString currentLine = TciSpanExtension::spanLine(request->trx, *current);
    if (!request->isSet) {
        result.reply = currentLine;
        return result;
    }
    const TciSpanExtension::Model model
        = TciSpanExtension::model(m_model->backendCapabilities());
    const qint64 target = TciSpanExtension::snap(request->hz, model, minHz, maxHz);
    if (target == *current) {
        // A snap or clamp that kept the span is answered to the sender; an
        // exact set of the span in force is not.
        if (request->hz != *current) {
            result.reply = currentLine;
        }
        return result;
    }
    if (model.followsRate && extensionKeyed()) {
        // On a radio whose span is its sample rate, a change rebuilds the
        // receive chains; not while keyed. The operator gets the reason once
        // per keyed period, the client the span in force every time.
        if (!m_spanRefusalWarned) {
            m_spanRefusalWarned = true;
            const QString why = QStringLiteral("TCI: the span cannot change while "
                                               "transmitting; it stays %1 Hz.").arg(*current);
            qCWarning(lcCat).noquote() << why;
            emit m_model->configurationWarning(why);
        }
        result.reply = currentLine;
        return result;
    }
    // Known limit: the desktop leaves the radio's pan alone while its pane
    // shows a KiwiSDR (MainWindow::applyPanRangeRequest); TciServer cannot
    // see that, so a set here still re-spans the radio's pan.
    const QString panId = sliceForTrxStrict(request->trx)->panId();
    m_spanAnswerOwed.insert(request->trx,
        SpanAnswer{panId, *current, m_model->panadapter(panId)->centerMhz(), false,
                   QDeadlineTimer(kSpanAnswerTimeoutMs)});
    armSpanAnswerTimer();
    m_model->requestPanBandwidth(panId, static_cast<double>(target) / 1.0e6);
    return result;
}

void TciServer::queueSpanNotice()
{
    m_spanNotice->queue();
}

// Fires at the nearest deadline among the owed answers; none owed, stopped.
void TciServer::armSpanAnswerTimer()
{
    qint64 nearestMs = -1;
    for (const SpanAnswer& owed : std::as_const(m_spanAnswerOwed)) {
        const qint64 remainingMs = owed.deadline.remainingTime();
        nearestMs = nearestMs < 0 ? remainingMs : std::min(nearestMs, remainingMs);
    }
    if (nearestMs < 0) {
        m_spanAnswerTimer->stop();
    } else {
        m_spanAnswerTimer->start(static_cast<int>(std::max<qint64>(nearestMs, 1)));
    }
}

// What moved since the last notice, and the answer to a dispatched set once
// its pan has reported (or its kSpanAnswerTimeoutMs passed), even if the radio
// kept the span. The record is kept with no client enabled too, so a later
// change is never measured against a value from before someone enabled.
bool TciServer::broadcastSpan()
{
    if (!spanOffered()) {
        m_spanAnnounced.clear();
        m_spanRatesAnnounced.clear();
        m_spanAnswerOwed.clear();
        m_spanAnswerTimer->stop();
        return false;
    }
    const QString rates = spanRatesLine();
    const QHash<int, qint64> spans = currentSpans();
    QStringList lines;
    if (rates != m_spanRatesAnnounced) {
        lines << rates;
    }
    QList<int> trxs = spans.keys();
    std::sort(trxs.begin(), trxs.end());
    for (const int trx : std::as_const(trxs)) {
        const qint64 hz = spans.value(trx);
        const auto owed = m_spanAnswerOwed.constFind(trx);
        const bool answered = owed != m_spanAnswerOwed.cend()
            && (owed->reported || owed->deadline.hasExpired());
        if (answered || m_spanAnnounced.value(trx, -1) != hz) {
            lines << TciSpanExtension::spanLine(trx, hz);
            m_spanAnswerOwed.remove(trx);
        }
    }
    // A trx that has gone has nothing to answer.
    for (auto it = m_spanAnswerOwed.begin(); it != m_spanAnswerOwed.end();) {
        it = it->deadline.hasExpired() ? m_spanAnswerOwed.erase(it) : std::next(it);
    }
    m_spanRatesAnnounced = rates;
    m_spanAnnounced = spans;
    armSpanAnswerTimer();
    if (lines.isEmpty() || !anyExtensionClient()) {
        return false;
    }
    for (const QString& line : std::as_const(lines)) {
        broadcastExtension(line);
    }
    return true;
}

// ── Extension set: transmit ceiling ─────────────────────────────────────────
// Read only: TransmitModel::maxPowerLevel(), the value MQTT publishes as
// max_power_level, named for the TX trx the way tx_filter_band names it.
void TciServer::registerTxPowerMaxGroup()
{
    m_txPowerMaxNotice = std::make_unique<TciExtensionNotice>(
        this, kPowerRateLimitMs, [this] { return broadcastTxPowerMax(); });
    TciExtensionSet::Group group;
    group.token = QString::fromLatin1(TciTxPowerExtension::kToken);
    group.commands = QStringList{QString::fromLatin1(TciTxPowerExtension::kCommand)};
    group.offered = [this] { return txPowerMaxOffered(); };
    group.stateLines = [this] {
        const QString line = txPowerMaxLine(currentTxPowerMax());
        return line.isEmpty() ? QStringList{} : QStringList{line};
    };
    group.handle = [this](const QString&, const QStringList& args) {
        return handleTxPowerMax(args);
    };
    group.resent = [this] { m_txPowerMaxAnnounced = currentTxPowerMax(); };
    registerExtensionGroup(std::move(group));
    if (!m_model) {
        return;
    }
    m_txPowerMaxAnnounced = currentTxPowerMax();
    connect(m_model, &RadioModel::capabilitiesChanged, this,
            [this](bool, const RadioCapabilities&) { m_txPowerMaxNotice->queue(); });
    // The value, and its latch: a first report equal to the default moves only
    // the latch, and that edge is powerProvenanceChanged.
    const TransmitModel* tx = &m_model->transmitModel();
    connect(tx, &TransmitModel::maxPowerLevelChanged, this,
            [this](int) { m_txPowerMaxNotice->queue(); });
    connect(tx, &TransmitModel::powerProvenanceChanged, this,
            [this] { m_txPowerMaxNotice->queue(); });
    // The line names the TX trx. A reconnect's reclaim binds slices on the
    // occupancy edge alone, without sliceAdded.
    connect(m_model, &RadioModel::sliceAdded, this, [this](SliceModel* slice) {
        wireTxPowerMaxSlice(slice);
        m_txPowerMaxNotice->queue();
    });
    connect(m_model, &RadioModel::sliceRemoved, this,
            [this](int) { m_txPowerMaxNotice->queue(); });
    connect(m_model, &RadioModel::slotOccupancyChanged, this,
            [this](int) { m_txPowerMaxNotice->queue(); });
    for (SliceModel* slice : m_model->slices()) {
        wireTxPowerMaxSlice(slice);
    }
}

void TciServer::wireTxPowerMaxSlice(SliceModel* slice)
{
    if (!slice) {
        return;
    }
    // A band change drops TX for ~340 ms; look once it has settled.
    connect(slice, &SliceModel::txSliceChanged, this, [this](bool) {
        QTimer::singleShot(kSplitSettleMs, this, [this] { m_txPowerMaxNotice->queue(); });
    });
}

TciServer::TxPowerMax TciServer::currentTxPowerMax() const
{
    TxPowerMax state;
    if (!m_model) {
        return state;
    }
    // canTransmit is read live: another group's handler on the same capability
    // edge can announce the set before this group's handler has run.
    const TransmitModel& tx = m_model->transmitModel();
    if (TciTxPowerExtension::offered(m_model->isConnected(),
                                     m_model->backendCapabilities().canTransmit,
                                     tx.haveMaxPowerLevel(), tx.maxPowerLevel())) {
        state.trx = extensionTxTrx();
        state.watts = tx.maxPowerLevel();
    }
    return state;
}

bool TciServer::txPowerMaxOffered() const
{
    return currentTxPowerMax().trx >= 0;
}

QString TciServer::txPowerMaxLine(const TxPowerMax& state) const
{
    return state.trx < 0 ? QString() : TciTxPowerExtension::line(state.trx, state.watts);
}

TciExtensionSet::Result TciServer::handleTxPowerMax(const QStringList& args)
{
    TciExtensionSet::Result result;
    const std::optional<int> trx = TciTxPowerExtension::parseRead(args);
    const TxPowerMax current = currentTxPowerMax();
    if (trx && current.trx >= 0 && (*trx < 0 || *trx == current.trx)) {
        result.reply = txPowerMaxLine(current);
    }
    return result;
}

// A gate edge (connection, canTransmit, the latch) re-announces the set, which
// carries the state or its absence; otherwise one line when value or trx moved.
bool TciServer::broadcastTxPowerMax()
{
    const TxPowerMax current = currentTxPowerMax();
    if (!anyExtensionClient()) {
        m_txPowerMaxAnnounced = current;
        return false;
    }
    if (announceExtensionSet() || current == m_txPowerMaxAnnounced) {
        return false;
    }
    m_txPowerMaxAnnounced = current;
    if (current.trx < 0) {
        return false;
    }
    broadcastExtension(txPowerMaxLine(current));
    return true;
}

void TciServer::broadcastBinary(const QByteArray& data)
{
    for (auto& cs : m_clients) {
        if (cs.audioEnabled)
            cs.socket->sendBinaryMessage(data);
    }
}

void TciServer::prepareTxAudio()
{
    if (m_txAudioPrepared) {
        return;
    }
    m_txAudioPrepared = true;

    // TCI always uses the radio-native DAX TX route (dax=1, int16 mono).
    // The legacy DaxTxLowLatency AppSettings key is retired. Leaving TCI's
    // route here unconditional guarantees every WSJT-X / digital-mode client
    // keeps the path that works on firmware v4.1.5.
    m_txUseRadioRoute = true;
    // TCI has its own TX gain (decoupled from DaxTxGain) so users who split
    // DAX and TCI routing get independent slider control.  On first read,
    // copy DaxTxGain into TciTxGain so upgrading users see no behavior
    // change — later the DAX/TCI applet split supplies separate UI.
    auto& txGainSettings = AppSettings::instance();
    if (!txGainSettings.contains("TciTxGain")) {
        const QString legacy = txGainSettings.value("DaxTxGain", "0.5").toString();
        txGainSettings.setValue("TciTxGain", legacy);
        txGainSettings.save();
    }
    m_txGain = std::clamp(
        txGainSettings.value("TciTxGain", "0.5").toString().toFloat(),
        0.0f, 1.0f);
    {
        bool ok = false;
        int rawMode = txGainSettings.value("TciTxOverflowMode", "0").toString().toInt(&ok);
        if (!ok || rawMode < 0 || rawMode > 2) rawMode = 0;
        m_overflowMode = static_cast<OverflowMode>(rawMode);
    }
    m_io->post([io = m_io.get(), gain = m_txGain, mode = overflowMode()] {
        io->setTxGain(gain, mode);
    });
    // TCI always routes through the radio-native DAX stream (int16 mono,
    // PCC 0x0123) — matches the dax=1 command sent below.
    if (m_audio) {
        m_audio->setDaxTxUseRadioRoute(m_txUseRadioRoute);
        // The mode is the engine's, shared with the TX slice's digital mode
        // and the DAX bridge: note what it was, to hand it back (#7737).
        m_daxTxModeBeforeTxAudio = m_audio->isDaxTxMode();
        m_audio->setDaxTxMode(true);
        m_daxTxModeWritesAtPrepare = m_audio->daxTxModeWrites();
    }

    // Create the TX resampler with the 48 kHz default (WSJT-X). onBinaryMessage
    // re-derives the source rate from each frame's hdr.sampleRate and rebuilds
    // this if a client transmits at a non-48k negotiated rate (#3306).

    // The DAX TX stream is how a Flex radio is told to modulate from the
    // network instead of its mic jack. A host-modulating backend (HL2) has no
    // such stream and no such command set: its modulator is AudioEngine's, so
    // arranging a radio-side route here would send Flex text at a radio that
    // does not speak it. AudioEngine::feedTciTxAudio routes to the local
    // modulator on that backend and never reaches the VITA-49 packetizers.
    if (m_model && !hostModulatingBackend()) {
        // Always dax=1 for TCI TX. The DaxTxLowLatency flag only controls
        // VITA-49 packet format (PCC 0x03E3 vs 0x0123 in feedTciTxAudio);
        // both formats require dax=1 so the radio routes the dax_tx stream
        // to the modulator. Sending dax=0 keeps the radio on the physical
        // mic and silently discards every dax_tx packet. — fw v1.4.0.0
        m_model->ensureDaxTxStream(DaxTxRequestReason::TciTxAudio);
        // The flag is the radio's TX audio source for every later
        // transmission, not just this one: left on, the next mic
        // transmission keys with no modulation, and on Windows nothing else
        // ever clears it. Hold it through RadioModel so stopTxChrono() hands
        // back what the operator had, without clearing it under RADE or any
        // other producer still holding it (#5524, #6538).
        if (m_model->hasCommandPlane()) {
            m_model->acquireTransmitDax(RadioModel::DaxTxFlagHolder::Tci);
        }
    }
}

void TciServer::requestTciPttOff()
{
    if (!m_model) {
        return;
    }
    const TxCoordinator::Request request = m_tciPttRequest;
    const bool wantsAudio = m_tciPttWantsAudio;
    ([model = m_model, request, wantsAudio]() {
        if (wantsAudio) {
            model->setProducerTransmit(request, false, TransmitModel::PttSource::Dax);
        } else {
            model->requestProducerPttOff(request, TransmitModel::PttSource::TciHardware);
        }
    })();
}

void TciServer::abortTciPtt()
{
    // A key-up held for this session's unkey is refused, not left to replay on
    // the next drain: the session it waited on is gone, and on Icom the unkey
    // barrier is cancelled below before CI-V has confirmed receive.
    if (m_pendingTrxRequest && m_pendingTrxRequest->heldForRelease) {
        declinePendingKeyUp("the transmit session ended before the radio confirmed receive");
    }
    const bool hadSession = m_tciPttClient || m_tciPttRequestedOn || m_tciPttConfirmedOn;
    const bool pendingKeyUp = m_tciPttRequestedOn && !m_tciPttConfirmedOn;
    ++m_tciPttGeneration;
    const quint64 generation = m_tciPttGeneration;
    m_tciPttRequestedOn = false;
    m_tciPttCancelPending = m_tciPttCancelPending || pendingKeyUp;
    m_tciPttUnkeyReported = false;
    m_icomUnkeySettle.cancel();

    // Teardown paths fail closed and bypass optional PTT outro delays.
    if (m_model && hadSession) {
        const TxCoordinator::Request request = m_tciPttRequest;
        const TransmitModel::PttSource source =
            m_tciPttWantsAudio ? TransmitModel::PttSource::Dax
                               : TransmitModel::PttSource::TciHardware;
        ([model = m_model, request, source]() {
            model->abortProducerPtt(request, source);
        })();
    }
    stopTxChrono();
    m_tciPttConfirmedOn = false;
    m_tciPttWantsAudio = false;
    clearTciPttClient();
    if (hadSession && m_tciPttLastOutcome == QLatin1String("key-on-pending")) {
        notePttOutcome(QStringLiteral("aborted"));
    }

    if (pendingKeyUp) {
        QPointer<TciServer> self(this);
        QTimer::singleShot(1250, this, [self, generation]() {
            if (!self || generation != self->m_tciPttGeneration
                || !self->m_tciPttCancelPending) {
                return;
            }
            self->m_tciPttCancelPending = false;
            if (self->m_model && self->m_model->isRadioTransmitting()) {
                // The fail-closed unkey did not settle inside the bounded
                // barrier. Resume reporting the authoritative radio state;
                // routing remains blocked by raw TX until the radio unkeys.
                self->broadcastActualTxState(true);
            }
            self->drainDeferredRoutingAndPtt();
        });
    }
}

void TciServer::startTxChrono(TciClient* client, int trx)
{
    if (!client || !client->live()) { return; }
    prepareTxAudio();
    m_txChronoClient = client;
    m_io->post([io = m_io.get(), id = client->id(), trx, context = m_tciTxContext] {
        io->startChrono(id, trx, context);
    });
}

void TciServer::stopTxChrono()
{
    m_io->post([io = m_io.get()] { io->stopChrono(); });
    m_txChronoClient = nullptr;
    // Hand the engine's DAX TX mode back as prepareTxAudio() found it: a
    // digital-mode TX slice and the DAX bridge rely on it after the over (#7737).
    // A write during the over (the TX slice changed mode) is newer than the
    // saved value and stays.
    if (m_audio && m_txAudioPrepared
        && m_audio->daxTxModeWrites() == m_daxTxModeWritesAtPrepare) {
        m_audio->setDaxTxMode(m_daxTxModeBeforeTxAudio);
    }
    m_txAudioPrepared = false;
    if (m_model) {
        m_model->releaseTransmitDax(RadioModel::DaxTxFlagHolder::Tci);
    }
}







QJsonObject TciServer::txChronoStallSnapshot() const
{
    return m_io->cachedChronoSnapshot();
}



void TciServer::broadcastActualTxState(bool transmitting)
{
    if (!m_model) {
        return;
    }
    SliceModel* txSlice = m_model->txSlice();
    // An over ends under the number it was announced with, even when the TCI
    // client that held it has gone or TX has moved to another slice since.
    const int trx = m_announcedTrx >= 0 ? m_announcedTrx : txStateTrx();
    m_announcedTrx = transmitting ? trx : -1;
    broadcast(QStringLiteral("trx:%1,%2;").arg(trx).arg(transmitting ? "true" : "false"));
    if (transmitting && txSlice) {
        broadcast(
            QStringLiteral("tx_frequency:%1;").arg(TciProtocol::mhzToHz(m_model->transmitFrequencyMhz(txSlice))));
    }
}

namespace {
constexpr int kCwMsgAdmissionRetryMs = 10;
constexpr qint64 kCwMsgAdmissionWindowMs = 2000;
} // namespace

TciCwCounts TciServer::cwCountsOf(RadioModel& model)
{
    return {model.cwxModel().clearCount(), model.transmitStopCount()};
}

std::optional<TxCoordinator::Request> TciServer::cwTextRequestFor(TciClient* client,
                                                                 const TxCoordinator::Request& input)
{
    ClientState* state = client && client->live() ? clientStateFor(client) : nullptr;
    if (!state || !m_model || !input.valid() || !state->txProducer.ownsRequest(input)) {
        return std::nullopt;
    }
    QList<TxCoordinator::Request>& requests = state->cwTextRequests;
    requests.removeIf([this](const TxCoordinator::Request& request) {
        return !request.valid() && !m_model->producerRequestHasWork(request);
    });
    if (requests.isEmpty() || !requests.constLast().valid()) {
        requests.append(input);
    } else if (!requests.constLast().sameInputEpoch(input)) {
        return std::nullopt;
    }
    return requests.constLast();
}

bool TciServer::cwxTextFromClient(TciClient* client)
{
    ClientState* state = client ? clientStateFor(client) : nullptr;
    if (!state || !m_model) {
        return false;
    }
    return std::any_of(state->cwTextRequests.cbegin(), state->cwTextRequests.cend(),
                       [this](const TxCoordinator::Request& request) {
        return m_model->cwxTextFrom(request);
    });
}

bool TciServer::refuseCwTextForTciPtt(TciClient* client, const QString& verb)
{
    ClientState* state = client ? clientStateFor(client) : nullptr;
    if (!m_tciPttClient || m_tciPttClient == client) {
        if (state) {
            state->cwTextRefusalNoticed = false;
        }
        return false;
    }
    // A departed sender has no run to track; its refusal is logged each time.
    if (state && state->cwTextRefusalNoticed) {
        return true;
    }
    if (state) {
        state->cwTextRefusalNoticed = true;
    }
    const QString refused = clientDisplayName(client);
    const QString holder = clientDisplayName(m_tciPttClient.data());
    qCWarning(lcCat).noquote() << "TCI:" << verb << "declined - another client holds TCI PTT"
                               << QStringLiteral("peer=\"%1\" owner=\"%2\"")
                                      .arg(logFieldValue(refused), logFieldValue(holder));
    if (state) {
        emit cwTextRefusedForTciPtt(refused, holder);
    }
    return true;
}

QString TciServer::clientDisplayName(const TciClient* client) const
{
    if (!client) {
        return QString();
    }
    QString name = client->localLabel.isEmpty()
        ? normalisedPeerAddress(client->peerAddress()).toString() + QLatin1Char(':')
            + QString::number(client->peerPort())
        : QStringLiteral("USB: ") + client->localLabel;
    for (const ClientState& state : m_clients) {
        if (state.socket == client && !state.processName.isEmpty()) {
            name += QStringLiteral(" (%1)").arg(state.processName);
            break;
        }
    }
    return name;
}

void TciServer::noteCwTextAdmitted(TciClient* client, TciCwCounts before)
{
    ClientState* state = client ? clientStateFor(client) : nullptr;
    if (state && m_model && cwCountsOf(*m_model) == before) {
        state->cwTextCounts = before;
        state->ownCwClosure.reset();
    }
}

void TciServer::noteCwMacrosStop(TciClient* client)
{
    ClientState* state = clientStateFor(client);
    if (!state || !m_model) {
        return;
    }
    ++state->cwMsgGeneration;
    // The protocol has queued its clear. Credit exactly that clear, and only
    // if this client's admitted text was uninterrupted when the stop arrived.
    const TciCwCounts before = cwCountsOf(*m_model);
    const bool own = state->cwTextCounts == before;
    const qint64 started = TxCoordinator::monotonicMs();
    QMetaObject::invokeMethod(this, [this, client = QPointer<TciClient>(client), before, own, started] {
        ClientState* state = client ? clientStateFor(client.data()) : nullptr;
        if (!state || !m_model) {
            return;
        }
        const TciCwCounts now = cwCountsOf(*m_model);
        if (!own || !now.singleClearAfter(before)) {
            state->cwTextCounts.reset();
            state->ownCwClosure.reset();
            return;
        }
        state->cwTextCounts = now;
        state->ownCwClosure = ClientState::CwClosure{now, started};
    }, Qt::QueuedConnection);
}

void TciServer::sendCwMsgWhenAdmitted(QPointer<TciClient> client, PendingCwMsg message, bool firstAttempt)
{
    const QPointer<RadioModel> model = m_model;
    const QPointer<TciServer> self(this);
    ClientState* state = client && client->live() ? clientStateFor(client.data()) : nullptr;
    if (!model || !state || !message.input.valid() || !state->txProducer.ownsRequest(message.input)) {
        qCInfo(lcCat) << "TCI: cw_msg cancelled — client or input expired";
        return;
    }
    if (message.generation != state->cwMsgGeneration) {
        qCInfo(lcCat) << "TCI: cw_msg cancelled — superseded or stopped by sender";
        return;
    }
    const TciCwCounts now = cwCountsOf(*model);
    if (now != message.counts) {
        // A preceding cw_macros_stop in the same frame can finish during
        // handoff. A later one changes the generation and cancels this input.
        const auto& own = state->ownCwClosure;
        if (!firstAttempt || !own || own->counts != now || !now.singleClearAfter(message.counts)) {
            qCInfo(lcCat) << "TCI: cw_msg cancelled — stopped or cleared";
            return;
        }
        message.counts = now;
    }
    if (TxCoordinator::monotonicMs() >= message.deadlineMs) {
        qCWarning(lcCat) << "TCI: cw_msg dropped — admission deadline expired";
        return;
    }
    // TCI PTT has one owner, as for keyer: (#7688). Checked on every attempt.
    // A refused cw_msg sends nothing, and still stops this client's own text,
    // so that text does not key through the other client's over. Unlike the
    // replacing clear below, this stop applies on a retry too: it only ever
    // removes this client's text, so it can only mean less keying. On a retry
    // the first attempt has already cleared the earlier text; what is left to
    // clear is text this client sent while the message waited.
    if (refuseCwTextForTciPtt(client.data(), QStringLiteral("cw_msg"))) {
        if (cwxTextFromClient(client.data())) {
            const qint64 started = TxCoordinator::monotonicMs();
            model->cwxModel().clearBuffer();
            // The clear may synchronously re-enter us.
            ClientState* after = self && model && client && client->live()
                ? clientStateFor(client.data()) : nullptr;
            const TciCwCounts cleared = after ? cwCountsOf(*model) : TciCwCounts{};
            if (after && message.generation == after->cwMsgGeneration
                && cleared.singleClearAfter(message.counts)) {
                after->cwTextCounts = cleared;
                after->ownCwClosure = ClientState::CwClosure{cleared, started};
            }
        }
        return;
    }
    if (!model->hasRadioSideCwKeyer()) {
        qCWarning(lcCat) << "TCI: cw_msg dropped — radio has no radio-side CW keyer";
        return;
    }
    const QString rejection = model->cwTextValidationError(message.text);
    if (!rejection.isEmpty()) {
        qCWarning(lcCat) << "TCI: cw_msg dropped:" << rejection;
        return;
    }

    // Only the first attempt may replace text. A retry cannot clear a batch
    // that started while it waited. The clear may synchronously re-enter us.
    if (firstAttempt && cwxTextFromClient(client.data())) {
        const qint64 started = TxCoordinator::monotonicMs();
        model->cwxModel().clearBuffer();
        if (!self || !model || !client || !client->live()) {
            return;
        }
        state = clientStateFor(client.data());
        if (!state || message.generation != state->cwMsgGeneration) {
            return;
        }
        const TciCwCounts cleared = cwCountsOf(*model);
        if (!cleared.singleClearAfter(message.counts)) {
            qCInfo(lcCat) << "TCI: cw_msg cancelled — another stop during replacement";
            return;
        }
        state->cwTextCounts = cleared;
        state->ownCwClosure = ClientState::CwClosure{cleared, started};
        message.counts = cleared;
        // Recheck input, capability and time after all cancellation handlers.
        sendCwMsgWhenAdmitted(client, message, false);
        return;
    }

    const std::optional<ClientState::CwClosure>& own = state->ownCwClosure;
    const bool recentOwnClear = own && own->counts == message.counts
        && TxCoordinator::monotonicMs() - own->atMs < kCwMsgAdmissionWindowMs;
    if ((!firstAttempt || recentOwnClear) && (model->transmitRecovering() || model->transmitWritesInFlight())) {
        QTimer::singleShot(kCwMsgAdmissionRetryMs, this, [this, client, message] {
            sendCwMsgWhenAdmitted(client, message, false);
        });
        return;
    }

    const std::optional<TxCoordinator::Request> request = cwTextRequestFor(client.data(), message.input);
    if (request && model->requestProducerCwx(*request, message.text) && self && client) {
        noteCwTextAdmitted(client.data(), message.counts);
    }
}

void TciServer::handleCwTextSend(TciClient* client, const TciProtocol::CwTextSend& send)
{
    ClientState* state = client && client->live() ? clientStateFor(client) : nullptr;
    if (!state || !m_model) {
        return;
    }
    if (send.replaces) {
        // Only in-process clients bypass the I/O worker. Never renew an
        // invalid worker request or restart its clock on the model thread.
        const TxCoordinator::Request input = client->ingressRequest
            ? *client->ingressRequest : state->txProducer.request();
        const TciCwIngress ingress = client->ingressRequest
            ? client->cwIngress : TciCwIngress{cwCountsOf(*m_model), TxCoordinator::monotonicMs()};
        const PendingCwMsg message{send.text, input, ingress.counts, ++state->cwMsgGeneration,
                                   ingress.receivedMs + kCwMsgAdmissionWindowMs};
        QMetaObject::invokeMethod(this, [this, client = QPointer<TciClient>(client), message] {
            sendCwMsgWhenAdmitted(client, message, true);
        }, Qt::QueuedConnection);
        return;
    }
    const std::optional<TxCoordinator::Request> current = cwTextRequestFor(client, state->txProducer.request());
    if (!current) {
        return;
    }
    // Queued, as the speed and stop verbs are, so one client's commands reach
    // the model in the order it sent them. A request whose client has gone by
    // then is refused by the model: its producer is no longer valid.
    QMetaObject::invokeMethod(m_model.data(), [model = m_model.data(), send, request = *current,
                                               server = QPointer<TciServer>(this),
                                               client = QPointer<TciClient>(client)]() {
        // Capability check runs HERE, on the model's thread, with the model's
        // state as it is when the text is sent. So does the TCI PTT owner rule.
        if (server && server->refuseCwTextForTciPtt(client.data(), send.verb)) {
            return;
        }
        if (!model->hasRadioSideCwKeyer()) {
            qCWarning(lcCat).noquote() << "TCI:" << send.verb
                                       << "ignored — radio has no radio-side CW keyer";
            return;
        }
        const QString rejection = model->cwTextValidationError(send.text);
        if (!rejection.isEmpty()) {
            qCWarning(lcCat).noquote() << "TCI:" << send.verb << "ignored:" << rejection;
            return;
        }
        const TciCwCounts before = cwCountsOf(*model);
        if (model->requestProducerCwx(request, send.text) && server && client) {
            server->noteCwTextAdmitted(client.data(), before);
        }
    }, Qt::QueuedConnection);
}

void TciServer::abortTciCwText(ClientState& client)
{
    const QList<TxCoordinator::Request> requests = std::exchange(client.cwTextRequests, {});
    if (!m_model) {
        return;
    }
    for (const TxCoordinator::Request& request : requests) {
        m_model->abortProducerCwx(request);
    }
}

void TciServer::handleTuneRequest(TciClient* client, const TciProtocol::TuneRequest& request)
{
    if (!m_model) {
        return;
    }
    QMetaObject::invokeMethod(this, [this, client = QPointer<TciClient>(client), request]() {
        if (!m_model) {
            return;
        }
        // Never key for a client that has gone away.
        if (request.tune && !(client && client->live())) {
            return;
        }
        TransmitModel& tx = m_model->transmitModel();
        if (request.tune) {
            // Owned before the call, so the edge carries the requester's trx;
            // kept only if this request started the tune.
            const bool joining = tx.isTuning();
            if (!joining) {
                m_tuneClient = client;
                m_tuneClientTrx = request.trx;
                // A repeated start changes nothing, so it does not restart
                // TCI 2.1 §3.5's window.
                m_tuneClientChangedAtMs = m_tuneNow();
            }
            tx.startTune(TransmitModel::PttSource::Dax);
            if (!joining && !tx.isTuning()) {
                m_tuneClient.clear();
            }
        } else if (m_tuneClient && m_tuneClient != client && m_tuneClient->live()
                   && m_tuneNow() - m_tuneClientChangedAtMs < kTuneClientHoldMs) {
            // TCI 2.1 §3.5: another client cannot take control of the tune
            // until 200 ms after the client started it (#5873). Every non-TCI
            // stop still applies, and the operator's tune stays stoppable over
            // TCI (#6200).
            qCWarning(lcCat) << "TCI: tune stop ignored: another client started the tune"
                             << (m_tuneNow() - m_tuneClientChangedAtMs) << "ms ago";
        } else {
            tx.stopTune();
        }
        m_tuneRequesters.append({client, request.trx});
        scheduleTuneBroadcast();
    }, Qt::QueuedConnection);
}

// keyer: keys through this client's TX producer; the key-up reuses the
// key-down's request, so it releases only this client's key (#5873). A refused
// key-down holds nothing, so its key-up is ignored (#7347); a declined one while
// practising holds its sidetone. A timed key-down is released through that key-up
// path. A key-down from a client other than the TCI PTT owner is refused.
void TciServer::handleKeyerRequest(TciClient* client, const TciProtocol::KeyerRequest& request)
{
    if (!m_model || !client) {
        return;
    }
    // Captured here, at the input boundary, before the queued hop: the request
    // the I/O worker took for this key-down (ingressRequest is cleared once the
    // text has been handled), so a release that revoked it refuses it.
    TxCoordinator::Request input;
    if (request.down) {
        ClientState* state = clientStateFor(client);
        if (!state || !client->live()) {
            return;
        }
        input = client->ingressRequest ? *client->ingressRequest : state->txProducer.request();
    }
    QMetaObject::invokeMethod(this, [this, client = QPointer<TciClient>(client), request, input]() {
        if (!m_model || !client) {
            return;
        }
        ClientState* state = clientStateFor(client);
        if (!state) {
            return;
        }
        if (!request.down) {
            releaseTciKeyer(*state);
            return;
        }
        if (!client->live()) {
            return;
        }
        // TCI PTT has one owner: while another client holds it, this client's
        // key-down is refused, as its trx: is, and holds nothing, so its key-up
        // lifts nothing. keyer: has no reply; the refusal is logged once a run.
        // A run ends when this client next keys, or when TCI PTT is granted or
        // released (endTciPttRefusalRuns), as the cw text notice run does.
        if (m_tciPttClient && m_tciPttClient != client) {
            if (!state->keyerRefusalLogged) {
                state->keyerRefusalLogged = true;
                qCWarning(lcCat) << "TCI keyer: key-down declined - another client holds TCI PTT"
                                 << "peer=" << client->peerAddress().toString();
            }
            return;
        }
        state->keyerRefusalLogged = false;
        if (state->keyerHeld) {
            // Still down: only its pending release is replaced or cancelled.
            armTciKeyerRelease(client, *state, request.durationMs);
            return;
        }
        state->keyerRequest = input;
        state->keyerHeld = true;
        const bool toneBefore = m_model->cwPracticeToneOn();
        // A declined key-down that started the practice sidetone still owns
        // it: only this client's key-up or disconnect ends the tone.
        if (!m_model->sendProducerRemoteCwKey(true, QStringLiteral("tci:keyer"), input)
            && (toneBefore || !m_model->cwPracticeToneOn())) {
            state->keyerRequest = {};
            state->keyerHeld = false;
        }
        if (state->keyerHeld) {
            armTciKeyerRelease(client, *state, request.durationMs);
        }
    }, Qt::QueuedConnection);
}

// The release is this client's own key-up, so it lifts only what this client
// holds; a later keyer command or a release cancels it.
void TciServer::armTciKeyerRelease(TciClient* client, ClientState& state, int durationMs)
{
    const quint64 generation = ++state.keyerReleaseGeneration;
    if (durationMs <= 0) {
        return;
    }
    QTimer::singleShot(std::chrono::milliseconds(durationMs), Qt::PreciseTimer, this,
                       [this, client = QPointer<TciClient>(client), generation]() {
        ClientState* held = client ? clientStateFor(client) : nullptr;
        if (held && held->keyerReleaseGeneration == generation) {
            releaseTciKeyer(*held);
        }
    });
}

void TciServer::releaseTciKeyer(ClientState& state)
{
    ++state.keyerReleaseGeneration;
    if (!state.keyerHeld) {
        return;
    }
    // Revoked or invalidated requests are released too; the model decides
    // whether the request still owns a CwKey intent.
    state.keyerHeld = false;
    const TxCoordinator::Request request = std::exchange(state.keyerRequest, {});
    if (m_model) {
        (void)m_model->sendProducerRemoteCwKey(false, QStringLiteral("tci:keyer"), request);
    }
}

// A TCI-started tune has no TxCoordinator producer, so nothing else ends it
// when its client or this server goes away.
void TciServer::stopTciOwnedTune()
{
    if (!m_tuneClient) {
        return;
    }
    m_tuneClient.clear();
    if (m_model && m_model->transmitModel().isTuning()) {
        m_model->transmitModel().stopTune();
    }
}

// One event-loop turn late, so tune: follows the trx: edge the same command
// produced. A TCI tuner controller (ICOM AH-4 type) must learn the carrier is
// already up: the AH-4 does not tune when its START comes after the carrier,
// and over a network an SDR-started tune always does.
void TciServer::scheduleTuneBroadcast()
{
    if (m_tuneBroadcastQueued) {
        return;
    }
    m_tuneBroadcastQueued = true;
    QMetaObject::invokeMethod(this, &TciServer::broadcastTuneState, Qt::QueuedConnection);
}

void TciServer::broadcastTuneState()
{
    m_tuneBroadcastQueued = false;
    const auto requesters = std::exchange(m_tuneRequesters, {});
    if (!m_model) {
        return;
    }
    const bool tuning = m_model->transmitModel().isTuning();
    if (tuning != m_lastTuneSent) {
        m_lastTuneSent = tuning;
        const int trx = m_tuneClient ? m_tuneClientTrx
            : m_tciPttClient ? m_tciPttTrx
            : m_trxMap.trxForSlice(m_model, m_model->txSlice());
        if (!tuning) {
            m_tuneClient.clear();
        }
        // Reaches every requester too, so none is answered twice.
        broadcast(QStringLiteral("tune:%1,%2;").arg(trx).arg(tuning ? "true" : "false"));
        return;
    }
    // Nothing moved: a refused start, or a stop with no tune running. The
    // requester still gets the state, or a client that repeats its stop until
    // confirmed never hears one.
    for (const auto& [client, trx] : requesters) {
        if (client && client->live()) {
            replyText(client, QStringLiteral("tune:%1,%2;").arg(trx).arg(tuning ? "true" : "false"));
        }
    }
}

void TciServer::onRadioTransmittingChanged(bool transmitting)
{
    const bool changed = transmitting != m_lastRadioTx;
    m_lastRadioTx = transmitting;

    if (changed) {
        m_io->post([io = m_io.get()] { io->resetStreamPacketCounts(); });
    }
    if (changed && !transmitting) {
        // Same as the S-meter on un-key: the next over starts from rest, not
        // from the last over's held reading.
        m_txSwrFilter.reset();
        m_cachedSwr = 1.0f;
    }

    if (transmitting) {
        if (m_icomUnkeySettle.isSettling()) {
            // The model/UI has already adopted this radio-authoritative keyed
            // edge. Suppress only its TCI presentation during the bounded Icom
            // settle window, preventing one accepted unkey from looking like a
            // new key request to WSJT-X. If it persists, the timer republishes
            // true and records the failed unkey.
            ++m_tciPttSuppressedRekeyCount;
            notePttOutcome(QStringLiteral("icom-unkey-transient-keyed"));
            qCWarning(lcCat)
                << "TCI Icom unkey settle: withheld transient keyed readback"
                << "generation" << m_icomUnkeySettle.activeGeneration();
            return;
        }
        if (m_tciPttCancelPending) {
            // A cancelled key-up won the command race. Do not publish a
            // transient trx:true that clients could interpret as a new owner.
            // Force the radio back to RX and wait for that authoritative edge.
            if (m_model) {
                m_model->abortProducerPtt(m_tciPttRequest, TransmitModel::PttSource::TciHardware);
            }
            return;
        }
        if (m_tciPttClient && m_tciPttRequestedOn) {
            m_tciPttConfirmedOn = true;
            m_tciPttRequestedOn = false;
            ++m_tciPttConfirmedOnCount;
            m_tciPttLastConfirmedAtMs = m_tciPttTelemetryClock.elapsed();
            notePttOutcome(QStringLiteral("radio-confirmed-keyed"));
            ++m_tciPttGeneration;
            broadcastActualTxState(true);
            if (m_tciPttWantsAudio) {
                startTxChrono(m_tciPttClient, m_tciPttTrx);
            }
            return;
        }
        if (changed) {
            broadcastActualTxState(true);
        }
        return;
    }

    // Interlock REQUESTED/DELAY states are reported as not-yet-transmitting.
    // Keep a pending explicit TCI key request alive until the confirmation
    // timeout rather than treating an intermediate state as a rejection.
    if (m_tciPttRequestedOn && !m_tciPttConfirmedOn) {
        return;
    }
    if (m_icomUnkeySettle.isSettling()) {
        if (!m_tciPttUnkeyReported) {
            broadcastActualTxState(false);
            m_tciPttUnkeyReported = true;
        }
        stopTxChrono();
        return;
    }
    if (m_icomUnkeySettle.isAwaitingConfirmation()) {
        // The bounded window timed out and conservatively republished keyed.
        // An accepted CI-V readback is delivered separately immediately after
        // this state edge and is the only event allowed to release ownership.
        return;
    }
    const bool cancelledLateKeyUp = m_tciPttCancelPending;
    if (cancelledLateKeyUp) {
        m_tciPttCancelPending = false;
        ++m_tciPttGeneration;
    }
    if ((!cancelledLateKeyUp && changed) || m_tciPttClient) {
        broadcastActualTxState(false);
    }
    if (m_tciPttClient) {
        notePttOutcome(QStringLiteral("radio-confirmed-unkeyed"));
        ++m_tciPttGeneration;
        clearTciPttClient();
        m_tciPttConfirmedOn = false;
        m_tciPttWantsAudio = false;
        stopTxChrono();
    }
    drainDeferredRoutingAndPtt();
}

void TciServer::onRadioTransmitConfirmed(bool transmitting)
{
    // A pending TCI key-on is confirmed by ANY accepted keyed readback, not
    // only a change edge. radioTransmittingChanged is change-gated, so when
    // the radio still reports keyed from the previous period (its unkey
    // readback not yet landed — back-to-back FT8) no edge ever arrives and the
    // 1250 ms timeout would abort a transmission the radio is making. This is
    // the readback the backend accepted for the CURRENT command generation —
    // radio truth, not the optimistic command edge.
    if (transmitting && m_tciPttClient && m_tciPttRequestedOn
        && !m_tciPttConfirmedOn && !m_tciPttCancelPending
        && !m_icomUnkeySettle.isSettling()) {
        onRadioTransmittingChanged(true);
        return;
    }

    const IcomTciUnkeySettle::Confirmation confirmation =
        m_icomUnkeySettle.confirm(transmitting);
    if (confirmation == IcomTciUnkeySettle::Confirmation::Ignored) {
        return;
    }
    if (confirmation == IcomTciUnkeySettle::Confirmation::PendingExpiry) {
        // Preserve the field-tested 500 ms presentation barrier. An accepted
        // off readback confirms the generation, while a later accepted keyed
        // readback revokes that proof so expiry fails safe and republishes true.
        return;
    }

    // A readback may arrive after the bounded presentation window. The timeout
    // deliberately retained ownership and republished keyed; retire that
    // conservative state only when the radio eventually answers PTT off.
    notePttOutcome(QStringLiteral("radio-confirmed-unkeyed-late"));
    broadcastActualTxState(false);
    ++m_tciPttGeneration;
    clearTciPttClient();
    m_tciPttConfirmedOn = false;
    m_tciPttWantsAudio = false;
    stopTxChrono();
    drainDeferredRoutingAndPtt();
}

void TciServer::teardownTciRoute()
{
    scheduleClientSplitSync();
    const quint64 pendingCreate = m_pendingVfoBCreate ? m_pendingVfoBCreate->ticket : 0;
    m_pendingVfoBCreate.reset();
    ++m_routeTransitionGeneration;
    m_routeTransitionInFlight = false;
    if (m_model && pendingCreate) { m_model->cancelSliceCreation(pendingCreate); }
    if (!m_model) {
        m_routingState.reset();
        return;
    }
    if (m_tciPttClient || m_tciPttRequestedOn || m_tciPttConfirmedOn) {
        abortTciPtt();
    }

    if (!m_routingState.ownsRoute()) {
        m_routingState.reset();
        return;
    }
    const int rxSliceId = m_routingState.rxSliceId();
    const int txSliceId = m_routingState.txSliceId();
    const bool removeCreated = m_routingState.owner() == TciRoutingState::TxRouteOwner::TciCreated;
    const QPointer<SliceModel> originalTx(m_model->slice(txSliceId));
    const RadioControlSession session = m_model->controlSession();
    dropOwedRoute();   // this teardown decides afresh
    m_routingState.reset();

    if (rxSliceId < 0 || !m_model->slice(rxSliceId)) {
        return;
    }
    const OwedRouteFinish owed{rxSliceId, txSliceId, m_model->slice(rxSliceId), originalTx, session, 0, {}};
    if (removeCreated && originalTx && m_model->keyedTxSliceChangeRefused(rxSliceId)) {
        // Asked first: TX can't move back while keyed, and asking would raise
        // the operator's refusal Notice for a move TCI made (#7589 note 6).
        oweRouteFinish(owed);
        return;
    }
    QPointer<TciServer> self(this);
    promoteTxSliceWithReply(rxSliceId,
        [self, txSliceId, removeCreated, originalTx, session, owed](bool selected, const RadioControlReply& reply) {
        if (!self || !removeCreated || !self->m_model || !originalTx
            || !self->m_model->controlSessionCurrent(session)
            || self->m_model->slice(txSliceId) != originalTx) {
            return;
        }
        if (selected) {
            self->reapCreatedVfoBSlice(txSliceId);
        } else if (refusedWhileKeyed(reply) && self->m_routingState.owner() == TciRoutingState::TxRouteOwner::None
                   && self->m_routingState.txSliceId() < 0) {
            self->oweRouteFinish(owed);   // decided from the refusal itself (#7589 note 4)
        }
    });
}

bool TciServer::txSensorsKeyed(RadioModel& model)
{
    // This station's own transmission only. On a multiFLEX radio another
    // station can hold the transmitter, and a TCI client must not show that
    // station's power and SWR as its own. txOwnedByUs() follows the
    // interlock's tx_client_handle (true when nobody holds it, and always on a
    // single-station backend), so it also covers a key the radio reports.
    if (!model.txOwnedByUs()) {
        return false;
    }
    // isTransmitting() is MOX/PTT only; tune is a transmission too, and it is
    // when an operator reads SWR.
    return model.transmitModel().isTransmitting()
           || model.transmitModel().isTuning()
           || model.isRadioTransmitting();
}

void TciServer::broadcastStatus()
{
    if (m_clients.isEmpty() || !m_model || !m_model->isConnected())
        return;

    // Broadcast S-meter for each owned slice (throttled to 200ms)
    // TCI spec: rx_smeter:receiver,value; (2 args)
    for (auto* s : m_model->slices()) {
        const int trx = m_trxMap.trxForSlice(m_model,s);
        const int meterIndex = s->sliceId();
        if (trx >= 0 && meterIndex >= 0 && meterIndex < 8) {
            float dbm = m_cachedSLevel[meterIndex];
            if (dbm > -200.0f)
                broadcast(QStringLiteral("rx_smeter:%1,%2;")
                              .arg(trx).arg(static_cast<int>(dbm)));
        }
    }

    // Broadcast RX/TX sensor telemetry to clients that enabled them. Whether
    // this station is keyed is the same for every client.
    const bool txKeyed = txSensorsKeyed(*m_model);
    for (auto& cs : m_clients) {
        if (cs.rxSensorsEnabled) {
            for (auto* s : m_model->slices()) {
                const int trx = m_trxMap.trxForSlice(m_model,s);
                const int meterIndex = s->sliceId();
                if (trx >= 0 && meterIndex >= 0 && meterIndex < 8) {
                    float dbm = m_cachedSLevel[meterIndex];
                    if (dbm > -200.0f) {
                        const QString message =
                            QStringLiteral("rx_channel_sensors:%1,0,%2;")
                                .arg(trx).arg(dbm, 0, 'f', 1);
                        sendClientText(cs.socket, message);
                    }
                }
            }
        }
        if (cs.txSensorsEnabled && txKeyed) {
            // tx_sensors:trx,mic_dbm,fwd_watts,peak_watts,swr,alc_dbfs
            // alc_dbfs (trailing field, AetherSDR extension) is the SW-ALC
            // peak; index-based parsers safely ignore the extra field.
            const QString message =
                QStringLiteral("tx_sensors:0,%1,%2,%3,%4,%5;")
                    .arg(m_cachedMicLevel, 0, 'f', 1)
                    .arg(m_cachedFwdPower, 0, 'f', 1)
                    .arg(m_cachedFwdPower, 0, 'f', 1)  // peak ≈ avg for now
                    .arg(m_cachedSwr, 0, 'f', 1)
                    .arg(m_cachedAlc, 0, 'f', 1);
            sendClientText(cs.socket, message);
        }
    }
}

void TciServer::serviceHwSensors()
{
    // Disconnected: park until connectionStateChanged(true) re-arms.
    if (!m_model || !m_model->isConnected()) {
        m_hwSensorsTimer->stop();
        return;
    }
    const qint64 now = m_tciPttTelemetryClock.elapsed();
    std::optional<QString> message;
    bool built = false;
    qint64 nextDue = -1;
    for (ClientState& cs : m_clients) {
        if (!cs.hwSensorsEnabled) {
            continue;
        }
        if (cs.hwSensorsDueAtMs <= now) {
            if (!built) {
                built = true;
                message = TciProtocol::hwSensorsMessage(TciProtocol::hwSensorReadings(
                    m_model->backendCapabilities(), m_model->meterModel(), m_model->family()));
            }
            if (message) {
                sendClientText(cs.socket, *message);
            }
            cs.hwSensorsDueAtMs = now + cs.hwSensorsIntervalMs;
        }
        nextDue = nextDue < 0 ? cs.hwSensorsDueAtMs : std::min(nextDue, cs.hwSensorsDueAtMs);
    }
    if (nextDue >= 0 && m_running.load(std::memory_order_acquire)) {
        m_hwSensorsTimer->start(static_cast<int>(std::max<qint64>(0, nextDue - now)));
    } else {
        m_hwSensorsTimer->stop();
    }
}

// ── IQ data from DAX IQ stream → TCI binary frames (type=0) ───────────

void TciServer::onDaxStreamUnregistered(int channel, quint32 /*streamId*/)
{
    // The DAX channel's radio-side stream went away; drop its stale channel→TRX
    // routing-cache entry so a re-registration re-resolves cleanly (#3669/#3766).
    const quint64 key = TciIoWorker::rxRouteKey(true, channel);
    m_io->post([io = m_io.get(), key] { io->retireRxRoute(key); });
    const TciRxBinding old = m_rxBindings.take(key);
    if (old.alive) { old.alive->store(false, std::memory_order_release); }
    m_rxBindingOwners.remove(key);
    m_channelTrx.remove(channel);
    m_channelSlice.remove(channel);
    // A slice that keeps its DAX channel emits nothing when the stream comes
    // back, so the binding is rebuilt from the live slice list here (#6006).
    refreshRxBindings();
}

void TciServer::bindDaxReceive()
{
    disconnect(m_daxPcm);
    disconnect(m_daxIq);
    if (auto* source = m_model->daxReceive()) {
        m_daxPcm = source->bindPcmQueue(this, daxPcmSink());
        m_daxIq = source->subscribeIq(this, [this](const DaxIqFrame& frame) {
            if (!frame.current() || !ownsIqChannel(frame.channel)) { return; }
            const auto& stream = m_model->daxIqModel().stream(frame.channel);
            const auto* pan = m_model->panadapter(m_iqPanChannel.key(frame.channel));
            if (stream.streamId == frame.streamId && pan && pan->ownedByClient(m_model->ourClientHandle())
                && (!stream.panId.isEmpty() || pan->daxiqChannel() == frame.channel)) {
                onIqDataReady(frame.channel, frame.samples, frame.sampleRate);
            }
        });
    }
}

bool TciServer::ownsIqChannel(int channel) const
{
    if (!m_model || !m_tciIqChannels.contains(channel) || !m_iqRevisions.contains(channel)) { return false; }
    const DaxIqModel& iq = m_model->daxIqModel();
    const auto& stream = iq.stream(channel);
    if (iq.streamRevision(channel) != m_iqRevisions.value(channel)) { return false; }
    const QString expected = m_iqPanChannel.key(channel);
    if (expected.isEmpty()) { return false; }
    if (stream.panId.isEmpty() || stream.panId.compare(expected, Qt::CaseInsensitive) == 0) { return true; }
    const quint32 actualId = stream.panId.toUInt(nullptr, 16);
    return actualId != 0 && actualId == expected.toUInt(nullptr, 16);
}

void TciServer::onIqDataReady(int channel, const QVector<float>& samples, int sampleRate)
{
    if (samples.isEmpty() || samples.size() % 2 != 0) { return; }
    // Which receivers does this channel feed? Normally one (receiver n ↔ channel
    // n+1), but two receivers whose slices share a panadapter share its channel
    // — and see the same spectrum, so both are served from this one payload,
    // each with its own receiver index in the frame header. Sorted so the send
    // order is reproducible rather than QSet hash order.
    QList<int> receivers;
    for (const auto& cs : m_clients) {
        for (int trx : cs.iqReceivers) {
            if (iqChannelForTrx(trx) == channel && !receivers.contains(trx)) {
                receivers.append(trx);
            }
        }
    }
    if (receivers.isEmpty()) return;
    std::sort(receivers.begin(), receivers.end());

    const int iqFrames = samples.size() / 2;
    for (int trx : std::as_const(receivers)) {
        const QByteArray frame = buildAudioFrame(
            trx, 0 /*IQ*/, sampleRate, 2,
            samples.constData(), iqFrames);
        for (auto& cs : m_clients) {
            if (cs.iqReceivers.contains(trx))
                cs.socket->sendBinaryMessage(frame);
        }
    }
}

int TciServer::iqChannelForTrx(int trx) const
{
    SliceModel* slice = sliceForTrx(trx);
    if (!slice || slice->panId().isEmpty()) {
        return 0;
    }
    return m_iqPanChannel.value(slice->panId(), 0);
}

bool TciServer::iqChannelInUse(int channel) const
{
    for (const ClientState& cs : m_clients) {
        for (int trx : cs.iqReceivers) {
            if (iqChannelForTrx(trx) == channel) {
                return true;
            }
        }
    }
    return false;
}

bool TciServer::startIqForClient(ClientState& client, int trx)
{
    // Subscribe only once the physical stream is actually armed. Recording the
    // subscription first and answering `iq_start:` unconditionally told a
    // skimmer it had a receiver when the create, the pan bind, or the DAX
    // capability check had in fact refused — and a client cannot retry what it
    // was told worked.
    if (!ensureIqStream(trx)) {
        return false;
    }
    client.iqReceivers.insert(trx);
    return true;
}

void TciServer::stopIqForClient(ClientState& client, int trx)
{
    if (client.iqReceivers.remove(trx) == 0) {
        return;
    }
    releaseIqStreamIfUnused(trx);
}

bool TciServer::ensureIqStream(int trx)
{
    if (!m_model || trx < 0 || trx >= DaxIqModel::NUM_CHANNELS
        || !m_trxMap.trxHasLiveSlice(m_model, trx)) {
        return false;
    }
    if (!m_model->backendCapabilities().hasDaxStreams) {
        return armHostIq(trx);
    }

    SliceModel* slice = sliceForTrx(trx);
    if (!slice || slice->panId().isEmpty()) {
        return false;
    }
    const QString panId = slice->panId();
    DaxIqModel& iq = m_model->daxIqModel();
    const int rate = effectiveIqSampleRate();
    if (rate == 0) {
        return false;
    }

    announceEffectiveIqSampleRate();

    // A DAX IQ stream is inert until a pan owns its channel, and a pan owns
    // exactly one. If this receiver's pan already carries a TCI channel, share
    // it — re-binding would only steal it from the receiver that has it.
    const int shared = m_iqPanChannel.value(panId, 0);
    if (shared != 0 && ownsIqChannel(shared)) {
        iq.setSampleRate(shared, rate);
        if (!iq.stream(shared).exists) {
            if (!iq.createStream(shared) && !iq.createPending(shared)) { return false; }
            m_iqRevisions.insert(shared, iq.streamRevision(shared));
        }
        return true;
    }

    // Otherwise this receiver takes its documented channel, trx+1 (#3913).
    const int channel = trx + 1;

    // Never borrow. A channel that exists but TCI did not create belongs to the
    // DAX IQ applet; binding it here would move the operator's pan off it (the
    // radio pushes daxiq_channel=0 to the displaced pan) and force our rate
    // onto their consumer, with nothing restoring either.
    if ((iq.stream(channel).exists || (iq.createPending(channel) && !iq.retiringCreate(channel)))
        && !ownsIqChannel(channel)) {
        qCWarning(lcCat) << "TCI: refusing IQ start for trx" << trx
                         << "— DAX IQ channel" << channel
                         << "belongs to the DAX IQ applet";
        return false;
    }

    // The receiver's slice moved pans. Unbind the stale pan before re-pointing
    // the channel, so a pan is never left routed at a channel nothing reads.
    const QString stalePan = m_iqPanChannel.key(channel, QString());
    // A pan that has since closed has no binding left to undo.
    if (!stalePan.isEmpty() && stalePan != panId) {
        PanadapterModel* stale = m_model->panadapter(stalePan);
        if (stale && ownsIqChannel(channel) && m_model->requestPanIqBinding(stale, 0) == ReceiveDispatch::Unsupported) { return false; }
        m_iqPanChannel.remove(stalePan);
    }

    // Do not allocate an IQ channel for a pan owned by another client.
    if (PanadapterModel* pan = m_model->panadapter(panId);
        pan && !pan->ownedByClient(m_model->ourClientHandle())) {
        qCWarning(lcCat) << "TCI: refusing IQ start for trx" << trx
                         << "— pan" << panId << "is owned by another client";
        return false;
    }
    if (m_model->requestPanIqBinding(m_model->panadapter(panId), channel) == ReceiveDispatch::Unsupported) { return false; }

    m_iqPanChannel.insert(panId, channel);
    m_tciIqChannels.insert(channel);
    iq.setSampleRate(channel, rate);
    if (!iq.stream(channel).exists) {
        if (!iq.createStream(channel) && !iq.createPending(channel)) {
            m_model->requestPanIqBinding(m_model->panadapter(panId), 0);
            m_iqPanChannel.remove(panId);
            m_tciIqChannels.remove(channel);
            return false;
        }
    }
    m_iqRevisions.insert(channel, iq.streamRevision(channel));
    return true;
}

bool TciServer::armHostIq(int trx)
{
    SliceModel* slice = sliceForTrx(trx);
    if (!slice || !m_model->setBackendSliceIqTap(slice->sliceId(), true)) {
        return false;
    }
    m_hostIqSlices.insert(slice->sliceId());
    // A receiver that moved slices leaves its old tap behind otherwise.
    reconcileHostIqTaps(slice->sliceId());
    return true;
}

void TciServer::reconcileHostIqTaps(int keepSliceId)
{
    if (!m_model) {
        m_hostIqSlices.clear();
        return;
    }
    QSet<int> wanted;
    if (keepSliceId >= 0) {
        wanted.insert(keepSliceId);
    }
    for (const ClientState& cs : std::as_const(m_clients)) {
        for (int trx : cs.iqReceivers) {
            if (SliceModel* slice = sliceForTrx(trx)) {
                wanted.insert(slice->sliceId());
            }
        }
    }
    const QSet<int> held = m_hostIqSlices;
    for (int sliceId : held) {
        if (!wanted.contains(sliceId)) {
            m_model->setBackendSliceIqTap(sliceId, false);
            m_hostIqSlices.remove(sliceId);
            m_hostIqDecimators.remove(sliceId);
        }
    }
    if (m_hostIqSlices.isEmpty()) {
        m_hostIqRate = 0;
        m_hostIqDecimators.clear();
    }
}

void TciServer::onSliceIqReady(int sliceId, const QByteArray& iqFloat32, int sampleRate)
{
    if (!m_hostIqSlices.contains(sliceId) || sampleRate <= 0) {
        return;
    }
    // The frames go out at the radio's rate halved toward the requested one
    // (a 384 kHz pan is 3 MB/s of IQ, more than a phone keeps up with). Say
    // which rate when it first shows or changes, so a client's FFT axis
    // matches the frames.
    const bool radioRateChanged = sampleRate != m_hostIqRate;
    m_hostIqRate = sampleRate;
    const int outRate = hostIqOutputRate();
    if (radioRateChanged || outRate != m_announcedIqSampleRate) {
        m_announcedIqSampleRate = outRate;
        for (ClientState& cs : m_clients) {
            if (cs.protocol) {
                cs.protocol->setIqSampleRate(outRate);
            }
        }
        broadcast(QStringLiteral("iq_samplerate:%1;").arg(outRate));
    }

    const int inFrames = static_cast<int>(iqFloat32.size() / (2 * sizeof(float)));
    if (inFrames <= 0) {
        return;
    }
    // The guard above admits held slices only; the first frame creates one.
    auto decimatorIt = m_hostIqDecimators.find(sliceId);
    if (decimatorIt == m_hostIqDecimators.end()) {
        decimatorIt = m_hostIqDecimators.insert(sliceId, TciIqDecimator{});
    }
    TciIqDecimator& decimator = *decimatorIt;
    decimator.configure(sampleRate, m_iqSampleRate);
    decimator.process(reinterpret_cast<const float*>(iqFloat32.constData()),
                      inFrames, m_hostIqOut);
    const float* samples = m_hostIqOut.data();
    const int iqFrames = static_cast<int>(m_hostIqOut.size() / 2);
    if (iqFrames <= 0) {
        return;   // a short block the decimator is still filling from
    }
    // Every receiver on this slice, each with its own index in the header.
    // Sorted so the send order is reproducible, as in onIqDataReady().
    QList<int> receivers;
    for (const auto& cs : m_clients) {
        for (int trx : cs.iqReceivers) {
            SliceModel* slice = sliceForTrx(trx);
            if (slice && slice->sliceId() == sliceId && !receivers.contains(trx)) {
                receivers.append(trx);
            }
        }
    }
    std::sort(receivers.begin(), receivers.end());
    for (int trx : std::as_const(receivers)) {
        const QByteArray frame = buildAudioFrame(trx, 0 /*IQ*/, outRate, 2,
                                                 samples, iqFrames);
        for (auto& cs : m_clients) {
            if (cs.iqReceivers.contains(trx))
                cs.socket->sendStreamMessage(frame);
        }
    }
}

void TciServer::releaseIqStreamIfUnused(int trx)
{
    if (!m_model || trx < 0 || trx >= DaxIqModel::NUM_CHANNELS) {
        return;
    }
    if (!m_hostIqSlices.isEmpty()) {
        reconcileHostIqTaps();
        return;
    }
    const int channel = iqChannelForTrx(trx);
    if (channel == 0 || iqChannelInUse(channel)) {
        return;  // another subscribed receiver shares this pan's channel
    }
    releaseIqChannel(channel);
}

void TciServer::releaseIqChannel(int channel)
{
    if (!m_model || !m_tciIqChannels.contains(channel)) {
        return;  // not ours to remove
    }
    const bool matchesPan = ownsIqChannel(channel);
    const bool current = m_iqRevisions.contains(channel);
    const quint64 revision = m_iqRevisions.take(channel);
    const QString panId = m_iqPanChannel.key(channel, QString());
    m_tciIqChannels.remove(channel);
    if (!panId.isEmpty()) { m_iqPanChannel.remove(panId); }
    // A late stop must never clear the replacement owner's pan or stream.
    if (current) {
        auto* pan = m_model->panadapter(panId);
        if (matchesPan && pan && (pan->daxiqChannel() == channel || !pan->daxiqChannel())) {
            m_model->requestPanIqBinding(pan, 0);
        }
        if (m_model && m_model->daxIqModel().streamRevision(channel) == revision) {
            m_model->daxIqModel().removeStream(channel);
        }
    }
}

// The DaxIqModel mutations below are called DIRECTLY, not via
// QMetaObject::invokeMethod(..., Qt::QueuedConnection) as the single-stream
// code they replace did. That deferral was not needed for thread safety —
// TciServer is constructed on the GUI thread alongside RadioModel
// (MainWindow_Session.cpp) — and dropping it is deliberate, so that
// ensureIqStream() can report whether the receiver was actually armed. The
// consequence to keep in mind when editing: the streamChanged reaper can now
// run reentrantly inside onTextMessage()/onClientDisconnected(). It only reads
// m_clients, never mutates it, which is what makes that safe.
void TciServer::reconcileIqStreams()
{
    QSet<int> receivers;
    for (const ClientState& cs : std::as_const(m_clients)) {
        receivers.unite(cs.iqReceivers);
    }
    for (int trx : receivers) {
        ensureIqStream(trx);
    }
}

void TciServer::releaseAllIqStreams()
{
    if (!m_model) {
        resetIqStreamBookkeeping();
        return;
    }
    for (int sliceId : std::as_const(m_hostIqSlices)) {
        m_model->setBackendSliceIqTap(sliceId, false);
    }
    m_hostIqSlices.clear();
    m_hostIqRate = 0;
    m_hostIqDecimators.clear();
    const QSet<int> owned = m_tciIqChannels;
    for (int channel : owned) {
        releaseIqChannel(channel);
    }
    // The same TciServer object is stopped and restarted by TciApplet (enable
    // toggle, port change), so a claim left behind here outlives the session
    // that made it.
    m_iqPanChannel.clear();
    m_tciIqChannels.clear();
    m_iqRevisions.clear();
}

void TciServer::resetIqStreamBookkeeping()
{
    // Release host taps BEFORE forgetting which slices hold them: once the
    // set is empty, an iq_stop or a client leaving during the outage has
    // nothing left to release, and the backend would keep copying IQ for a
    // subscriber that is gone. Turning a tap off needs no live receiver.
    // The logical subscriptions survive; reconcileIqStreams() re-arms them
    // when the slices return.
    if (m_model) {
        for (int sliceId : std::as_const(m_hostIqSlices)) {
            m_model->setBackendSliceIqTap(sliceId, false);
        }
    }
    m_hostIqSlices.clear();
    m_hostIqRate = 0;
    m_hostIqDecimators.clear();
    m_tciIqChannels.clear();
    m_iqRevisions.clear();
    m_iqPanChannel.clear();
}

int TciServer::achievedIqSampleRate() const
{
    // Host IQ: the rate the frames actually carry once decimated.
    if (m_hostIqRate > 0) {
        return hostIqOutputRate();
    }
    if (m_model) {
        QList<int> channels(m_tciIqChannels.cbegin(), m_tciIqChannels.cend());
        std::sort(channels.begin(), channels.end());
        for (int channel : std::as_const(channels)) {
            const DaxIqModel::IqStream& stream = m_model->daxIqModel().stream(channel);
            if (stream.exists) {
                return stream.sampleRate;
            }
        }
    }
    const int rate = effectiveIqSampleRate();
    return rate != 0 ? rate : m_iqSampleRate;
}

int TciServer::hostIqOutputRate() const
{
    return TciIqDecimator::outputRate(m_hostIqRate, m_iqSampleRate);
}

int TciServer::effectiveIqSampleRate() const
{
    return m_model ? m_model->daxIqModel().sampleRateForPreference(m_iqSampleRate)
                   : m_iqSampleRate;
}

void TciServer::announceEffectiveIqSampleRate()
{
    const int rate = effectiveIqSampleRate();
    if (rate == 0 || rate == m_announcedIqSampleRate) {
        return;
    }
    m_announcedIqSampleRate = rate;
    for (ClientState& cs : m_clients) {
        if (cs.protocol) {
            cs.protocol->setIqSampleRate(rate);
        }
    }
    broadcast(QStringLiteral("iq_samplerate:%1;").arg(rate));
}

// ── Waterfall row → TCI binary spectrum frames (type=4) ──────────────────────

void TciServer::onWaterfallRowReady(quint32 streamId, const QVector<float>& binsDbm,
                                    double lowMhz, double highMhz,
                                    quint32 timecode, qint64 emittedNs)
{
    Q_UNUSED(timecode); Q_UNUSED(emittedNs);

    bool anySpectrum = false;
    for (const auto& cs : m_clients) {
        if (cs.spectrumEnabled) { anySpectrum = true; break; }
    }
    if (!anySpectrum) return;

    const int nBins = binsDbm.size();
    if (nBins == 0) return;

    // Resolve waterfall streamId → TRX for multi-pan disambiguation.
    // Waterfall IDs are 0x42xx; each PanadapterModel knows its wfStreamId().
    int trx = 0;
    if (m_model) {
        for (auto* pan : m_model->panadapters()) {
            if (pan->wfStreamId() == streamId) {
                for (auto* s : m_model->slices()) {
                    if (s->panId() == pan->panId()) {
                        trx = m_trxMap.trxForSlice(m_model, s);
                        break;
                    }
                }
                break;
            }
        }
    }

    // TciAudioHeader (64 bytes) + float32 dBm bins.
    // type=4 (SPECTRUM, frozen AetherSDR extension; TCI 2.1 assigns 4 to LINEOUT_STREAM, #7474).
    // The legacy spectrum extension carries its edges in words 8 and 9.
    // Word 8 serves as the packet counter only in RX_AUDIO and TX_CHRONO.
    QByteArray frame(static_cast<int>(sizeof(TciAudioHeader)) + nBins * static_cast<int>(sizeof(float)),
                     Qt::Uninitialized);

    TciAudioHeader hdr{};
    hdr.receiver    = static_cast<quint32>(trx);
    hdr.format      = 3;      // float32
    hdr.length      = static_cast<quint32>(nBins);
    hdr.type        = 4;      // SPECTRUM (AetherSDR extension)
    hdr.channels    = 1;
    hdr.count       = static_cast<quint32>(lowMhz  * 1'000'000.0);
    hdr.reserved[0] = static_cast<quint32>(highMhz * 1'000'000.0);
    std::memcpy(frame.data(), &hdr, sizeof(hdr));

    auto* dst = reinterpret_cast<float*>(frame.data() + sizeof(hdr));
    std::memcpy(dst, binsDbm.constData(), nBins * sizeof(float));

    for (auto& cs : m_clients) {
        if (cs.spectrumEnabled)
            cs.socket->sendBinaryMessage(frame);
    }
}

// ── DAX channel management for TCI audio (#1331) ─────────────────────────────
//
// TCI receives pre-monitor DAX samples so that speaker mute
// doesn't kill TCI audio. We auto-assign a DAX channel to each slice that
// doesn't already have one, and release it when the last TCI audio client
// disconnects.

// True when the connected backend demodulates and modulates in this process
// (Hermes-Lite 2) rather than inside the radio. Such a backend has no DAX /
// VITA-49 data plane at all, so every DAX arrangement in this file is not just
// unnecessary but actively wrong — it would push Flex slice/transmit text at a
// radio that speaks HPSDR. Capability, not a family-name test.
bool TciServer::hostModulatingBackend() const
{
    return m_model && m_model->backendCapabilities().hostModulates;
}

int TciServer::freeDaxChannelForTci(const RadioModel& model)
{
    QSet<int> used;
    for (auto* sl : model.slices()) {
        if (sl->daxChannel() > 0) {
            used.insert(sl->daxChannel());
        }
    }
    // A program on the radio holding a slot keeps its channel (#7139):
    // giving it to our slice would take it off theirs.
    for (int ch = 1; ch <= 8; ++ch) {
        if (!used.contains(ch) && !model.daxChannelReserved(ch)) {
            return ch;
        }
    }
    return 0;
}

void TciServer::ensureDaxForTci()
{
    if (!m_model || !m_model->isConnected()) return;

    // In-process backends feed the typed per-slice bus bound by TciServer;
    // only DAX-capable sources need channel assignments.
    if (!m_model->daxReceive()) return;

    QSet<int> channelsNeeded;

    for (auto* s : m_model->slices()) {
        if (!s || !m_model->sliceMayBelongToUs(s->sliceId())) { continue; }
        if (s->daxChannel() == 0) {
            // Slice has no DAX channel — auto-assign one
            if (const int ch = freeDaxChannelForTci(*m_model); ch > 0) {
                qCInfo(lcCat) << "TCI: auto-assigning DAX channel" << ch
                              << "to slice" << s->sliceId() << "for TCI audio (#1331)";
                s->setDaxChannel(ch);
                m_tciDaxSlices.insert(s->sliceId(), ch);
                channelsNeeded.insert(ch);
            }
        } else {
            // Slice already has a DAX channel (from radio profile) —
            // still need to ensure a stream exists for it.
            channelsNeeded.insert(s->daxChannel());
        }
    }

    // Acquire channels from the central manager (#3305): it creates the radio
    // stream only for a channel's first holder (duplicates double the sample rate)
    // and reuses existing ones; acquire is idempotent. Don't re-assert dax_clients
    // here: re-asserting live bindings triggers dax=0/dax=<ch> churn (#4009); the
    // #1439 re-assert is a one-shot in RadioModel on `stream create`.
    if (m_model->daxReceive()) {
        for (int ch : channelsNeeded) {
            m_model->daxReceive()->acquireDaxChannel(
                ch, DaxConsumer::Tci, this);
        }
    }
    // Every audio_start lands here; rebinding keeps RX routable however the
    // re-acquire and the stream unregister are ordered (#6006).
    refreshRxBindings();
}

void TciServer::scheduleDaxRelease()
{
    // Debounce the DAX RX teardown. A TCP client drop is frequently transient:
    // WSJT-X throws a rig-control error (e.g. a vfo: echo delayed past its 2s
    // timeout by an ATU tune, or a profile-load band change) and reconnects
    // within ~2s. Tearing DAX RX down immediately turns that blip into
    // permanent silence (#3363 / #3476 / Tune-ATU). Defer it; a reconnecting
    // client that re-arms audio cancels the timer (cancelDaxRelease()), so the
    // stream survives and audio resumes with no recreate. If the radio actually
    // destroyed the streams meanwhile (profile slice recreate), the centralized
    // manager's removed-status recovery re-creates them (#3305).
    if (!m_daxReleaseTimer) { releaseDaxForTci(); return; }
    qCWarning(lcCat) << "TCI: last audio client gone — deferring DAX RX release"
                     << kDaxReleaseGraceMs << "ms (cancelled if a client reconnects)";
    m_daxReleaseTimer->start(kDaxReleaseGraceMs);
}

void TciServer::cancelDaxRelease()
{
    if (m_daxReleaseTimer && m_daxReleaseTimer->isActive()) {
        m_daxReleaseTimer->stop();
        qCWarning(lcCat) << "TCI: audio client (re)armed — cancelled pending DAX RX release; stream kept alive";
    }
}

void TciServer::rearmDaxForProfileLoad()
{

    if (!m_model || !m_model->isConnected()) {
        return;
    }

    bool hasAudioClient = false;
    for (const auto& cs : m_clients) {
        if (cs.audioEnabled) {
            hasAudioClient = true;
            break;
        }
    }
    if (!hasAudioClient) {
        return;
    }

    // Streams the profile load destroyed radio-side are re-created
    // automatically by the DAX channel manager's removed-status recovery
    // (#3305/#3476); we only need to refresh the routing cache and re-run the
    // slice policy (idempotent acquires).
    m_channelSlice.clear();
    m_channelTrx.clear();   // routing cache stale across a profile load (#3669)
    m_tciDaxSlices.clear();

    qCInfo(lcCat) << "TCI: profile load completed - re-arming DAX for active audio client";
    ensureDaxForTci();
}

void TciServer::releaseDaxForTci()
{
    if (!m_model) return;

    // DIAG (qCWarning so it survives default log levels): this is the path that
    // silences WSJT-X RX on a client disconnect / audio_stop. It ran invisibly
    // in the 26.6.2 repro because qCInfo(lcCat) is suppressed below warning.
    qCWarning(lcCat) << "TCI: releaseDaxForTci() releasing DAX RX —"
                     << m_tciDaxSlices.size() << "slice assignment(s);"
                     << "RX audio stops until the next audio_start re-arms it";

    // Release TCI's hold on every channel. The centralized manager removes a
    // radio-side stream only when the LAST holder releases (after a grace
    // window), so a channel the DAX bridge still uses survives — the
    // old "skip borrowed" bookkeeping, enforced structurally (#3305).
    if (m_model->daxReceive()) {
        m_model->daxReceive()->releaseAllDaxChannels(
            DaxConsumer::Tci, this);
    }
    m_channelSlice.clear();
    m_channelTrx.clear();   // routing cache stale once the channel holds are dropped (#3669)

    // Release DAX channel assignments we made
    const auto assigned = std::exchange(m_tciDaxSlices, {});
    for (auto [sliceId, channel] : assigned.asKeyValueRange()) {
        if (auto* s = m_model->slice(sliceId);
            s && s->daxChannel() == channel && m_model->sliceMayBelongToUs(sliceId)) {
            qCWarning(lcCat) << "TCI: releasing DAX channel from slice" << sliceId << "(#1331)";
            s->setDaxChannel(0);
        }
    }
}

} // namespace AetherSDR

#endif // HAVE_WEBSOCKETS

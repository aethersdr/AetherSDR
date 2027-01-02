#pragma once

#include "core/backends/SetupStatusObservation.h"

#include "core/TxGrantManager.h"
#include "core/SpotRequestQueue.h"
#include "core/SpectrumDecodeScale.h"
#include "core/ReceiveData.h"
#include "core/backends/IndependentTxControl.h"
#include "core/backends/AudioControlRequest.h"

#include "core/RadioMessageTypes.h"
#include "core/GuiClientRegistrationState.h"
#include "models/LicenseEntitlement.h"
#include "core/RadioDiscovery.h"
#include "core/RadioSettingsScope.h"  // RFC #4603 radio-scoped feature documents
#include "core/backends/GpsDelta.h"     // applyGpsChanges payload (aetherd 2.3)
#include "core/backends/MemoryDelta.h"  // applyMemoryChanges payload (aetherd 2.3)
#include "core/backends/ProfileDelta.h" // applyProfileChanges payload (aetherd 2.3)
#include "core/backends/RadioStatusObservation.h"
#include "core/backends/RadioDelta.h"   // applyRadioChanges payload (aetherd 2.3)
#include "core/backends/FrontEndOverload.h"
#include "core/backends/RadioCapabilities.h" // backendCapabilities() return type
#include "core/backends/IRadioBackend.h"     // backendHealthSnapshot() return type
#include "core/backends/SessionCommandGuard.h"
#include "core/backends/OfflineHealthSource.h" // health that survives disconnection

#include <QHostAddress>
#include "SmartLinkAccountModel.h"
#include "core/backends/flex/PanadapterStream.h"
#include "core/AppActivity.h"
#include "core/SleepInhibitor.h"
#include "core/DaxTxPolicy.h"
#include "core/DaxTxAudioPermit.h"
#include "core/backends/TxAudioOutput.h"
#include "core/backends/DaxTxStream.h"
#include "core/backends/DaxReceive.h"
#include "core/NetworkMtuPolicy.h"  // networkMtuParam(); Radio Setup's MTU range
#include "core/LocalMemoryBank.h"   // memory channels for a radio that has none
#include "core/DigitalVoiceWaveformTelemetry.h"
#include "core/backends/DigitalVoiceControl.h"
#include <QThread>
#include <chrono>
#include <array>
#include <optional>
#include "SliceModel.h"
#include "ClientTransverter.h"
#include "MeterModel.h"
#include "PanadapterModel.h"
#include "PanBandTransitions.h"
#include "ProfileLoadPanWriteQueue.h"
#include "TunerModel.h"
#include "AmpModel.h"
#include "TransmitModel.h"
#include "EqualizerModel.h"
#include "TnfModel.h"
#include "SpotModel.h"
#include "CwxModel.h"
#include "core/TxCoordinator.h"
#include "core/TxStripFacts.h"
#include "TxTimeoutGuard.h"
#include "DvkModel.h"
#include "StationAntenna.h"
#include "UsbCableModel.h"
#include "DaxIqModel.h"
#include "NavtexModel.h"
#include "FlexWaveformModel.h"
#include "DStarModel.h"
#include "MemoryEntry.h"
#include "ModelCapabilities.h"
#include "RadioStatusOwnership.h"
#include "DisplayInventoryPolicy.h"

#include <QObject>
#include <QPointer>
#include <QString>
#include <QList>
#include <QJsonObject>
#include <QHash>
#include <QMap>
#include <QSet>
#include <functional>
#include <atomic>
#include <memory>
#include <vector>
#include "core/backends/SessionCommandGuard.h"

#include <QTimer>
#include <QElapsedTimer>

namespace AetherSDR {
class ClientEq;
class TxController;
class SerialPortController;
struct TxBandDelta;
struct StreamStatusDelta;
struct InterlockStatusDelta;
class IAutoRfGainControl;


inline bool wsprSeamAudioRouteReady(bool armed, const RadioCapabilities& capabilities)
{
    return armed && capabilities.canTransmit
        && capabilities.takesTxAudioOverSeam;
}

class AprsDigipeaterModel;
struct BandStackEntry;
class IRadioBackend;   // aetherd RFC §5.5 radio-facing seam (owned via unique_ptr below)
class FlexBackend;     // transitional concrete alias for 2.3 status-decode driving
class HostCwTextEngine;

struct LicenseFeatureState {
    bool    seen{false};
    bool    enabled{false};
    QString reason;
};

// One reported band row's radio-owned TUNE RCA output suppression.
struct TuneOutputControlState {
    bool supported = false;
    bool haveValue = false;
    bool suppressed = false;
    bool pending = false;
    QString reason;
};

// RadioModel is the central data model for a connected radio.
// It owns the backend, processes incoming status messages,
// and exposes the radio's current state to the GUI via Qt properties/signals.
class RadioModel : public QObject {
    Q_OBJECT
    friend class FlexWanSessionTestAccess;

    Q_PROPERTY(QString name        READ name        NOTIFY infoChanged)
    Q_PROPERTY(QString model       READ model       NOTIFY infoChanged)
    Q_PROPERTY(QString version     READ version     NOTIFY infoChanged)
    Q_PROPERTY(bool    connected   READ isConnected NOTIFY connectionStateChanged)
    // NO txPower PROPERTY. There was one — READ txPower NOTIFY metersChanged —
    // over a member nothing in the tree ever assigned, so it advertised a
    // freshness it could not have: metersChanged fired and the value behind it
    // never moved. A property declaring NOTIFY over a constant is the specific
    // thing #4533 settled against. The measured quantity lives in MeterModel
    // and reaches automation as `get radio`.txPower through
    // MeterModel::fwdPowerIfLive(); the operator's REQUEST lives in
    // TransmitModel as `get transmit`.rfPower. (#5499 item 1)

public:
    explicit RadioModel(QObject* parent = nullptr);
    AprsDigipeaterModel* aprsDigipeater();
    ~RadioModel() override;

    // Compatibility stream for consumers still using the in-process audio path.
    PanadapterStream* panStream()   { return m_panStream; }
    // As it arrives, not as asked for: neither Opus nor reduced bandwidth.
    bool speakerAudioIsFloat32() const;
    // The radio-facing backend seam (aetherd RFC §5.5). Non-owning; used to wire
    // seam-native signals (e.g. a SimBackend's audioFrameReady) that don't flow
    // through PanadapterStream. Null before the first connect.
    IRadioBackend*    backend()     { return m_backend.get(); }

    DaxReceive* daxReceive() const { return m_daxReceive; }
    bool acquireDaxChannel(int channel, DaxConsumer who, const QObject* subscriber = nullptr);
    void releaseDaxChannel(int channel, DaxConsumer who, const QObject* subscriber = nullptr);
    void releaseAllDaxChannels(DaxConsumer who, const QObject* subscriber = nullptr);

    // Sub-models owned by RadioModel (main thread). (#502)
    MeterModel&       meterModel()       { return m_meterModel; }
    const MeterModel& meterModel() const { return m_meterModel; }

    // Proof of life per data class: ms since the last arrival, or -1 if none
    // ever arrived this session (distinct from "long ago"). Models keep their
    // last values after a session is revoked; this says whether data still flows.
    struct DataLiveness {
        qint64 spectrumMs = -1;   // scope sweeps / FFT frames
        qint64 audioMs    = -1;   // demodulated RX audio
        qint64 meterMs    = -1;   // any meter value at all
    };
    [[nodiscard]] DataLiveness dataLiveness() const;
    TunerModel&       tunerModel()       { return m_tunerModel; }
    TransmitModel&    transmitModel()    { return m_transmitModel; }
    EqualizerModel&   equalizerModel()   { return m_equalizerModel; }
    [[nodiscard]] bool applyClientGraphicEq(GraphicEqRequest::Path path, ClientEq& eq) const;
    TnfModel&         tnfModel()         { return m_tnfModel; }
    SpotModel&        spotModel()        { return m_spotModel; }
    CwxModel&         cwxModel()         { return m_cwxModel; }
    DvkModel&         dvkModel()         { return m_dvkModel; }
    NavtexModel&      navtexModel()      { return m_navtexModel; }
    UsbCableModel&    usbCableModel()    { return m_usbCableModel; }
    // True while a cable edit still has its status request to send.
    bool usbCableStatusPending() const { return m_usbCableStatusTimer.isActive(); }
    DaxIqModel&       daxIqModel()       { return m_daxIqModel; }
    void enableDaxIqOutputs() { m_daxIqModel.enableOutputs(); }
    // Whether any program, this one or another, streams IQ from the panadapter.
    [[nodiscard]] bool panHasIqStream(const QString& panId, int channel) const;
    FlexWaveformModel& flexWaveformModel() { return m_flexWaveformModel; }
    DStarModel&        dstarModel()        { return m_dstarModel; }
    void enableDigitalVoiceHelper() { m_digitalVoiceHelperEnabled = true; }
    bool canStartDigitalVoice() const;
    bool startDigitalVoice(QString* reason = nullptr);
    void stopDigitalVoice(bool waitForExit = false);
    const DigitalVoiceWaveformMetrics& digitalVoiceWaveformMetrics() const;
    DigitalVoiceWaveformHealth digitalVoiceWaveformHealth() const;
    QString digitalVoiceWaveformHealthName() const;
    QString digitalVoiceWaveformHealthDetail() const;
    // Power amplifier (PGXL / any non-TGXL amp the radio proxies). Extracted
    // from RadioModel (#4094); consumers bind it like the other sub-models.
    AmpModel&         amplifier()        { return m_amplifier; }
    const AmpModel&   amplifier() const  { return m_amplifier; }

    // Getters
    QString name()    const { return m_name; }
    QString model()   const { return m_model; }
    QString version() const { return m_version; }
    // Backend-supplied word for what `version` IS ("Gateware" on an HL2),
    // empty when the bare value speaks for itself. Display only — version()
    // stays the unadorned token that rigctl and the bridge serve.
    QString versionLabel() const { return m_versionLabel; }
    bool isConnected() const;
    // While a new diversity slice gets the first one's volume: not the operator's.
    bool isMatchingDiversityChild() const { return m_matchingDiversityChild; }
    // The backend's last radioSpeakerAudioReported() this session; unknown until then.
    std::optional<bool> reportedRadioSpeaker() const { return m_reportedRadioSpeaker; }
    TuneOutputControlState tuneOutputControl(int bandId) const;
    void requestTuneOutputSuppression(int bandId, bool suppressed);

    // "Prevent system sleep while connected" (#1420), on unless the operator
    // turned it off (#6192). Setting it takes or drops the sleep block on the
    // session already connected, not only from the next connect.
    static bool sleepInhibitWhileConnected();
    void setSleepInhibitWhileConnected(bool on);

    // Firmware-upload retry barrier (#5572). A dispatched firmware upload has
    // no attempt identifier in the `file update` status, so a late failure from
    // a previous attempt cannot be told apart from a fresh one on the same
    // command session. The barrier therefore has to outlive the uploader, and
    // the uploader is parented to RadioSetupDialog — which carries
    // WA_DeleteOnClose, so closing the window would otherwise drop the barrier
    // and hand the operator exactly the ambiguous retry it exists to forbid.
    // It lives here because the connection is what it is really keyed to: only
    // a genuine disconnect→reconnect clears it (see setConnected()).
    bool firmwareRetryBlocked() const;
    void blockFirmwareRetryUntilReconnect() { m_firmwareRetryBlocked = true; }
    // Only for an outcome the radio itself settled (`file update failed=`),
    // which leaves nothing pending to misattribute to the next attempt.
    void clearFirmwareRetryBlock();
    // "idle" / "connecting" / "connected" — the bridge's third value, so a
    // caller can tell a connect that is working from one that is not happening
    // at all. `isConnected()` is unchanged (#5413 item 3). Derived from
    // isConnected() and isConnectAttemptInFlight() below — one lifecycle, not
    // a second one owned by this field.
    QString connectState() const;
    // True from the moment a connect is requested until it lands, fails, or is
    // abandoned. isConnected() alone cannot express "still working": it is
    // false both before an attempt starts and while one is in flight, which is
    // why the bridge's `connect wait` could not tell a timeout worth retrying
    // from one that never had a chance (#4912). The HL2 makes the gap wide —
    // Hl2Backend::connectRadio() parks the request in m_queuedConnect behind
    // the DSP open and re-drives it from finishDspSetup(), and nothing about
    // that queue reaches this model, so no signal fires for seconds.
    bool isConnectAttemptInFlight() const { return m_connectAttemptActive || (m_backend && m_backend->connectionClosing()); }
    bool fullDuplexEnabled() const { return m_fullDuplex; }
    void setFullDuplex(bool on) { m_fullDuplex = on; emit infoChanged(); }
    bool transmitFrequencyCheck() const { return m_transmitFrequencyCheck; }
    void setTransmitFrequencyCheck(bool on);
    bool  isRadioTransmitting() const { return m_radioTransmitting; }
    // Unkey requested but not yet settled: RF can still be up, although
    // isRadioTransmitting() is already false.
    bool  isRadioUnkeying() const { return m_interlockState == QLatin1String("UNKEY_REQUESTED"); }
    // Only a fresh radio idle report after this stop leaves the queue confirms it.
    quint64 stopTuneForRestore();
    bool tuneStopConfirmed(quint64 receipt) const;
    // True from a session's teardown until the next connect: transmit
    // admission is closed for that whole span.
    bool  isTxSessionClosing() const { return m_txSessionClosing; }
    // True when the interlock's tx_client_handle is this client (or has
    // never been reported) — false only when another client provably owns
    // the transmitter. See the interlock status parse.
    bool  txOwnedByUs() const { return m_txOwnedByUs; }
    // Whether our transmission was started by the radio's VOX: no request of ours
    // and no PTT switch stands behind it.
    bool  txKeyedByVox() const;
    // True while the local operator is keying a phone/data mode (MOX/PTT/VOX/
    // tune), false for TCI-hardware, DAX, and CW transmits. See
    // operatorTransmitChanged().
    bool  isOperatorTransmitting() const { return m_operatorTransmitting; }
    // What is keyed is PTT for a live microphone, here or at the radio: not a program's
    // or a recording's own audio, nor CW or another keyer.
    bool ownedHardwarePtt() const;
    bool  pttForMicrophone() const;
    QStringList antennaList() const { return m_antList; }
    QString antennaAlias(const QString& token) const;
    QString antennaDisplayName(const QString& token,
                               bool includeTokenForDisambiguation = false) const;
    QString antennaShortDisplayName(const QString& token, int maxChars = 6) const;
    QMap<QString, QString> antennaAliases() const;
    bool antennaAliasNeedsDisambiguation(const QString& token,
                                         const QStringList& tokens) const;
    void setAntennaAlias(const QString& token, const QString& alias);
    void clearAntennaAlias(const QString& token);
    QStringList knownAntennaTokens() const;
    // knownAntennaTokens() for an RX antenna menu. With IndependentTxAntenna
    // declared (#4954) a token only the TX side publishes is not a receive input.
    QStringList rxAntennaMenuTokens() const;
    QString serial()       const;
    QString chassisSerial() const { return m_chassisSerial; }
    // The operator's callsign, from the radio when it has one and from the
    // client-side station setting when it does not. Only a Flex stores one
    // (discovery/`info`, written by `radio callsign`). The callsign belongs to
    // the operator, so the fallback is one station-wide key (unlike the
    // per-radio nickname). The radio's own value always wins when present.
    QString callsign() const;
    // Persist the operator's callsign client-side and publish it. Safe to call
    // on any family; on a Flex the caller is additionally responsible for
    // sending `radio callsign` so the radio's own copy stays in step.
    void setStationCallsign(const QString& callsign);
    QString nickname()     const { return m_nickname; }
    ReceiveDispatch requestRadioNickname(const QString& nickname,
                                         IRadioBackend::NicknameCompletion completion = {});
    QString region()       const { return m_region; }
    std::optional<int> iaruRegion() const { return m_iaruRegion; }
    int     rttyMarkDefault() const { return m_rttyMarkDefault; }
    QString radioOptions() const { return m_radioOptions; }
    RadioInfo lastRadioInfo() const { return m_lastInfo; }

    // License info (populated from "sub license all" responses)
    QString licenseRadioId()        const { return m_licenseRadioId; }
    QString licenseExpirationDate() const
    {
        return m_licenseSubscription.expiration.isValid()
            ? m_licenseSubscription.expiration.date().toString(QStringLiteral("MM/dd/yyyy"))
            : QString();
    }
    QString licenseMaxVersion()     const { return m_licenseMaxVersion; }
    QString licenseSubscription()   const
    {
        return m_licenseSubscription.label(QDateTime::currentDateTime());
    }
    // CW Autotune (`slice auto_tune`) is a SmartSDR+ feature the radio keeps
    // after the subscription lapses; see LicenseEntitlement.h.
    bool cwAutotuneLicensed() const;
    LicenseFeatureState licenseFeature(const QString& name) const;
    bool licenseFeatureSeen(const QString& name) const;
    // The radio refused a dvk command as unlicensed (50004001); the reliable
    // DVK entitlement signal, since `dvk … enabled=` is always 1. Changes emit
    // licenseFeaturesChanged() like the other entitlement inputs.
    bool dvkLicenseRefused() const { return m_dvkModel.licenseRefused(); }
    bool licenseFeatureEnabled(const QString& name) const;
    // While a profile loads, writes to the radio's state are dropped.
    bool profileLoadRadioStateWritesHeld() const;
    QString licenseFeatureReason(const QString& name) const;
    QString autoAgcThresholdUnavailableReason(const SliceModel* slice) const;
    // Empty when the radio has this noise filter and has not reported it
    // unlicensed. A license the radio has not reported leaves it available.
    QString radioNoiseFilterUnavailableReason(
        RadioCapabilities::RadioNoiseFilterControl::Filter filter,
        const RadioCapabilities* snapshot = nullptr) const;
    // Empty when the radio can take a noise floor range for its panadapters.
    QString panNoiseFloorRangeUnavailableReason() const;

    QString ip()          const { return m_ip; }
    QString netmask()     const { return m_netmask; }
    QString gateway()     const { return m_gateway; }
    QString networkName() const { return m_networkName; }
    QString mac()         const { return m_mac; }
    bool    enforcePrivateIp() const { return m_enforcePrivateIp; }

    // GPS data
    QString gpsStatus()    const { return m_gpsStatus; }
    GpsFixState gpsFixState() const { return m_gpsFixState; }
    // Uses legacy backend validity with a no-fix veto; no separate time-valid bit is reported.
    bool gpsTimeValid() const
    {
        return m_gpsPositionValid && m_gpsFixState != GpsFixState::NoFix;
    }
    bool    gpsPositionValid() const
    {
        return m_gpsPositionValid && m_gpsFixState != GpsFixState::NoFix
            && m_gpsFixState != GpsFixState::TimeOnly;
    }
    QString gpsSource()    const { return m_gpsSource; }
    int     gpsTracked()   const { return m_gpsTracked; }
    int     gpsVisible()   const { return m_gpsVisible; }
    QString gpsGrid()      const { return m_gpsGrid; }
    QString gpsAltitude()  const { return m_gpsAltitude; }
    QString gpsLat()       const { return m_gpsLat; }
    QString gpsLon()       const { return m_gpsLon; }
    QString gpsTime()      const { return m_gpsTime; }
    QString gpsDate()      const { return m_gpsDate; }
    QString gpsSpeed()     const { return m_gpsSpeed; }
    QString gpsTrack()     const { return m_gpsTrack; }
    QString gpsFreqError() const { return m_gpsFreqError; }
    QString gpsNtpServerAddress() const;
    bool gpsNtpEnabled() const { return m_gpsNtpEnabled; }
    QString gpsNtpServer() const { return m_gpsNtpServer; }
    bool gpsTimeCorrectionEnabled() const { return m_gpsTimeCorrectionEnabled; }
    QString gpsNtpSyncStatus() const { return m_gpsNtpSyncStatus; }
    void setGpsNtpEnabled(bool on);
    void setGpsNtpServer(const QString& address);
    void setGpsTimeCorrectionEnabled(bool on);
    void requestGpsNtpSync();

    // Max slices reported by radio
    int maxSlices() const {
        // Keep the last reported slice limit during reconnect. A backend
        // without a current positive count uses the existing estimate.
        if (m_backend && m_backend->receiverTopology().capacity == ReceiverTopology::Capacity::Backend) {
            const int reported = m_backend->capabilities().maxSlices;
            if (reported > 0) { return reported; }
        }
        return m_maxSlices;
    }
    static int maxSlicesForModel(const QString& model);

    // Per-model feature flags from the central ModelCapabilities table.
    // First consumer is the band selector (#695); future model-conditional
    // UI should pull from here rather than adding more model.contains()
    // checks.
    ModelCapabilities capabilities() const {
        return capabilitiesFor(m_model);
    }

    // The live BACKEND's capabilities (RadioCapabilities: canTransmit, canReboot,
    // sample rates, …). Distinct from capabilities() above, which is the
    // FlexLib-derived model table. Use this for anything the backend/seam owns —
    // e.g. TX capability and reboot support, which differ by radio family (#4448).
    // Non-inline: IRadioBackend is only forward-declared here.
    RadioCapabilities backendCapabilities() const;

    // Start or stop backendSliceIqFrameReady for one slice; false when the
    // backend has no raw IQ of its own (IRadioBackend::setSliceIqTap).
    bool setBackendSliceIqTap(int sliceId, bool on);

    // The connected backend's health/status registers, for the Radio Health
    // dialog. Empty when no backend is connected or the family reports none —
    // which the dialog renders as "this radio reports no health registers"
    // rather than as an empty table.
    IRadioBackend::HealthSnapshot backendHealthSnapshot() const;

    // Health that survives disconnection, separate from backendHealthSnapshot()
    // because every backend blanks its rows when not talking to the radio
    // (e.g. while another client holds it). Families declare sources via
    // OfflineHealthRegistry::declare; no family is named here. Not const:
    // reading the rows is the demand signal that restarts the polling window.
    [[nodiscard]] IRadioBackend::HealthSnapshot offlineHealthRows();

    // Whether an offline health source exists in this session at all. The gate
    // a family-agnostic consumer asks before merging these rows into a snapshot
    // — without it a Flex or Icom `health` grows another family's attribution
    // keys.
    [[nodiscard]] bool hasOfflineHealth() const
    {
        return m_offlineHealth != nullptr;
    }

    // Which family's instrument is currently held, or empty when none is. The
    // caller needs it for `telemetry target off`, which names no radio and so
    // has no address to resolve a family from.
    [[nodiscard]] QString offlineHealthFamily() const
    {
        return m_offlineHealthFamily;
    }

    // Why an aim was refused. TWO reasons, because a caller that cannot tell
    // them apart retries the one it cannot fix: "you are connected" is worth a
    // retry after disconnecting and "this family has no such instrument" never
    // is.
    enum class OfflineAimResult { Ok, FamilyDeclaresNone, SessionConnected };

    // Aim the offline source at a radio WITHOUT connecting. `family` is the
    // target radio's family (from discovery), not this session's. A null
    // address stops the poller and releases the source. Never connects, never
    // writes to the radio, never changes this session's family.
    OfflineAimResult setOfflineHealthTarget(const QString& family,
                                            const QHostAddress& addr);

    // Bands the radio itself declared via the optional discovery/status
    // key "bands=2m,440,23cm" (names validated against BandDefs).  Empty
    // for real Flex radios — the band UI then falls back to the model
    // capability flags.  Lets a gateway presenting non-Flex hardware
    // (e.g. an Icom IC-9700 shown as a FLEX-6700) offer its true band
    // set rather than the impersonated model's.
    QStringList declaredBands() const { return m_declaredBands; }

    // True for radios with the extended firmware DSP filters (NRL, NRS, RNN,
    // NRF): BigBend/DragonFire platforms (8400, 8600, AU-/ML-/MLS-/CL-/CLS-,
    // RT-2122), not the 6000 series (#2177). The connected backend's
    // RadioCapabilities::hasExtendedDsp is authoritative; the FlexLib
    // ModelCapabilities table is the fallback only when disconnected.
    bool hasExtendedDspFilters() const;

    // Whether the RADIO runs its own NR/NB/ANF family (NR, NB, ANF, NRL, ANFL,
    // ANFT, APD, WNB) per RadioCapabilities::hasRadioSideDsp. Permissive
    // (true) when disconnected. Says nothing about the host-side modules
    // (NR2/NR4/MNR/BNR/DFNR/RN2), which work on any family.
    bool hasRadioSideDsp() const;
    // Narrower claims under hasRadioSideDsp() (see the capability struct).
    // hasLmsNoiseFilters() and hasAudioPeakingFilter() are permissive when
    // disconnected (existing controls must not blink on unplug);
    // hasManualNotch() is not, so MN never appears before a backend claims it
    // (Flex notches with TNFs instead).
    bool hasLmsNoiseFilters() const;
    bool hasAudioPeakingFilter() const;
    bool hasManualNotch() const;
    // Whether THIS HOST blanks impulse noise in the radio's IQ
    // (RadioCapabilities::hasHostNoiseBlanker). Non-permissive on the same
    // reasoning as hasManualNotch(): it can only add the NB button.
    bool hasHostNoiseBlanker() const;
    // The backend's automatic receive-gain control (AutoRfGainControl.h), or
    // nullptr with no radio or none offered. One interface handle instead of
    // forwarders keeps the control's vocabulary behind the seam. Not permissive
    // on disconnect: it can only add a control. Borrowed, never cached — the
    // pointer dies with the backend.
    IAutoRfGainControl* autoRfGain() const;

    // The last front-end state the backend published, for a view that is built
    // or shown after the radio has already said something. Default-constructed
    // (Unobserved) before any radio speaks and after a disconnect, which is the
    // honest answer rather than a stale Clean.
    [[nodiscard]] AetherSDR::FrontEndOverload frontEndOverload() const
    {
        return m_frontEndOverload;
    }
    // The filter widths the radio declares, narrowest first, or an EMPTY list
    // when it declares none. Empty is the permissive answer here — it means
    // "use the operator's own presets", which is what every radio without a
    // fixed IF ladder wants and what a disconnected app should show.
    QList<int> radioFilterWidthsHz() const;
    RxFilterControl radioFilterControl(int sliceId = -1) const;
    void selectRadioFilterPreset(int sliceId, int presetId);
    // Whether the RADIO computes the waterfall black level per tile
    // (RadioCapabilities::hasRadioSideWaterfallAutoBlack) — the HW position of
    // the Display panel's Black Level button. Same permissive disconnected rule.
    //
    // Says nothing about auto-black itself: the client-side (SW) estimate works
    // on every family and is never gated on this.
    bool hasRadioSideWaterfallAutoBlack() const;
    // Whether the RADIO has a CW text buffer/keyer (hasRadioSideCwKeyer) and a
    // voice keyer (hasVoiceKeyer); permissive when disconnected. Every cwx/dvk
    // entry point (macros, MQTT, TCI, rigctl, SmartCAT KY, bridge) bypasses
    // MainWindow's gate and must ask here, returning an error when absent.
    // Says nothing about CW keying itself, which works without a text buffer.
    // hasVoiceKeyer is also false for a session whose firmware refused the
    // DVK API (DvkModel::unsupported(), #7156); a change emits
    // licenseFeaturesChanged().
    bool hasRadioSideCwKeyer() const;
    // Whether THIS HOST can key CW text on the connected radio: no radio-side
    // buffer, but a transmit-capable backend that keys host-timed elements
    // (hostCwKeyingControl engaged). False when disconnected, unlike hasRadioSideCwKeyer().
    bool hasHostCwTextKeyer() const;
    // Send-time preflight for host-keyed text, as pure reads with no interlock
    // notice. Each element still passes the per-edge gates of a paddle.
    // BreakInOffUnkeyed: break-in is off and this host holds no MOX/PTT
    // (TransmitModel::isTransmitting()), so the backend would not raise MOX
    // and the text would play to an unkeyed radio. Tuning: TUNE is active, and a
    // CW key-down is refused while tuning (TransmitModel::admitsCwxSend()).
    enum class HostCwTextRefusal { None, Unsupported, NoTxSlice, NotCwMode, ReceiveOnlyMode, Inhibited,
                                   Tuning, BreakInOffUnkeyed };
    HostCwTextRefusal hostCwTextRefusal() const;
    // "Can this radio send CW text?": hasRadioSideCwKeyer() || hasHostCwTextKeyer(),
    // so it keeps the permissive disconnected rule. The one check every text-CW
    // surface asks once it can reach the host engine (#7146).
    bool hasCwTextKeyer() const;
    bool hasCwTextProgress() const;
    bool hasCwTextStoredMacros() const;
    int cwTextStoredMacroCount() const;
    int cwTextMaxMacroChars() const;
    void requestCwStoredMacros(bool force = false);
    int cwTextMinWpm() const;
    int cwTextMaxWpm() const;
    QString cwTextValidationError(const QString& text) const;
    bool hasVoiceKeyer() const;
    // Whether this radio has DAX audio/IQ channels. Same permissive
    // disconnected rule as hasRadioSideDsp(): with nothing attached there is
    // nothing to be honest about, and blanking the controls on unplug would look
    // like a fault rather than a fact about the radio.
    bool hasDaxStreams() const;
    // Whether the connected radio declares a transmit monitor (MON on/volume)
    // or voice-operated transmit (VOX on/level/delay): RadioCapabilities::
    // txMonitorControl / voxControl. Same permissive disconnected rule as
    // hasDaxStreams(). Where false, the TCI, CAT, shortcut and MIDI roads to
    // those controls refuse instead of flipping a model value nothing consumes.
    bool transmitMonitorAvailable() const;
    bool voxAvailable() const;

    // True for 2-SCU radios that support diversity RX, from the FlexLib-sourced
    // ModelCapabilities table (Principle I).  Replaces the hand-maintained
    // contains("6500")|... checks, which wrongly enabled diversity on the
    // single-SCU FLEX-6500 and omitted the ML-/MLS-/CL-/CLS- dual-SCU models.
    bool isDiversityAllowed() const {
        return capabilitiesFor(m_model).isDiversityAllowed;
    }

    // Max panadapters supported by this radio model.  Panadapter capacity
    // tracks the radio's SCU/slice capacity (identical across every current
    // model), so this comes from the same FlexLib-sourced ModelCapabilities
    // table (Principle I) rather than an ad-hoc contains() list — the old list
    // omitted the dual-SCU ML-/MLS-/CL-/CLS- models, capping them at 2 pans
    // instead of 4.  Examples: FLEX-6700 -> 8; 6600/6500/8600/AU-520/ML/CL -> 4;
    // 6300/6400/8400/AU-510/RT-2122 -> 2.
    int maxPanadapters() const {
        // Non-Flex capacity comes from the backend, including zero for a
        // radio with no scope. The FlexLib model table is not a fallback for
        // another family's declared capacity.
        if (m_backend && m_backend->receiverTopology().capacity == ReceiverTopology::Capacity::Backend) {
            return m_backend->capabilities().maxPanadapters;
        }
        // What the radio said in its discovery packet beats a per-model
        // estimate: the table is keyed off the model string and is the same for
        // every radio of that kind, while this is what THIS radio reports for
        // its own hardware and licence. 0 means it never said (older firmware,
        // or a connect by IP with no discovery packet), and then the table is
        // still the best answer available. (#5594 item 3)
        if (m_maxPanadapters > 0)
            return m_maxPanadapters;
        return capabilitiesFor(m_model).maxSlices;
    }

    // Panadapter bandwidth limits by radio model (MHz).
    // Values from SmartSDR TCP packet captures (#1385).
    // Dual-SCU: 6700, 8600. Single-SCU: 6300, 6400, 6500, 6600, 8400.
    double maxPanBandwidthMhz() const {
        if (m_model.contains("6700") || m_model.contains("8600"))
            return 14.745601;
        if (m_model.contains("6500"))
            return 14.745601;
        // 6300, 6400, 6600, 8400, Aurora: single SCU
        return 5.4;
    }
    // Span limits for zooming ONE pan: the backend-reported limits when known,
    // else the Flex model-string table (only a guess for non-Flex radios).
    // Every zoom path (wheel, drag, keyboard, MIDI) must clamp through here.
    double panMinBandwidthMhz(const QString& panId) const {
        const PanadapterModel* pan = panadapter(panId);
        if (pan && pan->bandwidthLimitsKnown())
            return pan->minBandwidthMhz();
        return minPanBandwidthMhz();
    }
    double panMaxBandwidthMhz(const QString& panId) const {
        const PanadapterModel* pan = panadapter(panId);
        if (pan && pan->bandwidthLimitsKnown())
            return pan->maxBandwidthMhz();
        return maxPanBandwidthMhz();
    }

    double minPanBandwidthMhz() const {
        if (m_model.contains("6700") || m_model.contains("8600"))
            return 0.001230;
        if (m_model.contains("6500"))
            return 0.004920;
        // 6300, 6400, 6600, 8400, Aurora
        return 0.004920;
    }

    // Oscillator / RX settings
    QString oscState()     const { return m_oscState; }
    QString oscSetting()   const { return m_oscSetting; }
    bool    oscLocked()    const { return m_oscLocked; }
    bool    extPresent()   const { return m_extPresent; }
    bool    gpsdoPresent() const { return m_gpsdoPresent; }

    // True when this unit has a GPS position source: FLEX-8000 class (8400,
    // 8600) and Aurora by model, a live oscillator presence flag, or a `gps`
    // status object reporting data. The live signals cover optional GPSDOs on
    // 6000-series radios without turning the family-level capability into a
    // per-unit presence claim.
    bool hasGpsHardware() const {
        const RadioCapabilities caps = backendCapabilities();
        return (isConnected() && caps.hasGpsLocation && !caps.hasGpsFrequencyReference)
               || m_model.contains("8400") || m_model.contains("8600")
               || m_model.startsWith("AU-")
               || m_gpsdoPresent
               || (!m_gpsStatus.isEmpty()
                   && m_gpsStatus != QLatin1String("Not Present"));
    }
    // Settings needs a hardware-presence answer across families. Flex's backend
    // declaration is intentionally coarse (the family can carry an optional
    // GPSDO), so retain the live per-unit check above there. Other backends use
    // their model profile for fixed hardware such as the IC-705's internal GPS.
    bool hasGpsSetupHardware() const {
        const RadioCapabilities caps = backendCapabilities();
        return caps.hasGpsHardware
               && (!caps.gpsHardwareRequiresPresence || hasGpsHardware());
    }
    bool    tcxoPresent()  const { return m_tcxoPresent; }
    bool    binauralRx()   const { return m_binauralRx; }
    bool    cwxActive()    const { return m_cwxActive; }
    // #5422: physical paddle state from the admission points (MainWindow /
    // serial slot), so the TUNE-start refusal cannot slip through the gap
    // between two iambic elements when m_cwKeyActive is momentarily false.
    void    setCwPaddleHeld(bool held) { m_cwPaddleHeld = held; }
    // Each paddle source's held state per input (keyboard, serial, scoped
    // controller); its last release releases the time-out latch.
    void setProducerCwPaddleHeld(const TxCoordinator::Request& input, bool held);
    bool producerCwPaddleHeld(const TxCoordinator::Request& anyRequestOfProducer) const;
    void    setBinauralRx(bool on);  // optimistic update + radio command
    bool    muteLocalWhenRemote() const { return m_muteLocalWhenRemote; }
    bool    autoSave() const { return m_autoSave; }
    int     freqErrorPpb() const { return m_freqErrorPpb; }
    double  calFreqMhz() const { return m_calFreqMhz; }

    // Audio output
    int     lineoutGain()    const { return m_lineoutGain; }
    // The level of the output the operator hears, on every family: the PC sink's
    // MasterVolume with PC Audio on, this model's line-out gain with it off.
    [[nodiscard]] int activeOutputVolumePercent() const;
    bool    lineoutMute()    const { return m_lineoutMute; }
    int     headphoneGain()  const { return m_headphoneGain; }
    bool    headphoneMute()  const { return m_headphoneMute; }
    bool    frontSpeakerMute() const { return m_frontSpeakerMute; }
    void setLineoutGain(int v);
    void setLineoutMute(bool m);
    void setHeadphoneGain(int v);
    void setHeadphoneMute(bool m);
    void setFrontSpeakerMute(bool m);
    QHostAddress radioAddress() const { return m_lastInfo.address; }

    int     filterSharpnessVoice()     const { return m_filterVoice; }
    bool    filterSharpnessVoiceAuto() const { return m_filterVoiceAuto; }
    int     filterSharpnessCw()        const { return m_filterCw; }
    bool    filterSharpnessCwAuto()    const { return m_filterCwAuto; }
    int     filterSharpnessDigital()   const { return m_filterDigital; }
    bool    filterSharpnessDigitalAuto() const { return m_filterDigitalAuto; }

    // Global profiles
    QStringList globalProfiles() const { return m_globalProfiles; }
    QString activeGlobalProfile() const { return m_activeGlobalProfile; }
    void loadGlobalProfile(const QString& name);
    void buildBackend();   // RFC #4288 Route A: create + wire m_backend (Sim/Flex)
    void resetPanState();

    // Whether this session has a Flex transport. All controls still enter
    // through typed backend intents; this does not expose a wire writer.
    bool hasCommandPlane() const { return m_backend && m_backend->hasCommandPlane(); }
    // The slice's tuning step, applied on the client when the radio has no
    // command plane to carry `slice set <n> step=`. Returns false, doing
    // nothing, when a command plane exists: the typed backend request sets it and
    // the radio's status echo sets the step.
    bool applyClientOwnedSliceStep(int sliceId, int hz);

    // The receiver's own NR and ANF in a slice mode. A ReceiveDspControl record
    // decides when the backend declares one (HL2, ANAN, RTL); hasRadioSideDsp
    // decides only without one. Fails open with no backend. Without a record,
    // ANF is also there wherever a command plane exists: the Demo's synthetic
    // connection answers `anf=`.
    bool radioSideNoiseReductionAvailable(const QString& mode) const;
    bool radioSideAutoNotchAvailable(const QString& mode) const;
    // These return false, leaving the model untouched, where the radio lacks
    // the control (the predicates above, hasAmCarrierLevel); the caller says so.
    // NR/ANF OFF is accepted there: it is already true.
    bool requestRadioNoiseReduction(SliceModel* slice, bool on);
    bool requestRadioAutoNotch(SliceModel* slice, bool on);
    bool requestAmCarrierLevel(int level);

    // The caller supplies its tuning policy; the engine owns the remaining
    // recall sequence and fences it to the original slice, pan and session.
    void recallBandStack(SliceModel* slice, BandStackEntry entry,
                         const std::function<void(SliceModel*, double)>& tune);

    // Radio-side recording is `slice set <n> record=/play=` on the slice's
    // command plane. Without one there is no radio-side recorder to reach, so
    // "Radio Side" falls back to the client recorder instead of a button that
    // latches and records nothing.
    bool radioSideRecordingReachable() const { return hasCommandPlane(); }

    // Settle which store owns the memory cache for the session being started.
    // Read-only radio snapshots are ingested into the local bank; only a native
    // writable store takes exclusive ownership.
    void syncMemoryStoreForSession();
    // Push the loaded bank into m_memories, emitting per-slot memoryChanged so
    // the browse panel and the panadapter memory-spot feed populate exactly as
    // they do from a Flex's memory-status dump.
    void publishLocalMemories();
    // Apply a stored channel to the active slice. This is what `memory apply`
    // does on a Flex; with no radio to do it, the model drives SliceModel's
    // operator-issue setters so the change routes through the backend seam.
    bool recallCachedMemory(int index);
    void createAudioStream();
    // An operator CLICK on the PC Audio button. On a radio with network
    // modulation routing this asks the radio to switch its voice-mode input.
    void setPcAudioEnabled(bool on);
    // Publishes the client's PC Audio state so the backend can decide whether
    // to select the network voice input and advise on mismatches.
    void notePcAudioEnabled(bool on);
    bool autoSelectNetworkModulation() const;
    bool setAutoSelectNetworkModulation(bool enabled);
    bool ensureDaxTxStream(DaxTxRequestReason reason);
    // Await only allocation and radio selection of this input's absent stream.
    // Existing deselected streams require an explicit stream-selection action.
    bool prepareTciDaxTxStream(const TxCoordinator::Request& input,
                               const DaxTxAudioPermit& captured,
                               std::function<void(const DaxTxAudioPermit&)> completion);
    QJsonObject daxTxOwnershipSnapshot() const;
    // What the model knows about each stage of the DAX TX chain, for
    // DaxTxChain::build(): the stream, its radio-reported owner and selection,
    // another client's selected dax_tx stream if there is one, the radio's
    // `transmit dax` flag and the interlock's transmit state (#4640).
    QJsonObject daxTxChainState() const;
    QString daxTxOwnershipUnavailableReason(bool take) const;
    bool requestDaxTxOwnership(bool take);
    // Radio-confirmed, on this thread. AudioEngine::txStreamId() follows it through a
    // queued call, so a producer waiting for the stream asks this.
    bool daxTxStreamReady() const;
    bool microphoneStreamReady() const
    {
        return m_txAudioSession.output && m_txAudioSession.microphone.current();
    }
    quint32 daxTxStreamId() const { return daxTxStreamReady() ? m_daxTxStreamId : 0; }
    // A DAX-audio key-up refused because this client's dax_tx stream is
    // confirmed deselected tells the operator why, as an interlock notice and
    // a log line (#4640). `requester` names who asked ("TCI", "DAX"). Silent,
    // and false, while the stream is absent, being selected or unconfirmed, or
    // being created, unless `createdForThisKeyUp` and the radio reported tx=0.
    bool noticeDaxTxKeyRefused(const QString& requester, bool createdForThisKeyUp = false);
    // The radio's `transmit dax` flag is ONE bit for the whole radio, shared
    // with every client: it picks DAX TX or the microphone as the source of
    // the next transmission. Every in-process producer that needs it on holds
    // it here rather than saving and restoring it itself, so two producers
    // whose holds overlap cannot hand it back out of order (#6538, #6579).
    // Same shape as PanadapterStream's DAX RX holder table (#3305):
    //   first hold    -> remember the flag, then set dax=1
    //   later holds   -> set dax=1 again only if something turned it off
    //   last release  -> once the radio is in RX, put back what the first
    //                    hold found, but only while the flag is still the 1
    //                    a hold set; if the operator or another client turned
    //                    it off meanwhile, theirs is the newer choice.
    // No grace window: a mic or footswitch key-up straight after an FT8 over
    // has to modulate. Callers keep their own "does this radio have a
    // `transmit dax` at all" guard; the table does not second-guess it.
    enum class DaxTxFlagHolder : quint8 {
        Tci,
        VoiceKeyer,
        Ax25,
        Wspr,
        RxPlayback,
        Rtty,
    };
    void acquireTransmitDax(DaxTxFlagHolder who);
    void releaseTransmitDax(DaxTxFlagHolder who);
    // While a recording is transmitted (RFC #8355), no other key-down keys. The
    // operator's PTT, CAT's and the radio's own unkey it; a program with audio of
    // its own is only refused, as TCI is while the radio transmits (#7970).
    // `playing` says whether one is on the air that `request` is not the key of
    // (null = the local operator).
    struct PlaybackOnAir {
        std::function<bool(const TxCoordinator::Request* request)> playing;
        std::function<void()> stop;
    };
    void setPlaybackOnAir(PlaybackOnAir playback) { m_playbackOnAir = std::move(playback); }
    // True when a recording used up this key-down. For an input that changes
    // the transmit slice before it keys; the key-down itself asks too.
    bool playbackTakesKeyDown(const TxCoordinator::Request* request, TransmitModel::PttSource source);
    // Why a voice transmission may not start now, as MOX would say it.
    QString voiceTransmitRefusal() const { return localPttInterlockMessage(TransmitModel::PttSource::Mox); }
    bool transmitDaxHeldBy(DaxTxFlagHolder who) const;
    bool prepareWsprTransmit(const TxCoordinator::Request& input);
    void releaseWsprTransmit(const TxCoordinator::Request& input);

    // Revisions of controls the beacon switched off. A later edit, including
    // an edit back to the same value, supersedes the corresponding restore.
    struct WsprProcessing {
        RadioControlSession session{};
        std::optional<quint64> processor;
        std::optional<quint64> expander;
        std::optional<quint64> vox;
        std::optional<quint64> txEq;
    };
    bool suspendWsprProcessing(WsprProcessing& saved, const RadioControlFence& current);
    void restoreWsprProcessing(WsprProcessing saved, const RadioControlFence& current);
    // "The WSPR beacon's transmit-audio route is ready." On a Flex that is
    // literally a `dax_tx` stream; on a seam-audio backend (HL2 or Icom) there
    // is no stream to own — the pump feeds the backend through
    // txFinalMonitorPcmReady → submitTxAudio, which needs nothing created.
    //
    // The dialog polls this every 50 ms while transmitting and aborts the frame
    // if it goes false, so the host-modulated flag must stay latched from
    // prepareWsprTransmit() to releaseWsprTransmit() rather than being derived
    // from anything that can flicker.
    bool hasWsprTxStream() const;
    QJsonObject troubleshootingSnapshot() const;

    // Memory channel cache
    const QMap<int, MemoryEntry>& memories() const { return m_memories; }

    // True when the working memory model lives in the database on THIS host —
    // including every Icom (radio sync is an ingestion path), HL2/Kiwi/demo,
    // and the disconnected case. Only a native writable radio store opts out.
    bool usesLocalMemoryBank() const;
    // True when the active working store accepts create/edit/remove. Icom uses
    // the host bank even though its radio-side source is read-only; Flex writes
    // its own native store.
    bool memoriesWritable() const;
    bool memoriesRefreshable() const;
    void refreshMemories(const QString& group = QString());
    // The bank itself, for the automation bridge and tests. Empty and unread
    // until the first local memory command or connect.
    LocalMemoryBank& localMemoryBank() { return m_localMemories; }
    bool    lowLatencyDigital()        const { return m_lowLatencyDigital; }
    bool    hasStaticIp()     const { return m_hasStaticIp; }
    QString staticIp()        const { return m_staticIp; }
    QString staticNetmask()   const { return m_staticNetmask; }
    QString staticGateway()   const { return m_staticGateway; }
    bool    remoteOnEnabled() const { return m_remoteOnEnabled; }
    bool    multiFlexEnabled() const { return m_multiFlexEnabled; }
    const QMap<quint32, QString>& clientStations() const { return m_clientStations; }
    quint32 txClientHandle() const { return m_txClientHandle; }
    quint32 ourClientHandle() const;
    bool sliceMayBelongToUs(int sliceId) const;
    // TX requires confirmed ownership on multi-client radios; early RX state
    // may still be visible through sliceMayBelongToUs() before owners arrive.
    bool sliceOwnedByUs(int sliceId) const;

    struct ClientInfo {
        QString clientId;
        QString station;
        QString program;
        QString source;
        bool localPtt{false};
        QString txAntenna;
        double txFreqMhz{0};
    };
    const QMap<quint32, ClientInfo>& clientInfoMap() const { return m_clientInfoMap; }
    // #3977: per-source-handle tally of dBm-range writes made by OTHER
    // clients against pans we own — the #3951 zombie signature. Exposed via
    // the bridge `get clients` verb; feeds the evidence-based eviction.
    struct ForeignPanWrite {
        int count{0};
        QString panId;   // last pan written
        qint64 lastMs{0};
    };
    const QMap<quint32, ForeignPanWrite>& foreignPanWrites() const { return m_foreignPanWrites; }
    // Confirmed evictions only — a handle enters this set when the radio
    // acknowledges the `client disconnect`, never before (#3977).
    const QSet<quint32>& evictedPredecessorHandles() const { return m_evictedPredecessorHandles; }
    // #3977: force-disconnecting another client is opt-in
    // (AppSettings["StaleSessionDefense"].EvictionEnabled, default false);
    // detection and forensics always run.
    bool staleSessionEvictionEnabled() const;
    QString ourStationName() const;
    void    setKnownGuiClients(const QStringList& handles,
                               const QStringList& programs,
                               const QStringList& stations,
                               const QStringList& ips = {},
                               const QStringList& hosts = {});
    void    mergeKnownGuiClients(const QStringList& handles,
                                 const QStringList& programs,
                                 const QStringList& stations,
                                 const QStringList& ips = {},
                                 const QStringList& hosts = {});
    void    setRemoteOnEnabled(bool on);
    void    setMultiFlexEnabled(bool on);
    // Panadapter access (delegates to active pan)
    double panCenterMhz() const;
    double panBandwidthMhz() const;
    QString panId() const { return m_activePanId; }
    void setActivePanId(const QString& id) { m_activePanId = id; }
    PanadapterModel* activePanadapter() const;
    PanadapterModel* panadapter(const QString& panId) const;
    QList<PanadapterModel*> panadapters() const { return m_panadapters.values(); }
    // Exact live identity + confirmed ownership for an untrusted local intent.
    // Returns the backend's own id, not an invented or caller-supplied wire id.
    std::optional<QString> receiveControlPanId(const QString& modelPanId) const;

    // Radio-authoritative display inventory vs what we own (#3856 Layer B).
    // Built from the accumulated "display pan"/"display waterfall" status maps;
    // surfaces leaked waterfalls (parent pan gone), foreign and orphan objects.
    DisplayInventory::Report displayInventoryReport() const;

    // Force the radio to re-dump every currently-allocated display object by
    // re-subscribing to the pan/display domain. The status replies refresh the
    // Layer-B inventory maps (m_radioDisplayPans/Waterfalls) to the radio's
    // authoritative present-tense set — re-adding a resource-level lingering
    // waterfall that stopped emitting UDP and whose client view we already tore
    // down. Async: callers re-poll displayInventoryReport() after the re-dump
    // settles (#3856). Returns true if the re-subscribe was sent.
    bool resyncDisplayInventory();

    QList<SliceModel*> slices() const { return m_slices; }
    SliceModel* slice(int id) const;
    // The slice that transmits (IsTransmitSlice), or nullptr if none. Mirrors
    // FlexLib's TX-slice scan (CWX::getTXFrequency, CWX.cs:186) — keyer/CWX
    // targeting follows this slice, not the selected RX slice.
    SliceModel* txSlice() const;
    // Splits asked for by a rigctld, CAT or TCI client. The radio reports no
    // split state, so the server that took the request records it here and the
    // GUI shows it. One per owner; a repeated call replaces it, a null or equal
    // slice clears it. Any thread.
    struct ClientSplit {
        const void* owner{nullptr};
        QPointer<SliceModel> rx;
        QPointer<SliceModel> tx;
        std::function<void()> ended;   // the operator ended it: drop the request
    };
    void setClientSplit(const void* owner, SliceModel* rx, SliceModel* tx,
                        std::function<void()> ended = {});
    // The operator ends a client's split: TX returns to rx and, once the radio
    // has accepted that, the TX slice is removed. Until then, and when the radio
    // refuses, the split stands. refused is not called for a superseded request.
    void endClientSplit(SliceModel* rx, SliceModel* tx, std::function<void()> refused = {});
    // tx is being removed: tell every client transmitting on it that its split
    // ended, whichever receive slice it uses.
    void dropClientSplitsOn(SliceModel* tx);
    void clearClientSplit(const void* owner) { setClientSplit(owner, nullptr, nullptr); }
    QList<ClientSplit> clientSplits() const { return m_clientSplits; }   // in the order asked
    QMap<int, QString> rawSliceModeLists() const { return m_rawSliceModeLists; }
    int rawModeOccurrenceCount(const QString& mode) const;
    int activeTxSliceNum() const;
    void setPanTransmitInhibited(const QString& panId,
                                 bool inhibited,
                                 const QString& reason = {});
    bool panTransmitInhibited(const QString& panId) const;
    QString panTransmitInhibitReason(const QString& panId) const;

    // The registry of station devices (RFC #7238): antenna switches outside
    // the radio, each offered as a submenu of the RX ANT and TX ANT menus
    // (models/StationAntenna.h). RadioModel names no device; a peripheral
    // registers under its own `id`, which replaces an earlier entry with that
    // id. An entry goes when `owner` is destroyed. The owner calls
    // notifyStationAntennasChanged() whenever its view may have changed.
    using StationAntennaViewFn = std::function<StationAntennaView()>;
    using StationAntennaSelectFn = std::function<QString(const QString& token, bool tx)>;
    void addStationAntennaSource(QObject* owner, const QString& id, StationAntennaViewFn view,
                                 StationAntennaSelectFn select);
    // The active views, in registration order; each carries its id.
    QVector<StationAntennaView> stationAntennaViews() const;
    // Whether any device is active for the connected radio: its submenu is
    // shown, with its ports or with the reason it has none to offer now.
    bool hasStationAntennas() const;
    // Empty when the pick went out; otherwise the sentence for the operator.
    // A device or token not on offer is refused, and so is every pick while
    // the radio may still radiate (keyed, tuning, or in its transmit tail):
    // the switch would move under RF. Nothing here gates keying.
    QString selectStationAntenna(const QString& id, const QString& token, bool tx);
    // Keyed, tuning, MOX, CW key down, the radio's interlock in any state but
    // a settled receive one (radioReceivingForTransmitDax()), or the backend's
    // own tail (transmitPathBusy()).
    bool stationAntennaSwitchBlocked() const;
    void notifyStationAntennasChanged() { emit stationAntennasChanged(); }

    // Multi-Flex slot occupancy.  These let UI distinguish three slot
    // states for any global slice index: ours (we have a SliceModel for
    // it), foreign (another client owns it — we have no SliceModel but
    // know the slot is taken), and empty (neither).  Updated by
    // applySliceObservation() as slice ownership comes in.
    bool isSlotOurs(int sliceId) const;
    bool isSlotForeign(int sliceId) const;
    // Station name of the client occupying a foreign slot, or empty string
    // if not foreign / not known yet.
    QString foreignSliceOwnerStation(int sliceId) const;
    // A slot held by a program running on the radio itself, such as the WSPR
    // receiver. The radio reports such a slice as the connected GUI client's
    // own, so only the program can say which one it is. A reserved slot is
    // foreign under `label`: no SliceModel is made for it (one already made
    // is dropped), and the reservation ends when the radio removes the
    // slice. Session resets clear it.
    void reserveSlice(int sliceId, const QString& label);
    void releaseReservedSlice(int sliceId);
    bool isSliceReserved(int sliceId) const { return m_reservedSlices.contains(sliceId); }
    // Whether a reserved slot's slice is on DAX channel `channel`. A DAX
    // channel feeds one slice, so putting it on ours would take it from them.
    bool daxChannelReserved(int channel) const { return !daxChannelReservedBy(channel).isEmpty(); }
    // The label of the reserved slot on DAX channel `channel`, or empty.
    QString daxChannelReservedBy(int channel) const;
    // Runs on a LAN connect just before `client gui`, whose reply carries
    // the radio's slice statuses, so a reservation made here applies from
    // the first one. The gate must call `proceed`; registration also goes
    // ahead after kRegistrationGateCapMs if it doesn't.
    using RegistrationGate = std::function<void(const QHostAddress& radio, std::function<void()> proceed)>;
    void setRegistrationGate(RegistrationGate gate) { m_registrationGate = std::move(gate); }
    static constexpr int kRegistrationGateCapMs = 2000;
    bool automationApplySliceFixture(int sliceId,
                                     const QString& radioLetter,
                                     QString* error = nullptr);
    bool automationRemoveSliceFixture(int sliceId,
                                      QString* error = nullptr);
    // Isolated production reconciliation; creates no RadioModel or transport.
    static QJsonObject automationInterlockProbe(const QString& source,
                                               bool voxEnabled, bool txOwnedByUs);
    bool automationApplyGpsFixture(const GpsDelta& delta,
                                   const QString& referenceState,
                                   const QString& referenceSetting,
                                   bool referenceLocked,
                                   const QString& ntpServerAddress,
                                   QString* error = nullptr);

    // High-level actions
    void connectToRadio(const RadioInfo& info);
    // One explicit wake, followed by one bounded connection attempt. Never persisted.
    bool wakeIcomRadio(int modelId, int address, QString* error = nullptr);
    bool radioWakeActive() const { return m_radioWakeActive; }
    // An explicit radio choice supersedes the previous radio's armed
    // automatic reconnect; the next connect clears the intent again.
    void cancelAutomaticReconnect();
    bool connectViaSmartLink(const QString& serial, const QList<quint32>& disconnectHandles = {});
    SmartLinkAccountModel& smartLinkAccounts() { return m_smartLinkAccounts; }
    void setPendingClientDisconnects(const QList<quint32>& handles);
    bool disconnectClient(quint32 handle);
    // Called by MainWindow in response to multiFlexConflictDetected().
    // Disconnects handle and resumes the connection sequence.
    void resolveMultiFlexConflict(quint32 handle);
    // Called by MainWindow when the user cancels the conflict dialog.
    void cancelMultiFlexConflict();
    void disconnectFromRadio(bool requestStandby = false);
    void forceDisconnect();  // Close TCP but allow auto-reconnect
    // Send `radio reboot` (FlexLib Radio.cs:2575), surface a notification to
    // the operator, then trigger forceDisconnect so the standard reconnect
    // timer brings the link back when the radio finishes booting.
    bool rebootRadio(std::optional<RadioControlSession> expectedSession = {});
    bool isWan() const { return m_wanSession; }
    // WAN, routed or a radio at a tailnet address (RFC #6271 D4): the
    // network thresholds, NTP, discovery release.
    bool isRemoteSession() const;
    // Whether this session's connection runs through Tailscale's interface,
    // decided once at GUI-client registration (core/TailscaleInterface.h).
    bool sessionOverTailscale() const { return m_sessionOverTailscale; }
    // WAN, routed or sessionOverTailscale(): Radio Setup's IP Configuration
    // gate. Never an address match, so a LAN in 100.64.0.0/10 stays local.
    bool isRemoteForIpConfiguration() const;

    // Phase 2 of GHSA-wfx7-w6p8-4jr2 (#2951): forward the user's
    // cert-mismatch decision down to the active WAN connection. No-op
    // if not connected via WAN or no decision is pending.
    bool wanCertificateDecisionPending(quint64 attempt) const;
    void acceptPresentedWanCert(quint64 attempt);
    void rejectPresentedWanCert(quint64 attempt);
    void setTransmit(bool tx, TransmitModel::PttSource source = TransmitModel::PttSource::Mox);
    // Snapshot for engine-owned deferred release. This is not a credential or
    // an invitation to borrow whichever operation happens to be current later.
    TxCoordinator::Operation transmitOperation() const { return m_txOperation; }
    // Trusted daemon composition, sharing the desktop arbiter. Radio-owned;
    // authentication and explicit grant issuance remain the caller's job.
    TxGrantManager* independentTxGrants();
    bool independentTxReady() const;
    bool transmitRecovering() const { return m_txCoordinator.recovering(); }
    // A transmit write (for example a CWX clear) is queued or being written.
    // TxCoordinator::acquire() refuses new TX until it returns.
    bool transmitWritesInFlight() const { return m_txCoordinator.hasInFlightDispatches(); }
    // Counts operator and forced transmit stops: Stop / emergency stop, the TX
    // timeout, a coordinator cancel/revoke/expiry/reset and a session reset.
    // Work that waits for admission drops itself if this moves.
    quint64 transmitStopCount() const { return m_transmitStopCount->load(); }
    std::shared_ptr<const std::atomic<quint64>> transmitStopCounter() const { return m_transmitStopCount; }
    bool transmitOwnershipPending() const { return m_txCoordinator.hasOwnership(); }
    // Idle for a non-keying selection (DAX TX stream, TCI TX antenna): no TX
    // ownership, or only a locally completed over still awaiting qualified
    // stop evidence, with fresh settled RX seen since and nothing of it still
    // on its way to the radio. Ownership itself is retained either way.
    bool transmitIdleForSelection() const;
    void emergencyTransmitStop();
    // A station condition outside the radio that objects to a key-on from this
    // application: empty is no objection, anything else is the sentence shown
    // to the operator. Asked on the main thread at every key-on gate, never for
    // an un-key, and not while this client already transmits (VOX on is asked
    // even then, since VOX stays armed after the over); the first
    // non-empty answer refuses. It goes when `owner` is destroyed (#6237).
    using KeyObjection = std::function<QString()>;
    void addKeyObjection(QObject* owner, KeyObjection objection);
    // Trusted composition only. A producer is a lifetime, not an actor grant.
    TxCoordinator::Producer registerTxProducer(QObject* lifetime, bool continuousMicrophone = false);
    // Plain engine protocol objects invalidate this handle in their destructor.
    TxCoordinator::Producer registerTxProducer();
    // A producer under `input`'s actor, for a sequencer keying on its behalf.
    TxCoordinator::Producer registerTxProducerFor(const TxCoordinator::Request& input);
    // Trusted local operator control surface. UI buttons and equivalent
    // keyboard/MIDI toggles share this producer; external clients must bring
    // their own lifetime instead of borrowing it.
    std::shared_ptr<TxController> localTxController();
    // Trusted composition can wrap only an already acquired independent MOX
    // input for this exact radio/operation. This neither grants nor keys TX.
    bool canBindGrantedPtt(const TxCoordinator::Request& request,
                           const TxCoordinator::Operation& operation) const;
    void setTxProducerAdmissionObserver(const TxCoordinator::Producer& producer,
                                        std::function<void()> observer);
    TxCoordinator::Context captureTxMedia(const TxCoordinator::Producer& producer) const;
    // Hands the backend the media context for its own microphone input
    // (IRadioBackend::setRadioMicrophoneContext) at each local transmit
    // engagement, before keying: an empty one unless the over is the
    // operator's voice (TransmitModel::radioMicrophoneMayFeed).
    void engageRadioMicrophone(TransmitModel::PttSource source);
    // Mirrors AudioEngine's DAX TX mode to the backend, so a radio-side
    // microphone input is off whenever the computer microphone is.
    void setHostMicrophoneHeld(bool held);
    // A ceiling on transmit drive, in watts at the radio's output, handed to
    // every backend from construction (IRadioBackend::setTransmitDriveCeiling).
    // A backend without RadioCapabilities::transmitDriveCeiling holds nothing.
    void setTransmitDriveCeiling(const TransmitDriveCeiling& ceiling);
    const TransmitDriveCeiling& transmitDriveCeiling() const { return m_transmitDriveCeiling; }
    TxCoordinator::Context captureTxMedia(const TxCoordinator::Request& request) const;
    TxCoordinator::Context captureDaxTxMedia(const TxCoordinator::Producer& producer) const;
    TxCoordinator::Context captureDaxTxMedia(const TxCoordinator::Request& request) const;
    void noteDaxTxInput(const TxCoordinator::Request& request);
    void bindDaxTxBridge(QObject* endpoint, std::function<void(const TxCoordinator::Context&)> publish);
    DaxTxAudioPermit daxTxAudioPermit() const { return m_daxTxAudioPermit; }
    bool setProducerTransmit(const TxCoordinator::Request& request, bool tx,
                             TransmitModel::PttSource source = TransmitModel::PttSource::Dax);
    // `activity` is Mox, or Rtty for the RTTY pane's own over (#7814).
    bool requestProducerPttOn(const TxCoordinator::Request& request, TransmitModel::PttSource source,
                              TxCoordinator::Activity activity = TxCoordinator::Activity::Mox);
    void requestProducerPttOff(const TxCoordinator::Request& request, TransmitModel::PttSource source);
    // Routes a serial footswitch's PTT input through the two calls above.
    void connectSerialPttInput(SerialPortController* source);
    void abortProducerPtt(const TxCoordinator::Request& request, TransmitModel::PttSource source);
    // An RTTY over shares the transmitter with nothing: any other transmit control
    // ends it. True when one was on and has been told to unkey (#7814). `why` is
    // for the pane; empty when the control that ended it says so itself.
    bool stopRttyTransmit(const QString& why = {});
    QString rttyEndReason() const { return m_rttyEndReason; }
    void clearRttyEndReason() { m_rttyEndReason.clear(); }   // a new over begins
    // RTTY has been told to unkey, and a change to its transmit slice waits for
    // the radio to be in receive.
    bool transmitSliceChanging() const { return !m_afterRtty.empty(); }
    bool requestProducerTune(const TxCoordinator::Request& request, bool on, bool twoTone = false);
    bool requestProducerAtu(const TxCoordinator::Request& request, bool start);
    bool requestProducerAtuBypass(const TxCoordinator::Request& request);
    bool requestProducerCwx(const TxCoordinator::Request& request, const QString& text,
                            std::function<void()> admitted = {}, int macroIndex = 0, bool live = false);
    void abortProducerCwx(const TxCoordinator::Request& request);
    // True while the CWX text going to the radio was sent under this request,
    // not the operator's or another producer's, and no radio-side macro may
    // still be queued ahead of it.
    bool cwxTextFrom(const TxCoordinator::Request& request) const;
    bool requestProducerCw(const TxCoordinator::Request& request, bool down, bool ptt = false,
                           bool notifySidetone = true,
                           std::chrono::steady_clock::time_point scheduledAt = {},
                           const QString& debugSource = {}, quint64 debugTraceId = 0,
                           quint64 debugSourceMs = 0);
    bool producerRequestHasWork(const TxCoordinator::Request& request) const;
    // Host CW text: hostTextGates refuses a key-down unless the TX slice is in
    // a CW mode, TUNE is off and, with break-in off, this host holds MOX/PTT;
    // onDownRefused runs on the model thread when a key-down is not forwarded,
    // so the text keyer can end the message. Paddles pass neither.
    // `releaseAt`: a key-down's own key-up instant, when the producer knows it;
    // on a key-up, the earlier instant a keyer stop cut it to (CwControlRequest).
    void queueProducerCwKeyEdge(const TxCoordinator::Request& request, bool down,
                                const QString& source, quint64 traceId, quint64 sourceMs,
                                std::chrono::steady_clock::time_point scheduledAt,
                                bool hostTextGates = false,
                                std::function<void()> onDownRefused = {},
                                std::chrono::steady_clock::time_point releaseAt = {});
    bool txProducerHasWork(const TxCoordinator::Producer& producer) const;
    // An admitted input of `producer` has not finished: its backend still holds
    // its completion (an HL2 key-up stays held until it is on EP2, #7245).
    bool txProducerInputPending(const TxCoordinator::Producer& producer) const;
    void abortTxProducerInputs(const TxCoordinator::Producer& producer,
                               TransmitModel::PttSource source);
    // Best-effort stop of this captured compatibility operation only. This is
    // not a cancellation/recovery acknowledgment or proof that RF has stopped.
    void requestTransmitStop(const TxCoordinator::Operation& operation);
    // Explicit local operator override. Also discards pre-admission queued
    // inputs; never exposed as another client's ordinary release operation.
    void cancelLocalTransmit();
    // Host transmit time-out (RFC #7021): this radio's stored setting, or the
    // default for it (never shorter than the radio's own interlock timeout).
    TxTimeoutSettings txTimeoutSettings() const;
    // Persists to this radio's TxTimeout document; false when not stored.
    bool setTxTimeoutSettings(const TxTimeoutSettings& settings);
    // True after an expiry until every input has released and the radio is idle.
    bool txTimeoutLatched() const { return m_txTimeout.latched(); }
    // Prune released producers before a transmit preflight uses the latch.
    bool refreshTxTimeoutLatch();
    // An input's explicit off (TCI trx false, CAT RX, rigctl T 0, a footswitch
    // edge): always that producer letting go of the time-out latch, whatever
    // became of its request. Any request of the producer will do. Keys nothing.
    void noteTxInputReleased(const TxCoordinator::Request& anyRequestOfProducer);
    // A producer turning down its own key-down before admission (TCI: a stale,
    // inhibited or contended trx true): the teardown that follows is not that
    // input letting go of the time-out latch.
    void noteTxKeyDownRefused(const TxCoordinator::Request& request);
    QString audioCompressionParam() const;        // "none" or "opus" based on settings
    // The network_mtu to send for this session: the NetworkMtu setting (or
    // `requested`), out-of-range values replaced by the default, capped at
    // 1200 when the path to the radio runs over Tailscale (NetworkMtuPolicy.h,
    // #5949). The no-argument form logs when it caps or repairs the setting.
    int networkMtuParam() const;
    int networkMtuParam(int requested) const;
    // The NetworkMtu setting as Radio Setup should show it: an out-of-range
    // stored value reads as the default it is sent as.
    int networkMtuSetting() const;
    void sendCwKey(bool down, const QString& debugSource = {},
                   quint64 debugTraceId = 0, quint64 debugSourceMs = 0); // straight key via netcw stream
    // A remote client's key edge (TCI keyer) through that client's TX request:
    // requestProducerCw, but a key-down while host CW text plays is refused
    // with a notice and false. A key-up releases only this request's own key.
    bool sendProducerRemoteCwKey(bool down, const QString& debugSource,
                                 const TxCoordinator::Request& request);
    // A key the radio declined is sounding the local practice sidetone; the
    // next key-up through sendCwInput() ends it.
    bool cwPracticeToneOn() const { return m_cwPracticeKeyDown; }
    // A remote key edge with no request of its own: sendCwKey, but it never takes
    // over from host CW text, which only a local operator input does (#7347 ruling).
    // While host text plays its key-down is refused with a notice, and the
    // matching key-up keys nothing. A remote key-up with no accepted remote
    // key-down before it is ignored while host text plays (logged, no notice):
    // the text keys its own key-up. The other order is refused too: host text
    // sent while a CW key is held, remote or local, is refused with
    // cw-text-refused:key-held (admitHostCwx).
    void sendRemoteCwKey(bool down, const QString& debugSource);
    void sendCwPaddle(bool dit, bool dah, const QString& debugSource = {},
                      quint64 debugTraceId = 0, quint64 debugSourceMs = 0); // iambic paddle via netcw stream
    // Lower-level pieces used by the local iambic keyer: PTT and key
    // edges are managed separately so PTT stays asserted across the whole
    // squeeze while key transitions on each element boundary.
    void sendCwPtt(bool on, const QString& debugSource = {},
                   quint64 debugTraceId = 0, quint64 debugSourceMs = 0);
    // `scheduledAt` (#4890): the edge's instant on the producer's element grid;
    // netcw `time=` is derived from it rather than send time, so the radio sees
    // the intended rhythm. Default (epoch zero) = stamp at send. Unlike
    // sendCwKey, does not emit cwKeyDownChanged: the iambic keyer already drove
    // the sidetone (#4976). m_cwKeyActive is tracked on both paths.
    void sendCwKeyEdge(bool down, const QString& debugSource = {},
                       quint64 debugTraceId = 0, quint64 debugSourceMs = 0,
                       std::chrono::steady_clock::time_point scheduledAt = {});
    // Producer-thread entry: capture the session before queueing onto the model.
    // Old queued iambic edges cannot borrow the replacement radio's authority.
    void queueCwKeyEdge(bool down, const QString& debugSource,
                       quint64 debugTraceId, quint64 debugSourceMs,
                       std::chrono::steady_clock::time_point scheduledAt);
    void cwAutoTune(int sliceId, bool intermittent); // int=1 start loop, int=0 stop
    void cwAutoTuneOnce(int sliceId);                // one-shot (no int= param)
    void requestCwAutoTune(SliceModel* source, CwAutoTuneAction action);
    bool cwAutoTuneLoopRequested(int sliceId) const;
    QString cwAutoTuneUnavailableReason(SliceModel* source, CwAutoTuneAction action) const;
    bool remoteOnRequested() const;
    bool multiFlexRequested() const;
    bool administrationSettingAvailable(RadioSetupField field) const;
    bool addSlice();           // Create a new slice on the active panadapter
    bool addSliceOnPan(const QString& panId); // Create a new slice on a specific pan
    bool addSliceOnPan(const QString& panId, double freqMhz);
    // Ordinary RX close. Confirmation is sliceRemoved, never this return value.
    bool removeSlice(int sliceId);
    quint64 createSlice(const SliceCreateRequest& request, QObject* replyContext = nullptr,
                        const SliceCreationCompletion& completion = {}, bool transient = false);
    void cancelSliceCreation(quint64 ticket);
    bool removeCreatedSlice(const CreatedSliceReceipt& receipt);
    SliceModel* resolveCreatedSlice(const CreatedSliceReceipt& receipt) const;
    ReceiveDispatch requestTxSlice(SliceModel* source, bool enabled = true,
                                   QObject* replyContext = nullptr,
                                   const RadioControlCompletion& completion = {},
                                   std::optional<RadioControlSession> expectedSession = {});
    ReceiveDispatch requestFullDuplex(bool enabled, QObject* replyContext = nullptr,
                                      const RadioControlCompletion& completion = {});
    ReceiveDispatch requestSliceInventoryRefresh(std::optional<RadioControlSession> expectedSession = {});
    using PanCreationCompletion = std::function<void(const RadioControlReply&, PanadapterModel*)>;
    ReceiveDispatch requestPanCreation(QObject* context, const PanCreationCompletion& completion,
                                       bool initializeDisplay = true);
    bool createPanadapter();
    bool removePanadapter(const QString& panId, PanCloseIntent intent = PanCloseIntent::Ordinary);
    // Why removePanadapter(panId, intent) refuses before reaching the backend,
    // in the order it checks; None when it would go on (the backend can still
    // refuse). Transmitting is the keyed TX-pan refusal below.
    enum class PanCloseRefusal {
        None, InventoryUncertain, NoSuchPan, NotConnected, StaleSession,
        RemoveNotSupported, NotOwned, LastPan, Transmitting,
    };
    PanCloseRefusal panCloseRefusal(const QString& panId,
                                    PanCloseIntent intent = PanCloseIntent::Ordinary) const;
    // True when removePanadapter(panId) would be refused because the pan hosts
    // the TX slice, the radio is transmitting and the backend declares
    // PanLifecycleControl::TxPanCloseWhileKeyed::Refused. A caller that tears
    // down its own state for the pan first (a center lock) checks this.
    bool keyedTxPanCloseRefused(const QString& panId) const;
    // True when moving TX to sliceId would be refused now: the radio is
    // transmitting, the backend declares TxSliceControl::ChangeWhileKeyed::Refused and
    // sliceId is not already the TX slice. TCI's own TX moves ask this first.
    bool keyedTxSliceChangeRefused(int sliceId) const;
    ReceiveDispatch requestPanDisplay(PanadapterModel* pan, const PanDisplayRequest& request,
        const RadioControlCompletion& completion = {}, bool announce = true);
    ReceiveDispatch requestPanDimensions(PanadapterModel* pan, int width, int height, int localPoints);
    void setPanBandwidth(double bandwidthMhz);
    void setPanCenter(double centerMhz);
    void setPanDbmRange(float minDbm, float maxDbm);

    // The only supported way for a user-intent path to write pan center/
    // bandwidth/band (#4142). During the profile-load hold it defers: coalesced per pan and field, model not advanced,
    // replayed later. Returns true only if the radio matches the request;
    // optimistic callers must gate on it. bandwidthMhz > 0 sends center+bandwidth
    // as one command. Drag retunes a VFO-slaved scope (Icom); default Range cannot.
    // Confirmed backends return false while awaiting capture adoption; their
    // geometry report advances the model and view.
    bool requestPanCenter(const QString& panId,
                          double centerMhz,
                          double bandwidthMhz = -1.0,
                          IRadioBackend::PanCenterIntent intent =
                              IRadioBackend::PanCenterIntent::Range);
    bool requestPanBandwidth(const QString& panId, double bandwidthMhz);
    bool confirmsReceiveControls() const;
    bool requestConfirmedReceiveTune(int sliceId, double mhz, IRadioBackend::ReceiveTuneView view);
    bool requestReceiveCaptureRecenter(const QString& panId);
    bool requestPanAverage(const QString& panId, int average);
    // Weighted-average toggle for a backend that shapes its own spectrum:
    // straight down to that backend. Returns false on Flex, where the caller
    // sends the weighted_average= wire command itself.
    bool requestLocalPanWeightedAverage(const QString& panId, bool on);
    // "Show TX in Waterfall" where the backend declares the client owns it
    // (RadioCapabilities::clientPersistsShowTxInWaterfall()): the transmit
    // model takes it here and it is remembered per radio. Returns false
    // elsewhere, where the caller sends the wire command. Never keys anything.
    bool requestLocalShowTxInWaterfall(bool on);
    ReceiveDispatch requestRadioSetup(const RadioSetupRequest& request,
                                     QObject* replyContext = nullptr,
                                     const RadioSetupCompletion& completion = {});
    // The completion answers the radio's reply, or refuses at once when the
    // request is not dispatched; it is dropped once replyContext is destroyed.
    ReceiveDispatch requestTxBand(const TxBandRequest& request,
                                 std::optional<RadioControlSession> expectedSession = {},
                                 QObject* replyContext = nullptr,
                                 const RadioSetupCompletion& completion = {});
    ReceiveDispatch requestUsbCable(const UsbCableRequest& request);
    // Only to a known passthrough cable that is plugged in.
    ReceiveDispatch requestUsbCableWrite(const QString& serial, const QByteArray& bytes);
    // Asks the radio to resend every cable's status. It pushes one for a type
    // change but not for a serial setting (measured on a FLEX-8600, 4.3.16).
    ReceiveDispatch requestUsbCableStatus();
    ReceiveDispatch requestTransverter(const TransverterRequest& request,
                                      QObject* replyContext = nullptr,
                                      const RadioSetupCompletion& completion = {},
                                      std::optional<RadioControlSession> expectedSession = {});
    FileTransferHandle beginFileTransfer(FileTransferPurpose purpose, QObject* owner,
        const RadioControlSession& expectedSession, int timeoutMs);
    bool fileTransferCurrent(const FileTransferHandle& operation) const;
    void finishFileTransfer(const FileTransferHandle& operation, int settleMs = 0);
    ReceiveDispatch requestFileTransfer(const FileTransferHandle& operation,
        const FileTransferRequest& request, const FileTransferCompletion& completion);
    ReceiveDispatch requestWaveform(const WaveformRequest& request, QObject* owner,
        const RadioControlCompletion& completion);
    RadioControlSession controlSession() const;
    bool controlSessionCurrent(const RadioControlSession& session) const;
    ReceiveDispatch requestSpot(const SpotRequest& request, PanadapterModel* pan = nullptr,
                                std::optional<RadioControlSession> expectedSession = {},
                                std::optional<quint64> expectedEpoch = {});
    quint64 spotRequestEpoch() const { return m_spotRequestEpoch; }
    void queueSpot(const SpotRequest& request);
    void flushQueuedSpots(int limit);
    void clearQueuedSpots();
    ReceiveDispatch requestPanControl(PanadapterModel* pan, const PanControlRequest& request);
    ReceiveDispatch requestSlicePreset(SliceModel* slice, const SlicePresetRequest& request,
                                      std::optional<RadioControlSession> expectedSession = {});
    std::optional<RadioStationOverride> requestTemporaryStation(const QString& name);
    bool restoreTemporaryStation(const RadioStationOverride& owner);
    quint64 stationIdentityRevision() const { return m_stationIntentRevision; }
    ReceiveDispatch requestProfile(const ProfileRequest& request,
                                   QObject* replyContext = nullptr,
                                   const RadioControlCompletion& completion = {},
                                   std::optional<RadioControlSession> expectedSession = {});
    // External writers reconcile against radio status. A GUI edit may publish
    // on acknowledgement and clean up a definitely refused, untouched allocation.
    enum class MemoryWritePolicy { Gui, AwaitRadioStatus };
    ReceiveDispatch requestMemory(const MemoryRequest& request,
                                  QObject* replyContext = nullptr,
                                  const RadioControlCompletion& completion = {},
                                  std::optional<RadioControlSession> expectedSession = {},
                                  MemoryWritePolicy policy = MemoryWritePolicy::Gui);
    ReceiveDispatch requestWaveformEnv(const WaveformEnvRequest& request,
                                       QObject* replyContext = nullptr,
                                       const RadioControlCompletion& completion = {});
    // A waveform this client hosts (capabilities().waveformHost): open, close
    // and its TX steps. Everything after Open's answer arrives on
    // waveformSessionEvent / waveformRxBlock / waveformTxClock.
    ReceiveDispatch requestWaveformSession(const WaveformSessionRequest& request,
                                           QObject* replyContext = nullptr,
                                           const RadioControlCompletion& completion = {});
    // Host audio back to an open waveform; see IRadioBackend::submitWaveformAudio.
    void submitWaveformAudio(const QString& name, WaveformAudioPath path,
                             const std::vector<float>& mono);
    // Replace a container's environment and recreate it: clear the staged
    // environment, stage each variable, recreate, wait for the radio's `waveform
    // restarted` status and for a container status carrying the new environment,
    // and clear the stage again (acknowledged) so it cannot leak into a later
    // deploy. Staging is radio-wide, so the first clear also drops anything
    // another client staged. One apply at a time; an empty environment is refused
    // because the radio keeps the old one when nothing is staged. false = refused
    // before anything was sent. The completion runs exactly once unless
    // replyContext is destroyed first.
    bool applyWaveformEnvironment(const QString& name, const WaveformEnvironment& environment,
                                  QObject* replyContext,
                                  std::function<void(const WaveformEnvApplyResult&)> completion);
    bool waveformEnvironmentApplyActive() const { return m_waveformEnvApplyActive; }
    // This client staged variables on the connected radio and has not seen an
    // acknowledged clear since, so that radio may still hold them for its next
    // deploy. Tied to the radio's serial: another radio is never affected. A new
    // session to the same radio sends one clear automatically.
    bool waveformEnvironmentStagingUncertain() const;
    // An acknowledged `waveform env clear`; on success the staging is known clear.
    bool clearWaveformEnvironmentStaging(QObject* replyContext, const RadioControlCompletion& completion);
    // A container's environment as the radio last reported it, or nullopt when no
    // container of that name is installed. Values may be secrets.
    std::optional<QMap<QString, QString>> waveformContainerEnvironment(const QString& name) const;
    // The radio's NTP time sources as it last reported them, in arrival order
    // (SmartSDR 4.3.16, capabilities().ntpSourceControl). Nothing is kept locally.
    const QList<NtpSourceState>& ntpSources() const { return m_ntpSources; }
    // The list is asked for on demand, never on connect. With no internet access,
    // a radio on 4.3.16 answers the first request after a restart only once its
    // DNS lookup times out, about 40 s, and answers no other command meanwhile (#8174).
    enum class NtpListState { NotRequested, Waiting, Ready, Failed };
    NtpListState ntpListState() const { return m_ntpListState; }
    // The radio's reason, while Failed.
    QString ntpListError() const { return m_ntpListError; }
    // Ask once per session; a failed request may be repeated. False when nothing
    // was sent: already asked, no such list, no registered live session, or
    // ntpListHeldByTransmit(). While Waiting, beginTxActivity() refuses every
    // key-down.
    bool requestNtpSourceList();
    // Transmitting, or not yet back in settled receive: a radio that stops
    // answering then could not be unkeyed.
    bool ntpListHeldByTransmit() const;
    // Refused while an edit of the same id is in flight. With expectedSession,
    // a different session answers Cancelled and sends nothing.
    ReceiveDispatch requestNtpSource(const NtpSourceRequest& request,
                                     QObject* replyContext = nullptr,
                                     const RadioControlCompletion& completion = {},
                                     std::optional<RadioControlSession> expectedSession = {});
    // Edit a source. The radio has no update verb, so this removes it and creates
    // it again with the same id (FlexLib Radio.cs ReplaceNtpSource): a disabled
    // source is disabled again, and a refused create restores the original. The
    // row stays in ntpSources() throughout and shows its pre-edit Enabled state.
    // false = refused before anything was sent (invalid definition, unknown id,
    // another session, or a replace of that id already in flight). The
    // completion runs once unless replyContext is destroyed first.
    struct NtpSourceReplaceResult {
        enum class Outcome {
            Replaced,    // the new definition is on the radio
            Unchanged,   // the remove was refused; nothing changed
            Restored,    // the new definition was refused; the original was re-created
            Lost,        // removed, and neither definition could be created again
            Cancelled,   // the session ended mid-replace; the radio's list is the truth
            NoAnswer,    // a step timed out; the radio's list is the truth
        };
        Outcome outcome{Outcome::Unchanged};
        QString message;
    };
    bool replaceNtpSource(const NtpSourceDefinition& definition, QObject* replyContext,
                          std::function<void(const NtpSourceReplaceResult&)> completion,
                          std::optional<RadioControlSession> expectedSession = {});
    bool ntpSourceReplaceActive(const QString& id) const { return m_ntpReplacing.contains(id); }
    // Enabled as the Time page shows it: the pre-edit state while an edit is in
    // flight (FlexLib's enabled pin), otherwise what the radio reports.
    bool ntpSourceEnabledShown(const NtpSourceState& source) const
    {
        const auto guard = m_ntpReplacing.constFind(source.id);
        return guard != m_ntpReplacing.cend() ? guard->wasEnabled : source.enabled;
    }
    void createMemory(const MemoryEntry& entry, QObject* replyContext,
                      const MemoryCreateCompletion& completion,
                      std::optional<RadioControlSession> expectedSession = {},
                      MemoryWritePolicy policy = MemoryWritePolicy::Gui,
                      const std::function<void(int)>& slotAllocated = {});
    ReceiveDispatch recallMemory(int index, int sliceId);
    bool memoryRefreshActive() const { return m_memoryRefreshActive; }
    quint64 memorySlotRevision(int index) const { return m_memorySlotRevisions.value(index); }
    // Operator FFT FPS / waterfall rate intent: wire text on Flex; applied to
    // the pan model on self-shaping backends. Returns true if applied or sent.
    // `wfRate` is the 1..100 rate control, not milliseconds despite the Flex
    // wire name `line_duration` (core/WaterfallRate.h, #4606).
    bool requestPanDisplayRates(const QString& panId, int fps, int wfRate);
    bool requestPanBand(const QString& panId, const QString& bandKey);
    bool panBandDeferred(const QString& panId) const;

    // CAT (rigctld / SmartCAT) retune. In-span keeps autopan=0 (Doppler tools
    // step every few seconds); out-of-span/cross-band uses tuneAndRecenter. Goes
    // through SliceModel so frequencyChanged drives the client-side pan follow;
    // no pan command is sent here. GUI thread only. Returns false for a null,
    // locked or implausible target; a same-frequency retune returns true.
    bool tuneSliceForCat(SliceModel* slice, double mhz);

    // The single plausibility policy for CAT-tune targets (MHz): rejects
    // non-positive, non-finite and absurdly high values. rigctld pre-validates
    // with it because it answers before its queued tune runs. The radio still
    // enforces real band limits; this is not a bound on multi-step UP arithmetic.
    static bool isPlausibleCatTuneMhz(double mhz);

    // Effective pan geometry: the deferred pending value if one is queued,
    // else the live model value, else NaN when the pan is unknown. Caller-side
    // no-op guards must compare against THIS, not the raw model — during the
    // hold the model deliberately lags the user's deferred request.
    double effectivePanCenterMhz(const QString& panId) const;
    double effectivePanBandwidthMhz(const QString& panId) const;
    int effectivePanRfGain(const QString& panId) const;
    bool effectivePanWnb(const QString& panId) const;
    int effectivePanWnbLevel(const QString& panId) const;

    // Replays deferred pan writes. Hard invariant: this early-returns while
    // the hold is armed, so no deferred write can reach the wire inside the
    // hold window. Scheduling is owned by the defer path (hold-relative,
    // self-re-arming) — never by the profile-load ACK, which may never arrive.
    void flushPendingProfileLoadPanWrites();
    void setPanWnb(bool on);
    void setPanWnbLevel(int level);
    void setPanRfGain(int gain);
    // Same, addressed at a specific pan rather than the active one. The overlay
    // menu belongs to one panadapter and must drive that one, not whichever
    // happens to be active when the slider moves.
    void setPanRfGainFor(const QString& panId, int gain);
    // Discrete receive front-end stages — `step` indexes the label list the
    // backend published for that pan (PanadapterModel::preampLabels /
    // attenuatorLabels). Seam-only; see the .cpp for why there is no Flex
    // wire-text fallback.
    void setPanPreampFor(const QString& panId, int step);
    void setPanAttenuatorFor(const QString& panId, int step);
    // The radio's own scope mode — `index` addresses
    // PanadapterModel::scopeModeLabels. Seam-only, like the two above.
    void setPanScopeModeFor(const QString& panId, int index);

    // Display controls — FFT (display pan set)
    void setPanAverage(int frames);
    void setPanFps(int fps);
    void setPanWeightedAverage(bool on);

    // Display controls — Waterfall (display panafall set)
    void setWaterfallColorGain(int gain);
    void setWaterfallBlackLevel(int level);
    // The same two for one named pan, for a control the operator moved after
    // the widget applied the value; autoBlack is that pan's widget state. A
    // backend with no command plane is sent nothing, and the value is reported
    // as dropped unless the client draws it.
    void setWaterfallColorGainFor(const QString& panId, int gain, bool autoBlack);
    void setWaterfallBlackLevelFor(const QString& panId, int level);
    void setWaterfallAutoBlack(bool on);
    // Auto-black source: false = client-side estimate (radio auto_black off),
    // true = radio's per-tile level (radio auto_black on). The radio only
    // receives auto_black=1 when auto-black is on AND radio-side is selected.
    void setWaterfallAutoBlackSource(bool radioSide);
    void setWaterfallLineDuration(int ms);

    // Display controls — Noise floor
    void setPanNoiseFloorPosition(int pos);
    void setPanNoiseFloorEnable(bool on);

signals:
    void daxReceiveChanged();
    void daxStreamRetired(int channel, quint32 streamId);
    void radioSpeakerReportChanged();
    void cwAutoTuneIntentChanged(int sliceId);
    // RFC #5535's visibility condition, republished for the GUI. See
    // core/backends/FrontEndOverload.h.
    void frontEndOverloadChanged(const AetherSDR::FrontEndOverload& state);
    // IRadioBackend::autoRfGainArmSettled, republished for the GUI: an arm
    // request on autoRfGain() settled -- armed, refused, or disarmed -- from
    // whichever route asked.
    void autoRfGainArmSettled(bool armed);

    void infoChanged();
    void licenseFeaturesChanged();
    void autoAgcThresholdAvailabilityChanged();
    void panNoiseFloorRangeAvailabilityChanged();
    void connectionStateChanged(bool connected);
    void tuneOutputControlChanged();
    // Per-pan transmit permission changed. Consumers use the pan id to update
    // each slice sharing that pan without inferring anything from TX ownership.
    void panTransmitInhibitChanged(const QString& panId);
    void transmitSessionInvalidated();
    // This client is about to close a live session. Commands still reach the
    // radio, so whoever holds a radio setting can give it back here.
    void aboutToDisconnect();
    // A global profile, which keeps every panadapter, is about to be stored:
    // whoever has put one in the radio takes it out here.
    void globalProfileAboutToBeStored();
    // IRadioBackend::antennaIqLost, for whoever asked for the IQ.
    void antennaIqLost();
    // The desktop's own TUNE control asked to stop a tune that another
    // producer holds. It released nothing; the holder may end its own.
    void localTuneStopUnheld();
    // The backend's RadioCapabilities changed, or a connect/disconnect edge
    // changed which backend answers; this one signal covers both. `connected`
    // lets surfaces tell "radio lacks this" from "no radio", which restores the
    // permissive value (MainWindow::applyCapabilitiesToUi).
    void capabilitiesChanged(bool connected, const RadioCapabilities& caps);
    // An installed container's environment changed (name), or the list of
    // installed waveforms did (empty name).
    void waveformContainersChanged(const QString& name);
    // waveformEnvironmentApplyActive() or waveformEnvironmentStagingUncertain() changed.
    void waveformEnvironmentStagingChanged();
    // ntpSources(), ntpListState() or a replace in flight changed.
    void ntpSourcesChanged();
    void transmitFrequencyCheckChanged(bool on);
    // IRadioBackend::txRadioHeldFunctionsChanged, relayed; 0 on disconnect.
    void txRadioHeldFunctionsChanged(quint8 mask);
    // Straight-key-shaped local CW edges (serial key line, TCI `keyer:trx`,
    // MIDI/keyboard/HID), all via sendCwKey; drives the local sidetone
    // generator. Not emitted for the iambic keyer's sendCwKeyEdge (#4976) or
    // for CWX, which drive the sidetone gate themselves.
    void cwKeyDownChanged(bool down);
    void sliceAdded(SliceModel* slice);
    // A default create reused a staged model. Its UI is already wired.
    void defaultSliceReclaimed(SliceModel* slice);
    void sliceRemoved(int sliceId);
    void clientSplitsChanged();
    // Emitted immediately before "sub slice all" is dispatched during connect
    // handshake, opening the connect-time slice enumeration window.
    void sliceConnectEnumerationStarted();
    // Emitted when connect-time slice enumeration ends, closing the window: on
    // the "slice list" reply, or from the 500 ms deferred check when that reply
    // lists slices and none of ours has arrived yet.
    void sliceConnectEnumerationFinished();
    void rawSliceModeListsChanged();
    void metersChanged();
    void connectionError(const QString& msg);
    void radioWakeProgress(const QString& message, bool active);
    void radioWakeFailed(const QString& message);
    // Radio CONFIGURATION advice that does not end the session. See
    // IRadioBackend::configurationWarning for why this is a separate channel.
    void configurationWarning(const QString& msg);
    void disconnectStatus(const QString& message);
    // Phase 2 of GHSA-wfx7-w6p8-4jr2 (#2951): forwarded from
    // WanConnection. UI is expected to prompt the operator and call
    // accept/rejectPresentedWanCert() in response.
    void certFingerprintMismatch(quint64 attempt, const QString& host,
                                 const QString& expectedHex,
                                 const QString& presentedHex);
    // Emitted when another GUI client forces this client to disconnect.
    void forcedDisconnectRequested();
    // Emitted before teardown when the radio rejects `client gui`. The UI uses
    // this terminal signal to stop reconnect UX and preserve the radio's reason.
    void guiClientRegistrationFailed(const QString& message);
    // The attempt ended for a reason automatic retry cannot fix, such as a
    // refused SmartLink certificate. connectionError follows.
    void connectionRefused(const QString& message);
    // Backend-neutral panadapter render feed; signatures mirror PanadapterStream's
    // so the UI and TCI bind here, not to the Flex-only stream. Flex forwards its
    // typed receive outlets 1:1; other backends synthesise from spectrumFrameReady.
    // Coherent coverage declares final same-scale samples, avoiding repeated
    // intensity calibration and smoothing in the renderer.
    void panFeedSpectrumReady(quint32 streamId, const QVector<float>& binsDbm,
                              qint64 emittedNs,
                              const AetherSDR::SpectrumDecodeScale& decodeScale = {});
    void panFeedWaterfallRowReady(quint32 streamId, const QVector<float>& binsDbm,
                                  double lowFreqMhz, double highFreqMhz,
                                  quint32 timecode, qint64 emittedNs,
                                  bool coherentSpectrumCoverage = false);
    void panFeedWaterfallAutoBlackLevel(quint32 streamId, quint32 autoBlack);
    // Mixed speaker PCM, with the producer's native format and lifetime.
    void backendAudioFrameReady(const AetherSDR::PcmFrame& pcm);
    // ONE slice's demodulated audio, relayed from IRadioBackend. The per-slice
    // counterpart of backendAudioFrameReady, which is the mixed speaker feed.
    // Only a backend that demodulates in this process emits it; Flex per-slice
    // audio arrives as DAX channels instead.
    void backendSliceAudioFrameReady(int sliceId, const AetherSDR::PcmFrame& pcm);
    // A hosted waveform's lifecycle, passband and transmit clock, relayed from
    // the IRadioBackend signals of the same names for the current backend only.
    void waveformSessionEvent(const AetherSDR::WaveformSessionEvent& event);
    void waveformRxBlock(const AetherSDR::WaveformRxBlock& block);
    void waveformTxClock(const QString& name, int samples, bool synthesized);
    // ONE slice's raw IQ, relayed from IRadioBackend::sliceIqFrameReady.
    void backendSliceIqFrameReady(int sliceId, const QByteArray& iqFloat32, int sampleRate);

    // The demodulated mix before desktop playback mute. Per-slice taps are separate.
    void rxDemodAudioReady(const AetherSDR::PcmFrame& pcm);
    // The backend was replaced because the operator picked a radio of another
    // family. Consumers holding backend-owned objects (PanadapterStream) must
    // re-establish anything that binds to them directly.
    void backendRebuilt();
    // Emitted when a panadapter's center frequency or bandwidth changes.
    void panadapterInfoChanged(double centerMhz, double bandwidthMhz);
    // Emitted when the radio reports the panadapter's dBm display range.
    void panadapterLevelChanged(float minDbm, float maxDbm);
    // Emitted when the backend reports the span limits this pan can be zoomed
    // between (MHz). Per-pan and addressed, because the limits belong to the
    // receiver behind the pan rather than to the radio as a whole — a backend
    // that never reports leaves the GUI on its model-derived clamp.
    void panBandwidthLimitsChanged(const QString& panId,
                                   double minMhz, double maxMhz);
    // Emitted when the radio reports FFT pixel height for a panadapter.
    void panadapterFftScaleChanged(const QString& panId, int yPixels);
    void panadapterAdded(PanadapterModel* pan);
    // Emitted when a previous-session pan model is reclaimed on reconnect
    // instead of created fresh. The applet/widget wiring from the original
    // panadapterAdded survives (model and widget both outlive the disconnect),
    // but connections MainWindow tears down at disconnect (the per-pan
    // radio-status display connections wired by wirePanDisplayStatus(), #4261)
    // must be re-established from this.
    void panadapterReclaimed(PanadapterModel* pan);
    void panadapterRemoved(const QString& panId);
    // Brackets the actual wire dispatch of a radio-authoritative band-stack
    // recall. Unlike requestPanBand(), these signals fire after any profile-
    // load deferral, so clients can order dependent radio commands around the
    // real `display pan set ... band=...` write.
    void panBandAboutToDispatch(const QString& panId);
    // The same for a new center, in MHz as the radio gets it.
    void panCenterAboutToDispatch(const QString& panId, double centerMhz);
    // Emitted synchronously by removePanadapter() just before the remove
    // command, while the pan can still be written to.
    void panAboutToRemove(const QString& panId);
    void panBandDispatchFailed(const QString& panId);
    // The pan's last outstanding band change has settled: its reply (or a
    // dispatch failure) arrived, after the new band's own rates (#6791).
    void panBandSettled(const QString& panId);
    // Emitted when createPanadapter() is blocked because the radio's pan limit is reached.
    void panadapterLimitReached(int limit, const QString& model);
    // Emitted when the radio rejects a slice create command (e.g. limit reached across
    // all Multi-Flex clients — our local slice count may be below maxSlices()).
    void sliceCreateFailed(int limit, const QString& model);
    void sliceLifecycleFailed(const QString& operation, int sliceId,
                              const QString& reason);
    // Emitted when a pan needs xpixels/ypixels pushed (after profile change, reconnect, etc.)
    void panDimensionsNeeded(const QString& panId);
    // Emitted when the radio reports its antenna list (e.g. "ANT1,ANT2,RX_A,RX_B").
    void antListChanged(QStringList ants);
    // Local AetherSDR display aliases changed. The radio still uses canonical tokens.
    void antennaAliasesChanged();
    void stationAntennasChanged();
    // (Amplifier presence/state/telemetry signals moved to AmpModel — bind
    //  m_radioModel.amplifier() directly. #4094.)
    void radioMemoryObserved(const AetherSDR::MemoryDelta& delta);
    void memoryChanged(int index);
    void memoryRemoved(int index);
    void memoriesCleared();
    void memoryRefreshStarted(int total);
    void memoryRefreshProgress(int completed, int total);
    void memoryRefreshFinished(bool success, int completed, int total);
    void audioOutputChanged();
    // Emitted when multiFLEX is disabled and another client is already connected,
    // detected post-TCP-connect before client gui is sent. MainWindow should show
    // ConnectedStationsDialog and call resolveMultiFlexConflict() or cancelMultiFlexConflict().
    void multiFlexConflictDetected();
    // Emitted when TX ownership changes in Multi-Flex (another client transmitting)
    void txOwnerChanged(bool ownedByUs, const QString& otherStation);
    // Emitted when a global slice slot transitions between ours / foreign /
    // empty states.  UI listens to this to re-style slice-tab buttons
    // (e.g. RxApplet dims foreign slots).
    void slotOccupancyChanged(int sliceId);
    // A reserved slot gained, changed or lost its DAX channel (daxChannelReservedBy).
    void reservedDaxChanged();
    // Emitted when the set of other connected clients changes.
    void otherClientsChanged(int count, const QStringList& names);
    // Emitted when another GUI client logs in after our known client list.
    void clientConnected(quint32 handle,
                         const QString& source,
                         const QString& station,
                         const QString& program);
    // Emitted when GPS status changes (from "sub gps all").
    void gpsStatusChanged(const QString& status, int tracked, int visible,
                          const QString& grid, const QString& altitude,
                          const QString& lat, const QString& lon,
                          const QString& utcTime);
    // Radio-authoritative NTP and GPS clock settings changed after CI-V
    // read-back. No arguments keeps consumers coupled to normalized model
    // getters rather than an Icom-specific payload.
    void gpsTimeSettingsChanged();
    // Emitted when the station callsign becomes known or changes (from the
    // radio "info"/status feed). Lets features like the PSK Reporter map pick
    // up a late-arriving or edited callsign without a reconnect.
    void callsignChanged(const QString& callsign);
    // Emitted when the radio reports 10 MHz reference oscillator state.
    void oscillatorChanged();

    // Emitted when network quality assessment changes.
    // quality: "Off", "Excellent", "Very Good", "Good", "Fair", "Poor"
    // pingMs: round-trip time in milliseconds
    void networkQualityChanged(const QString& quality, int pingMs);
    void receiveBufferChanged();
    // Emitted when the radio assigns a TX audio stream ID (DAX TX).
    void txAudioStreamReady(quint32 streamId);
    void daxTxOwnershipChanged();
    void daxTxAudioRouteChanged(quint32 streamId, const AetherSDR::DaxTxAudioPermit& permit);
    // Emitted only after the active backend has drained finite TX-audio state.
    // drainMs is how much already-submitted audio (host queue plus radio
    // buffer) is still to be played — hold PTT for that long, then the tail.
    void txAudioFinished(quint64 token, int drainMs);
    // Emitted when the radio assigns a remote audio TX stream ID (voice/VOX).
    void remoteTxStreamReady(quint32 streamId);
    void txAudioSessionChanged(const AetherSDR::TxAudioSession& session);
    // Audio TX gate for sample pipeline (separate from optimistic MOX UI state).
    void txAudioGateChanged(bool transmitting);
    // Raw interlock TX state (regardless of ownership — for DAX passthrough).
    void radioTransmittingChanged(bool transmitting);
    // The radio's interlock state while the transmitter is ours or nobody's.
    // Emitted for every report, repeats included, after the transmit state above
    // has followed it. A radio-side unkey shows here as UNKEY_REQUESTED while the
    // local request is still on.
    void ownInterlockStateReported(const QString& state);
    // Accepted local PTT intent, including re-engage during a deferred tail.
    // Not radio readback: never use this to publish observed transmit state.
    void localTransmitEngaged();
    // The radio says that a PTT wired to it is held: on a Flex while the
    // transmission is ours, repeated with its reports, on an HL2 once a press.
    void ownedHardwarePttReported();
    // MOX was switched off by an input that was not holding it: the operator
    // ends what something else here is sending.
    void unheldMoxReleased();
    // A backend's explicit keyed-state readback, including unchanged answers
    // hidden by the change-gated radioTransmittingChanged signal.
    void radioTransmitConfirmed(bool transmitting);
    // Operator-driven RF transmit: true while THIS seat is keyed by the local
    // operator in a phone/data mode (MOX, local/hardware PTT, footswitch, VOX)
    // and false otherwise. Deliberately excludes TUNE/two-tone/ATU carriers,
    // TCI-hardware/DAX transmits (external-app keying paths, not the operator
    // on the mic), and CW (break-in/QSK per-element keying would thrash a
    // wall-clock timer). Drives the status-bar TX timer.
    void operatorTransmitChanged(bool active);
    // Short operator-facing interlock warnings for the panadapter overlay.
    // `key` is the stable, translation-invariant dedup key (e.g. "radio:...",
    // "pan-tx-inhibit:...", "tx-failed:N") so the UI can classify the notice
    // without sniffing the localized message text.
    void interlockNotificationRequested(const QString& message,
                                        const QString& key,
                                        const QString& panId);
    // Host transmit time-out (RFC #7021). Warning fires once per over, the
    // configured seconds before expiry; Expired after the stop was requested.
    void txTimeoutWarning(int secondsLeft);
    void txTimeoutExpired(int afterSeconds, const QString& keyingSource);
    void txTimeoutSettingsChanged();
    void networkModulationRoutingChanged();
    void txTimeoutLatchChanged(bool latched);
    // Emitted at most once per transmission when the TX filter is measurably
    // removing the operator's transmit audio (#4649). Carries a ready-to-show
    // operator-facing message naming the offending passband.
    void txFilterBlockingAudio(const QString& title,
                               const QString& detail,
                               const QString& panId);
    // A Flex-syntax command was dropped because this backend has no command
    // plane (HL2, Icom): the control that emitted it moved and nothing reached
    // the radio (M0, #5263). Emitted on EVERY drop; the UI's
    // one-shot-per-session throttling is the consumer's
    // job, so logs and any non-UI consumers can observe each occurrence.
    void commandDropped(const QString& command);
    // Emitted when global profile list or active profile changes.
    void globalProfilesChanged();
    void profileDatabaseImportingChanged(bool importing);
    void profileDatabaseExportingChanged(bool exporting);
    // Emitted when a profile load command is sent, before the radio tears down
    // and rebuilds profile-owned slices/pans.
    void profileLoadStarted(const QString& profileType, const QString& profileName);
    // Emitted after the radio accepts a profile load command. Profile recall can
    // tear down per-session streams; GUI/session code should re-arm client-owned
    // state from this signal instead of guessing from later status churn.
    void profileLoadCompleted(const QString& profileType, const QString& profileName);
    void profileLoadUnconfirmed(const QString& profileType, const QString& profileName,
                                bool sameSession);

    // Emitted when the radio reports a change to the global Auto-Save
    // profile setting (radio status field "auto_save").  UI consumers
    // should react via this signal rather than polling autoSave() — the
    // value can be flipped by the Auto-Save tab, the Profile Manager
    // "Enable Auto-Save" affirmation, TCI clients, profile load, and
    // other connected SmartSDR clients.
    void autoSaveChanged(bool autoSave);
    // Emitted on each successful ping response from the radio.
    void pingReceived();
    // Emitted when adaptive frame-rate throttling engages or lifts.
    // active=true: all pans are being throttled to fpsCap fps to reduce UDP load.
    // active=false: throttle lifted; receivers should restore user-configured fps.
    void adaptiveThrottleChanged(bool active, int fpsCap);
    // Local waveform diagnostics are proxied through the model so GUI
    // consumers do not depend on the helper process implementation.
    void digitalVoiceWaveformMetricsChanged();
    void digitalVoiceWaveformHealthChanged();
    void digitalVoiceWaveformDegradationStarted(const QString& message);
    // The radio's frequency calibration: running (done=false) or finished,
    // with the error that status line reported (empty when it carried none).
    void frequencyCalibrationReported(bool done, const QString& freqErrorPpb);
    // The radio's report on a firmware image it received (FirmwareUploader).
    void firmwareUpdateReported(const AetherSDR::FirmwareUpdateStatus& status);
    // txBandSettings() changed (a "transmit band" or "interlock band" status).
    void txBandSettingsChanged();
    // Emitted when the radio sends an M-prefix informational, warning, error,
    // or fatal message.  Severity comes from the high bits of the message
    // number per FlexLib Radio.cs:4498-4516.  MainWindow uses it to decide
    // log-only vs. modal-dialog surfacing — Info-severity messages like
    // "Client connected from IP …" must NOT pop a dialog (#2785).
    void radioMessageReceived(const QString& text, MessageSeverity severity);

public:
    // Backend family currently in use ("flex", "hl2", "icom", "sim", ...).
    QString family() const { return m_family; }
    // Flush any pending operating-state capture immediately (RFC #4603 PR 3).
    // PUBLIC because MainWindow::closeEvent() must call it explicitly: quit
    // tears down without pumping the event loop, so the queued
    // disconnect→flush path never runs there (PR #4619 review — same class
    // as the explicit TGXL/D-STAR teardown in closeEvent).
    void flushPendingOperatingState();

    // The (family, radio) handle into the radio-scoped feature-document store
    // (RFC #4603). Identity is the family's canonical serial (Flex serial /
    // HL2 MAC); an unconnected model yields a family-wide scope.
    RadioSettingsScope settingsScope() const
    {
        const QString radioId = settingsRadioId(m_family, serial(), m_lastInfo.serialIdentity);
        if (m_family == QLatin1String("rtl") && radioId.isEmpty() && isConnected()) {
            return RadioSettingsScope::anonymousRadio(m_family);
        }
        return RadioSettingsScope(m_family, radioId);
    }

    // Fire a vendor-extension verb at the connected backend (IRadioBackend
    // §"vendor-extension"). Generic on purpose: the model stays free of any one
    // family's verb vocabulary, exactly as it does for the tuner and amp
    // intents it already routes this way. requestId 0 means no reply is
    // expected; a caller that wants one connects to the backend's
    // extensionResult/extensionError and correlates its own id.
    //
    // A no-op when nothing is connected, rather than a crash or a queued call
    // that lands on the next radio.
    void invokeBackendExtension(const QString& ns, const QString& verb,
                                quint64 requestId = 0, const QVariant& arg = {});

    // Whether the connected backend DECLARES it answers an extension namespace.
    // The gate to use before invoking a family-specific verb —
    // extensionNamespaces is the handshake for exactly that (IRadioBackend.h:
    // "Clients discover available namespaces via capabilities()
    // .extensionNamespaces"), and a family-string comparison asks a subtly
    // different question. (#5262 M1)
    [[nodiscard]] bool backendDeclaresExtension(const QString& ns) const;
    // True when the ENGINE owns display rate shaping rather than the radio —
    // i.e. a backend that streams raw spectra and has no radio-side display
    // engine to ask. The single predicate behind requestPanDisplayRates' branch
    // and the seeding in MainWindow, so the two cannot drift into disagreeing
    // about who is in charge of the frame rate.
    bool shapesDisplayRatesLocally() const {
        return m_backend && m_backend->receiverTopology().pacing == ReceiverTopology::Pacing::Local;
    }
    // Forward processed transmit audio to a host-modulating backend. No-op when
    // the backend modulates on the radio side. `source` carries AudioEngine's
    // origin decision through unchanged — Microphone, ClientLeveled or
    // EngineGenerated. This seam neither reads it nor branches on it; the
    // backend does (#4796, and the mic-slider bypass for EngineGenerated).
    // `strip`: what the AetherTX strip did to the block (TxStripFacts.h); the
    // default is the facts a caller without them implies.
    void submitTxAudio(const QByteArray& int16Stereo, int sampleRateHz,
                       TxAudioSource source,
                       const TxCoordinator::Context& context);
    void submitTxAudio(const QByteArray& int16Stereo, int sampleRateHz,
                       TxAudioSource source,
                       const TxCoordinator::Context& context,
                       const TxStripFacts& strip);
    // Ordered completion barrier for a finite modem stream. The token lets the
    // producer reject a stale completion from an aborted transmission.
    void finishTxAudio(quint64 token, const TxCoordinator::Context& context);
    // Let receive audio through while transmitting. Diagnostic use only — see
    // IRadioBackend::setTxAudioMonitor.
    void setTxAudioMonitor(bool on);

    // Whether the BACKEND reports it can transmit.
    //
    // Distinct from capabilities(), which is the Flex model-name lookup. Note
    // that IRadioBackend::capabilities().canTransmit had no consumer anywhere
    // outside the backends when this was added — the same shape as meterUpdate
    // and setKeying, both of which were wired to nothing.
    bool backendCanTransmit() const;

    // Request local PTT for our station. Sends "client set local_ptt=1" and applies
    // an optimistic update in case the radio doesn't echo the state change.
    void requestLocalPtt();

    // Speaker mix shared by PC playback and independent Line Out demand.
    bool canRecordWithoutPcAudio() const;
    void createRxAudioStream();
    void removeRxAudioStream();
    ReceiveDispatch requestAudioStream(AudioStreamRequest request, const AudioStreamCompletion& completion = {});
    ReceiveDispatch requestGraphicEq(GraphicEqRequest request);
    ReceiveDispatch requestPanIqBinding(PanadapterModel* pan, int channel);
    void reassertSliceAudio(SliceModel* slice);
    void setLineOutAudioRequested(bool requested);
    bool lineOutAudioRequested() const { return m_lineOutAudioRequested; }
    bool lineOutAudioStreamDemanded() const;
    void setLineOutPcAudioOffConsent(bool enabled);

    // True only when dispatched; the callback reports the later radio reply.
    void refreshProfiles();
    bool isProfileTransferBlocked() const;
    bool profileDatabaseImporting() const { return m_profileDatabaseImporting; }
    bool profileDatabaseExporting() const { return m_profileDatabaseExporting; }

    // Radio software version string (from discovery broadcast, e.g. "4.1.5")
    QString softwareVersion() const { return m_version; }
    // Capture when binding an operator control; never refresh a stale intent at dispatch.
    quint64 receiveControlSession() const { return m_receiveControlGeneration; }
    QString dspParameterResetUnavailableReason(const SliceModel* source, quint64 session,
                                               DspParameterResetTarget target,
                                               const RadioCapabilities* snapshot = nullptr) const;
    bool requestDspParameterReset(SliceModel* source, quint64 session, DspParameterResetTarget target,
                                  const RadioControlCompletion& completion = {});
    QString dspParameterUnavailableReason(const SliceModel* source, quint64 session,
                                          std::optional<DspParameter> parameter = std::nullopt,
                                          const RadioCapabilities* snapshot = nullptr) const;
    bool requestDspParameter(SliceModel* source, quint64 session, const DspParameterRequest& request,
                             const RadioControlCompletion& completion = {});
    // SmartSDR protocol version from the V line (e.g. "1.4.0.0"), empty until connected
    QString protocolVersion() const { return m_protocolVersion; }

private slots:
    void onConnected();
    void onDisconnected();
    void onConnectionError(const QString& msg);
    void onVersionReceived(const QString& version);
    // aetherd Gap B (Step 2): adapt a backend that delivers spectra via the
    // normalized IRadioBackend data-plane signal (e.g. HL2) into the neutral
    // panFeed. Decodes the float32 frame and re-emits panFeedSpectrumReady. Flex
    // never triggers this (it feeds panFeed via the PanadapterStream passthrough).
    void onBackendSpectrumFrame(int panId, const QByteArray& frame,
                                const SpectrumCoverage& coverage);

private:
    RadioControlFence dspCommandFence(SliceModel* source, quint64 session, DspParameterResetTarget target,
                                       std::optional<DspParameter> parameter,
                                       const SessionCommandGuard& editGuard = {});

    std::optional<bool> m_reportedRadioSpeaker;
    void resetAudioControls();
    void reconcileMicrophoneRoute(const AudioStreamDelta& delta, quint32 localHandle);
    void applyAudioStreamDelta(const AudioStreamDelta& delta);
    DaxReceive* m_daxReceive{};
    DaxReceive::ControlConnections m_daxControl;
    void applyDaxStreamDelta(const AudioStreamDelta& delta);
    void retireDaxStream(quint32 id);
    struct AudioStreamIdentity {
        AudioStreamKind kind;
        int channel{0};
        quint32 owner{0};
        quint64 incarnation{0};
    };
    struct PendingAudioControl {
        AudioStreamRequest request;
        RadioControlSession session;
        quint64 retirementSerial{0};
        quint64 retirementEpoch{0};
        quint64 incarnation{0};
        AudioStreamCompletion completion;
        bool completed{false};
        bool answered{false};
        QPointer<QTimer> deadline{};
    };
    QHash<quint32, AudioStreamIdentity> m_audioStreams;
    QHash<quint32, quint64> m_audioRetirements;
    QHash<quint64, std::shared_ptr<PendingAudioControl>> m_audioPending;
    // Synchronous dispatch receipts, never evidence of radio readback.
    WsprProcessing m_processingDispatched;
    QHash<int, AudioControlGuard> m_graphicEqGuards;
    quint64 m_audioTicket{0};
    quint64 m_audioRetirementSerial{0};
    quint64 m_audioRetirementEpoch{0};
    AudioControlGuard m_remoteRxCreateGuard;
    bool m_remoteRxAllocationPending{false};
    quint64 m_remoteRxRequestRevision{0};
    bool m_remoteRxRestartAfterCancel{false};
    struct PendingPanCreation;
    QMap<quint64, std::shared_ptr<PendingPanCreation>> m_pendingPanCreations;
    quint64 m_nextPanCreation{0};
    QHash<QString, quint64> m_displayRetirements;
    quint64 m_displayHistoryEpoch{0};
    void settlePanCreations();
    void retireDisplayResource(const QString& id);
    void requestPanRfGainInfo(PanadapterModel* pan);
    friend struct RadioModelWakeTestAccess;
    void adoptSoftwareVersion(const QString& version);
    // Apply a normalized radio-global delta from the backend
    // (IRadioBackend::radioChanged). aetherd RFC 2.3 — RadioModel residual.
    void applyRadioChanges(const RadioDelta& delta, const std::function<bool()>& current = {});
    void applyRadioObservation(const RadioStatusObservation& observation);
    void resetRadioObservations();
    // Apply normalized GPS / memory-slot / profile deltas from the backend
    // (IRadioBackend::gpsChanged / memoryChanged / profileChanged). aetherd RFC
    // 2.3 — RadioModel residual.
    void applyGpsChanges(const GpsDelta& delta);
    friend class FlexSetupStatusTestPeer;
    friend class FlexSliceStatusTestPeer;
    friend class FlexReceiveDataTestAccess;
    friend class FlexTxAudioTestAccess;
    void applySetupObservation(const SetupStatusObservation& observation);
    void retireSetupObservations();
    void resetSetupObservations();
    bool refreshLicenseSubscription(const QDateTime& now);
    quint64 m_setupObservationGeneration{0};
    std::array<quint64, 6> m_filterSharpnessRevisions{};   // bumped by status and session end
    std::array<quint64, 6> m_filterSharpnessAccepted{};    // request sequence last applied
    quint64 m_filterSharpnessRequestSequence{0};
    QString m_licenseSubscriptionLabel;
    QTimer m_licenseExpiryTimer;
    void resetGpsState();
    void wireGpsSessionReceivers();
    Q_SIGNAL void statusSessionRetired(quint64 epoch);
    void connectToRadioRequest(const RadioInfo& info, const std::optional<RemoteRadioRequest>& remote);
    void wireStatusIngress(quint64 generation);
    void applyTxBandChanges(const TxBandDelta& delta);
    quint64 m_statusEpoch{0};            // the epoch of the session being run
    // Display and setup reports apply only from the session being run, and not
    // after it has begun to end (RadioModel_DisplayObservations.cpp,
    // RadioModel_SetupObservations.cpp).
    // How long a deferred display report stays applicable.
    static constexpr qint64 kDeferredDisplayAgeMs = 30'000;
    quint64 m_observationEpoch{0};
    bool m_observationSessionOpen{true};
    quint64 m_connectedStatusEpoch{0};   // the epoch onConnected() last ran for
    void handleRadioMessage(const QString& text, MessageSeverity severity);
    // Asks for the CW profile list once per session, whenever the backend's CW
    // capability is (or later becomes) engaged.
    void refreshCwProfilesIfSupported();
    void refreshCwProfilesOnCapabilityChange();
    void applyMemoryChanges(const MemoryDelta& delta, bool fromBackend = false);
    void reportMemoryImportFailure(const QString& reason);
    void applyProfileChanges(const ProfileDelta& delta);
    // fenced: only from the observation session being run (an automation
    // fixture, applied while disconnected, passes false).
    void applySliceObservation(const SliceObservation& observation, bool fenced = true);
    void initializeObservedSlice(SliceModel* slice);
    void retireObservedSlice(int id, bool keepForeign);
    void scheduleDStarRuntimeConfiguration();
    void applyPendingDStarRuntimeConfiguration();
    bool syncDigitalVoiceTxSelection(TxCoordinator::Operation* key = nullptr);
    bool digitalVoiceKeyPending() const;
    void failDigitalVoiceKey();
    void notifyDigitalVoiceSelectionFailed();
    SliceModel* controlledDStarSlice() const;
    void resetDigitalVoiceControls();
    void restoreDigitalVoiceSlice(int id, quint64 instance, const QString& previousMode);
    void onDisplayObservation(const DisplayObservation& observation);
    void openObservationSession(quint64 epoch);
    void retireObservationSession();
    bool observationSessionCurrent(quint64 statusEpoch) const;
    bool displayObservationCurrent(const DisplayObservation& observation) const;
    void applyDisplayObservation(const DisplayObservation& observation);
    bool applyDisplayValues(PanadapterModel* pan, const DisplayObservation& observation,
                            bool reclaimed = false);
    void deferDisplayObservation(const DisplayObservation& observation);
    DisplayObservation takeDeferredDisplayObservation(const DisplayObservation& observation);
    void retireDisplayPan(const QString& id);
    void replaceDisplayWaterfall(PanadapterModel* pan, const QString& id);
    void syncDisplayStream(PanadapterModel* pan, bool rangeReported = false, bool scaleReported = false);
    bool displayWaterfallOwned(const QString& id, const QString& parent) const;
    friend class DaxTxOwnershipTestAccess;
    void resetDaxTxOwnership();
    void beginHardwareDax(const QString& source);
    void retireHardwareDax();
    Q_SIGNAL void daxBridgeMediaReady(const TxCoordinator::Context& context);
    void retireDaxTxInputs();
    void observeDaxTxStream(const DaxTxStreamDelta& delta);
    void publishDaxTxOwnership();
    void refreshDaxTxOwnershipGuards();
    bool daxTxOwnershipWritten() const;
    void interruptDaxTxOwnership(const QString& reason);
    bool beginDaxTxOwnership(bool take, bool wspr);
    void continueDaxTxOwnership();
    void completeDaxTxOwnership();
    void expireDaxTxOwnership(quint64 ticket);
    // `maybeSelected`: a take went out, or had been confirmed, and the radio can
    // still report the stream selected. The beacon then keeps its hand-back.
    void finishDaxTxOwnership(bool success, const QString& reason, bool maybeSelected = false);
    void releaseWsprDaxTxOwnership();
    void finishWsprDaxTxRelease();
    bool acceptDaxTxCreate(quint32 id, quint64 startRevision);
    // A stream status's model rules: remote audio ownership, then (unless that
    // replaced the backend) the DAX stream trace and the DAX RX registry.
    void applyStreamStatus(const StreamStatusDelta& stream);
    void traceDaxStreamStatus(const StreamStatusDelta& stream);
    bool handleRemoteAudioRxStreamStatus(const StreamStatusDelta& stream);
    void scheduleRxAudioStreamEnsure(const QString& reason);
    void logRemoteAudioRxSummary(const QString& reason) const;

    void configurePan(const QString& panId);
    void configureWaterfall(const QString& waterfallId);
    // Sends the radio auto_black flag from the combined auto-black on/off +
    // client/radio-source state (auto_black=1 only when both select radio-side).
    void applyWaterfallAutoBlack();
    // Report unsupported remote controls only for operator intent; client-side
    // rendering can still apply these values locally.
    void sendWaterfallColorGain(const QString& panId, int gain, bool reportDrop);
    void sendWaterfallBlackLevel(const QString& panId, int level, bool reportDrop);
    bool m_wfAutoBlackOn{true};         // mirrors the client auto-black on/off
    bool m_wfAutoBlackRadioSide{false}; // false = client-side, true = radio-side
    void recoverUnconfirmedProfileLoad();
    // Raw senders (#4142): the single pan touchpoint for wire-string building.
    // dispatchPanCenterBandwidth re-clamps against the pan's current geometry,
    // writes the wire FIRST and, for an optimistic backend, advances the model
    // only if the send happened, so re-entrant requests converge. bandwidthMhz <= 0 = center-only; NaN
    // centerMhz = bandwidth-only. Profile-load replays use intent Range, the
    // value that cannot move a radio. A true return means the model advanced
    // synchronously. Confirmed backends return false after accepting an intent;
    // their later observation advances the model, so false does not imply refusal.
    bool dispatchPanCenterBandwidth(const QString& panId,
                                    double centerMhz,
                                    double bandwidthMhz,
                                    IRadioBackend::PanCenterIntent intent =
                                        IRadioBackend::PanCenterIntent::Range);
    // No model write: band-stack state arrives via radio status.
    bool dispatchPanBand(const QString& panId, const QString& bandKey);
    // Schedules the deferred-pan-write replay for when the hold lifts. Armed by
    // the act of deferring, NOT by the profile-load ACK — a large topology can
    // stall the radio into a disconnect before it ever ACKs. (#4142)
    void armProfileLoadPanWriteFlush();
    // Voids one pan's deferred writes, loudly naming what was destroyed.
    void voidPendingPanWrites(const QString& panId, const QString& reason);
    void registerAsGuiClient(const QString& clientId);
    void handleGuiClientRegistrationFailure(
        const GuiClientRegistrationState::Result& result);
    void disconnectPendingClientsThen(std::function<void()> continuation);
    // LAN-only: subscribe to radio+client topics early, wait 400 ms for
    // the radio status burst, then check for a multiFLEX conflict before
    // sending client gui. Calls continuation() if no conflict is found.
    void peekForMultiFlexConflictThen(std::function<void()> continuation);
    void runRegistrationGateThen(std::function<void()> continuation);
    // `current` is the session the gate was asked for: a proceed that comes
    // after a reconnect must not register into the new session.
    void runRegistrationGateThen(std::function<void()> continuation, RadioControlFence current);
    // Drops the SliceModel (live or stale) for a slot another owner holds.
    // Returns whether there was one.
    bool dropSliceModelForForeignSlot(int sliceId);
    void handleForcedClientDisconnect();
    void handleDuplicateClientIdDisconnect();
    // Shared transport teardown for a terminal session failure (forced,
    // duplicate-client-id, or rejected GUI registration). Callers set
    // m_intentionalDisconnect first.
    void closeConnectionForTerminalDisconnect();
    void resolveLiveGuiClientIdCollision();
    void applyKnownGuiClients(const QStringList& handles,
                              const QStringList& programs,
                              const QStringList& stations,
                              const QStringList& ips,
                              const QStringList& hosts,
                              bool replaceExisting);
    void armClientConnectionNoticeSuppression();
    bool clientConnectionNoticeSuppressionActive() const;
    bool shouldSuppressRadioMessageNotice(const QString& text, MessageSeverity severity) const;
    bool shouldSuppressClientConnectionNotice(quint32 handle);
    void announceClientConnection(quint32 handle,
                                  const QString& source,
                                  const QString& station,
                                  const QString& program);
    void disconnectClientHandlesThen(const QList<quint32>& handles,
                                     std::function<void()> continuation = {});

    void requestRadioInfo();
    ReceiveDispatch requestSessionControl(const SessionControlRequest& request,
                                         const SessionControlCompletion& completion = {});
    // `sub dvk all`, reading the radio's answer for a firmware with no DVK API.
    void subscribeDvk();
    void requestStartupSetup(const RadioSetupRequest& request);
    void resetSessionControls();
    bool sessionTransportCurrent() const;
    RadioControlFence sessionControlFence() const;
    RadioControlFence registrationRejectionFence() const;
    std::function<void()> sessionContinuation(std::function<void()> action) const;
    SessionCommandGuard m_sessionCommands;
    std::optional<SessionControl> m_sessionControl;
    quint64 m_sessionControlGeneration{~quint64{0}};
    QPointer<IRadioBackend> m_sessionBackend;
    quint64 m_commandEpoch{0};
    quint64 m_sessionRequestId{0};
    QMap<quint64, std::function<void()>> m_sessionCancellations;
    quint32 clientHandle() const;
    PanadapterModel* ensureOwnedPanadapter(const QString& panId,
                                          const DisplayObservation* initial = nullptr);
    void updateStreamFilters();
    void emitOtherClientsChanged();
    QString antennaAliasRadioKey() const;
    bool reloadAntennaAliases() const;

    // Standalone mode: create a panadapter then attach a slice to it.
    void createDefaultSlice(const QString& freqMhz = "14.225000",
                            const QString& mode    = "USB",
                            const QString& antenna = "ANT1");
    void createDefaultSliceOnPan(const QString& panId,
                                 const QString& freqMhz,
                                 const QString& mode,
                                 const QString& antenna);
    // Reconnect recovery (#3212): the radio's GUIClientID session restore can
    // bring back our panadapter without a slice, so "slice list" returns empty.
    // Reuse the already-claimed pan instead of allocating a second one; only
    // fall back to createDefaultSlice() (which issues "display panafall create")
    // when no owned pan exists yet.
    void ensureDefaultSlicePreferringRestoredPan();
    void stageSessionModelsForReconnect();
    void pruneStaleSessionModels(quint64 generation);
    // Destroy every live AND staged slice/pan model unconditionally. Called on a
    // radio-family switch, which is a hard radio change: no model from the old
    // family may survive to be reclaimed as one of the new family (their slice
    // indices and stream ids collide, and their command/TX/DV wiring differs, so
    // a reclaimed cross-family slice is a partially-wired, broken slice). The
    // serial-based reclaim guard cannot cover this — HL2 carries no chassis
    // serial — so the switch drops the models outright. (#4448)
    void dropAllSessionModelsForFamilySwitch();

    // aetherd Gap A (HL2 Phase 1c): the minimal backend-selection seam. Returns
    // the IRadioBackend for `family` ("flex" default, "hl2" for Hermes-Lite 2,
    // "icom" for Icom networked radios, "sim" for demo mode).
    // Replaces the hard-wired make_unique<FlexBackend>; a fuller step-3 registry
    // supersedes it later. Flex-specific construction wiring (command sinks,
    // PanadapterStream access) stays behind a dynamic_cast adapter
    // in the ctor, so a non-Flex backend simply skips it.
    static std::unique_ptr<IRadioBackend> makeBackend(const QString& family,
                                                     QString* unavailableReason);
    void handRestoredStateToBackend();  // RFC #4603
    // Put the remembered "Show TX in Waterfall" back into the transmit model
    // on connect, where the backend declares the client its owner.
    void restoreClientShowTxInWaterfall();
    void persistOperatingState(bool force = false);          // RFC #4603 PR 3
    void scheduleOperatingStateSave();
    // Build the offline health source for `family` on first need, or return
    // null when that family declared none. Rebuilds when the source it is
    // holding was built for a DIFFERENT family — without that, a second
    // declaring family is handed the first one's instrument and publishes its
    // rows. The only place m_offlineHealth is created, so "which sessions pay
    // for it" has one answer and it is visible at its call sites.
    IOfflineHealthSource* ensureOfflineHealth(const QString& family);
    // Take the backend's borrow back through the seam, then destroy it, so its
    // rows stop appearing. Without this the source was built once and never
    // released: `telemetry target off` left the rows standing for the life of
    // the process, and a family switch carried them across.
    void releaseOfflineHealth();
    void captureClientOwnedCwState(RestoredRadioState& state) const;
    void restoreClientOwnedCwState(const RestoredRadioState& state);
    // The step rides the Tuning domain only where no command plane carries it.
    bool clientOwnsSliceStep() const;
    // A declared receive CW pitch whose adoption the backend confirms: only then
    // does pitch intent bypass the optimistic model value.
    bool confirmsReceiveCwPitch() const;
    void restoreClientOwnedStep(const RestoredRadioState& state);

    // aetherd Gap B: build/destroy the backend for a radio family. The backend
    // follows the radio the operator picks in the connection manager, so these
    // run again on a family change — not just at construction.
    void setupBackend(const QString& family);
    void teardownBackend();
    // Front-end overload back to Unobserved, emitting only on a change.
    void resetFrontEndOverload();
    // The family switch itself: drop session models, tear down, build, announce.
    // One body, called by connectToRadio() and rebuildBackendForTest().
    void rebuildBackendForFamily(const QString& family);
    // Push the backend's RadioCapabilities into the models that own each flag,
    // then emit capabilitiesChanged. Called on every connect/disconnect edge and
    // whenever the backend revises its own capabilities.
    void publishCapabilities(bool connected);
    void updateTuneAvailability();
    void updateAtuAvailability();
    void finishVoiceTailOnPan(const QString& panId);
    // Apply a backend's band-dependent PA ceiling to TransmitModel. Backends
    // without per-band data leave the existing radio-reported limit alone.
    void refreshTxPowerLimit();
    void wireBackendPcm();
    void wireBackendWaveformSessions();

    // aetherd RFC step 2 (§5.5): the radio-facing seam. Held via std::unique_ptr
    // (owned via unique_ptr below). As of 2.2b it OWNS the RadioConnection +
    // PanadapterStream and their worker threads; RadioModel keeps the two
    // NON-OWNING pointers below, obtained from the backend at construction.
    // Radio family the live backend implements ("flex", "hl2", "icom"). Set by
    // setupBackend(); compared against the picked radio's RadioInfo::family to
    // decide whether a connect needs a different backend.
    QString m_family;
    std::unique_ptr<IRadioBackend> m_backend;
    std::unique_ptr<AprsDigipeaterModel> m_aprsDigipeater;
    // Health that survives disconnection, so it lives here rather than in the
    // backend. Null unless the selected family declared one (only that family
    // pays for its timer). Typed as the interface: this header must name no
    // family and include no family's header.
    std::unique_ptr<IOfflineHealthSource> m_offlineHealth;
    // Which family built m_offlineHealth (the interface deliberately carries no
    // family); empty when none is held. Lets ensureOfflineHealth() rebuild on a
    // family change.
    QString m_offlineHealthFamily;
    QVector<TxPowerBand> m_txPowerBands;
    // Last pitch handed to this backend, reset on teardown.
    int m_cwPitchHandedToBackend{-1};
    double m_activeTxPowerBandLowHz = 0.0;
    double m_activeTxPowerBandHighHz = 0.0;
    // Non-owning alias for Flex-only commands and family-specific policy.
    // Status delivery also works with injected backends that leave this null.
    FlexBackend* m_flexBackend{nullptr};
    PanadapterStream* m_panStream{nullptr};    // non-owning — owned by m_backend
    // Indexed by the source of spectrumFrameReady. Mapped backends get
    // neutral model IDs. Published displays keep their own IDs.
    QHash<int, double> m_backendPanCenterMhz;
    QHash<int, double> m_backendPanBandwidthMhz;
    quint32 m_backendWfTimecode{0};

    QHash<QString, int> m_backendPanIndex;
    QHash<int, QString> m_backendPanIdByIndex;
    bool mapsBackendPanIds() const
    {
        return m_backend && m_backend->receiverTopology().panIds == ReceiverTopology::PanIds::Mapped;
    }
    int neutralPanIndexFor(const QString& backendPanId);
    void forgetBackendPan(const QString& backendPanId);
    void resetBackendPans();
public:
    // Test hooks for the backend<->model pan-id mapping.
    //
    // Exposed because the property they pin is exactly the one that broke: the
    // mapping was built in ONE direction, so every pan signal arrived correctly
    // and every pan COMMAND was refused by a backend that could not resolve the
    // model's id. A round-trip assertion is the cheapest thing that fails when
    // half of a two-way mapping goes missing.
    int panIndexForBackendIdForTest(const QString& backendPanId)
    {
        return neutralPanIndexFor(backendPanId);
    }
    QString backendPanIdForTest(const QString& modelPanId) const
    {
        return backendPanIdFor(modelPanId);
    }
    static QString neutralPanIdStringForTest(int panIdx);
    // Stamped with the session being run, as the ingress would.
    void applySliceObservationForTest(SliceObservation observation)
    {
        observation.statusEpoch = m_observationEpoch;
        applySliceObservation(observation);
    }
    // Fire the LAN auto-reconnect timer's handler now instead of waiting for it.
    // Drives the REAL handler, not a copy of its body, so a test can pin what the
    // reconnect restores — see the licensed-capacity case in
    // radio_capacity_declaration_test (#5603 review).
    void triggerAutoReconnectForTest()
    {
        QMetaObject::invokeMethod(&m_reconnectTimer, "timeout", Qt::DirectConnection);
    }
    // Drive the reconnect/reclaim portion of the normalized backend seam
    // without a synthetic radio peer. The socket-free resource test uses these
    // to prove that a reclaimed non-Flex slice is republished.
    void stageSessionModelsForReconnectForTest()
    {
        stageSessionModelsForReconnect();
    }
    // setBackendForTest() does not connect transmitChanged; this is that handler.
    void applyBackendTransmitDeltaForTest(const TransmitDelta& delta)
    {
        applyBackendTransmitDelta(delta);
    }
    bool hasHostCwTextEngineForTest() const { return m_hostCwText != nullptr; }
    void emitBackendSliceChangedForTest(int sliceId, const SliceDelta& delta)
    {
        if (m_backend) {
            emit m_backend->sliceChanged(sliceId, delta);
        }
    }

    // Install a socket-free backend with the same normalized receiver-state
    // bindings used by production. Replacement drops old session models. An
    // optional unopened PanadapterStream must be owned by that backend and
    // live on the model's thread; it exercises the normal DAX holder/PCM path.
    void setBackendForTest(std::unique_ptr<IRadioBackend> backend, const QString& family,
                           PanadapterStream* panStream = nullptr);
    // The production family switch WITHOUT the dial that follows it: calls the
    // same rebuildBackendForFamily() connectToRadio() calls, so the two cannot
    // drift. Builds the REAL backend for `family` through makeBackend(), so a
    // test can cycle every family through construction, the full setupBackend()
    // wiring and teardown with no socket, no device and no radio. Returns false
    // when the family has no backend in this build (RTL without librtlsdr).
    bool rebuildBackendForTest(const QString& family);
private:
    friend class FlexDisplayStatusTestAccess;
    friend class RadioModelSliceLifecycleTestAccess;
    friend class FlexRadioStatusTestPeer;
    friend class RadioNicknameTestAccess;
    friend class FlexStatusTestPeer;
    friend class TuneOutputControlTestAccess;
    friend class TuneOutputDialogTestAccess;
    friend class TxOperationIntegrationTestAccess;
    friend class FlexCommandTestAccess;
    friend class RerouteDeadControlsTestAccess;
    friend class VoiceKeyerTxRouteTestAccess;
    friend class RttyTransmitTestAccess;
    friend class RadioSetupControlTestAccess;
    friend class SessionControlTestAccess;
    friend class RadioAdministrationTestAccess;
    friend class AdaptiveThrottleEchoTestAccess;
    struct PendingAdministrationWrite {
        RadioControlSession session{};
        SessionCommandGuard guard;
        RadioControlFence current;
        RadioControlCompletion completion;
        std::function<void()> written;
        bool delivered{false};
    };
    struct CwAutoTuneOperation;
    ReceiveDispatch dispatchAdministrationRequest(const RadioControlCompletion& completion,
        const RadioControlFence& current, const std::function<void()>& written,
        const std::function<ReceiveDispatch(const RadioControlCompletion&, const RadioControlFence&,
                                           const std::function<void()>&)>& dispatch);
    void finishAdministrationWrite(quint64 ticket, const RadioControlReply& reply);
    void administrationWriteResult(quint64 ticket, bool written);
    void reconcileAdministration();
    void resetAdministration(bool notify = true);
    ReceiveDispatch requestAdministrationSetting(const RadioSetupRequest& request,
        QObject* context, const RadioControlCompletion& completion);
    QHash<quint64, std::shared_ptr<PendingAdministrationWrite>> m_administrationWrites;
    QHash<int, std::shared_ptr<CwAutoTuneOperation>> m_cwAutoTuneOperations;
    quint64 m_administrationTicket{0};
    std::array<quint64, 2> m_administrationRevisions{};
    std::array<std::optional<bool>, 2> m_administrationPending{};
    std::array<bool, 2> m_administrationObserved{};
    quint64 m_rebootRevision{0};
    bool m_rebootQueued{false};
    QString m_rebootRadioSerial;
    bool m_reconcilingAdministration{false};
    bool m_resettingAdministration{false};
    friend class WaveformEnvTestAccess;
    friend class NtpSourcesTestAccess;
    friend struct Ax25DialogTestAccess;
    friend class StoredControlTestAccess;
    friend class TciServerReviewTest;
    friend class TciSpanExtensionTest;
    friend class TransmitDaxHoldTestAccess;
    friend class TxTimeoutTestAccess;

    // Whether this session's path to the radio runs over Tailscale, decided
    // once at GUI-client registration on this thread (networkMtuParam).
    bool m_pathOverTailnet{false};
    // Whether this session's local end sits on Tailscale's interface, decided
    // at the same point; reset by every connect.
    bool m_sessionOverTailscale{false};
    // Bumped at every session end. Captured by deferred work (the multiFLEX
    // peek window) so a timer armed in one session cannot fire into the next.
    quint64 m_sessionGeneration{0};
    quint64 m_spotRequestEpoch{0};
    SpotRequestQueue m_spotRequests;
    bool m_flushingSpotRequests{false};
    quint64 m_bandStackRecallRevision{0};
    quint64 m_stationIntentRevision{0};
    quint64 m_stationOverrideOwner{0};
    std::array<quint64, 5> m_outputIntentRevisions{};
    quint64 m_receiveControlGeneration{0};
    void wireBackendReceiverState();
    void wireBackendMemories();
    bool ownsReceivePan(const PanadapterModel* pan) const;
    void wireBackendReceiveData();
    std::optional<ReceiveTelemetry> backendReceiveTelemetry() const;
    void clearRadioSpeakerReport();
    struct PendingSliceCreate;
    void wireSliceLifecycle();
    void reconcileSliceCreates();
    void expireSliceCreation(quint64 ticket);
    void forgetSliceCreation(quint64 ticket);
    void noteSliceRetirement(int sliceId);
    void compactSliceRetirements();
    std::optional<quint64> retainSliceRetirement(int sliceId);
    void notifySliceCreate(const std::shared_ptr<PendingSliceCreate>& pending,
                           const SliceCreationResult& result);
    bool dispatchSliceRemoval(SliceModel* source, const RadioControlSession& session,
                              bool preserveLastReceiver = true);
    QHash<quint64, std::shared_ptr<PendingSliceCreate>> m_pendingSliceCreates;
    QHash<int, quint64> m_sliceRetirements;
    QHash<int, QPointer<QObject>> m_pendingSliceRemoves;
    quint64 m_nextSliceCreateTicket{0};
    quint64 m_fullDuplexRequestRevision{0};
    quint64 m_fullDuplexObservationRevision{0};
    quint64 m_txSliceSelectionRevision{0};
    quint64 m_backendReceiverGeneration = 0;
    quint64 m_sliceObservationRevision = 0;
    QHash<int, quint64> m_activeSliceObservations;
    // Created by a slice report that has not yet announced it (value: reclaimed).
    QHash<int, std::pair<QPointer<SliceModel>, bool>> m_unpublishedSlices;
    // Our own request to end a diversity pair, for each slice it may leave behind.
    // See expectDiversityEnd().
    struct DiversityEnd {
        QPointer<SliceModel> slice;
        RadioControlSession session;
        quint64 panRevision;   // any newer pan choice wins
        quint64 request;
        QElapsedTimer since;
    };
    QHash<int, DiversityEnd> m_diversityEnds;
    quint64 m_diversityEndRequests = 0;
    void expectDiversityEnd(SliceModel* slice);
    // Our own requests to begin one, by the slice they were made on, which may
    // be gone by now. See matchNewDiversityChild().
    struct DiversityStart {
        QPointer<SliceModel> slice;
        RadioControlSession session;
        QElapsedTimer since;
    };
    QHash<int, DiversityStart> m_diversityStarts;
    void matchNewDiversityChild(SliceModel* child);
    bool m_matchingDiversityChild{false};
    void centerPanOnceReportsSettle(int sliceId);
    PanadapterModel* resolveBackendPan(const QString& backendPanId);
    // Remaining selection bindings and initial global lock observation.
    // Both helpers must be called at every SliceModel construction site.
    void wireSliceObservationsAndTxIntentToBackend(SliceModel* s);
    void wireSliceReceiveIntentsToBackend(SliceModel* s);
    bool m_stagingReceiveModels{false};
    SliceModel* receiveCommandSource() const;
    void dispatchSliceTune(const SliceTuneRequest& request);
    void dispatchSliceMode(const QString& mode);
    void dispatchSliceFilter(const SliceFilterRequest& request);
    void dispatchSliceAgc(const SliceAgcRequest& request);
    void dispatchSliceAgcThresholdMode(AgcThresholdMode mode);
    void refreshSliceReceiveAvailability();
    void dispatchSliceDsp(const SliceDspRequest& request);
    void dispatchSliceAudio(const SliceAudioRequest& request);
    void dispatchSliceWfmForceMono(bool forceMono);
    void dispatchSliceWfmDeemphasis(int microseconds);
    void dispatchSliceWfm(const SliceWfmRequest& request);
    void dispatchSliceSquelch(const SliceSquelchRequest& request);
    void dispatchSliceRxAntenna(const QString& antenna, const QString& previous);
    void dispatchSliceLock(bool locked);
    void dispatchSliceControl(const SliceControlRequest& request);
    void dispatchTransmitControl(const TransmitControlRequest& request);
    void reportReceiveDispatch(ReceiveDispatch result, const QString& operation,
                               bool operatorOrigin = true);
    RadioSetupCompletion fencedSetupCompletion(QObject* context,
                                               const RadioSetupCompletion& completion,
                                               bool requiresLiveSession = true,
                                               int timeoutMs = 30000);
    // dispatchAllowed, when given, is checked again at the final write.
    bool fileTransferEligible(FileTransferPurpose purpose, bool holdingReservation) const;
    FileTransferHandle m_fileTransferOperation;
    // A transverter or USB cable write, refused at the final write once the
    // entity it was aimed at has been removed or replaced.
    // Translate a MODEL pan id to the backend's own id for a command going down
    // the seam. The inverse of resolveBackendPan(); both are needed or the
    // mapping is one-way and every pan command addresses a pan the backend
    // cannot resolve. Published display IDs pass through unchanged.
    QString backendPanIdFor(const QString& modelPanId) const;

    // Waterfall pacing for raw-spectrum (non-Flex) backends: drops pan frames
    // to one row per WaterfallRate::localRowIntervalMs(rate) (0 at rate 100 =
    // gate lifted). A plain drop, not a coalesce: it fixes cadence only, and a
    // row is the single frame that hit the gate (HL2: time-averaged over FFT
    // AVG x 10 ms when FFT AVG > 0; RTL: temporal FFT average; ANAN:
    // WDSP-averaged; Icom: a CI-V sweep). Where rows get integrated is open in
    // RFC #5782 — do not add an accumulator here until it lands.
    QHash<int, qint64> m_backendWfLastRowNs;
    // Backend pan indexes whose latest spectrum frame had a non-finite bin, so
    // a run of dropped frames logs once.
    QSet<int> m_backendNonFiniteSpectrumPans;
    // Pre-seed default only; 100 is the top of the 1..100 rate control and
    // matches SpectrumWidget's m_wfLineDuration default (#4606).
    static constexpr int kBackendDefaultWfRate = 100;
    // Sub-models — value members on main thread (#502)
    MeterModel       m_meterModel;
    AetherSDR::FrontEndOverload m_frontEndOverload;
    // Epoch ms of the last arrival of each class; 0 = never. Written on the
    // hot path, so they are plain scalars rather than anything that allocates.
    qint64 m_lastSpectrumMs{0};
    qint64 m_lastAudioNs{0};
    PcmEpochLease m_lastAudioSource;
    TunerModel       m_tunerModel;
    TransmitModel    m_transmitModel;
    // Transitional desktop actor: existing integrations still enter through
    // the desktop methods. Independent daemon clients use separate granted
    // actors on the same coordinator and cannot obtain this desktop actor.
    TxCoordinator m_txCoordinator;
    TxTimeoutGuard m_txTimeout{[this] { return m_txCoordinator.currentTimeMs(); }};
    QTimer* m_txTimeoutTimer{nullptr};
    quint64 m_txTimeoutInterval{0};
    std::optional<TxTimeoutSettings> m_txTimeoutStored;
    // Releases made inside a key-down call (a refusal rolling itself back) or
    // by the time-out's own stop are not an input letting go.
    int m_txKeyDownDepth{0};
    bool m_txTimeoutStopping{false};
    bool m_radioPttObservedDown{false};
    std::vector<TxCoordinator::Request::Weak> m_txTimeoutRefusedRequests;
    bool m_txTimeoutRefusedClearQueued{false};
    std::shared_ptr<std::atomic_bool> m_transmitServiceSession{std::make_shared<std::atomic_bool>(true)};
    quint64 m_dvkTxRequest{0};
    quint64 m_navtexTxRequest{0};
    TxCoordinator::Intent m_dvkTxIntent;
    TxCoordinator::Intent m_navtexTxIntent;
    void dispatchDvk(const DvkRequest& request, quint64 requestId);
    void dispatchNavtex(const NavtexRequest& request, quint64 requestId);
    TransmitServiceCompletion transmitServiceCompletion(const TransmitServiceCompletion& completion,
        const std::shared_ptr<std::atomic_bool>& current);
    std::shared_ptr<TxController> m_localTxController;
    TxCoordinator::Actor m_desktopTxActor;
    TxCoordinator::Operation m_txOperation;
    std::unique_ptr<TxGrantManager> m_independentTxGrants;
    TxCoordinator::StopRequest m_independentStop;
    TxCoordinator::Producer m_backendTxProducer;
    using TxActivity = TxCoordinator::Activity;
    // One handle per existing compatibility entry point, not per client yet.
    // Future producers retain their own handles rather than sharing these slots.
    QMap<TxActivity, TxCoordinator::Intent> m_localTxIntents;
    unsigned m_txOperationActivities{0}; // includes radio-buffered tails after local handoff
    unsigned m_pendingTxDeliveries{0};
    bool m_txSessionClosing{false};
    bool m_txInputsStopping{false};
    const std::shared_ptr<std::atomic<quint64>> m_transmitStopCount{std::make_shared<std::atomic<quint64>>(0)};
    quint64 m_txCommandEpoch{0};
    // A key-on held until the radio has finished the over before it; see setTransmitImpl().
    struct DeferredKeyOn {
        QPointer<SliceModel> slice;
        qint64 expiresMs;
        TxCoordinator::Operation operation;
        quint64 commandEpoch;
        TransmitModel::PttSource source;
    };
    std::optional<DeferredKeyOn> m_deferredKeyOn;
    bool deferredKeyOnStands() const;
    quint64 m_tuneCommandEpoch{0};
    quint64 m_tuneStopAwaitingIdle{0};
    quint64 m_tuneStopIdle{0};
    quint64 m_atuCommandEpoch{0};
    TxCoordinator::Intent m_atuCommandIntent; // captured before synchronous readback notifications
    TxCoordinator::Intent m_cwxCommandIntent;
    TxCoordinator::Operation m_cwxCommandOperation;
    unsigned m_cwxPendingDeliveries{0};
    bool m_cwxHandoffComplete{false};
    std::shared_ptr<std::atomic<bool>> m_cwxSessionValid{std::make_shared<std::atomic<bool>>(true)};
    std::atomic<quint64> m_cwInputSession{0};
    std::chrono::steady_clock::time_point m_cwInputNotBefore{};
    static qint64 txMonotonicMs();
    bool beginLocalTxActivity(TxActivity activity);
    bool txTimeoutApplies() const;
    void onTxTimeoutTransmitting(bool transmitting);
    void onTxTimeoutTick();
    void expireTransmitTimeout();
    void loadTxTimeoutSettings();
    QString txTimeoutKeyingSource() const;
    bool txTimeoutExemptHolder(const TxCoordinator::Request& request) const;
    bool txTimeoutCanHold(const TxCoordinator::Request& request);
    // False when the holder table is full: the key-down must be refused.
    bool noteTxTimeoutHold(const TxCoordinator::Request& request);
    void noteTxTimeoutRelease(const TxCoordinator::Request& request);
    void noteTxTimeoutRefused(const TxCoordinator::Request& request);
    bool txTimeoutRefused(const TxCoordinator::Request& request) const;
    void publishTxTimeoutLatch(bool before);
    bool beginTxActivity(TxActivity activity, const TxCoordinator::Request* request,
                         bool askKeyObjection = true);
    TransmitModel::KeyingRoute producerKeyingRoute(const TxCoordinator::Request& request,
                                                  TxActivity activity, bool& dispatched);
    bool dispatchTuneIntent(bool on, const TxCoordinator::Request* request = nullptr);
    bool dispatchAtuIntent(bool start, const TxCoordinator::Request* request = nullptr);
    // Why a recording, a keyer or a program cannot be sent in the mode of the TX slice, or empty.
    QString micOnlyModeRefusal() const;
    bool setTransmitImpl(bool tx, TransmitModel::PttSource source,
                         const TxCoordinator::Request* request, bool alreadyClosing = false);
    void endLocalTxActivity(const TxCoordinator::Intent& intent);
    unsigned activeTxActivities() const;
    bool tuneCarrierLive() const;
    // Activities that hold the radio's PTT itself, through setTransmitImpl().
    static constexpr unsigned kPttActivities =
        static_cast<unsigned>(TxActivity::Mox) | static_cast<unsigned>(TxActivity::Rtty);
    static bool holdsPtt(const TxCoordinator::Intent& intent)
    {
        return intent.isActivity(TxActivity::Mox) || intent.isActivity(TxActivity::Rtty);
    }
    static QString rttyInterruptedMessage();
    // For a change to the transmit slice: ends an RTTY over and keeps `apply`
    // until the radio reports receive. Sent before that, the end of the over
    // would go out on the new slice or in the new mode. False, and `apply` not
    // kept, when no RTTY is on.
    bool afterRttyEnds(std::function<void()> apply, const QString& why);
    void runAfterRtty();
    // afterRttyEnds() for a slice's new mode. True when `apply` waits.
    bool modeWaitsForRtty(const SliceModel* source, const QString& mode, std::function<void()> apply);
    // A slice's tune or filter: sent now, or behind the changes that wait in
    // afterRttyEnds(). CAT sets mode, frequency and filter one by one, and the
    // radio applies its own filter with the mode, so the order must hold.
    void sendAfterWaitingChanges(SliceModel* source, std::function<void(SliceModel*)> send);
    std::vector<std::function<void()>> m_afterRtty;
    quint64 m_afterRttyTicket{0};
    bool m_refreshAfterRtty{false};   // a tune or filter waits, see runAfterRtty()
    QString m_rttyEndReason;
    // stopRttyTransmit() for a key-down by `request`, null = the local operator.
    // False for an independent client, which may not interrupt the desktop.
    bool endRttyFor(const TxCoordinator::Request* request);
    // The request requestProducerPttOn() is keying, for the preflight it runs.
    const TxCoordinator::Request* m_keyDownRequest{nullptr};
    bool hasOtherPttHolds(const TxCoordinator::Operation& operation,
                          const TxCoordinator::Intent& excluded) const;
    void completeLocalTxIfDrained();
    void requestIndependentTxStop(const TxCoordinator::Operation& operation);
    void acknowledgeIndependentTxStop(const TxStopEvidence& evidence);
    void acknowledgeTxTransportTeardown(const TxCoordinator::Operation& operation);
    std::function<void()> trackTxDelivery(const TxCoordinator::Operation& operation);
    TxCoordinator::Completion trackTxQueue(const TxCoordinator::Operation& operation,
                                           std::function<void()> finished = {});
    ReceiveDispatch dispatchCwxRequest(const CwTextRequest& request, TxCoordinator::Operation operation,
                                       int epoch, int nChars, RadioControlFence current);
    bool dispatchCwxText(const QString& text, TxCoordinator::Operation operation, int wpm);
    // A radio-side text keyer (CI-V) is handed the whole message at once and
    // reports nothing while it plays, so the model ends the Cwx activity at
    // hand-off. Until this time (txMonotonicMs) the message may still be
    // keying the radio between break-in gaps; 0 when nothing is playing.
    qint64 m_cwxMayPlayUntilMs{0};
    // A radio-side macro (`cwx macro send N`) was queued and has no character
    // count, so it may still be keying after its intent ended at hand-off.
    // Cleared by a CWX clear, a drained batch behind it, an operator cancel or
    // a new session; there is no time bound. Until then cwxTextFrom() is
    // false for every request, so a TCI cw_msg cannot replace even its own
    // client's text: it is queued behind it or refused, never keyed over it.
    bool m_cwxUntrackedMacroQueued{false};
    bool cwxMayStillBePlaying() const;
    void finishCwxDispatch(int epoch, bool untrackedMacro, TxCoordinator::Intent intent);
    TxCoordinator::Completion trackCwxQueue(const TxCoordinator::Operation& operation);
    bool hostCwTextRoute() const;
    // A CW key or paddle is held: a key element is down, or a paddle is held
    // between iambic elements (#5422), by any source.
    bool cwKeyHeld() const;
    bool admitHostCwx(const TxCoordinator::Request& request, const QString& text,
                      const std::function<void()>& onAdmitted, int macroIndex, bool live, bool& held);
    ReceiveDispatch dispatchHostCwxRequest(const CwTextRequest& request);
    bool dispatchHostCwText(const TxCoordinator::Request& request, const QString& text, int wpm);
    void startWaitingHostCwx();
    void hostCwTextEnded(const TxCoordinator::Request& sender, bool refused);
    void createHostCwTextEngine();
    void stopTxOperation(const TxCoordinator::Operation& operation, TxCoordinator::StopReason reason);
    void resetTxOperations();
    void applyBackendTransmitDelta(const TransmitDelta& delta);
    EqualizerModel   m_equalizerModel;
    TnfModel         m_tnfModel;
    SpotModel        m_spotModel;
    CwxModel         m_cwxModel;
    // Created on connect of a backend with hostCwKeyingControl; closed, key up,
    // in resetTxOperations() while the coordinator can still deliver the key-up.
    std::unique_ptr<HostCwTextEngine> m_hostCwText;
    bool m_hostCwTextEdge{false};   // a host-text element is being dispatched, not a paddle
    // True, with the notice and the log line, while host CW text plays.
    bool refuseRemoteCwKeyDown(const QString& debugSource);
    bool m_remoteCwKeyRefused{false};  // a remote key-down was refused; its key-up keys nothing
    bool m_remoteCwKeyDown{false};     // a remote key-down was accepted and is not yet released
    DvkModel         m_dvkModel;
    NavtexModel         m_navtexModel;
    UsbCableModel       m_usbCableModel;
    QTimer              m_usbCableStatusTimer;  // combines quick cable edits
    RadioControlSession m_usbCableStatusSession;
    DaxIqModel          m_daxIqModel;
    FlexWaveformModel   m_flexWaveformModel;
    bool m_waveformEnvApplyActive{false};
    bool m_waveformEnvStagingUncertain{false};
    QString m_waveformEnvStagingSerial;
    std::optional<RadioControlSession> m_waveformEnvAutoClearSession;
    void setWaveformEnvironmentStagingState(bool active, bool uncertain, const QString& serial);
    void autoClearWaveformEnvironmentStaging(bool connected, const RadioCapabilities& caps);
    int  m_waveformEnvConfirmTimeoutMs{60000};
    QList<NtpSourceState> m_ntpSources;
    // An edit in flight, by id. The row is kept through the radio's `removed`
    // (removedSeen) until its re-create status arrives, as FlexLib does; the
    // guard outlives the operation only while that status is still due.
    struct NtpReplaceGuard {
        bool wasEnabled{true};
        bool operating{true};
        bool removedSeen{false};
    };
    QHash<QString, NtpReplaceGuard> m_ntpReplacing;
    std::optional<RadioControlSession> m_ntpListSession;
    NtpListState m_ntpListState{NtpListState::NotRequested};
    QString m_ntpListError;
    int m_ntpListTimeoutMs{NtpSourceRequest::kListTimeoutMs};
    void applyNtpSourceChanges(const NtpSourceDelta& delta);
    ReceiveDispatch dispatchNtpSource(const NtpSourceRequest& request, QObject* replyContext,
                                      const RadioControlCompletion& completion,
                                      std::optional<RadioControlSession> expectedSession);
    void endNtpSourceReplace(const QString& id, NtpSourceReplaceResult::Outcome outcome);
    // A new session, or a radio without NTP sources, starts with no list.
    void syncNtpSources(bool connected, const RadioCapabilities& caps);
    DStarModel          m_dstarModel{nullptr, true};


    QString     m_name;
    QString     m_model;
    QStringList m_declaredBands;    // optional "bands=" declaration (see declaredBands())
    int         m_maxSlices{4};
    // Hand the radio-declared capacity to the Flex backend so the capability
    // descriptor RadioResourceAdapter serializes onto the aetherd protocol
    // agrees with what this model enforces (#5594). Called on connect/seed edges.
    void publishRadioReportedCapacity();

    // Capacity declared in discovery (max_slices / max_panadapters), taken at
    // the connect edge; 0 = undeclared, fall back to the FlexLib model table.
    // Live-status `slices=N` / `panadapters=N` are FREE counts, not capacity (#5603).
    int         m_declaredMaxSlices{0};
    int         m_maxPanadapters{0};
    QString     m_version;          // software version from discovery (e.g. "4.1.5")
    QString     m_versionLabel;     // display-only word for it (Gateware on an HL2)
    QString     m_protocolVersion;  // protocol version from V line (e.g. "1.4.0.0")
    QString     m_chassisSerial;
    QString     m_callsign;
    QString     m_nickname;
    QString     m_region;
    std::optional<int> m_iaruRegion;
    QString     m_radioOptions;
    // Clears every license record of the session, so the next radio inherits
    // none of them, and emits licenseFeaturesChanged when anything was held.
    void clearLicenseState();
    QString     m_licenseRadioId;
    QString     m_licenseMaxVersion;
    LicenseSubscriptionState m_licenseSubscription;
    QHash<QString, LicenseFeatureState> m_licenseFeatures;
    QString     m_ip;
    QString     m_netmask;
    QString     m_gateway;
    QString     m_networkName;
    QString     m_mac;
    bool        m_hasStaticIp{false};
    QString     m_staticIp;
    QString     m_staticNetmask;
    QString     m_staticGateway;
    // Oscillator state
    QString     m_oscState;
    QString     m_oscSetting{"auto"};
    bool        m_oscLocked{false};
    bool        m_extPresent{false};
    bool        m_gpsdoPresent{false};
    bool        m_tcxoPresent{false};
    bool        m_binauralRx{false};
    bool        m_muteLocalWhenRemote{false};
    bool        m_autoSave{true};
    int         m_lineoutGain{50};
    // This radio's client-owned tuning step: restored at connect, seeded into
    // each new slice, and updated by any slice's step change. 0 = none.
    int         m_clientStepHz{0};
    bool        m_lineoutMute{false};
    int         m_headphoneGain{50};
    bool        m_headphoneMute{false};
    bool        m_frontSpeakerMute{false};
    int         m_freqErrorPpb{0};
    double      m_calFreqMhz{15.0};
    int         m_filterVoice{2};
    bool        m_filterVoiceAuto{false};
    int         m_filterCw{2};
    bool        m_filterCwAuto{true};
    int         m_filterDigital{2};
    bool        m_filterDigitalAuto{true};
    bool        m_lowLatencyDigital{true};
    bool        m_enforcePrivateIp{true};
    bool        m_remoteOnEnabled{false};
    bool        m_multiFlexEnabled{true};
    bool        m_txRequested{false}; // local MOX command intent (for edge sync)
    bool        m_cwKeyActive{false}; // true while CW key/paddle is held (#1379)
    // One CW message, for the key objection: opened by a key-down admitted
    // while none runs; ended by the radio reporting un-keyed after it reported
    // keyed, or, with no keyed report, by the break-in delay after the last
    // key-up. The radio's keyed state holds a message open only while TX is
    // this client's (txOwnedByUs()). The objection is asked at its first
    // element only.
    bool        m_cwMessageOpen{false};
    bool        m_cwMessageSawKeyed{false};
    qint64      m_cwMessageLastUpMs{-1};
    bool        cwMessageRunning();
    bool        m_cwxActive{false};   // true while CWX send is in flight (#2047, #2097)
    bool        m_cwPaddleHeld{false}; // true while a paddle is physically held (#5422)
    std::vector<TxCoordinator::Request> m_producerCwPaddleInputs;
    bool        m_cwxDrainArmed{false}; // CWX drain-release latch, immune to interlock flicker (#3949)
    bool        m_txAudioGate{false}; // actual TX audio gate state
    bool        m_radioTransmitting{false}; // raw interlock TX state, any owner
    bool        m_daxTxSelectionRxObserved{false};
    // Last interlock state= the radio reported, any owner; empty until one
    // arrives and on backends that report none. m_radioTransmitting is only
    // `state == TRANSMITTING`, so it is already false in PTT_REQUESTED and
    // UNKEY_REQUESTED; restoring the radio's audio source needs this.
    QString     m_interlockState;
    // Last mox a RadioCapabilities::radioPttObservation backend published; ORed
    // into the command-edge fallback. Always false for every other backend.
    bool        m_backendObservedTransmit{false};
    // The host key followRadioPtt() took for the radio's own PTT, released on the
    // radio's falling edge. m_radioPttKeyed is false when the host was already
    // keyed or the key was refused, so that path never releases another's key.
    TxCoordinator::Producer m_radioPttProducer;
    TxCoordinator::Producer m_radioMicProducer;
    bool                    m_hostMicHeld{false};
    TransmitDriveCeiling    m_transmitDriveCeiling;
    TxCoordinator::Request  m_radioPttInput;
    bool                    m_radioPttKeyed{false};
    bool        m_operatorTransmitting{false}; // owned MOX/PTT/VOX (not tune/ATU/TCI/DAX)
    // TGXL autotune keys over the interlock line, so no PttSource tags it: arm a
    // short window on `tgxl autotune` and latch the cycle as a tune carrier.
    RadioStatusOwnership::TgxlTuneCycle m_tgxlTune;
    QTimer      m_tgxlConfirmTimer;  // re-evaluates a provisional tune at its deadline
    int         m_txFilterKillSamples{0};      // consecutive qualifying meter packets (#4649)
    bool        m_txFilterKillReported{false}; // latched, so we speak once per transmission
    QString     m_lastInterlockNotificationKey;
    qint64      m_lastInterlockNotificationMs{0};
    quint64     m_txFailedNotices{0};   // makes each "tx-failed:" key distinct
    qint64      m_interlockNotificationArmedUntilMs{0};
    TransmitModel::PttSource m_interlockNotificationSource{TransmitModel::PttSource::Mox};
    friend class DigitalVoiceControlTest;
    bool m_digitalVoiceHelperEnabled{false};
    struct VoiceTarget {
        quint64 run;
        quint64 instance;
        quint32 owner;
        bool operator==(const VoiceTarget&) const = default;
    };
    std::optional<VoiceTarget> m_voiceTarget;
    std::optional<DigitalVoiceSelection> m_voiceSelection;
    SessionCommandGuard m_voiceSelectionGuard;
    SessionCommandGuard m_voiceConfigGuard;
    quint64 m_voiceSelectionRevision{0};
    // The selection a key-on is waiting behind, and that key's command epoch.
    quint64 m_voiceKeyRevision{0};
    quint64 m_voiceKeyEpoch{0};
    quint64 m_voiceConfigRevision{0};
    bool m_dstarRuntimeConfigurationPending{false};
    QString     m_lastInterlockSource;   // last seen interlock source= (#2373)
                                         // SW/MIC/ACC/RCA/TUNE per FlexLib
                                         // v4.2.18 ParsePTTSource. Persists
                                         // across status updates that omit
                                         // the field; cleared on non-TX
                                         // interlock states and on disconnect.
    QStringList m_antList;
    mutable QString m_antennaAliasRadioKey;
    mutable QMap<QString, QString> m_antennaAliases;

    QMap<QString, PanadapterModel*> m_panadapters;  // panId → model
    QMap<QString, PanadapterModel*> m_stalePanadapters;  // previous session, kept alive for UI reuse
    // #3977: eviction bookkeeping, all cleared on disconnect (handles are
    // radio-boot-scoped and recycled). m_evictedPredecessorHandles holds
    // radio-CONFIRMED disconnects; m_evictionsInFlight guards double-sends
    // while a `client disconnect` reply is pending.
    QSet<quint32> m_evictedPredecessorHandles;
    QSet<quint32> m_evictionsInFlight;
    QMap<quint32, ForeignPanWrite> m_foreignPanWrites;
    void noteForeignPanWriteIfAny(const QString& panId, quint32 sourceHandle);
    void evictStaleSession(quint32 handle, const QString& reason);
    QString m_activePanId;       // currently active panadapter

    // Radio-authoritative display inventory (#3856 Layer B). Accumulated from
    // ALL "display pan"/"display waterfall" status (ours, foreign, and orphan),
    // pruned on the matching "removed" — independent of m_panadapters, which only
    // holds objects WE own. A leaked waterfall (panafall closed without
    // "display panafall remove") therefore lingers here after its pan is pruned,
    // making it detectable even when the radio has stopped streaming it.
    // Main-thread only (written by display observations, read in the bridge).
    struct RadioDisplayPan { quint32 clientHandle{0}; QString waterfallId; bool ownerKnown{false}; };
    struct RadioDisplayWf  { quint32 clientHandle{0}; QString parentPanId; bool ownerKnown{false}; };
    QMap<QString, RadioDisplayPan> m_radioDisplayPans;        // panId → entry
    QMap<QString, RadioDisplayWf>  m_radioDisplayWaterfalls;  // wfId  → entry
    struct PendingDisplayObservation { qint64 insertedMs{0}; DisplayObservation observation; };
    QMap<QString, PendingDisplayObservation> m_pendingDisplayObservations;
    QElapsedTimer m_displayObservationClock;
    QList<DisplayObservation> m_displayObservationQueue;
    bool m_applyingDisplayObservation{false};
    bool m_displayInventoryUncertain{false};

    AmpModel m_amplifier;            // power amp (PGXL) state + relay (#4094)

    // GPS state
    QString m_gpsStatus;           // "Locked", "Present", "Not Present"
    bool    m_gpsPositionValid{false};
    GpsFixState m_gpsFixState{GpsFixState::Unknown};
    quint64 m_gpsSessionGeneration{0};
    QMetaObject::Connection m_gpsBackendConnection;
    QString m_gpsSource;
    int     m_gpsTracked{0};
    int     m_gpsVisible{0};
    QString m_gpsGrid;
    QString m_gpsAltitude;
    QString m_gpsLat;
    QString m_gpsLon;
    QString m_gpsTime;
    QString m_gpsDate;
    QString m_gpsSpeed;
    QString m_gpsTrack;
    QString m_gpsFreqError;
    bool    m_gpsNtpEnabled{false};
    QString m_gpsNtpServer;
    bool    m_gpsTimeCorrectionEnabled{false};
    QString m_gpsNtpSyncStatus;
    QString m_automationGpsNtpServerAddress;

    // Per-band TX settings (from "transmit band" and "interlock band" status)
    struct TxBandInfo {
        int     bandId{0};
        QString bandName;
        int     rfPower{100};
        int     tunePower{10};
        bool    inhibit{false};
        bool    hwAlc{false};
        bool    accTxReq{false};
        bool    rcaTxReq{false};
        bool    accTx{false};
        bool    tx1{false};
        bool    tx2{false};
        bool    tx3{false};
    };
    QMap<int, TxBandInfo> m_txBandSettings;
    QHash<QString, QString> m_panTransmitInhibitReasons;
    struct StationAntennaSource {
        QPointer<QObject>      owner;
        QString                id;
        StationAntennaViewFn   view;
        StationAntennaSelectFn select;
    };
    std::vector<StationAntennaSource> m_stationAntennaSources;
    struct InhibitedTxSelection {
        int id{-1};
        QPointer<SliceModel> identity;
        RadioControlSession session{};
        quint64 retirement{0};
    };
    QHash<QString, InhibitedTxSelection> m_panTransmitInhibitedTxSlices;
    struct TuneInhibitState {
        enum class Phase { Applying, Active, Restoring };
        int bandId{-1};
        quint64 session{0};
        quint64 backend{0};
        QList<TxBandRequest::Field> pending;
        QList<TxBandRequest::Field> outputs;
        Phase phase{Phase::Applying};
    };
    std::optional<TuneInhibitState> m_tuneInhibit;
    quint64 m_tuneInhibitEpoch{0};
    QMap<int, QSet<TxBandRequest::Field>> m_tuneInhibitKnownOutputs;
    // #5572 firmware-upload retry barrier. Set when an upload is dispatched to
    // the radio; cleared only when a NEW connection is established, so it
    // survives the Radio Setup dialog (and its uploader) being closed.
    bool m_firmwareRetryBlocked{false};

    struct TuneOutputState {
        std::optional<bool> confirmed;
        quint64 requestId = 0;
        bool requested = false;
        QString reason;
    };
    QMap<int, TuneOutputState> m_tuneOutputBands;
    quint64 m_tuneOutputRequestId = 0;
    quint64 m_tuneOutputGeneration = 0;
    void resetTuneOutputControl();
    void wireTuneOutputControl();
    void expireTuneOutputRequest(int bandId, quint64 requestId, quint64 generation);

    int bandIdForFrequency(double freqMhz) const;  // map TX freq → band ID
    bool applyTuneInhibit();    // suppress selected TX outputs before tune
    void restoreTuneInhibit();  // restore only this cycle's temporary writes
    void discardTuneInhibit();
    void relinquishTuneInhibit(const TxBandRequest& request);
    enum class TxBandWrite { Operator, Inhibit, Restore };
    ReceiveDispatch dispatchTxBand(const TxBandRequest& request,
        std::optional<RadioControlSession> expectedSession, QObject* replyContext,
        const RadioSetupCompletion& completion, TxBandWrite origin);
    QString transmitInhibitMessageForSlice(const SliceModel* slice) const;
    QString transmitInhibitMessageForTxSlice() const;
    void enforceTransmitInhibitForPan(const QString& panId);
    void enforceTransmitInhibitForSlice(SliceModel* slice);
    void selectSoleValidTxAntennaIfNeeded(SliceModel* slice, bool txAntennaStatusReceived);
    bool transmitStartBlockedByInhibit(const QString& key);
    struct KeyObjectionEntry {
        QPointer<QObject> owner;
        KeyObjection      objection;
    };
    std::vector<KeyObjectionEntry> m_keyObjections;
    // The gate of an objection the PTT preflight just returned, so its
    // pttBlocked notice is filed under key-objection:<pan>:<gate>.
    QString m_keyObjectionPreflightGate;
    // The first registered objection with something to say, trimmed; empty
    // when none objects or while this client already transmits.
    QString keyObjectionMessage() const;
    // The same question without the "already transmitting" exemption, for a
    // key-on that outlives the current over (VOX on).
    QString firstKeyObjection() const;
    // The refusal: the notice under key-objection:<pan>:<gate> and the pan
    // inhibit's rollback.
    bool transmitStartBlockedByKeyObjection(const QString& gate);
    void emitKeyObjectionNotice(const QString& message, const QString& gate);
    void noteLocalTxSliceEnableIntent(int sliceId);
    bool moxKeysRadioDax() const;
    QString localPttInterlockMessage(TransmitModel::PttSource source) const;
    QString txFilterFrequencyLimitMessage(int lowHz, int highHz) const;
    QString radioInterlockNotificationMessage(const QString& reason, const QString& state) const;
    void applyInterlockStatus(const InterlockStatusDelta& delta);
    void evaluateTxFilterAudioLoss(float scFilt1, float scFilt2);
    void armInterlockNotification(TransmitModel::PttSource source = TransmitModel::PttSource::Mox);
    // Recompute the operator-transmit predicate and emit operatorTransmitChanged
    // on a rising/falling edge. Cheap; safe to call from every TX-state path.
    void updateOperatorTransmit();
    // Raw-TX edge for backends with no interlock status plane (HL2). No-op on
    // Flex, where the edge is decoded from `interlock` status instead.
    void publishBackendTransmitEdge(bool tx);
    // Key or release the host for a radioPttObservation backend's own PTT edge.
    void followRadioPtt(bool down);
    PlaybackOnAir m_playbackOnAir;
    // Command-edge fallback for a backend with no radio TX readback. One that
    // declares RadioCapabilities::hasRadioPttReadback (Icom) waits for the
    // decoded backend edge instead.
    void publishCommandedBackendTransmitEdge(bool tx);
    // Key-on guard for the MOX/TUNE seam paths, which do not run through
    // setTransmit() and therefore missed its canTransmit test. Returns true when
    // keying may proceed; on refusal it rolls back the optimistic transmit state
    // and notifies, so no raw-TX edge is ever published for a refused key.
    bool refuseKeyOnTransmitIncapableBackend();
    // The same guard, for the radio that transmits everywhere EXCEPT the mode
    // it is currently in (WFM on an IC-705, #5040). True when keying may
    // proceed. See the definition for why the refusal has to happen on this
    // side of the seam and not in the backend.
    bool refuseKeyInReceiveOnlyMode();
    // The refusal both of the above perform: raise the interlock notification
    // and roll back TransmitModel's optimistic transmit state. Always false.
    bool refuseKeyWithInterlock(const QString& message, const QString& key);
    bool sendCwInput(bool down, bool ptt, bool notifySidetone,
                     const QString& debugSource, quint64 debugTraceId, quint64 debugSourceMs,
                     std::chrono::steady_clock::time_point scheduledAt,
                     const TxCoordinator::Request* request = nullptr,
                     std::chrono::steady_clock::time_point releaseAt = {});
    bool dispatchCwInput(bool down, bool ptt, bool notifySidetone,
                         const QString& debugSource, quint64 debugTraceId, quint64 debugSourceMs,
                         std::chrono::steady_clock::time_point scheduledAt,
                         const TxCoordinator::Request* request,
                         std::chrono::steady_clock::time_point releaseAt);
    bool m_cwPracticeKeyDown{false};
    quint64 m_cwCommandEpoch{0};
    bool interlockNotificationArmed() const;
    // A transmit-setup change refused while keyed, as a panadapter Notice.
    void noticeTransmitChangeRefused(int sliceId, const QString& message);
    // The TX slice on panId when its keyed close is refused; nullptr otherwise.
    SliceModel* txSliceRefusingKeyedPanClose(const QString& panId) const;
    QList<ClientSplit> m_clientSplits;
    void emitInterlockNotification(const QString& message,
                                   const QString& key,
                                   const QString& panId = QString());

public:
    const QMap<int, TxBandInfo>& txBandSettings() const { return m_txBandSettings; }
    // The TX band table's id for a frequency; -1 outside the table's bands.
    int txBandIdForFrequency(double freqMhz) const { return bandIdForFrequency(freqMhz); }

    struct XvtrInfo {
        std::shared_ptr<SetupStatusLifetime> lifetime;
        int     index{0};
        int     order{-1};
        QString name;
        double  rfFreq{0.0};
        double  ifFreq{0.0};
        double  loError{0.0};
        double  rxGain{0.0};
        double  maxPower{10.0};
        bool    rxOnly{false};
        bool    isValid{false};
        bool    hasIsValid{false};
    };
    const QMap<int, XvtrInfo>& xvtrList() const { return m_xvtrList; }

    // Client-side transverters for a backend that declares
    // RadioCapabilities::clientTransverters. RadioModel translates RF<->IF at
    // the backend seam, so every model and consumer above it (VFO, pan, spots,
    // TCI, rigctl, logging) sees RF. Receive-only: see refuseKeyInReceiveOnlyMode().
    bool usesClientTransverters() const { return m_backend && m_clientXvtrsAvailable; }
    const ClientTransverterSet& clientTransverters() const { return m_clientXvtrs; }
    // The transverter that makes this session receive-only, or none. Every
    // change to it republishes capabilities, so a reader bound to
    // capabilitiesChanged (TCI tx_enable) follows it.
    const ClientTransverter* activeClientTransverter() const
    {
        return usesClientTransverters() ? m_clientXvtrs.active() : nullptr;
    }
    // Why no second slice may open now (a transverter is active on a backend
    // that declares singleOpenSliceSuffices); empty = admitted.
    QString clientTransverterSecondSliceRefusal() const;
    // False, with nothing stored or applied, when the connected backend does
    // not qualify (no capability record, or more than one receiver without
    // singleOpenSliceSuffices).
    bool setClientTransverters(const QVector<ClientTransverter>& list);
    // The frequency a slice transmits on. Equal to its frequency, except under a
    // client transverter with its own TX LO (QO-100: RX 10489.540 transmits on
    // 2400.040), which TCI tx_frequency and logging must report.
    double transmitFrequencyMhz(const SliceModel* slice) const;
    // Ahead of a command that moves the transmitter: a release still held for a
    // stage's tail unkeys first. Pass the slice the command is for (nothing
    // happens unless it transmits), or null when it may move any of them.
    void finishVoiceTailBefore(const SliceModel* moved);
    // Seam entry points for the headless control plane, which tunes a slice or
    // pan without a SliceModel intent. They carry the same RF->IF translation
    // as the desktop path; calling the backend directly would send RF raw.
    // Returns a local refusal message, or an empty string after dispatch.
    QString requestBackendSliceTune(int sliceId, const SliceTuneRequest& request);
    void requestBackendPanCenter(const QString& backendPanId, double hz,
                                 IRadioBackend::PanCenterIntent intent);

private:
    QMap<int, XvtrInfo> m_xvtrList;
    ClientTransverterSet m_clientXvtrs;
    bool m_clientXvtrsAvailable{false};
    void loadClientTransverters();
    // Qualification is the backend's, not the session's: recomputed when its
    // capabilities change and dropped with it in teardownBackend().
    void refreshClientTransverterQualification();
    void clearClientTransverterState();
    void saveClientTransverters();
    void noteClientTransverterActivation(int previousIndex);
    // Evaluate on a copy so a local refusal leaves the selection unchanged.
    std::optional<double> probeClientTransverterRadioMhz(double requestedMhz,
                                                         ClientTransverterSet& probe,
                                                         QString& refusal);
    void commitClientTransverterProbe(const ClientTransverterSet& probe);
    void cacheClientTransverterNativeRange();
    QString clientTransverterReceiveOnlyMessage(const ClientTransverter& t) const;
    // Why VOX may not be turned on on this transverter; empty = admitted.
    QString clientTransverterVoxRefusal(const ClientTransverter& t) const;
    // The record, on a backend with one receiver or one that declares
    // singleOpenSliceSuffices: the active transverter is a single model-wide state.
    bool backendQualifiesForClientTransverters() const;
    // Why t may not be active (IF outside the declared tuning range; or, when
    // activating, more than one slice open); empty = admitted.
    QString clientTransverterActivationRefusal(const ClientTransverter& t, bool activating) const;
    // Hands clientTransverterBackendPowerCap() to the backend when it changes.
    void pushClientTransverterPowerCap();
    // The cap the backend holds drive to: the held Max Power, 0 while a
    // receive-only transverter holds, -1 = none.
    int clientTransverterBackendPowerCap() const;
    // A receive-only transverter holds drive at 0 while active, and after it
    // stops applying until the radio is unkeyed and reports off its IF.
    void updateClientTransverterRxOnlyHold();
    // Some reported receive frequency lies in lowMhz..highMhz, or none is reported.
    bool radioReportedInside(double lowMhz, double highMhz) const;
    // Puts back what the radio last reported after a refused tune, so the
    // slice does not go on showing a frequency the radio is not on.
    void showLastReportedSliceFrequency(SliceModel* slice);
    QHash<int, double> m_xvtrReportedRadioMhz;
    // The active client transverter's Max Power in percent; 0 when none is
    // active or it has none set.
    int clientTransverterPowerCap() const;
    // The cap power requests are held to: the active transverter's, or after
    // leaving it while the radio is still keyed or on its IF, the cap that was
    // in force when it stopped applying. 0 = none.
    int clientTransverterHeldPowerCap() const;
    // A power request held to that cap; unchanged when there is no cap.
    int clientTransverterCappedPower(int percent) const;
    // Lowers the radio's RF power to the cap on entering a capped transverter
    // and writes the earlier value back once the cap no longer applies, the
    // radio is unkeyed and it reports a frequency off the transverter's IF.
    // Never raises power while keyed or on the IF, and never keys.
    void applyClientTransverterPowerCap();
    void writeClientTransverterPower(int percent);
    // Keyed by anything: this client's MOX or TUNE, the radio's own PTT or
    // key, a TX activity in flight, or a CI-V keyer message that may play.
    bool radioMayBeKeyed() const;
    // This client's own over is live: a TX activity it holds or a CI-V keyer
    // message it sent that may still play.
    bool clientOverLive() const;
    // A reported radio frequency lies in the held transverter's IF range, or
    // none has been reported.
    bool radioOnHeldClientTransverterIf() const;
    // A radio-reported power other than the one the radio confirmed for the
    // cap is a change made at the radio: the earlier power is not restored.
    void noteRadioPowerUnderClientTransverterCap();
    // A radio-reported RF power above the cap during this client's own over
    // ends that over: the key-on check cannot see a raise made after key-on.
    void unkeyIfRadioPowerAboveCap();
    // With VOX on, a radio-reported power above the cap turns VOX off and
    // ends a VOX over: the radio keys VOX itself, past the key-on check.
    void endVoxIfRadioPowerAboveCap();
    // Logs the radio's keying and power reports, on change, while a Max
    // Power is in force.
    void logClientTransverterTxReport(const TransmitDelta& d);
    // The same for the level the radio reports while this client's TUNE
    // carrier runs (TransmitDelta::tuneCarrierPower).
    void unkeyIfTuneCarrierAboveCap(int percent);
    void unkeyAboveClientTransverterCap(int percent, int cap);
    // The RF power to write back on leaving the capped transverter; -1 = none.
    int m_xvtrRestoreRfPower{-1};
    // The last Max Power applied; held after leaving until the radio is
    // unkeyed and off the IF.
    int m_xvtrAppliedCap{0};
    // The IF range of the transverter the held cap belongs to.
    double m_xvtrHeldIfLowMhz{0.0};
    double m_xvtrHeldIfHighMhz{0.0};
    // The cap no longer applies, but power stays held until the radio is
    // unkeyed and reports a frequency off the IF.
    bool m_xvtrHoldAfterLeave{false};
    // The RF power the radio was last set to for the cap, and whether the
    // radio has reported it since. -1 = none.
    int m_xvtrLastWrittenPower{-1};
    // The last keying and power values logged while a Max Power is in force;
    // -1 = none logged yet.
    int m_xvtrLoggedMox{-1};
    int m_xvtrLoggedTune{-1};
    int m_xvtrLoggedRfPower{-1};
    int m_xvtrLoggedCarrier{-1};
    bool m_xvtrWriteConfirmed{false};
    QTimer* m_xvtrRestoreRetry{nullptr};
    // The cap waits for the radio's first RF power report.
    bool m_xvtrCapPending{false};
    bool m_xvtrWritingPower{false};
    bool m_xvtrApplyingCap{false};
    // The cap last handed to the backend; empty = none handed yet.
    std::optional<int> m_xvtrBackendCap;
    bool m_xvtrRxOnlyHold{false};
    double m_xvtrRxOnlyIfLowMhz{0.0};
    double m_xvtrRxOnlyIfHighMhz{0.0};

    // Backward-compat helpers for active panadapter (Phase 1)
    QString activeWfId() const {
        auto* p = activePanadapter();
        return p ? p->waterfallId() : QString();
    }
    void setActiveWfId(const QString& id) {
        if (auto* p = activePanadapter()) p->setWaterfallId(id);
    }
    bool activePanResized() const {
        auto* p = activePanadapter();
        return p ? p->isResized() : false;
    }
    void setActivePanResized(bool r) {
        if (auto* p = activePanadapter()) p->setResized(r);
    }
    bool activeWfConfigured() const {
        auto* p = activePanadapter();
        return p ? p->isWaterfallConfigured() : false;
    }
    void setActiveWfConfigured(bool c) {
        if (auto* p = activePanadapter()) p->setWaterfallConfigured(c);
    }

private:
    QList<SliceModel*> m_slices;
    QMap<int, QString> m_rawSliceModeLists;
    QMap<int, SliceModel*> m_staleSlices;  // previous session, kept alive for UI reuse
    quint64 m_sessionModelGeneration{0};
    // chassis_serial of the radio the staged session models came from.
    // Reclaim-by-ID is only valid against the same radio — slice indexes and
    // stream IDs collide near-certainly across different radios.
    QString m_staleSessionSerial;
    // Discovery serial of the non-Flex session that actually connected. This
    // cannot be derived from m_lastInfo at disconnect: a same-family selection
    // replaces m_lastInfo before the old backend emits disconnected().
    QString m_connectedSessionSerial;
    // #3977: OUR handle from the PREVIOUS session (captured at registration
    // into m_ownSessionHandle, consumed at stage time). Reclaim eviction must
    // only fire when the staged pan still records THIS handle — pan status
    // parsing (client_handle) can legitimately rewrite a pan's owner to
    // another live client before we disconnect (ownership transfer), and
    // evicting that client would kick a healthy session, not a zombie.
    quint32 m_staleSessionOwnHandle{0};
    quint32 m_ownSessionHandle{0};   // this session's handle, set at registration
    QMap<int, MemoryEntry> m_memories;
    QMap<int, quint64> m_memorySlotRevisions;
    QMap<int, quint64> m_memorySlotRetirements;
    QMap<int, quint64> m_memoryWriteIntents;
    // Backing store for m_memories when the radio has no memory slots of its
    // own. It is always constructed but only read/written on that path, so a
    // Flex session never touches the file.
    LocalMemoryBank m_localMemories;
    // Does the radio THIS SESSION belongs to own its memory slots? Latched on the
    // connect edge and held across an unexpected drop, because isConnected()
    // alone cannot tell "never connected" from "the link blipped and a reconnect
    // is armed" — and during a blip the Memory dialog stays fully usable, so an
    // Add would be answered by the host bank, reported as saved, then wiped by
    // syncMemoryStoreForSession() on reconnect, leaving a phantom channel in
    // memories.json that reappears on every later disconnect. Cleared only when
    // the session really ends. See usesLocalMemoryBank().
    bool        m_sessionRadioOwnsMemories{false};
    bool        m_memoryRefreshActive{false};
    int         m_memoryImportFailures{0};
    QStringList m_globalProfiles;
    QString     m_activeGlobalProfile;
    bool        m_profileDatabaseImporting{false};
    bool        m_profileDatabaseExporting{false};
    bool        m_cwProfilesRequested{false};   // this session asked for "profile cw info"
    RadioStatusOwnership::RemoteAudioRxTracking m_rxAudio;
    bool m_lineOutAudioRequested{false};
    bool m_lineOutPcAudioOffConsent{false};
    struct DaxStreamDebugState {
        QString type;
        quint32 clientHandle{0};
        int daxChannel{0};
        int daxIqChannel{0};
        int sliceId{-1};
        int daxIqRate{0};
        QString panId;
        QString ip;
        bool active{false};
        bool tx{false};
        bool activeKnown{false};
        bool txKnown{false};
    };
    QMap<quint32, DaxStreamDebugState> m_daxStreamDebug;
    quint32     m_daxTxStreamId{0};
    bool        m_daxTxActive{false};
    bool        m_daxTxKnown{false};
    quint64     m_daxTxSession{1};
    quint64     m_daxTxIncarnation{1};
    quint64     m_daxTxObservationRevision{0};
    quint64     m_daxTxTicket{0};
    quint64     m_daxTxCreateTicket{0};
    QMap<quint32, quint64> m_daxTxRetiredAt;
    struct DaxTxOwnershipIntent {
        quint64 ticket{0};
        quint64 session{0};
        quint64 incarnation{0};
        quint64 startRevision{0};
        quint32 streamId{0};
        bool take{false};
        bool dispatched{false};
        bool accepted{false};
        DaxTxRequestGuard guard;
    };
    DaxTxRequestGuard m_daxTxCreateGuard;
    std::optional<DaxTxOwnershipIntent> m_daxTxOwnershipIntent;
    std::vector<TxCoordinator::Request::Weak> m_daxTxInputs;
    QTimer m_daxTxGuardTimer;
    TxAudioSession m_txAudioSession;
    DaxTxAudioPermit m_daxTxAudioPermit{DaxTxAudioPermit::blocked()};
    bool m_daxTxUncertain{false};
    QString m_daxTxOutcome;
    QString m_daxTxError;
    TxCoordinator::Producer m_daxBridgeProducer;
    QMetaObject::Connection m_daxBridgeConnection;
    std::shared_ptr<std::atomic_bool> m_hardwareDaxLive;
    int m_hardwareDaxSlice{-1};
    QString m_hardwareDaxSource;
    bool        m_wsprTxOwnershipRequested{false};
    TxCoordinator::Request m_wsprTxInput;
    bool        m_wsprTxTransition{false};
    bool        m_wsprTxYieldAfterUse{false};
    bool        m_wsprTxReleaseWhenReady{false};
    // The beacon armed against a seam-audio backend, so it borrowed no Flex DAX
    // stream and no `transmit dax`. Latched by prepareWsprTransmit() and the
    // only thing releaseWsprTransmit() has to undo on that path.
    bool        m_wsprTxSeamAudioArmed{false};
    quint32     m_daxTxClientHandle{0};
    bool        m_daxTxCreatePending{false};
    // acquireTransmitDax() table: a bit per DaxTxFlagHolder, the flag the
    // first hold found, and a restore owed once the radio reaches RX.
    quint8      m_transmitDaxHolders{0};
    bool        m_transmitDaxBaseline{false};
    bool        m_transmitDaxRestorePending{false};
    // TransmitModel::daxWrites() just after the hold's own last setDax(). Any
    // other value at release means someone wrote the flag after the hold did,
    // and that newer choice is not the hold's to undo (#7822).
    quint64     m_transmitDaxOwnWriteMark{0};
    void        resetTransmitDaxSessionState();
    void        finishTransmitDaxRelease();
    bool        transmitDaxEffective() const;
    bool        radioReceivingForTransmitDax() const;
    bool        localTxCompletionDrained() const;
    void        observePttForSelection(bool keyed);
    QSet<quint32> m_deadDaxRxSeen;
    QSet<quint32> m_externalDaxTxSeen;
    QSet<quint32> m_externalDaxRxSeen;
    // #1439 nudge one-shot (#4383): stream ids we have already re-asserted
    // `slice set dax=` for. Armed on nudge send, cleared only on a real
    // `stream remove` (unregisterDaxStream). Stops the radio's own transient
    // empty-slice= unbind echo from re-triggering the nudge → #4009 storm.
    QSet<quint32> m_nudgedDaxStreams;
    quint64 m_radioObservationGeneration{0};
    SmartLinkAccountModel m_smartLinkAccounts;
    bool m_wanSession{false};
    QSet<int>          m_ownedSliceIds;   // slice IDs that belong to our client
    QHash<int, quint32> m_foreignSliceOwners;  // slot id → owning client handle
    struct ReservedSlice {
        QString label;
        QString panId;
        double frequencyMhz{0.0};
    };
    QHash<int, ReservedSlice> m_reservedSlices;
    QHash<int, int>    m_reservedDax;         // reserved slot id → its DAX channel, as the radio reports
    RegistrationGate   m_registrationGate;
    QSet<int>          m_automationSliceFixtures; // disconnected bridge fixtures
    bool               m_automationSliceFixtureBaselineActive{false};
    QString            m_automationSliceFixtureBaselineModel;
    int                m_automationSliceFixtureBaselineMaxSlices{4};
    bool               m_txOwnedByUs{true};  // true when tx_client_handle matches our handle
    bool               m_fullDuplex{false};
    bool               m_transmitFrequencyCheck{false};
    std::optional<bool> m_radioDialLocked;
    int                m_rttyMarkDefault{2125};
    quint32            m_txClientHandle{0};  // handle of the client that owns TX
    qint64             m_profileLoadRadioStateWriteHoldUntilMs{0};

    // #4142 — user pan writes deferred while the profile-load hold is
    // armed. Field-wise coalescing lives in the queue
    // type; see ProfileLoadPanWriteQueue.h for the semantics and
    // profile_load_command_test for the contract.
    ProfileLoadPanWriteQueue m_pendingProfileLoadPanWrites;
    // Single owner of the replay schedule (stop/start re-arm — never a fan of
    // one-shot timers, which would fire a stale flush for every extension).
    QTimer m_profileLoadPanWriteFlushTimer;
    struct UnconfirmedProfileLoad {
        quint64 serial;
        QString type;
        QString name;
        RadioControlSession session;
    };
    std::optional<UnconfirmedProfileLoad> m_unconfirmedProfileLoad;
    quint64 m_profileLoadSerial{0};
    QTimer m_profileLoadRecoveryTimer;

    quint64 m_clientLifecycleRevision{0};
    QMap<quint32, quint64> m_clientLifecycles;
    QSet<quint32> m_liveClientHandles;
    QSet<quint32> m_retiredClientHandles;
    bool m_clientHistoryComplete{true};
    static constexpr qsizetype kMaxObservedClients = 256;
    static constexpr qsizetype kMaxRetiredClients = 1024;
    QMap<quint32, ClientInfo> m_clientInfoMap; // handle → full client info
    std::function<void()> m_multiFlexContinuation; // saved continuation during conflict pause
    QMap<quint32, QString> m_clientStations;   // handle → station name (legacy, kept in sync)
    QList<quint32> m_pendingClientDisconnects; // LAN picker selection for the next attempt
    QList<quint32> m_registrationClientDisconnects; // consumed before this attempt registers
    QSet<quint32> m_announcedClientConnections; // client login notices shown this session
    QSet<quint32> m_startupClientConnections; // clients present before our connect status replay
    QElapsedTimer m_clientConnectionNoticeTimer;
    static constexpr qint64 CLIENT_CONNECTION_STARTUP_SUPPRESS_MS = 5000;
    void clearAutomationSliceFixtures();
    void restoreAutomationSliceFixtureBaseline();

    SleepInhibitor m_sleepInhibitor;     // prevents OS idle sleep while connected
    LatencyCriticalHold m_latencyCritical;   // macOS: asks for timer precision while connected
    bool m_radioWakeActive = false;
    quint64 m_radioWakeGeneration = 0;
    QString m_radioWakeModel;
    void cancelRadioWake();
    void finishRadioWake(const QString& message, bool success);
    RadioInfo m_lastInfo;               // stored for auto-reconnect
    bool      m_intentionalDisconnect{false};
    // See isConnectAttemptInFlight(). Set by the connect entry points, cleared
    // by every way an attempt can end.
    bool      m_connectAttemptActive{false};
    quint64   m_connectionIntentRevision{0};
    quint64 m_certificateDecisionId{0};
    struct CertificateDecision { quint64 id; quint64 backend; quint64 attempt; quint64 intent; };
    std::optional<CertificateDecision> m_certificateDecision;
    bool      m_forcedDisconnectInProgress{false};
    GuiClientRegistrationState m_guiClientRegistrationState;
    // Suppress connection-error toasts between rebootRadio() and the next
    // successful reconnect — multiple `Connection refused` retries fire
    // while the radio is still booting and would otherwise spam the UI.
    bool      m_rebootInProgress{false};
    QTimer    m_reconnectTimer;
    // RFC #4603 PR 3: debounces operatingStateChanged into one store write.
    // The companion max-wait timer guarantees a sustained burst (continuous
    // tuning) still stores at least every interval; the disconnect path
    // flushes whatever is pending (PR #4619 review — the state most likely
    // to be lost was the operator's last edit before disconnecting).
    QTimer    m_operatingStateSaveTimer;
    QTimer    m_operatingStateMaxWaitTimer;

    // ── Network quality monitor ──
    // Take a transport snapshot from the backend seam: feed the loss window,
    // rescore the link, and beat the heartbeat if traffic actually arrived.
    void applyBackendLinkStats(const IRadioBackend::LinkStats& stats);
    // Everything a new scoring session must forget. Shared by the two paths that
    // start one — the Flex ping timer and the first backend LinkStats snapshot —
    // because when it was open-coded in both they drifted.
    void resetNetworkQualitySession();
    void startNetworkMonitor();
    void stopNetworkMonitor();
    void evaluateNetworkQuality();
    void resetNetworkHealthSamples();
    void recordNetworkHealthSample(int currentErrors, int currentPackets);
    enum class NetState { Off, Excellent, VeryGood, Good, Fair, Poor };
    void applyAdaptiveFrameRate(NetState newState, NetState oldState);
    static int fpsCapForState(NetState s);  // single source of truth; see obs. 1 in PR review
    // adaptiveWfRateForCap() and sendAdaptiveCapToPan() are in the public
    // network-diagnostics section (#4261).
    double networkQualityTargetScore(int pingMs) const;
    NetState networkStateForScore(double score, NetState currentState) const;
    bool usesRemoteNetworkThresholds() const;

    static constexpr int LAN_PING_FAIR_MS = 50;
    static constexpr int LAN_PING_POOR_MS = 100;
    static constexpr int REMOTE_PING_FAIR_MS = 180;
    static constexpr int REMOTE_PING_POOR_MS = 350;
    static constexpr int NETWORK_LOSS_WINDOW_SAMPLES = 10;
    static constexpr int NETWORK_MIN_LOSS_WINDOW_PACKETS = 100;

    QTimer        m_pingTimer;           // 1-second interval
    // RTT now measured by RadioConnection::pingRttMeasured at socket-read time
    int           m_lastPingRtt{0};      // ms
    int           m_maxPingRtt{0};       // max RTT seen this session
    int           m_lastErrorCount{0};   // snapshot for delta
    int           m_lastPacketCount{0};  // snapshot for delta
    int           m_lossSamplePackets[NETWORK_LOSS_WINDOW_SAMPLES]{};
    int           m_lossSampleErrors[NETWORK_LOSS_WINDOW_SAMPLES]{};
    int           m_lossSampleCursor{0};
    int           m_lossSampleCount{0};
    int           m_packetLossWindowPackets{0};
    int           m_packetLossWindowErrors{0};
    double        m_networkQualityScore{100.0};
    NetState      m_netState{NetState::Off};
    int           m_pingMissCount{0};          // consecutive unanswered pings
    bool          m_pingDisconnectTriggered{false};
    qint64        m_lastMultiFlexClientConnectMs{0};
    qint64        m_multiFlexPingGraceUntilMs{0};
    // Normal: disconnect after 5 unanswered pings (~5 s).
    // Poor: allow 15 (~15 s) — adaptive throttle has already cut UDP load, so
    // brief TCP stalls are more likely to be transient congestion than a dead link.
    static constexpr int PING_MISS_DISCONNECT      = 5;
    static constexpr int PING_MISS_DISCONNECT_POOR = 15;
    static constexpr qint64 MULTIFLEX_CLIENT_CONNECT_PING_GRACE_MS = 5000;
    // Minimum time at a throttled state before the throttle is allowed to lift.
    // Prevents Good<->VeryGood oscillation: reducing fps lowers UDP load which
    // improves the score, which would immediately lift the throttle and restart
    // the cycle. 5 s of hysteresis breaks the loop without delaying recovery
    // on a genuinely improving link.
    static constexpr qint64 THROTTLE_MIN_DWELL_MS = 5000;
    qint64 m_lastThrottleEngageMs{0};   // QDateTime::currentMSecsSinceEpoch() at last engage
    bool   m_pendingThrottleLift{false}; // lift deferred by min-dwell; fired in evaluateNetworkQuality()
    PanBandTransitions m_panBandTransitions;

    // Backend-reported statistics for stream-only transports. Populated from
    // IRadioBackend::linkStatsUpdated; every fallback is gated on `reported`
    // and consults the Flex sources first, so the Flex path is unaffected.
    IRadioBackend::LinkStats m_linkStats;

    // What this backend's transport can measure, independent of the live
    // counters stopNetworkMonitor() drops. Keeps a disconnected HL2 from falling
    // back to the Flex branch and rendering "< 1 ms".
    // Sticky-once-true per field; reset only in teardownBackend().
    struct BackendLinkShape {
        bool reports   = false;   // a backend has published a LinkStats at all
        bool hasRtt    = false;   // ...and that transport times a round trip
        bool hasTiming = false;   // ...and it measures delivery spacing
    };
    BackendLinkShape m_backendLinkShape;

    // True when the network figures come from the backend seam rather than from
    // a Flex PanadapterStream. The single predicate every fallback branches on.
    bool usesBackendLinkStats() const { return !hasCommandPlane() && m_linkStats.reported; }

    // Network diagnostics — byte counters for rate calculation

public:
    // Network diagnostics getters
    int     lastPingRtt()      const { return m_lastPingRtt; }
    int     maxPingRtt()       const { return m_maxPingRtt; }

    // Whether the current transport has a round trip to time at all (HL2
    // Protocol 1 is one-way and has none). Every RTT readout must ask this
    // first: lastPingRtt() answers 0 when unmeasured, which renders "< 1 ms".
    // Answers for the wire, not the moment: between sessions m_linkStats is
    // cleared, so the last branch consults the latched shape.
    bool    hasLinkRtt() const {
        if (hasCommandPlane())
            return true;                        // Flex VITA-49 stack: TCP ping RTT
        if (m_linkStats.reported)
            return m_linkStats.rttMs >= 0;      // live snapshot from the seam
        return !m_backendLinkShape.reports || m_backendLinkShape.hasRtt;
    }
    // Whether the transport has produced a delivery-timing window yet. Same trap
    // as the RTT: the seam's -1 means "not measured", the getters clamp it to 0
    // for the charts, and formatNetworkMs(0) renders "< 1 ms". A backend is
    // `reported` from its first tick on purpose (so the readouts leave the Flex
    // branch immediately), but its first gap window has not closed yet — so for
    // about a second the pane would advertise sub-millisecond delivery it has
    // not measured.
    bool    hasLinkTiming() const {
        if (hasCommandPlane())
            return true;
        if (m_linkStats.reported)
            return m_linkStats.gapMs >= 0;
        return !m_backendLinkShape.reports || m_backendLinkShape.hasTiming;
    }
    // Whether per-stream (Audio / FFT / Waterfall / Meter / DAX) sequence
    // counters exist. They are a property of the Flex VITA-49 multiplex, where
    // each category is a separately-sequenced stream on one socket. A transport
    // that carries everything in one stream has nothing to break down, and
    // rendering five rows of "0 / 0 packets" for it invents a distinction the
    // wire does not have.
    bool    hasStreamCategoryStats() const;
    bool    pendingThrottleLift() const { return m_pendingThrottleLift; }
    int     currentAdaptiveFpsCap() const;  // 0 = throttle inactive
    // The 1..100 waterfall RATE the adaptive throttle caps to for a given fps
    // cap — NOT milliseconds, see core/WaterfallRate.h for why the distinction
    // is load-bearing. Public so MainWindow can recognize (and suppress) that
    // cap's own status echo while distinguishing it from a real radio/profile
    // update (#4261).
    int     adaptiveWfRateForCap(int fpsCap) const;
    // Send one pan the adaptive cap's FPS and waterfall rate. Public so
    // MainWindow can put the cap back on after a band change while capped.
    // Does nothing while the pan has a band change in flight.
    void    sendAdaptiveCapToPan(const QString& panId, int fpsCap);
    // True while a band change sent to this pan awaits its reply: the client
    // does not hold the new band's rates yet (see PanBandTransitions).
    bool    panBandInFlight(const QString& panId) const
    { return m_panBandTransitions.inFlight(panId); }
    // True while another pan's display write to this one must wait for its
    // band change: the change is in flight and the radio owns the values.
    bool    holdsPanDisplayWrites(const QString& panId) const
    { return !shapesDisplayRatesLocally() && panBandInFlight(panId); }
    // Holds a Link Rates or Clone write until the band change settles; false
    // when the pan takes it now. takeHeldPanDisplayWrites() hands back what is
    // still held, once, after panBandSettled, in the session that held it.
    bool    holdPanDisplayWrite(const QString& panId, PanDisplayField field, int value);
    QHash<PanDisplayField, int> takeHeldPanDisplayWrites(const QString& panId);
    // A newer write of the field on that pan, sent or not, replaces the held one.
    void    supersedeHeldPanDisplayWrite(const QString& panId, PanDisplayField field)
    { m_panBandTransitions.supersede(panId, field); }
    QString networkQuality()   const;
    int     packetLossWindowSeconds() const { return NETWORK_LOSS_WINDOW_SAMPLES; }
    int     packetLossWindowDrops() const { return m_packetLossWindowErrors; }
    int     packetLossWindowPackets() const { return m_packetLossWindowPackets; }
    double  packetLossPercent() const;
    int     audioPacketGapMs() const;
    int     audioPacketGapMaxMs() const;
    int     audioPacketJitterMs() const;
    int     packetDropCount()  const;
    int     packetTotalCount() const;
    qint64  rxBytes()          const;
    qint64  txBytes()          const;
    QString targetRadioIp()    const;
    QString selectedSourceMode() const;
    QString selectedSourcePath() const;
    QString localTcpEndpoint() const;
    QString localUdpEndpoint() const;
    bool    firstUdpPacketSeen() const;

    // Per-category stream stats (Audio, FFT, Waterfall, Meter, DAX)
    ReceiveStreamStats::Counters categoryStats(ReceiveStreamStats::Category cat) const;
    SpectrumDecodeScale setReceiveRange(PanadapterModel* pan, float low, float high, bool waitForEcho = false);
    void cancelReceiveRange(PanadapterModel* pan);
    void setReceiveHeight(PanadapterModel* pan, int pixels);
    void setReceiveBufferBytes(int bytes);
    void setReceiveConcealment(bool enabled);
    std::optional<ReceiveStreamDiagnostics> receiveStreamDiagnostics() const;
    void resetReceiveOrphans();
    QVector<AudioStreamDiagnostics> audioStreamDiagnostics() const;
    void resetAudioStreamDiagnostics();

private:
    // Per-consumer replay cursors for the three typed PCM relays wired in
    // the backend relay and the demodulated audio bus.
    PcmFrameGate m_backendPcmGate;
    PcmFrameGate m_slicePcmGate;
    PcmFrameGate m_demodPcmGate;
};

} // namespace AetherSDR

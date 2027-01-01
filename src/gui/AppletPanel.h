#pragma once

#include "core/AudioEngine.h"
#include "core/backends/RadioCapabilities.h"
#include "AppletRailMetrics.h"
#include "SharedTxMeterSelection.h"
#include "VuMeterSettings.h"

#include <QWidget>
#include <QMap>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <QVector>

class QComboBox;
class QPushButton;
class QScrollArea;
class QTimer;
class QVBoxLayout;
class QHBoxLayout;
class QGridLayout;

namespace AetherSDR {
class ContainerManager;
class ContainerWidget;
} // namespace AetherSDR

namespace AetherSDR {

class SliceModel;
class RxApplet;
class BandApplet;
class SMeterSettingsDialog;
class SMeterWidget;
class CrossNeedleMeterApplet;
class CrossNeedleMeterWidget;
class TunerApplet;
class AmpApplet;
class DemoApplet;
class AcomApplet;
class SpeApplet;
class VkampApplet;
class PassiveAmpApplet;
class Kpa500Applet;
class Kat500Applet;
class Kxpa100Applet;
class Kpa1500Applet;
class RfkitApplet;
class OmPowerApplet;
class LpMeterApplet;
class Lp500MeterApplet;
class TxApplet;
class PhoneCwApplet;
enum class MicMeterSessionState;
class PhoneApplet;
class EqApplet;
class WaveApplet;
class AetherClockApplet;
class WfmApplet;
class PureSignalApplet;
class TxLinearityPanel;
class TxProcApplet;
class MiniPanApplet;
class ClientEqApplet;
class ClientCompApplet;
class ClientGateApplet;
class ClientTubeApplet;
class ClientPuduApplet;
class ClientReverbApplet;
class ClientCfcApplet;
class ClientMultibandApplet;
class ClientRxDspApplet;
class ClientChainApplet;
class CatControlApplet;
class DaxApplet;
class TciApplet;
class DaxIqApplet;
class AntennaGeniusApplet;
class ContainerStatusLight;
class ShackSwitchApplet;
class GreenHeronApplet;
class MeterApplet;
class ProfileSwitcherApplet;
class HealthApplet;
class SatelliteApplet;
class MqttApplet;
class KiwiSdrApplet;
class FavoritesPickerDialog;
#ifdef HAVE_RADE_V2
class RadeApplet;
#endif

// AppletPanel — right-side panel with a row of toggle buttons at the top,
// an S-Meter gauge below them, and a scrollable stack of applets.
// Multiple applets can be visible simultaneously. Applets can be reordered
// by dragging their title bars (QDrag with custom MIME type).
class AppletPanel : public QWidget {
    Q_OBJECT

public:
    explicit AppletPanel(QWidget* parent = nullptr);

    static constexpr int kRailWidth      = AppletRailMetrics::kRailWidth;
    static constexpr int kRailScrollBarW = AppletRailMetrics::kRailScrollBarW;
    static constexpr int kStackedApplet  = AppletRailMetrics::kStackedApplet;

    void setSlice(SliceModel* slice);
    void setAntennaList(const QStringList& ants);
    void setMaxSlices(int maxSlices);
    void clearSliceButtons();
    void updateSliceButtons(const QList<SliceModel*>& slices, int activeSliceId);

    RxApplet*     rxApplet()      { return m_rxApplet; }
    BandApplet*   bandApplet()    { return m_bandApplet; }
    SMeterWidget* sMeterWidget()  { return m_sMeter; }
    CrossNeedleMeterWidget* crossNeedleMeterWidget() const;
    // swrMeasured false: swr is a stand-in for one the source did not report.
    void setMeterTxValues(float forwardWatts, float swr, bool swrMeasured = true);
    void setStandardMeterTxValues(float forwardWatts, float swr, bool swrMeasured);
    void setStandardRadioMeterTxValues(float forwardWatts,
                                       float forwardWattsInstant,
                                       float swr, bool swrMeasured);
    void setCrossNeedleDirectionalValues(float forwardWatts,
                                         float reflectedWatts,
                                         float swr,
                                         bool reflectedPowerMeasured);
    void setMeterTransmitting(bool transmitting);
    // fittedRedStartWatts above 0: a passive amplifier's fitted S-Meter arc
    // (SharedTxMeterSelection::fittedRedStartWatts).
    void setMeterPowerScale(int maxWatts, bool amplifierActive, int fittedRedStartWatts = 0);
    // The shared TX power is an estimated or measured output of an amplifier
    // with no data link (None: the source reports its own power).
    void setMeterTxPowerQualifier(TxPowerQualifier qualifier);
    // The shared TX meter source changed; call before setMeterPowerScale().
    void meterSourceChanged();
    TunerApplet*  tunerApplet()   { return m_tunerApplet; }
    AmpApplet*    ampApplet()     { return m_ampApplet; }
    DemoApplet*   demoApplet()    { return m_demoApplet; }
    AcomApplet*   acomApplet()    { return m_acomApplet; }
    SpeApplet*    speApplet()     { return m_speApplet; }
    VkampApplet*  vkampApplet()   { return m_vkampApplet; }
    Kat500Applet* kat500Applet() { return m_kat500Applet; }
    Kxpa100Applet* kxpa100Applet() { return m_kxpa100Applet; }
    PassiveAmpApplet* passiveAmpApplet() { return m_passiveAmpApplet; }
    Kpa500Applet* kpa500Applet()  { return m_kpa500Applet; }
    Kpa1500Applet* kpa1500Applet() { return m_kpa1500Applet; }
    RfkitApplet*  rfkitApplet()   { return m_rfkitApplet; }
    LpMeterApplet* lpMeterApplet() { return m_lpMeterApplet; }
    Lp500MeterApplet* lp500MeterApplet() { return m_lp500MeterApplet; }
    TxApplet*       txApplet()       { return m_txApplet; }
    PhoneCwApplet*  phoneCwApplet()  { return m_phoneCwApplet; }
    PhoneApplet*    phoneApplet()    { return m_phoneApplet; }
    EqApplet*       eqApplet()       { return m_eqApplet; }
    WaveApplet*     waveApplet() const { return m_waveApplet; }
    AetherClockApplet* aetherClockApplet() const { return m_aetherClockApplet; }
    WfmApplet* wfmApplet() const { return m_wfmApplet; }
    PureSignalApplet* pureSignalApplet() const { return m_pureSignalApplet; }
    TxProcApplet* txProcApplet() const { return m_txProcApplet; }
    TxLinearityPanel* txLinearityApplet() const { return m_txLinearityApplet; }
    MiniPanApplet*  miniPanApplet() const { return m_miniPanApplet; }
    // Phase 7.1: each side has its own CEQ applet — clientEqTxApplet()
    // is the original "ceq" tile bound to TX, clientEqRxApplet() is
    // the new "ceq-rx" tile bound to RX.  clientEqApplet() retained as
    // an alias for the TX-side instance so legacy call sites compile
    // unchanged.
    ClientEqApplet* clientEqApplet()   { return m_clientEqTxApplet; }
    ClientEqApplet* clientEqTxApplet() { return m_clientEqTxApplet; }
    ClientEqApplet* clientEqRxApplet() { return m_clientEqRxApplet; }
    // Phase 7.3: CMP-TX retains the legacy accessor; CMP-RX is the new
    // sibling tile bound to AudioEngine::clientCompRx().
    ClientCompApplet* clientCompApplet()   { return m_clientCompApplet; }
    ClientCompApplet* clientCompTxApplet() { return m_clientCompApplet; }
    ClientCompApplet* clientCompRxApplet() { return m_clientCompRxApplet; }
    // AetherRX's gate tile, bound to AudioEngine::clientGateRx(). AetherTX
    // has no gate tile (RN2 replaces the TX gate).
    ClientGateApplet* clientGateRxApplet() { return m_clientGateRxApplet; }
    // Phase 7.4: TUBE-TX retains the legacy accessor; TUBE-RX is the new
    // sibling tile bound to AudioEngine::clientTubeRx().
    ClientTubeApplet* clientTubeApplet()   { return m_clientTubeApplet; }
    ClientTubeApplet* clientTubeTxApplet() { return m_clientTubeApplet; }
    ClientTubeApplet* clientTubeRxApplet() { return m_clientTubeRxApplet; }
    // Phase 7.5: PUDU-TX retains the legacy accessor; PUDU-RX is the new
    // sibling tile bound to AudioEngine::clientPuduRx().
    ClientPuduApplet* clientPuduApplet()   { return m_clientPuduApplet; }
    ClientPuduApplet* clientPuduTxApplet() { return m_clientPuduApplet; }
    ClientPuduApplet* clientPuduRxApplet() { return m_clientPuduRxApplet; }
    ClientReverbApplet* clientReverbApplet() { return m_clientReverbApplet; }
    ClientCfcApplet* clientCfcApplet() { return m_clientCfcApplet; }
    ClientMultibandApplet* clientMultibandApplet() { return m_clientMultibandApplet; }
    ClientRxDspApplet*  clientRxDspApplet() { return m_clientRxDspApplet; }
    ClientChainApplet* clientChainApplet() { return m_clientChainApplet; }
    CatControlApplet* catControlApplet() { return m_catControlApplet; }
    DaxApplet*      daxApplet()      { return m_daxApplet; }
    TciApplet*      tciApplet()      { return m_tciApplet; }
    DaxIqApplet*    daxIqApplet()    { return m_daxIqApplet; }
    AntennaGeniusApplet* agApplet()  { return m_agApplet; }
    QPushButton* agSettingsButton()  { return m_agSettingsBtn; }
    ContainerStatusLight* agStatusLight() { return m_agStatusLight; }
    QPushButton* tgxlSettingsButton() { return m_tgxlSettingsBtn; }
    ContainerStatusLight* tgxlStatusLight() { return m_tgxlStatusLight; }
    QPushButton* ampSettingsButton() { return m_ampSettingsBtn; }
    QPushButton* lpMeterSettingsButton() { return m_lpMeterSettingsBtn; }
    ContainerStatusLight* ampStatusLight() { return m_ampStatusLight; }
    ShackSwitchApplet*   ssApplet()  { return m_ssApplet; }
    // The GHE tile owns its own GreenHeronModel — see GreenHeronApplet.h for
    // why this one is not handed a model by MainWindow.
    GreenHeronApplet*    greenHeronApplet() const { return m_greenHeronApplet; }
    MeterApplet*  meterApplet()  { return m_meterApplet; }
    ProfileSwitcherApplet* profileSwitcherApplet() { return m_profApplet; }
    HealthApplet* healthApplet() { return m_healthApplet; }
    SatelliteApplet* satelliteApplet() { return m_satelliteApplet; }
    KiwiSdrApplet* kiwiSdrApplet() { return m_kiwiSdrApplet; }
#ifdef HAVE_RADE_V2
    RadeApplet*   radeApplet()   { return m_radeApplet; }
#endif
#ifdef HAVE_MQTT
    MqttApplet*   mqttApplet()   { return m_mqttApplet; }
#endif

    // Show/hide the TUNE button and applet based on tuner presence.
    void setTunerVisible(bool visible);

    // Show/hide the AMP button and applet based on amplifier presence.
    void setAmpVisible(bool visible);

    // Show/hide the ACOM button and applet based on a direct ACOM amplifier
    // connection. Independent of setAmpVisible — a station can have both a
    // radio-relayed PGXL and a direct-connected ACOM amplifier at once.
    void setAcomVisible(bool visible);

    // Show/hide the SPE button and applet based on a direct SPE Expert
    // amplifier connection. Independent of setAmpVisible/setAcomVisible for
    // the same multi-amplifier-station reason.
    void setSpeVisible(bool visible);

    // Show/hide the VKAMP button and applet based on a direct VK3AMP
    // amplifier connection. Independent of setAmpVisible/setAcomVisible — a
    // station can have a radio-relayed PGXL, a direct ACOM, and a direct
    // VK3AMP all present at once, each fully independent hardware.
    void setVkampVisible(bool visible);

    // Show/hide the KPA500 button and applet based on a direct Elecraft KPA500
    // serial amplifier connection. Fully independent of all other amp applets.
    void setKpa500Visible(bool visible);
    void setKat500Visible(bool visible);
    void setKxpa100Visible(bool visible);
    // Show/hide the KPA1500 button and applet based on a direct Elecraft
    // KPA1500 connection (#4097). Independent of every other amplifier
    // applet for the same reason setVkampVisible is: these are separate,
    // simultaneously-present pieces of hardware, not alternatives.
    void setKpa1500Visible(bool visible);

    // Show/hide the RFKIT button and applet based on a direct RF-KIT
    // amplifier connection. Independent of every other amplifier applet for
    // the same reason setKpa1500Visible is.
    void setRfkitVisible(bool visible);
    void setOmPowerVisible(bool visible);
    OmPowerApplet* omPowerApplet() { return m_omPowerApplet; }

    // Show/hide the PAMP button and applet: a passive amplifier (no data link)
    // is listed under Peripherals. There is no connection to gate on.
    void setPassiveAmpVisible(bool visible);

    // Show/hide the LP100 button and applet from the direct LP-100A connection,
    // independent of any amplifier applet. Gated on the connection like
    // ACOM/SPE/VKAMP; LpMeterConnection keeps the link when the meter stops
    // answering (the tile shows NO DATA), so only an absent transport hides it.

    void setLpMeterVisible(bool visible);
    // Same, for the LP-500 / LP-700 USB connection.
    void setLp500Visible(bool visible);

    // Show/hide the AG button and applet based on Antenna Genius presence.
    void setAgVisible(bool visible);

    // Show/hide the ShackSwitch applet based on device presence.
    void setShackSwitchVisible(bool visible);
    // DEMO's availability edge — its "hardware" is the connected radio
    // being the simulator (#4968 red-team B1).
    void setDemoVisible(bool visible);

    // Show/hide the PROF button and applet based on whether the connected radio
    // has an on-radio profile store (RadioCapabilities::hasProfiles).
    //
    // Unlike TUN/AMP/AG these are NOT markHardwareConditional() at
    // construction: PROF and DAX have always been in defaultButtonOrder() and
    // users have them in saved layouts, so the button starts available and only
    // a connected radio that reports the capability false takes it away. A
    // disconnected session keeps both, which is what the operator saw before.
    void setProfilesVisible(bool visible);
    // Capability passthrough to the Phone/CW applet — same shape as above.
    void setSelectableMicInputs(bool selectable, const QStringList& inputs = {});
    void setMicLevelMeterState(MicMeterSessionState session, bool available);
    void setRadioFilterWidths(const QList<int>& widthsHz);
    void setRadioFilterControl(const RxFilterControl& control);

    // Show/hide the DAX and DAX-IQ buttons and applets based on whether the
    // connected radio produces per-slice audio / per-pan IQ streams
    // (RadioCapabilities::hasDaxStreams). Same not-markHardwareConditional
    // reasoning as setProfilesVisible above.
    void setDaxStreamsVisible(bool visible, bool nativeReceive = false);

    // Show/hide the EQ button and applet — the radio's own 8-band hardware
    // equalizer (RadioCapabilities::hasRadioSideDsp). Deliberately does NOT
    // touch the Aetherial RX/TX EQ tiles ("ceq" / "ceq-rx"), which are
    // host-side and are what a radio without a hardware EQ uses instead.
    void setHardwareEqVisible(bool visible);

    // Reset applet order to default
    void resetOrder();

    // Move the vertical scroll bar to the left edge of the panel.  When the
    // applet panel is docked on the left side of the panadapter, this puts
    // the scroll bar against the window edge rather than against the
    // waterfall.  Inner content stays LTR — only the scroll-area direction
    // flips.
    void setScrollBarOnLeft(bool onLeft);

    // Show / hide an applet by ID — used to drive visibility from
    // external state (e.g. the CHAIN widget mirrors DSP bypass onto
    // CEQ and CMP tile visibility).  No-op for unknown IDs.
    void setAppletVisible(const QString& id, bool visible);

    // Phase 7.1+: side filter for the PooDoo Audio sub-containers.
    // ClientChainApplet calls this when the TX/RX tab flips.  Sub-
    // containers tagged for the inactive side are hidden; tiles for
    // the active side are restored to their last visibility state
    // (driven by per-stage bypass).  TX-only tiles (DESS, REVERB)
    // hide entirely on RX.
    enum class PooDooSide { Tx, Rx };
    void setPooDooActiveSide(PooDooSide side);
    void setTxAudioPathBlocked(bool blocked);

    // Reorder the TX DSP sub-containers inside the "tx_dsp" parent to
    // mirror the CHAIN's current stage order.  Call whenever the user
    // drags to reorder the chain; the applet tiles follow.
    void setTxDspChainOrder(const QVector<AudioEngine::TxChainStage>& stages);
    void setRxDspChainOrder(const QVector<AudioEngine::RxChainStage>& stages);

    // ── Container system (Phase 4a groundwork, #1713) ───────────
    //
    // The panel owns a ContainerManager and a root sidebar container
    // so Phase 5+ code can nest new applets under "sidebar" without
    // waiting for the full AppletEntry → container migration to
    // finish.  The existing m_appletOrder plumbing remains primary
    // for all legacy applets — these accessors exist so new features
    // can opt in to the container system early.
    ContainerManager* containerManager() { return m_containerMgr; }

    // Canonical applet entry ids in current column order — the same ids the
    // Applet_<ID> keys and AppletOrder use.  The workspace controller feeds
    // these to the legacy-key migration (RFC #4887 phase 3).
    QStringList appletIds() const;

    // The widget palette (phase 6 field request): every applet with its
    // display title and functional category, in panel order.  The category
    // taxonomy lives in ONE table in the .cpp — reshuffling it is a
    // one-line-per-applet edit.
    struct AppletCatalogEntry {
        QString id;
        QString title;
        QString category;
    };
    QList<AppletCatalogEntry> appletCatalog() const;
    // Live hardware availability for one applet (the bar's own record).
    bool appletHardwareAvailable(const QString& id) const;

    // While true, recall-driven visibility changes do NOT write the
    // operator's Applet_<ID> preferences (red-team B2): a workspace switch
    // opens and closes applets in bulk, and persisting those as preference
    // changes rewrote keys the operator never touched — and, because
    // readLegacyLayoutState() feeds resetToClassic()/create-from-Classic,
    // one switch to a blank workspace destroyed Classic itself.  The
    // operator's own clicks (flag false) keep dual-writing as designed.
    void setRecallInProgress(bool on) { m_recallInProgress = on; }
    ContainerWidget*  rootSidebarContainer() { return m_rootSidebar; }

    // Global controls lock — disables wheel/mouse on sidebar sliders (#745)
    bool controlsLocked() const;
    void setControlsLocked(bool locked);

    // One entry per tile in the reorderable applet stack.  `widget`
    // is always a ContainerWidget; `titleBar` is its ContainerTitleBar
    // (kept as a raw pointer so AppletDropArea can compute drop-indicator
    // positions without touching the container internals).
    struct AppletEntry {
        QString id;
        QWidget* widget{nullptr};
        QWidget* titleBar{nullptr};
        QPushButton* btn{nullptr};
    };

    friend class AppletDropArea;

signals:
    // A canvas-mode container was dropped back onto the panel; the workspace
    // controller owns the transition (RFC #4887 phase 3).
    void canvasReturnRequested(const QString& appletId);


protected:
    bool eventFilter(QObject* obj, QEvent* ev) override;

private:
    void rebuildStackOrder();
    void saveOrder();
    int dropIndexFromY(int localY) const;
    void setScrollHandleActive(bool active);

    // Button bar buckets, driven by m_buttonOrder + m_hiddenButtons:
    //   * Active: first kFavoriteCount shown entries → favourites row
    //   * Drawer: remaining shown entries, in order → grid below
    //   * Hidden: not in the bar; applets forced off (Applet_<id>=False) when
    //     first moved here
    // Picker reordering updates m_buttonOrder; the drawer follows.
    struct BarButton {
        QString      id;     // canonical persistence id (e.g. "P/CW")
        QString      label;  // bar label (e.g. "P/CW", "VUDU")
        QString      tooltip; // hover description for the picker
        QPushButton* btn{nullptr};
        bool         hardwareAvailable{true};
        // Whether this applet opens by default when Applet_<id> is UNSET.
        //
        // Recorded because the re-enable path has to answer "should this be
        // open?" for an applet the operator has never touched, and the honest
        // answer is the applet's own default — not a blanket yes. PROF, DAX and
        // IQ are created closed; assuming otherwise force-opened all three on
        // the first connect and then persisted that. See
        // updateHardwareAvailability().
        bool         defaultOn{true};
    };

    void registerBarButton(const QString& id, const QString& label,
                           const QString& tooltip, QPushButton* btn,
                           bool defaultOn = true);
    void applyBarLayout();
    void setDrawerOpen(bool open);
    void openFavoritesPicker();
    void loadButtonLayout();
    void saveButtonLayout();
    QStringList defaultButtonOrder() const;
    void disableAppletForButton(const QString& id);
    void updateHardwareAvailability(const QString& id,
                                    const QString& appletKey,
                                    bool hardwareVisible);
    // updateHardwareAvailability() plus the container hide it deliberately
    // omits, with the operator's persisted open/closed preference preserved
    // across the round trip. Backs the capability-driven setXVisible() methods.
    void applyCapabilityVisibility(const QString& id,
                                   const QString& appletKey,
                                   bool available);
    void markHardwareConditional(const QString& id);
    void setWfmAvailable(bool available);
    void setPureSignalAvailable(bool available);
    void setTxProcAvailable(bool available);
    // Shared by the two above: presentation follows availability, the
    // workspace's open/closed choice is left alone.
    void setPresentationAvailable(const QString& id, bool available);
    void persistVuMeterSettings() const;
    void openSMeterSettings();
    static const int kFavoriteCount = 5;

    ContainerManager* m_containerMgr{nullptr};
    ContainerWidget*  m_rootSidebar{nullptr};

    // S-Meter sits above the reorderable applet stack (not in
    // m_appletOrder).  Its ContainerWidget lives directly in the
    // sidebar root layout, toggled by m_vuBtn.
    ContainerWidget* m_sMeterContainer{nullptr};
    QPushButton*     m_vuBtn{nullptr};
    SMeterWidget*    m_sMeter{nullptr};
    CrossNeedleMeterApplet* m_crossNeedleApplet{nullptr};
    VuMeterSettingsCodec::Snapshot m_vuSettings;
    QPointer<SMeterSettingsDialog> m_sMeterSettings;
    RxApplet*    m_rxApplet{nullptr};
    BandApplet*  m_bandApplet{nullptr};
    TunerApplet* m_tunerApplet{nullptr};
    QPushButton* m_tgxlSettingsBtn{nullptr};   // gear in the applet's title bar
    ContainerStatusLight* m_tgxlStatusLight{nullptr};
    AmpApplet*   m_ampApplet{nullptr};
    DemoApplet*  m_demoApplet{nullptr};
    QPushButton* m_ampBtn{nullptr};
    AcomApplet*  m_acomApplet{nullptr};
    QPushButton* m_acomBtn{nullptr};
    SpeApplet*   m_speApplet{nullptr};
    QPushButton* m_speBtn{nullptr};
    VkampApplet* m_vkampApplet{nullptr};
    Kpa1500Applet* m_kpa1500Applet{nullptr};
    QPushButton* m_kpa1500Btn{nullptr};
    RfkitApplet* m_rfkitApplet{nullptr};
    OmPowerApplet* m_omPowerApplet{nullptr};
    QPushButton* m_rfkitBtn{nullptr};
    LpMeterApplet* m_lpMeterApplet{nullptr};
    QPushButton* m_lpMeterSettingsBtn{nullptr};   // gear in the applet's title bar
    Lp500MeterApplet* m_lp500MeterApplet{nullptr};
    QPushButton* m_vkampBtn{nullptr};
    Kat500Applet* m_kat500Applet{nullptr};
    Kxpa100Applet* m_kxpa100Applet{nullptr};
    PassiveAmpApplet* m_passiveAmpApplet{nullptr};
    Kpa500Applet* m_kpa500Applet{nullptr};
    QPushButton*  m_kpa500Btn{nullptr};
    TxApplet*      m_txApplet{nullptr};
    PhoneCwApplet* m_phoneCwApplet{nullptr};
    PhoneApplet*   m_phoneApplet{nullptr};
    EqApplet*      m_eqApplet{nullptr};
    WaveApplet*    m_waveApplet{nullptr};
    AetherClockApplet* m_aetherClockApplet{nullptr};
    WfmApplet* m_wfmApplet{nullptr};
    PureSignalApplet* m_pureSignalApplet{nullptr};
    TxProcApplet* m_txProcApplet{nullptr};
    TxLinearityPanel* m_txLinearityApplet{nullptr};
    MiniPanApplet* m_miniPanApplet{nullptr};
    ClientEqApplet* m_clientEqTxApplet{nullptr};
    ClientEqApplet* m_clientEqRxApplet{nullptr};
    ClientCompApplet* m_clientCompApplet{nullptr};
    ClientCompApplet* m_clientCompRxApplet{nullptr};
    ClientGateApplet* m_clientGateRxApplet{nullptr};
    ClientTubeApplet* m_clientTubeApplet{nullptr};
    ClientTubeApplet* m_clientTubeRxApplet{nullptr};
    ClientPuduApplet* m_clientPuduApplet{nullptr};
    ClientPuduApplet* m_clientPuduRxApplet{nullptr};
    ClientReverbApplet* m_clientReverbApplet{nullptr};
    ClientCfcApplet*    m_clientCfcApplet{nullptr};
    ClientMultibandApplet* m_clientMultibandApplet{nullptr};
    ClientRxDspApplet*  m_clientRxDspApplet{nullptr};
    ClientChainApplet* m_clientChainApplet{nullptr};
    bool m_txAudioPathBlocked{false};
    CatControlApplet* m_catControlApplet{nullptr};
    DaxApplet*     m_daxApplet{nullptr};
    TciApplet*     m_tciApplet{nullptr};
    DaxIqApplet*   m_daxIqApplet{nullptr};
    AntennaGeniusApplet* m_agApplet{nullptr};
    QPushButton* m_agSettingsBtn{nullptr};   // gear in the applet's title bar
    ContainerStatusLight* m_agStatusLight{nullptr};
    QPushButton* m_ampSettingsBtn{nullptr};
    ContainerStatusLight* m_ampStatusLight{nullptr};
    ShackSwitchApplet*   m_ssApplet{nullptr};
    GreenHeronApplet*    m_greenHeronApplet{nullptr};
    MeterApplet* m_meterApplet{nullptr};
    ProfileSwitcherApplet* m_profApplet{nullptr};
    HealthApplet* m_healthApplet{nullptr};
    SatelliteApplet* m_satelliteApplet{nullptr};
    KiwiSdrApplet* m_kiwiSdrApplet{nullptr};
#ifdef HAVE_RADE_V2
    RadeApplet*  m_radeApplet{nullptr};
#endif
#ifdef HAVE_MQTT
    MqttApplet*  m_mqttApplet{nullptr};
#endif
    QPushButton* m_tuneBtn{nullptr};
    QPushButton* m_agBtn{nullptr};
    QPushButton* m_ssBtn{nullptr};
    QVBoxLayout* m_stack{nullptr};
    QScrollArea* m_scrollArea{nullptr};
    QTimer*      m_scrollDimTimer{nullptr};
    QWidget*     m_dropIndicator{nullptr};
    QPushButton* m_lockBtn{nullptr};   // controls-lock toggle (#745)

    // Button-bar widgets — both rows are QGridLayout with the same
    // column count so cell widths match between favorites and drawer.
    QWidget*     m_favRow{nullptr};
    QGridLayout* m_favLayout{nullptr};
    QWidget*     m_drawer{nullptr};
    QGridLayout* m_drawerLayout{nullptr};
    QPushButton* m_drawerToggleBtn{nullptr};
    QVector<BarButton> m_barButtons;
    QStringList  m_buttonOrder;     // shown buttons in user-chosen order
    QSet<QString> m_hiddenButtons;  // ids removed from the bar entirely
    QPointer<FavoritesPickerDialog> m_favoritesPicker;

    // Ordered list of applets (drag-reorderable)
    QVector<AppletEntry> m_appletOrder;
    bool m_recallInProgress{false};
    static const QStringList kDefaultOrder;
};

} // namespace AetherSDR

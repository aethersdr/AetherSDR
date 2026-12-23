// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#pragma once
// Tools -> FT8/FT4, a workspace window on the style guide's CanonWindow. Four panes in resizable
// splitters: the audio waterfall with decoded callsigns on their signals, a map of the stations
// heard, band activity grouped by slot, and the Rx Frequency pane (messages to the operator and those
// near the Rx offset). The strip along the foot has the band, the mode, File, Settings, the Rx gain,
// the input level and the slot clock. Receive only.

#include "CanonWindow.h"
#include "models/Ft8Alerts.h"
#include "models/Ft8DecodeFilter.h"
#include "models/Ft8FalseDecodeFilter.h"
#include "models/Ft8Highlighter.h"
#include "models/Ft8ReceiveModel.h"
#include "models/Ft8ToolConfig.h"

#include <QColor>
#include <QHash>
#include <QVector>

#include <limits>

class QAction;
class QCheckBox;
class QComboBox;
class QEvent;
class QHideEvent;
class QLabel;
class QDoubleSpinBox;
class QFrame;
class QPushButton;
class QShowEvent;
class QSlider;
class QSpinBox;
class QSplitter;
class QTableWidget;
class QTimer;
class QToolButton;

namespace AetherSDR {

class CtyDatParser;
class DxccColorProvider;
class Ft8AlertPlayer;
class Ft8LotwUsers;
class Ft8SlotClock;
class Ft8InputMeter;
class Ft8WaterfallWidget;
class WarningChip;
class MapDisplayWidget;
struct Ft8Message;

class Ft8Window : public CanonWindow {
    Q_OBJECT
public:
    Ft8Window(Ft8ReceiveModel* model, DxccColorProvider* dxcc, QWidget* parent = nullptr);
    ~Ft8Window() override;

    // A map marker's and path's color: the rule's, made readable on the dark basemap; with no rule, the decode
    // tables' text color, as on the waterfall.
    static QColor mapMarkerColor(const QColor& ruleColor);

    void refreshSlice();
    void showWarning(const QString& text);
    // The header chip's whole text (empty: nothing to warn of).
    QString warningText() const;
    // Decoding starts when the window opens, unless it is running already.
    void startMonitoringAtOpen();
    // WSJT-X's File > Open / "Decode remaining files in directory": a file, a folder, or a file and the
    // ones after it. False with `error` when refused (not running, transmitting, a bad name).
    bool replayFiles(const QString& path, bool all, QString* error);
    // The band the map shows: the slice's. With no slice (tests), the band set here; empty: none.
    void setMapBandWithoutSlice(const QString& band);

signals:
    // The band selector wants the
    // FT8 tool's slice on this dial frequency (MHz) and mode. MainWindow tunes it
    // through its usual tune path; the dialog never touches the slice itself.
    void tuneRequested(double mhz, const QString& mode);

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    QWidget* buildHeaderBar();
    void buildStationControls();
    QWidget* buildBottomStrip();
    QWidget* makeCard(const QString& title, QLabel** subtitle, QWidget* content,
                      const QList<QWidget*>& headerRight = {});
    // The two main splitters' positions, kept as the first pane's share of the whole (so a window of
    // another size does not collapse a pane), in AppSettings next to the geometry key.
    void restoreSplitters();
    void saveSplitters();
    void onRunningChanged(bool running);
    void onSlotStarted(int slotUtc, const QString& band, double dialMhz, bool decoding);
    void onDecoded(const Ft8Decode& decode);
    void onStageFinished(int slotUtc, int stage, int decodes, double startS, double doneS);
    void tick();
    void applyMyGrid();
    void openSettings();
    // The band selector: the preferred FT8 rows for the IARU region, then the others.
    void rebuildBandCombo();
    void syncBandCombo(SliceModel* slice);
    void onBandActivated(int index);
    void onModeActivated(int index);
    // False when it is refused (transmitting).
    bool switchMode(const QString& name);
    void applyMode();
    void startMonitoring();
    void requestRetune(double mhz);
    void onReplayChanged(bool on, const QString& text);
    void openReplayFile(bool all);
    void openReplayFolder();
    // The waterfall's live look controls: the Display panel and the Calls chip.
    QFrame* buildDisplayPanel();
    void showDisplayPanel();
    void syncDisplayControls();
    void onRxGainMoved(int db);
    QToolButton* m_qsoClearChip{nullptr};   // the RX/QSO card's own Clear
    void showRxGain();
    void syncFilterChips();
    void updateBandOffList();
    void onDisplayChanged();
    void applyWaterfallConfig(const Ft8ToolConfig& cfg);
    void flushSave();
    // The map's Display panel: age-out, which stations, callsign labels.
    QFrame* buildMapPanel();
    void showMapPanel();
    void syncMapControls();
    void onMapDisplayChanged();
    void refreshMap();
    void setMapNear(bool near);

    // Decode Lists settings: the tables' columns, font, rows and separators.
    void applyDisplayConfig();
    // The decode tables' column widths: measured from the font (never from the contents), the operator's own
    // when they have dragged one, and the Message column filling what the others leave.
    int tableIndex(const QTableWidget* t) const;
    QVector<int> defaultColumnWidths(const QTableWidget* t) const;
    QString columnSignature() const;
    void applyColumnWidths(QTableWidget* t);
    void fitMessageColumn(QTableWidget* t);
    void saveColumnWidths();
    void presentHeader(int slotUtc);
    void onEraseClicked(bool rightClick);
    void eraseActivityTable();
    void eraseActivity();
    void eraseQso();
    void onRxOffsetClicked(int hz);
    void updateRxSubtitle();
    void addQsoHeader(const Ft8Decode& d);
    void presentQsoHeaders();
    void keepTopSlotInView();

    // Band activity: a header row per slot, decodes under their own slot.
    int endOfSlot(int slotUtc) const;
    int addRow(QTableWidget* table, int row, const QStringList& cells, const QColor& color, bool header,
               bool follow = true);
    QStringList decodeCells(const Ft8Decode& d, const Ft8Message& msg) const;
    // The Colors page: one classifier for the tables, the map and the waterfall labels.
    Ft8HighlightContext highlightContext(const Ft8Decode& d) const;
    Ft8Highlight highlightFor(const Ft8Decode& d) const;
    void applyHighlight(QTableWidget* table, int row, const Ft8Highlight& hl);
    // The alert a decode earns is held until its stage ends (Ft8AlertGate), then played.
    void playAlert(const QString& category);
    void trimActivity();
    // The Filters page: a hidden decode stays out of Band activity, the map and the waterfall labels (not the
    // Rx Frequency pane, but for the three lists). As in WSJT-X, filters, colors and the log apply to decodes as
    // they arrive: a row already shown is never drawn again for a change of them.
    bool filteredOut(const Ft8Decode& d) const;
    bool listDropped(const Ft8Decode& d) const;
    Ft8FilterContext filterContext(const Ft8Decode& d) const;
    Ft8FalseDecodeFilter::Context fdrContext(const Ft8Decode& d) const;
    void noteDecode(const Ft8Decode& d, const Ft8Message& msg, const Ft8Highlight& hl, bool toMe);

    Ft8ReceiveModel* m_model{nullptr};
    DxccColorProvider* m_dxcc{nullptr};   // cty.dat and what the log has worked
    const CtyDatParser* m_cty{nullptr};
    Ft8LotwUsers* m_lotw{nullptr};
    Ft8FalseDecodeFilter m_fdr;           // "Reduce false decodes"
    Ft8AlertGate m_alertGate;
    Ft8AlertPlayer* m_alertPlayer{nullptr};     // on the default output
    QVector<QPair<QString, QColor>> m_legend;   // what the map's legend shows now

    QComboBox* m_band{nullptr};       // the band selector
    QList<Ft8FrequencyItem> m_bandEntries;   // what the selector offers, in its order
    double m_bandPendingMhz = 0;      // a selection the slice has not echoed yet
    qint64 m_bandPendingMs = 0;
    Ft8WaterfallWidget* m_waterfall{nullptr};
    QLabel* m_waterfallSub{nullptr};
    QToolButton* m_callsChip{nullptr};
    QToolButton* m_displayBtn{nullptr};
    QFrame* m_displayPanel{nullptr};
    QTimer* m_saveTimer{nullptr};     // debounces saving the look controls
    QSplitter* m_topSplit{nullptr};   // waterfall | map
    QSplitter* m_paneSplit{nullptr};  // that row over everything below it
    QTimer* m_colTimer{nullptr};      // debounces saving the column widths
    QVector<int> m_colDefault[2];     // each table's computed default widths (Band activity, Rx Frequency)
    int m_columnsBusy = 0;            // the window is setting column widths itself, not the operator
    QTimer* m_splitTimer{nullptr};    // debounces saving the splitter positions
    bool m_splitRestored = false;     // positions applied once, after the first layout; nothing saved before
    // What the pending save writes: a copy, so a save at destruction never
    // touches the model, which MainWindow may already have destroyed.
    Ft8ToolConfig m_pendingSave;
    bool m_syncing = false;           // the panel is being filled from the config
    QComboBox* m_palette{nullptr};
    QComboBox* m_levelMode{nullptr};
    QSpinBox* m_autoOffset{nullptr};
    QSpinBox* m_autoRange{nullptr};
    QDoubleSpinBox* m_floorTrack{nullptr};
    QSpinBox* m_manualBottom{nullptr};
    QSpinBox* m_manualRange{nullptr};
    QSpinBox* m_timeSpan{nullptr};
    QComboBox* m_labelKinds{nullptr};
    QSpinBox* m_labelFont{nullptr};
    MapDisplayWidget* m_map{nullptr};
    QLabel* m_mapSub{nullptr};
    QToolButton* m_spanBtn{nullptr};   // the map's span: Near or World, one chip that alternates
    bool m_mapNear = true;
    QToolButton* m_mapDisplayBtn{nullptr};
    QFrame* m_mapPanel{nullptr};
    QSpinBox* m_mapAge{nullptr};
    QComboBox* m_mapShow{nullptr};
    QCheckBox* m_mapLabels{nullptr};
    QTableWidget* m_activity{nullptr};
    QLabel* m_activitySub{nullptr};
    QTableWidget* m_qso{nullptr};
    QLabel* m_qsoSub{nullptr};        // the Rx Frequency pane's subtitle
    int m_qsoHeaderSlot = -1;         // the slot of the pane's newest separator row
    QString m_qsoLastFrom;            // the last station to call me, for the subtitle
    QToolButton* m_clearChip{nullptr};
    QToolButton* m_cqChip{nullptr};   // "CQ only" / "CQ/73" (WSJT-X's cbCQonly)
    QToolButton* m_bpChip{nullptr};   // bypass the filters (WSJT-X's cbBypass)
    QString m_lastBand;               // for "Erase decodes after band change"
    qint64 m_msErase = 0;             // the last Clear click, for the double-click
    int m_topSlot = -1;               // the newest slot with a header, for "decodes at top"
    QPushButton* m_fileBtn{nullptr};   // File: Open / Decode remaining files / Open folder
    QComboBox* m_mode{nullptr};
    Ft8InputMeter* m_meter{nullptr};   // the bottom strip's input level
    QSlider* m_rxGain{nullptr};        // the bottom strip's Rx gain (config decoder.rxGainDb), left of the meter
    QLabel* m_rxGainValue{nullptr};
    Ft8SlotClock* m_clock{nullptr};
    WarningChip* m_warning{nullptr};   // the header's warning chip
    QPushButton* m_settingsBtn{nullptr};
    QAction* m_outputAction{nullptr};  // File > Show output folder
    QTimer* m_timer{nullptr};

    QString m_myCall;                 // base call, for "to me" / "from me"
    double m_homeLat = 0, m_homeLon = 0;
    QString m_homeGrid;
    bool m_haveHome = false;

    struct SlotHeader {
        int row = -1;
        QString base;       // "23:24:00 · FT8 · 20m"
        QString stages;     // "41: 35 @ 13.0 s · 50: 5 @ 15.7 s"
        int decodes = 0;
    };
    QHash<int, SlotHeader> m_headers;   // by slot hhmmss

    struct Station {
        double lat = 0, lon = 0;
        qint64 heardMs = 0;    // slot start of the last decode
        static constexpr int kNoRule = std::numeric_limits<int>::max();
        int priority = kNoRule;   // the best highlight rule's index in the list; kNoRule: none applies
        QString rule;             // its key
        QColor color;             // its marker color (invalid: the plain marker)
        QString lastMessage;
        bool cq = false;       // its last message was a CQ
        int snr = 0;
        QString band;          // the band of its last decode: the map shows the slice's band only
    };
    QHash<QString, Station> m_stations;   // by sender call
    // The last grid each station sent (a CQ or a reply that carries one), kept while the window is open: a station
    // heard later without a grid is placed by it.
    QHash<QString, QPair<double, double>> m_gridCache;
    qint64 m_liveSlotMs = -1;   // Live: the slot whose decodes the map shows (the last one decoded to the end)
    QString currentMapBand() const;
    QString m_mapBand;          // the band the map was last drawn for
    QString m_bandNoSlice;

    void setMapSubtitle(int stations, bool live, int ageMinutes);
    void applyMapLook();   // Globe, Paths, Day/night, Dark map and Brightness, from the config
    QCheckBox* m_mapGlobe{nullptr};
    QCheckBox* m_mapPaths{nullptr};
    QCheckBox* m_mapDayNight{nullptr};
    QCheckBox* m_mapDark{nullptr};
    QSlider* m_mapBrightness{nullptr};
    QLabel* m_mapBrightnessValue{nullptr};
};

} // namespace AetherSDR

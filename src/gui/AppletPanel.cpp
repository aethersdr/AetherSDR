#include "AppletPanel.h"
#include "containers/ContainerManager.h"
#include "containers/ContainerTitleBar.h"
#include "containers/ContainerWidget.h"
#include "GlassGround.h"
#include "PlasmaPanel.h"
#include "GuardedSlider.h"
#include "ComboStyle.h"
#include "RxApplet.h"
#include "BandApplet.h"
#include "SMeterSettingsDialog.h"
#include "SMeterWidget.h"
#include "CrossNeedleMeterApplet.h"
#include "CrossNeedleMeterSettings.h"
#include "CrossNeedleMeterWidget.h"
#include "TunerApplet.h"
#include "AmpApplet.h"
#include "DemoApplet.h"
#include "AcomApplet.h"
#include "SpeApplet.h"
#include "VkampApplet.h"
#include "PassiveAmpApplet.h"
#include "Kpa500Applet.h"
#include "Kat500Applet.h"
#include "Kxpa100Applet.h"
#include "Kpa1500Applet.h"
#include "RfkitApplet.h"
#include "LpMeterApplet.h"
#include "Lp500MeterApplet.h"
#include "TxApplet.h"
#include "PhoneCwApplet.h"
#include "PhoneApplet.h"
#include "EqApplet.h"
#include "AetherClockApplet.h"
#include "WfmApplet.h"
#include "PureSignalApplet.h"
#include "TxLinearityPanel.h"
#include "TxProcApplet.h"
#include "MiniPanApplet.h"
#include "MiniPanSettingsDialog.h"
#include "WaveApplet.h"
#include "ClientEqApplet.h"
#include "ClientCompApplet.h"
#include "ClientGateApplet.h"
#include "ClientTubeApplet.h"
#include "ClientPuduApplet.h"
#include "ClientReverbApplet.h"
#include "ClientCfcApplet.h"
#include "ClientMultibandApplet.h"
#include "ClientRxDspApplet.h"
#include "ClientChainApplet.h"
#include "CatControlApplet.h"
#include "DaxApplet.h"
#include "TciApplet.h"
#include "DaxIqApplet.h"
#include "AntennaGeniusApplet.h"
#include "ShackSwitchApplet.h"
#include "GreenHeronApplet.h"
#include "MeterApplet.h"
#include "ProfileSwitcherApplet.h"
#include "HealthApplet.h"
#include "SatelliteApplet.h"
#include "KiwiSdrApplet.h"
#ifdef HAVE_RADE_V2
#include "RadeApplet.h"
#endif
#ifdef HAVE_MQTT
#include "MqttApplet.h"
#endif
#include "models/SliceModel.h"
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDir>
#include <QFileInfo>
#include <QLabel>
#include "core/AppSettings.h"
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QStyle>
#include <QTimer>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QLabel>
#include <QFrame>
#include <QDrag>
#include <QMimeData>
#include <QMouseEvent>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QScrollBar>
#include <QPainter>
#include <QPixmap>
#include <QTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include "core/LogManager.h"
#include "core/ThemeManager.h"
#include "FavoritesPickerDialog.h"

namespace AetherSDR {

namespace {

namespace MeterSettings = VuMeterSettingsCodec;
namespace PowerMeterSettings = CrossNeedleMeterSettingsCodec;

MeterSettings::Snapshot loadVuMeterSettings()
{
    AppSettings& appSettings = AppSettings::instance();
    if (appSettings.contains(MeterSettings::kSettingsKey)) {
        const QByteArray raw =
            appSettings.value(MeterSettings::kSettingsKey, QString())
                .toString().toUtf8();
        QString error;
        MeterSettings::LegacyCrossNeedle legacyCrossNeedle;
        const MeterSettings::Snapshot settings =
            MeterSettings::decode(raw, &error, &legacyCrossNeedle);
        const int storedVersion = QJsonDocument::fromJson(raw).object()
                                      .value(QStringLiteral("version")).toInt();
        if (!error.isEmpty()) {
            qCWarning(lcGui).noquote()
                << "AppletPanel: ignoring invalid VuMeter settings:"
                << error;
        } else if (storedVersion < MeterSettings::kVersion) {
            // Version 1 temporarily combined both meters. Move that PWR theme
            // first, then rewrite either legacy version as the version-3
            // standard-only object with the established Aether face. Queue
            // every value before one save so AppSettings changes atomically.
            if (legacyCrossNeedle.present
                && !appSettings.contains(PowerMeterSettings::kSettingsKey)) {
                const PowerMeterSettings::Snapshot powerSettings =
                    PowerMeterSettings::migrateLegacyTheme(
                        legacyCrossNeedle.faceTheme);
                appSettings.setValue(PowerMeterSettings::kSettingsKey,
                                     PowerMeterSettings::encode(powerSettings));
            }
            appSettings.setValue(MeterSettings::kSettingsKey,
                                 MeterSettings::encode(settings));
            appSettings.save();
        }
        return settings;
    }

    // One-time migration into the packed, versioned client-visual settings
    // object. After this point all meter choices are committed together.
    const int legacyTxSelect =
        appSettings.value(QStringLiteral("SMeter_TxSelect"), 0).toInt();
    const int legacyRxSelect =
        appSettings.value(QStringLiteral("SMeter_RxSelect"), 0).toInt();
    const bool legacyPeakHoldEnabled =
        appSettings.value(QStringLiteral("PeakHoldEnabled"), QStringLiteral("False"))
            .toString() == QStringLiteral("True");
    const QString legacyDecay =
        appSettings.value(QStringLiteral("PeakDecayRate"),
                          QStringLiteral("Medium")).toString();
    const MeterSettings::Snapshot settings = MeterSettings::migrateLegacy(
        legacyTxSelect, legacyRxSelect, legacyPeakHoldEnabled, legacyDecay);
    appSettings.setValue(MeterSettings::kSettingsKey,
                         MeterSettings::encode(settings));
    appSettings.remove(QStringLiteral("SMeter_TxSelect"));
    appSettings.remove(QStringLiteral("SMeter_RxSelect"));
    appSettings.remove(QStringLiteral("PeakHoldEnabled"));
    appSettings.remove(QStringLiteral("PeakDecayRate"));
    appSettings.save();
    return settings;
}

// Padding at the bottom of the scroll range so the last docked tile never rests
// flush against the viewport edge. Belongs to the scroll area because overflow
// depends on which tiles are open; when content is shorter, addStretch(1)
// below absorbs the slack.
constexpr int kStackBottomMargin = 8;

} // namespace

const QStringList AppletPanel::kDefaultOrder = {
    "PWR", "RX", "WFM", "BAND", "TUN", "AMP", "TX", "PS", "TXP", "LIN", "PHNE", "P/CW", "EQ", "WAVE", "TXDSP", "CAT", "DAX", "TCI", "IQ", "MTR", "PROF", "KSDR", "HLTH", "AG", "SS", "GHE", "CLOCK", "SAT"
};

// ── Drop-aware scroll area ──────────────────────────────────────────────────

// On a theme whose applets are glass, an applet is a pane of it. Its scope is set
// here because a popped-out applet leaves the rail.
static void glaze(ContainerWidget* applet)
{
    theme::setContainer(applet->bodyWidget(), QStringLiteral("applet"));
    (new GlassGround(applet->bodyWidget(), applet->bodyWidget(), nullptr))->leaveArtworkToApplet();
    new PlasmaPanel(applet, PlasmaPanel::Kind::Applet);
    theme::setContainer(applet->titleBar(), QStringLiteral("titlebar/applet"));
    applet->titleBar()->setAttribute(Qt::WA_OpaquePaintEvent, false);   // may lie on the panel
}

class AppletDropArea : public QScrollArea {
public:
    AppletDropArea(AppletPanel* panel) : QScrollArea(panel), m_panel(panel) {
        setAcceptDrops(true);
        // Opt out of the app-wide touch-scroll hook: applets are rearranged by
        // touch-dragging them, which QScroller would swallow as a scroll.
        setProperty("_aetherNoTouchScroll", true);
    }

protected:
    void dragEnterEvent(QDragEnterEvent* ev) override {
        if (ev->mimeData()->hasFormat("application/x-aethersdr-applet"))
            ev->acceptProposedAction();
    }

    void dragMoveEvent(QDragMoveEvent* ev) override {
        if (!ev->mimeData()->hasFormat("application/x-aethersdr-applet")) return;
        ev->acceptProposedAction();
        m_panel->m_dropIndicator->setVisible(true);

        // Position the indicator at the computed drop index
        int localY = ev->position().toPoint().y() + verticalScrollBar()->value();
        int idx = m_panel->dropIndexFromY(localY);

        // Find the Y position for the indicator
        int indicatorY = 0;
        bool indicatorPlaced = false;
        auto isDockedVisible = [](const AppletPanel::AppletEntry& entry) {
            auto* w = entry.widget;
            if (!w || !w->isVisible()) return false;
            if (auto* cw = qobject_cast<ContainerWidget*>(w); cw && cw->isFloating())
                return false;
            return true;
        };
        for (int i = idx; i < m_panel->m_appletOrder.size(); ++i) {
            const auto& entry = m_panel->m_appletOrder[i];
            if (!isDockedVisible(entry)) continue;
            if (auto* title = entry.titleBar) {
                indicatorY = title->mapTo(widget(), QPoint(0, 0)).y();
                indicatorPlaced = true;
                break;
            }
        }
        if (!indicatorPlaced) {
            for (int i = m_panel->m_appletOrder.size() - 1; i >= 0; --i) {
                const auto& entry = m_panel->m_appletOrder[i];
                if (!isDockedVisible(entry)) continue;
                if (auto* w = entry.widget) {
                    indicatorY = w->mapTo(widget(), QPoint(0, w->height())).y();
                    indicatorPlaced = true;
                    break;
                }
            }
        }
        m_panel->m_dropIndicator->setParent(widget());
        m_panel->m_dropIndicator->setGeometry(4, indicatorY - 1, widget()->width() - 8, 2);
        m_panel->m_dropIndicator->raise();
    }

    void dragLeaveEvent(QDragLeaveEvent*) override {
        m_panel->m_dropIndicator->setVisible(false);
    }

    void dropEvent(QDropEvent* ev) override {
        m_panel->m_dropIndicator->setVisible(false);
        if (!ev->mimeData()->hasFormat("application/x-aethersdr-applet")) return;

        QString draggedId = QString::fromUtf8(ev->mimeData()->data("application/x-aethersdr-applet"));
        int localY = ev->position().toPoint().y() + verticalScrollBar()->value();
        int dropIdx = m_panel->dropIndexFromY(localY);

        // Find the dragged applet's current index.  Composite tiles
        // (e.g. TXDSP) set ContainerWidget::setDragId() at construction
        // so the drag MIME payload matches AppletEntry.id directly — no
        // fallback lookup needed (#3057, supersedes #1836 workaround).
        int srcIdx = -1;
        for (int i = 0; i < m_panel->m_appletOrder.size(); ++i) {
            if (m_panel->m_appletOrder[i].id == draggedId) { srcIdx = i; break; }
        }
        if (srcIdx < 0) return;

        // No canvas-return branch here (review m10): phase 5 replaced the
        // canvas title-bar QDrag with the live gesture stream, so a canvas
        // item can no longer arrive as a QDrag drop — returns flow through
        // WorkspaceCanvas::itemDraggedOut and the controller's return
        // target instead.

        // Adjust drop index if moving down (after removing source)
        if (dropIdx > srcIdx) dropIdx--;
        if (dropIdx == srcIdx) return;

        // Move the entry
        auto entry = m_panel->m_appletOrder[srcIdx];
        m_panel->m_appletOrder.remove(srcIdx);
        m_panel->m_appletOrder.insert(dropIdx, entry);
        m_panel->rebuildStackOrder();
        m_panel->saveOrder();

        ev->acceptProposedAction();
    }

private:
    AppletPanel* m_panel;
};

// ── AppletPanel ──────────────────────────────────────────────────────────────

AppletPanel::AppletPanel(QWidget* parent) : QWidget(parent)
{
    // Parent container for every applet hosted in this rail.  Each
    // individual applet declares its own child scope ("applet.tx",
    // "applet.rx", …) inside its own constructor so widgets inside
    // an applet inherit applet.<name> → applet → root.
    theme::setContainer(this, QStringLiteral("applet"));

    // The docked panel paints its own background, and must.  MainWindow's
    // paintEvent is the only other thing filling a region the widget tree
    // leaves bare, and Qt excludes native children (the QRhi panadapter) from
    // that backdrop entirely — so during a dock flip the strip a panel slides
    // over can be left unpainted.  The window is opaque now (WindowChrome
    // clears WA_TranslucentBackground), so that strip shows stale pixels
    // rather than the desktop, but it is the same hole.  The FLOATING panel
    // has always been opaque (its window sets WA_StyledBackground); this
    // gives the docked panel the same guarantee instead of leaving it
    // dependent on whatever happens to be painted underneath.
    setObjectName(QStringLiteral("appletPanel"));
    setAttribute(Qt::WA_StyledBackground, true);
    // Scoped to this widget by object name so the rule cannot cascade into
    // the applets, which own their own surfaces.
    ThemeManager::instance().applyStyleSheet(
        this,
        QStringLiteral("QWidget#appletPanel { background: {{color.background.app}}; }"));
    (new GlassGround(this, nullptr, nullptr))->leaveArtworkToApplet();
    new PlasmaPanel(this, PlasmaPanel::Kind::Rail);

    setFixedWidth(kRailWidth);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // Top button bar: kFavoriteCount (5) favourite buttons in one row plus a
    // drawer toggle (▾/▴) revealing every other button; right-click opens the
    // picker. Every button is created in the drawer; applyBarLayout() then lifts
    // the favourites into m_favRow (see registerBarButton()). Colours resolve
    // through ThemeManager so the bar re-themes live.
    const QString kBarContainerStyle =
        QStringLiteral("QWidget#barContainer { background: {{color.tile.clear|color.background.0}}; }");
    const QString kBarBtnStyle =
        QStringLiteral(
            "QPushButton { background: {{color.tile.key|color.background.1}}; "
            "border: 1px solid {{color.tile.keyEdge|color.background.2}}; border-radius: {{sizing.key.radius|3}}px; "
            "padding: 2px 3px; font-size: 11px; font-weight: bold; "
            "color: {{color.tile.keyInk|color.text.primary}}; }"
            "QPushButton:hover { background: {{color.tile.keyHover|color.background.2}}; }"
            // Active/checked state mirrors the kBlueActive style used by
            // the RxApplet filter-preset buttons (1.8K/2.1K/…): dim cyan
            // fill, light text, slightly brighter outline.
            "QPushButton:checked { background: {{color.tile.on|color.accent.dim}}; "
            "color: {{color.tile.onInk|color.text.primary}}; "
            "border: 1px solid {{color.tile.accent|color.accent.bright}}; }"
            "QPushButton:disabled { color: {{color.text.disabled}}; "
            "border-color: {{color.background.1}}; }"
            "QPushButton#kpa500BarButton { font-size: 10px; }");

    m_favRow = new QWidget;
    m_favRow->setObjectName("barContainer");
    ThemeManager::instance().applyStyleSheet(m_favRow, kBarContainerStyle + kBarBtnStyle);
    m_favLayout = new QGridLayout(m_favRow);
    m_favLayout->setContentsMargins(2, 3, 2, 3);
    m_favLayout->setSpacing(2);
    root->addWidget(m_favRow);

    m_drawer = new QWidget;
    m_drawer->setObjectName("barContainer");
    ThemeManager::instance().applyStyleSheet(m_drawer, kBarContainerStyle + kBarBtnStyle +
        QStringLiteral("QWidget#barContainer { border-bottom: 1px solid {{color.border.subtle}}; }"));
    m_drawerLayout = new QGridLayout(m_drawer);
    m_drawerLayout->setContentsMargins(2, 0, 2, 3);
    m_drawerLayout->setSpacing(2);
    m_drawer->hide();
    root->addWidget(m_drawer);
    // A new sheet on a widget not polished yet never reaches buttons that are,
    // as when the saved theme loads between here and the first show.
    m_favRow->ensurePolished();
    m_drawer->ensurePolished();

    // Drawer toggle button — always occupies the last slot of the
    // favorites row.  Right-click also opens the favorites picker
    // so users can reach it without clicking through to find a favorite.
    // Uses full-size triangle glyphs (▼/▲) at a larger font size so the
    // affordance reads at panel-bar scale; the small caret glyphs (▾/▴)
    // were nearly invisible at the bar's 11px default.
    m_drawerToggleBtn = new QPushButton(QString::fromUtf8("\xe2\x96\xbc"), m_favRow); // ▼
    m_drawerToggleBtn->setCheckable(true);
    m_drawerToggleBtn->setToolTip("Show / hide additional buttons\nRight-click: customize favorites");
    m_drawerToggleBtn->setAccessibleName("Toggle button drawer");
    m_drawerToggleBtn->setAccessibleDescription(
        "Show or hide the panel of non-favorite buttons");
    m_drawerToggleBtn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_drawerToggleBtn->setFixedHeight(20);
    m_drawerToggleBtn->setStyleSheet("QPushButton { font-size: 14px; padding: 0px; }");
    m_drawerToggleBtn->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_drawerToggleBtn, &QPushButton::toggled,
            this, &AppletPanel::setDrawerOpen);
    connect(m_drawerToggleBtn, &QWidget::customContextMenuRequested,
            this, [this](const QPoint&){ openFavoritesPicker(); });

    // Phase 4a (#1713) — container system groundwork.  Created early
    // so the S-Meter (and any future root-level containers) can wrap
    // themselves here.  The root "sidebar" container is a hidden peer
    // reserved for later phases; existing applets still live in the
    // legacy m_stack alongside it.
    m_containerMgr = new ContainerManager(this);
    m_rootSidebar = m_containerMgr->createContainer("sidebar", "Sidebar");
    m_rootSidebar->titleBar()->setCloseButtonVisible(false);
    m_rootSidebar->hide();

    // ── S-Meter section (wrapped in a ContainerWidget like every
    //    other applet — #1713 Phase 4d) ─────────────────────────────
    auto* sMeterContent = new QWidget;
    auto* contentLayout = new QVBoxLayout(sMeterContent);
    contentLayout->setContentsMargins(0, 0, 0, 0);
    contentLayout->setSpacing(0);

    m_sMeter = new SMeterWidget(sMeterContent);
    m_sMeter->setObjectName(QStringLiteral("standardSMeter"));
    m_sMeter->setAccessibleName("S-Meter");
    m_sMeter->setAccessibleDescription(
        "Signal strength meter, shows S-units or TX power");
    contentLayout->addWidget(m_sMeter);

    m_vuSettings = loadVuMeterSettings();
    m_vuSettings.faceTheme = MeterSettings::normalizeFaceTheme(m_vuSettings.faceTheme);
    SMeterSettingsDialog::applyTo(m_sMeter, m_vuSettings);

    // One-shot migration: legacy Applet_ANLG visibility key → Applet_VU.
    // Run before reading Applet_VU so the first launch after upgrade
    // picks up the user's prior on/off state.
    {
        auto& s = AppSettings::instance();
        if (!s.contains("Applet_VU") && s.contains("Applet_ANLG")) {
            s.setValue("Applet_VU", s.value("Applet_ANLG", "True").toString());
            s.remove("Applet_ANLG");
        }
    }

    // Wrap the S-Meter content in a container and park it at the top
    // of the sidebar (outside the reorderable applet stack).  The
    // container's own titlebar provides drag/float/close; the VU
    // tray button toggles its visibility.
    m_sMeterContainer = m_containerMgr->createContainer("VU", "S-Meter");
    glaze(m_sMeterContainer);
    m_sMeterContainer->setContent(sMeterContent);
    connect(m_sMeterContainer->titleBar()->addSettingsButton(tr("Open S-Meter settings")),
            &QPushButton::clicked, this, &AppletPanel::openSMeterSettings);
    connect(m_sMeterContainer, &ContainerWidget::dockModeChanged,
            m_sMeter, [this](ContainerWidget::DockMode mode) {
                // Canvas takes the floating presentation (8600 field
                // report: an item resized on the canvas kept the rail's
                // Fixed vertical policy and refused to grow — the meter
                // must fill the rect the operator drew, exactly as it
                // fills a pop-out window).
                m_sMeter->setFloating(
                    mode != ContainerWidget::DockMode::PanelDocked);
            });
    const bool sMeterOn = AppSettings::instance()
        .value("Applet_VU", "True").toString() == "True";
    m_sMeterContainer->setContainerVisible(sMeterOn);
    root->addWidget(m_sMeterContainer);

    // ── Scrollable applet stack (drop-aware) ────────────────────────────────
    m_scrollArea = new AppletDropArea(this);
    m_scrollArea->setObjectName(QStringLiteral("appletRail"));
    m_scrollArea->setAccessibleName(tr("Applet panel"));
    m_scrollArea->setFrameShape(QFrame::NoFrame);
    m_scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scrollArea->setWidgetResizable(true);
    // Handle dims to #2a3a4a at rest, brightens to #4a6880 on hover/drag.
    // 500 ms delay before dimming back so quick drags don't flicker.
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_scrollArea,
        QStringLiteral("QScrollBar:vertical { background: {{color.tile.clear|color.background.0}}; width: %1px; }"
                       "QScrollBar::handle:vertical { background: {{color.background.1}}; border-radius: 4px; min-height: 20px; }"
                       "QScrollBar::handle:vertical[active=\"true\"] { background: {{color.tile.accent|#4a6880}}; }"
                       "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }"
                       // On glass the rail's own ground shows below the last applet and behind the scroll bar.
                       "QScrollArea#appletRail, QScrollArea#appletRail > QWidget#qt_scrollarea_viewport,"
                       " QScrollArea#appletRail > QWidget#qt_scrollarea_vcontainer, QWidget#appletStack {"
                       " background: {{color.tile.clear|color.background.0}}; }")
            .arg(kRailScrollBarW));

    if (auto* sb = m_scrollArea->verticalScrollBar()) {
        sb->setProperty("active", false);
        sb->installEventFilter(this);
    }
    m_scrollDimTimer = new QTimer(this);
    m_scrollDimTimer->setSingleShot(true);
    m_scrollDimTimer->setInterval(500);
    connect(m_scrollDimTimer, &QTimer::timeout, this,
            [this]() { setScrollHandleActive(false); });

    // sizeHint of 0 width lets QScrollArea::setWidgetResizable size this
    // container to the viewport. Reporting kRailWidth instead pins it at
    // max(viewport, 260) and clips each applet header's close button.
    // Viewport width: kStackedApplet with the scrollbar showing, kRailWidth
    // without it (the policy is ScrollBarAsNeeded).
    struct FlexContainer : QWidget {
        using QWidget::QWidget;
        QSize sizeHint() const override
            { return QSize(0, QWidget::sizeHint().height()); }
        QSize minimumSizeHint() const override
            { return QSize(0, QWidget::minimumSizeHint().height()); }
    };
    auto* container = new FlexContainer;
    container->setObjectName(QStringLiteral("appletStack"));
    m_stack = new QVBoxLayout(container);
    m_stack->setContentsMargins(0, 0, 0, kStackBottomMargin);
    const auto spaceApplets = [this, root] {
        const int gap = PlasmaPanel::active() ? PlasmaPanel::kGap : 0;
        m_stack->setSpacing(gap);
        root->setSpacing(gap);
    };
    spaceApplets();
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, spaceApplets);
    // Stretch factor 1 (not the default 0) so all surplus vertical space is
    // routed to this trailing spacer.  With a factor-0 spacer, Qt distributes
    // surplus equally among every item whose expandingDirections() includes
    // Vertical — which is any tile whose body contains a vertically-expanding
    // child — parking a blank band below those headers (#3461/#4098).  A
    // non-zero factor here pins every container to its sizeHint and collects
    // the slack at the bottom, regardless of a tile's internal size policy.
    m_stack->addStretch(1);
    m_scrollArea->setWidget(container);
    root->addWidget(m_scrollArea, 1);

    // Drop indicator line (cyan, hidden by default)
    m_dropIndicator = new QWidget(container);
    m_dropIndicator->setFixedHeight(2);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_dropIndicator, "background: {{color.accent}};");
    m_dropIndicator->hide();

    auto& settings = AppSettings::instance();

    // Migrate Applet_DIGI → Applet_CAT on first run after the DIGI split (#1627).
    // DAX/TCI/IQ default off regardless — only the CAT tile inherits the old
    // DIGI visibility because the CAT button replaces DIGI's slot in the tray.
    if (settings.contains("Applet_DIGI") && !settings.contains("Applet_CAT")) {
        settings.setValue("Applet_CAT", settings.value("Applet_DIGI", "False").toString());
        settings.remove("Applet_DIGI");
        settings.save();
    }

    // ── Build all applets with title bars ────────────────────────────────────

    // Helper: create an applet entry with draggable title bar
    // Event filter to initiate drag from existing applet title bars (top 16px).
    // Installed on each wrapper widget.
    class DragFilter : public QObject {
    public:
        DragFilter(const QString& id, QWidget* parent) : QObject(parent), m_id(id) {}
    protected:
        bool eventFilter(QObject* obj, QEvent* ev) override {
            auto* w = qobject_cast<QWidget*>(obj);
            if (!w) return false;
            if (ev->type() == QEvent::MouseButtonPress) {
                auto* me = static_cast<QMouseEvent*>(ev);
                if (me->button() == Qt::LeftButton && me->pos().y() < 18)
                    m_dragStart = me->pos();
            } else if (ev->type() == QEvent::MouseMove) {
                auto* me = static_cast<QMouseEvent*>(ev);
                if ((me->buttons() & Qt::LeftButton) && !m_dragStart.isNull()
                    && (me->pos() - m_dragStart).manhattanLength() > 10) {
                    auto* drag = new QDrag(w);
                    auto* mimeData = new QMimeData;
                    mimeData->setData("application/x-aethersdr-applet", m_id.toUtf8());
                    drag->setMimeData(mimeData);
                    QPixmap pm(w->width(), 16);
                    pm.fill(Qt::transparent);
                    w->render(&pm, QPoint(), QRegion(0, 0, w->width(), 16));
                    drag->setPixmap(pm);
                    drag->setHotSpot(me->pos());
                    drag->exec(Qt::MoveAction);
                    m_dragStart = {};
                    return true;
                }
            } else if (ev->type() == QEvent::MouseButtonRelease) {
                m_dragStart = {};
            }
            return false;
        }
    private:
        QString m_id;
        QPoint m_dragStart;
    };

    // Post-Phase-4c: each applet lives inside a ContainerWidget with
    // its own ContainerTitleBar (drag handle + float + close buttons).
    // `contentOrContainer` may be either the raw applet widget (we
    // wrap it in a new leaf container) or an already-built
    // ContainerWidget (used by composite tiles like TXDSP whose
    // structure was built outside this helper) — qobject_cast picks
    // the right path.
    auto makeEntry = [&](const QString& id, const QString& label,
                         QWidget* contentOrContainer, bool defaultOn,
                         QWidget* rowParent, QLayout* rowLayout,
                         const QString& buttonText = QString()) -> AppletEntry {
        ContainerWidget* c =
            qobject_cast<ContainerWidget*>(contentOrContainer);
        if (!c) {
            c = m_containerMgr->createContainer(id, label);
            c->setContent(contentOrContainer);
            glaze(c);
        }

        QPushButton* btn = nullptr;
        // rowLayout != nullptr is the legacy "this applet has a bar button"
        // signal — we now register the button into m_barButtons and let
        // applyBarLayout() decide whether it lands in the favorites
        // row or the drawer.  The rowParent/rowLayout args themselves
        // are ignored (kept in the signature only to minimise churn at
        // the call sites).
        (void)rowParent;
        if (rowLayout) {
            const QString visible = buttonText.isEmpty() ? id : buttonText;
            btn = new QPushButton(visible, m_drawer);
            btn->setCheckable(true);
            registerBarButton(id, visible, label, btn, defaultOn);
        }

        const QString key = QStringLiteral("Applet_%1").arg(id);
        bool on = settings.value(key, defaultOn ? "True" : "False").toString() == "True";
        if (btn) btn->setChecked(on);
        c->setContainerVisible(on);

        // One-shot legacy-float migration: if the old
        // FloatingApplet_<ID>_IsFloating key says this applet was
        // floating before the container refactor, route it through
        // the container manager so the float state carries over.
        // The key is read once; the new ContainerManager persistence
        // takes over from that point.
        // Sanitize '/' in IDs like "P/CW" — System A's floatKey() helper
        // replaced '/' with '_', so match that exact key format here.
        QString safeId = id;
        safeId.replace('/', '_');
        const QString legacyFloatKey =
            QStringLiteral("FloatingApplet_%1_IsFloating").arg(safeId);
        if (settings.value(legacyFloatKey, "False").toString() == "True" && on) {
            QTimer::singleShot(0, this, [this, id, legacyFloatKey]() {
                if (!m_containerMgr) return;
                m_containerMgr->floatContainer(id);
                AppSettings::instance().remove(legacyFloatKey);
                AppSettings::instance().save();
            });
        }

        if (btn) {
            connect(btn, &QPushButton::toggled, this,
                    [c, key](bool checked) {
                // Floating containers: raising = show the window,
                // lowering = hide it.  The manager owns the window
                // so we just toggle the container's visibility.
                if (c->isFloating()) {
                    if (c->isPresentationManaged()) {
                        c->setContainerVisible(checked);
                    }
                    if (auto* w = c->window())
                        w->setVisible(checked);
                    return;
                }
                c->setContainerVisible(checked);
                AppSettings::instance().setValue(key, checked ? "True" : "False");
            });
        }

        // Propagate visibility changes (e.g. driven by the close
        // button on the ContainerTitleBar) back to the tray toggle
        // and settings so everything stays in sync.
        connect(c, &ContainerWidget::visibilityChanged, this,
                [this, btn, key](bool visible) {
            if (btn) {
                QSignalBlocker b(btn);
                btn->setChecked(visible);
            }
            // Recall-driven changes are workspace state, not preference
            // changes (red-team B2) — the button sync above still runs so
            // the bar stays honest either way.
            if (!m_recallInProgress) {
                AppSettings::instance().setValue(key, visible ? "True" : "False");
            }
        });

        return {id, c, c->titleBar(), btn};
    };

    // Controls lock toggle — disables wheel/mouse on sidebar sliders (#745)
    {
        m_lockBtn = new QPushButton("LOCK", m_drawer);
        m_lockBtn->setCheckable(true);
        m_lockBtn->setToolTip("Lock sidebar controls — prevent accidental\n"
                              "value changes while scrolling");
        m_lockBtn->setAccessibleName("Lock controls");
        m_lockBtn->setAccessibleDescription("Lock sidebar controls to prevent accidental value changes");
        // LCK is session-only: start every app launch unlocked and do not
        // restore or persist the prior session's state.
        AppSettings::instance().remove("ControlsLocked");
        m_lockBtn->setChecked(false);
        ControlsLock::setLocked(false);
        // ID stays "LCK" so saved layouts from earlier builds still match.
        registerBarButton("LCK", "LOCK", "Lock sidebar controls", m_lockBtn);
        connect(m_lockBtn, &QPushButton::toggled, this, [this](bool on) {
            setControlsLocked(on);
        });
    }

    // VU button — toggles the S-Meter container (not in the
    // reorderable stack; sits permanently at the top of the sidebar).
    {
        m_vuBtn = new QPushButton("VU", m_drawer);
        m_vuBtn->setCheckable(true);
        m_vuBtn->setChecked(sMeterOn);
        registerBarButton("VU", "VU", "S-Meter", m_vuBtn);

        connect(m_vuBtn, &QPushButton::toggled, this, [this](bool on) {
            if (!m_sMeterContainer) return;
            // When floating, toggle the floating window visibility
            // instead of the (empty) panel slot.
            if (m_sMeterContainer->isFloating()) {
                if (auto* w = m_sMeterContainer->window())
                    w->setVisible(on);
                return;
            }
            m_sMeterContainer->setContainerVisible(on);
            AppSettings::instance().setValue(
                "Applet_VU", on ? "True" : "False");
        });

        // Keep the button in sync with close-button / external
        // visibility changes.
        connect(m_sMeterContainer, &ContainerWidget::visibilityChanged,
                this, [this](bool visible) {
            if (m_vuBtn) {
                QSignalBlocker b(m_vuBtn);
                m_vuBtn->setChecked(visible);
            }
            AppSettings::instance().setValue(
                "Applet_VU", visible ? "True" : "False");
        });

        // Legacy float-state migration: if the user had the S-Meter
        // popped out under the old FloatingAppletWindow path, carry
        // that over to the container system on first launch.
        if (sMeterOn && settings.value(
                "FloatingApplet_VU_IsFloating", "False").toString() == "True") {
            QTimer::singleShot(0, this, [this]() {
                if (!m_containerMgr) return;
                m_containerMgr->floatContainer("VU");
                AppSettings::instance().remove("FloatingApplet_VU_IsFloating");
                AppSettings::instance().save();
            });
        }
    }

    // Create all applets — row 1: core, row 2: accessories/conditional.
    // PWR is independent from the fixed VU container and participates in the
    // normal order/float/visibility system. Keep it first so enabling it places
    // it directly below the S-meter, but leave it off until the user opts in.
    // Its bar button remains visible through defaultButtonOrder().
    m_crossNeedleApplet = new CrossNeedleMeterApplet;
    {
        AppletEntry powerEntry = makeEntry("PWR", "Power & SWR",
                                           m_crossNeedleApplet, false,
                                           m_drawer, m_drawerLayout);
        if (ContainerWidget* container =
                qobject_cast<ContainerWidget*>(powerEntry.widget)) {
            // 640x427 meter face plus the container's fixed 18px title bar.
            // Saved geometry takes over after the user resizes it.
            container->setDefaultFloatingSize(QSize(640, 445));
            connect(container, &ContainerWidget::dockModeChanged,
                    m_crossNeedleApplet,
                    [this](ContainerWidget::DockMode mode) {
                        // Canvas = floating presentation (see the VU
                        // handler above).
                        m_crossNeedleApplet->setFloating(
                            mode != ContainerWidget::DockMode::PanelDocked);
                    });
        }
        m_appletOrder.append(powerEntry);
    }

    m_rxApplet = new RxApplet;
    m_appletOrder.append(makeEntry("RX", "RX Controls", m_rxApplet, true, m_drawer, m_drawerLayout));

    // A cohesive broadcast receiver tile follows the selected slice. The
    // container owns docking, floating, layout and the operator's open/closed
    // choice; temporary mode/capability loss must not overwrite that choice.
    m_wfmApplet = new WfmApplet;
    m_appletOrder.append(makeEntry("WFM", "WFM", m_wfmApplet, true,
                                   m_drawer, m_drawerLayout));
    markHardwareConditional("WFM");
    connect(m_wfmApplet, &WfmApplet::availabilityChanged,
            this, &AppletPanel::setWfmAvailable);

    m_bandApplet = new BandApplet;
    m_appletOrder.append(makeEntry("BAND", "Band", m_bandApplet, false, m_drawer, m_drawerLayout, "BAND"));

    // HL2 PureSignal: present only while a Hermes-Lite 2 backend is bound,
    // with the same presentation gate as WFM.
    m_pureSignalApplet = new PureSignalApplet;
    m_appletOrder.append(makeEntry("PS", "PureSignal", m_pureSignalApplet, true,
                                   m_drawer, m_drawerLayout));
    markHardwareConditional("PS");
    connect(m_pureSignalApplet, &PureSignalApplet::availabilityChanged,
            this, &AppletPanel::setPureSignalAvailable);

    // HL2 "TX proc": the radio's own transmit voice stages, on the same gate.
    m_txProcApplet = new TxProcApplet;
    m_appletOrder.append(makeEntry("TXP", "TX proc", m_txProcApplet, true,
                                   m_drawer, m_drawerLayout));
    markHardwareConditional("TXP");
    connect(m_txProcApplet, &TxProcApplet::availabilityChanged,
            this, &AppletPanel::setTxProcAvailable);

    // The TX Linearity window's picture and power meter. Off until opened: showing it
    // is what starts the measurement.
    m_txLinearityApplet = new TxLinearityPanel(TxLinearityPanel::Layout::Applet);
    {
        auto entry = makeEntry("LIN", "TX Linearity", m_txLinearityApplet, false,
                               m_drawer, m_drawerLayout);
        m_txLinearitySettingsBtn = static_cast<ContainerTitleBar*>(entry.titleBar)
                                       ->addSettingsButton(tr("Open the TX Linearity window"));
        m_txLinearitySettingsBtn->setToolTip(
            tr("Antennas, power source, runs, report and two-tone test"));
        m_txLinearitySettingsBtn->setAccessibleDescription(m_txLinearitySettingsBtn->toolTip());
        m_appletOrder.append(entry);
    }

    // Tuner / Amp entries use makeEntry like everything else;
    // MainWindow toggles tray-button visibility via setTunerVisible /
    // setAmpVisible once the hardware reports its presence.  Until
    // then the tray button stays hidden and the container itself
    // starts hidden (defaultOn = false).
    m_tunerApplet = new TunerApplet;
    {
        auto entry = makeEntry("TUN", "TGXL", m_tunerApplet, false,
                               m_drawer, m_drawerLayout);
        m_tuneBtn = entry.btn;
        auto* bar = static_cast<ContainerTitleBar*>(entry.titleBar);
        m_tgxlSettingsBtn = bar->addSettingsButton(tr("Open Tuner Genius XL setup"));
        m_tgxlStatusLight = bar->addStatusLight();
        m_tunerApplet->setStatusLight(m_tgxlStatusLight);
        markHardwareConditional("TUN");
        // Popped out or on the canvas, the applet switches to the tuner's
        // own front-panel layout — port strips, relay dials and discrete
        // keys — same pattern as PWR and SPE above.
        if (ContainerWidget* container =
                qobject_cast<ContainerWidget*>(entry.widget)) {
            // The expanded layout asks for 361x242; this rounds that up to a
            // comfortable strip — wide enough that the source and frequency
            // on a port row are never the thing that gets elided. Saved user
            // geometry takes over after the first resize.
            container->setDefaultFloatingSize(QSize(520, 275));
            connect(container, &ContainerWidget::dockModeChanged,
                    m_tunerApplet,
                    [this](ContainerWidget::DockMode mode) {
                        // Canvas is a floating presentation too (see PWR).
                        m_tunerApplet->setFloating(
                            mode != ContainerWidget::DockMode::PanelDocked);
                    });
        }
        m_appletOrder.append(entry);
    }

    m_ampApplet = new AmpApplet;
    {
        auto entry = makeEntry("AMP", "PGXL", m_ampApplet, false,
                               m_drawer, m_drawerLayout);
        m_ampBtn = entry.btn;
        auto* const ampTitleBar = static_cast<ContainerTitleBar*>(entry.titleBar);
        m_ampSettingsBtn = ampTitleBar->addSettingsButton(tr("Open Power Genius XL setup"));
        m_ampStatusLight = ampTitleBar->addStatusLight();
        m_ampApplet->setStatusLight(m_ampStatusLight);
        markHardwareConditional("AMP");
        // Popped out or on the canvas, the applet switches to the amplifier's
        // own front-panel layout — port strips and a discrete standby key —
        // same pattern as TUN above.
        if (ContainerWidget* container =
                qobject_cast<ContainerWidget*>(entry.widget)) {
            // Wide enough that a port strip's source name is never the thing
            // that gets elided. Saved user geometry takes over after the first
            // resize.
            container->setDefaultFloatingSize(QSize(540, 380));
            connect(container, &ContainerWidget::dockModeChanged,
                    m_ampApplet,
                    [this](ContainerWidget::DockMode mode) {
                        // Canvas is a floating presentation too (see PWR).
                        m_ampApplet->setFloating(
                            mode != ContainerWidget::DockMode::PanelDocked);
                    });
        }
        m_appletOrder.append(entry);
    }

    // Demo mode noise control — shown only while the demo radio is connected
    m_demoApplet = new DemoApplet;
    {
        auto entry = makeEntry("DEMO", "Demo Noise", m_demoApplet, false,
                               m_drawer, m_drawerLayout);
        markHardwareConditional("DEMO");
        m_appletOrder.append(entry);
    }

    // ACOM S-series amplifier — independent of AMP (PGXL): a station can
    // have both a radio-relayed PGXL and a direct-connected ACOM amplifier
    // at once. See docs/architecture/acom-600s-amplifier-design.md.
    m_acomApplet = new AcomApplet;
    {
        auto entry = makeEntry("ACOM", "ACOM Amplifier", m_acomApplet, false,
                               m_drawer, m_drawerLayout);
        m_acomBtn = entry.btn;
        markHardwareConditional("ACOM");
        m_appletOrder.append(entry);
    }

    // SPE Expert amplifier — independent of AMP (PGXL) and ACOM for the same
    // multi-amplifier-station reason. See
    // docs/architecture/spe-expert-amplifier-design.md.
    m_speApplet = new SpeApplet;
    {
        auto entry = makeEntry("SPE", "SPE Expert Amplifier", m_speApplet, false,
                               m_drawer, m_drawerLayout);
        m_speBtn = entry.btn;
        markHardwareConditional("SPE");
        // Popped out, the applet switches to its roomier presentation and
        // reveals the FRONT PANEL key group (SpeApplet::setFloating) — same
        // pattern as the PWR cross-needle above.
        if (ContainerWidget* container =
                qobject_cast<ContainerWidget*>(entry.widget)) {
            // Wide enough for the LCD mirror's 2x glass (480px + bezel).
            container->setDefaultFloatingSize(QSize(540, 760));
            connect(container, &ContainerWidget::dockModeChanged,
                    m_speApplet,
                    [this](ContainerWidget::DockMode mode) {
                        m_speApplet->setFloating(
                            mode != ContainerWidget::DockMode::PanelDocked);
                    });
        }
        m_appletOrder.append(entry);
    }

    // VK3AMP amplifier — independent of both AMP (PGXL) and ACOM: a station
    // can have a radio-relayed PGXL, a direct ACOM, and a direct VK3AMP all
    // present at once, each fully independent hardware. See
    // docs/architecture/vkamp-amplifier-design.md.
    m_vkampApplet = new VkampApplet;
    {
        auto entry = makeEntry("VKAMP", "VK3AMP Amplifier", m_vkampApplet, false,
                               m_drawer, m_drawerLayout);
        m_vkampBtn = entry.btn;
        markHardwareConditional("VKAMP");
        m_appletOrder.append(entry);
    }

    // An amplifier with no data link: shown while it is listed under
    // Peripherals. Its output is an estimate.
    m_passiveAmpApplet = new PassiveAmpApplet;
    {
        auto entry = makeEntry("PAMP", "Passive Amplifier", m_passiveAmpApplet, false,
                               m_drawer, m_drawerLayout);
        entry.btn->setObjectName(QStringLiteral("passiveAmpBarButton"));
        entry.btn->setAccessibleName(tr("Passive amplifier, no data link"));
        markHardwareConditional("PAMP");
        m_appletOrder.append(entry);
    }

    // Elecraft KPA500 serial/raw-TCP amplifier, independent
    // of every other amplifier applet. See
    // docs/architecture/elecraft-kpa500-kat500-design.md.
    m_kpa500Applet = new Kpa500Applet;
    {
        auto entry = makeEntry("KPA500", "Elecraft KPA500 Amplifier", m_kpa500Applet,
                               false, m_drawer, m_drawerLayout, "KP500");
        m_kpa500Btn = entry.btn;
        m_kpa500Btn->setObjectName(QStringLiteral("kpa500BarButton"));
        m_kpa500Btn->setAccessibleName(tr("Elecraft KPA500 amplifier"));
        markHardwareConditional("KPA500");
        if (auto* container = qobject_cast<ContainerWidget*>(entry.widget)) {
            container->setDefaultFloatingSize(QSize(560, 720));
            connect(container, &ContainerWidget::dockModeChanged, m_kpa500Applet,
                    [this](ContainerWidget::DockMode mode) {
                m_kpa500Applet->setFloating(mode != ContainerWidget::DockMode::PanelDocked);
            });
        }
        m_appletOrder.append(entry);
    }

    m_kat500Applet = new Kat500Applet;
    {
        auto entry = makeEntry("KAT500", "Elecraft KAT500 Tuner", m_kat500Applet,
                               false, m_drawer, m_drawerLayout, "KT500");
        entry.btn->setObjectName(QStringLiteral("kat500BarButton"));
        entry.btn->setAccessibleName(tr("Elecraft KAT500 tuner"));
        markHardwareConditional("KAT500");
        if (auto* container = qobject_cast<ContainerWidget*>(entry.widget)) {
            container->setDefaultFloatingSize(QSize(560, 720));
            connect(container, &ContainerWidget::dockModeChanged, m_kat500Applet,
                    [this](ContainerWidget::DockMode mode) {
                m_kat500Applet->setFloating(mode != ContainerWidget::DockMode::PanelDocked);
            });
        }
        m_appletOrder.append(entry);
    }

    m_kxpa100Applet = new Kxpa100Applet;
    {
        auto entry = makeEntry("KXPA100", "Elecraft KXPA100 Amplifier / Tuner", m_kxpa100Applet,
                               false, m_drawer, m_drawerLayout, "KX100");
        entry.btn->setObjectName(QStringLiteral("kxpa100BarButton"));
        entry.btn->setAccessibleName(tr("Elecraft KXPA100 amplifier and tuner"));
        markHardwareConditional("KXPA100");
        if (auto* container = qobject_cast<ContainerWidget*>(entry.widget)) {
            container->setDefaultFloatingSize(QSize(560, 720));
            connect(container, &ContainerWidget::dockModeChanged, m_kxpa100Applet,
                    [this](ContainerWidget::DockMode mode) {
                m_kxpa100Applet->setFloating(mode != ContainerWidget::DockMode::PanelDocked);
            });
        }
        m_appletOrder.append(entry);
    }

    // Elecraft KPA1500 — independent of AMP (PGXL), ACOM, SPE and VKAMP
    // for the same reason they are independent of each other: a station can
    // have any combination of them connected at once. Deliberately NOT in
    // kDefaultOrder: the KPA1500 has no discovery path, so the stored
    // Peripherals configuration is the only thing that can ever reveal it.
    // See docs/architecture/kpa1500-amplifier-design.md.
    m_kpa1500Applet = new Kpa1500Applet;
    {
        auto entry = makeEntry("KPA1500", "Elecraft KPA1500", m_kpa1500Applet, false,
                               m_drawer, m_drawerLayout);
        m_kpa1500Btn = entry.btn;
        markHardwareConditional("KPA1500");
        m_appletOrder.append(entry);
    }

    // RF-KIT amplifier — independent of every other amplifier applet for the
    // same reason the KPA1500 is: a station can have any combination of them
    // connected at once. Deliberately NOT in kDefaultOrder either: the RF-KIT
    // has no discovery path, so the stored Peripherals configuration is the
    // only thing that can ever reveal it. See
    // docs/architecture/rfkit-amplifier-design.md.
    m_rfkitApplet = new RfkitApplet;
    {
        auto entry = makeEntry("RFKIT", "RF-KIT Amplifier", m_rfkitApplet, false,
                               m_drawer, m_drawerLayout);
        m_rfkitBtn = entry.btn;
        markHardwareConditional("RFKIT");
        m_appletOrder.append(entry);
    }

    // LP-100A wattmeter — an instrument rather than an amplifier, so it is
    // independent of every amplifier applet above and lives in the Metering
    // category. Deliberately NOT in kDefaultOrder: it has no discovery path,
    // so the stored Peripherals configuration is the only thing that can ever
    // reveal it. See docs/architecture/lp-100a-wattmeter-design.md.
    m_lpMeterApplet = new LpMeterApplet;
    {
        auto entry = makeEntry("LP100", "LP-100A Meter", m_lpMeterApplet, false,
                               m_drawer, m_drawerLayout);
        m_lpMeterSettingsBtn = static_cast<ContainerTitleBar*>(entry.titleBar)
                                   ->addSettingsButton(tr("Open LP-100A settings"));
        m_lpMeterSettingsBtn->setToolTip(tr("Power reading, SWR alarm, meter screen and full scale"));
        m_lpMeterSettingsBtn->setAccessibleDescription(m_lpMeterSettingsBtn->toolTip());
        markHardwareConditional("LP100");
        m_appletOrder.append(entry);
    }

    // LP-500 / LP-700: same reasoning as LP100; a separate tile because the
    // instrument and its protocol differ (docs/architecture/lp-500-wattmeter-design.md).
    m_lp500MeterApplet = new Lp500MeterApplet;
    {
        auto entry = makeEntry("LP500", "LP-500/700 Meter", m_lp500MeterApplet, false,
                               m_drawer, m_drawerLayout);
        markHardwareConditional("LP500");
        m_appletOrder.append(entry);
    }

    m_txApplet = new TxApplet;
    m_appletOrder.append(makeEntry("TX", "TX Controls", m_txApplet, true, m_drawer, m_drawerLayout));

    m_phoneApplet = new PhoneApplet;
    m_appletOrder.append(makeEntry("PHNE", "Phone", m_phoneApplet, true, m_drawer, m_drawerLayout, "PHN"));

    m_phoneCwApplet = new PhoneCwApplet;
    m_appletOrder.append(makeEntry("P/CW", "Phone/CW", m_phoneCwApplet, true, m_drawer, m_drawerLayout));

    m_eqApplet = new EqApplet;
    m_appletOrder.append(makeEntry("EQ", "Equalizer", m_eqApplet, true, m_drawer, m_drawerLayout));

    m_waveApplet = new WaveApplet;
    m_appletOrder.append(makeEntry("WAVE", "Waveform", m_waveApplet, true, m_drawer, m_drawerLayout, "WAV"));

    m_aetherClockApplet = new AetherClockApplet;
    m_appletOrder.append(makeEntry("CLOCK", "AetherClock", m_aetherClockApplet, false, m_drawer, m_drawerLayout, "CLK"));

    // Mini-Pan — the K4-style narrow scope. Deliberately an applet and NOT a
    // View-menu item: the menu bar does not exist in Minimal Mode, which is
    // exactly when the operator wants this. The tray button below is the only
    // entry point reachable there. Off by default because it is a specialist
    // view, not because it is expensive — it creates nothing on the radio, it
    // just re-slices the main pan's frames. Float it out via the container
    // title bar to keep it over a logging app.
    m_miniPanApplet = new MiniPanApplet;
    {
        auto entry = makeEntry("MPAN", "Mini-Pan", m_miniPanApplet, false, m_drawer, m_drawerLayout, "MINI");
        QPushButton* gear = static_cast<ContainerTitleBar*>(entry.titleBar)
                                ->addSettingsButton(tr("Open Mini-Pan settings"));
        gear->setToolTip(tr("Mini-Pan span, averaging, smoothing and colors"));
        gear->setAccessibleDescription(gear->toolTip());
        connect(gear, &QPushButton::clicked, this, [this]() {
            MiniPanSettingsDialog::open(m_miniPanApplet, window());
        });
        m_appletOrder.append(entry);
    }

    // CEQ and CMP have no tray toggle; their visibility follows DSP bypass state
    // from the CHAIN widget and floating editors. The TX DSP applets live in one
    // "tx_dsp" container (#1713) whose titlebar is hidden (the AppletEntry wrapper
    // supplies drag handle and toggle); each applet is a sub-container with its own
    // float/close. CEQ has separate Tx- and Rx-bound instances.
    m_clientEqTxApplet  = new ClientEqApplet(ClientEqApplet::Path::Tx);
    m_clientEqRxApplet  = new ClientEqApplet(ClientEqApplet::Path::Rx);
    m_clientCompApplet   = new ClientCompApplet(ClientCompApplet::Side::Tx);
    m_clientCompRxApplet = new ClientCompApplet(ClientCompApplet::Side::Rx);
    m_clientGateRxApplet = new ClientGateApplet;
    m_clientTubeApplet   = new ClientTubeApplet(ClientTubeApplet::Side::Tx);
    m_clientTubeRxApplet = new ClientTubeApplet(ClientTubeApplet::Side::Rx);
    m_clientPuduApplet   = new ClientPuduApplet(ClientPuduApplet::Side::Tx);
    m_clientPuduRxApplet = new ClientPuduApplet(ClientPuduApplet::Side::Rx);
    m_clientReverbApplet = new ClientReverbApplet;
    m_clientCfcApplet    = new ClientCfcApplet;
    m_clientMultibandApplet = new ClientMultibandApplet;
    m_clientRxDspApplet  = new ClientRxDspApplet;
    m_clientChainApplet = new ClientChainApplet;

    auto* txDsp = m_containerMgr->createContainer(
        "tx_dsp", QString::fromUtf8("Aetherial Audio\xe2\x84\xa2"));
    // Cap the column width so popped-out floating windows don't grow
    // wider than the chain visualisation needs.  Docked columns are
    // already narrower so this is a no-op there.
    if (txDsp) {
        txDsp->setMaximumWidth(280);
        glaze(txDsp);
    }

    auto makeChildContainer = [this](const QString& id,
                                     const QString& title,
                                     QWidget* applet,
                                     int index) {
        auto* child = m_containerMgr->createContainer(
            id, title, /*contentType=*/{}, /*parentId=*/"tx_dsp", index);
        if (child) {
            child->setContent(applet);
            glaze(child);
        }
        return child;
    };
    // CHAIN lives directly inside the TX DSP container body — no
    // sub-titlebar, no independent pop-out.  Floating the TX DSP
    // parent carries CHAIN along with it.  (CEQ and CMP remain as
    // pop-outable sub-containers since users commonly want them
    // floating while working on the chain.)
    if (txDsp) txDsp->insertChildWidget(-1, m_clientChainApplet);
    makeChildContainer("gate-rx", "Aetherial AGC-G",          m_clientGateRxApplet, -1);
    makeChildContainer("ceq",     "Aetherial TX EQ",          m_clientEqTxApplet,   -1);
    makeChildContainer("ceq-rx",  "Aetherial RX EQ",          m_clientEqRxApplet,   -1);
    makeChildContainer("cmp",     "Aetherial Compressor",     m_clientCompApplet,   -1);
    makeChildContainer("cmp-rx",  "Aetherial AGC-C",          m_clientCompRxApplet, -1);
    makeChildContainer("tube",    "Aetherial Mic-PreAmp",     m_clientTubeApplet,   -1);
    makeChildContainer("tube-rx", "Aetherial Dynamic Tube",   m_clientTubeRxApplet, -1);
    makeChildContainer("pudu",    QStringLiteral("Aetherial TX Voice Processor"), m_clientPuduApplet,   -1);
    makeChildContainer("pudu-rx", QString::fromUtf8("Aetherial RX Poodoo\xe2\x84\xa2"), m_clientPuduRxApplet, -1);
    makeChildContainer("reverb",  "Aetherial FreeVerb",       m_clientReverbApplet, -1);
    makeChildContainer("cfc",     "Aetherial CFC",            m_clientCfcApplet,    -1);
    makeChildContainer("multiband", "Aetherial Multiband",    m_clientMultibandApplet, -1);
    makeChildContainer("dsp-rx",  "Aetherial Noise Reduction", m_clientRxDspApplet, -1);

    // One-shot settings migration (#1713 Phase 4b): carry over the
    // legacy Applet_CHAIN visibility to the new Applet_TXDSP key so
    // existing users who had the chain tile showing don't have to
    // re-enable it.  Run once — only fills TXDSP when it's absent.
    if (!settings.contains("Applet_TXDSP")
        && settings.contains("Applet_CHAIN")) {
        settings.setValue(
            "Applet_TXDSP",
            settings.value("Applet_CHAIN", "False").toString());
    }

    // Register the composite tx_dsp container as one tile in the
    // applet tray — users toggle it, drag it, and pop it out as a
    // unit.  Individual section pop-outs happen via each sub-
    // container's own titlebar inside.  Button label is "VUDU" —
    // marketing name for the whole TX-DSP composite.  Settings ID
    // stays TXDSP for persistence.
    {
        auto entry = makeEntry("TXDSP", QString::fromUtf8("Aetherial Audio\xe2\x84\xa2"),
                               txDsp, false, m_drawer, m_drawerLayout, "VUDU");
        // Make the composite's drag MIME match its owning AppletEntry.id
        // so the drop handler's fast lookup hits directly.  Container
        // persistence keys still use the internal id ("tx_dsp") — drag
        // identity and container identity are deliberately separate
        // concepts here. (#3057, supersedes #1836 dropEvent fallback)
        if (txDsp) txDsp->setDragId("TXDSP");
        m_appletOrder.append(entry);
    }

    m_catControlApplet = new CatControlApplet;
    {
        auto catEntry = makeEntry("CAT", "CAT Control", m_catControlApplet, false, m_drawer, m_drawerLayout);
        m_appletOrder.append(catEntry);
        // Switch the applet between its simple (docked) and full-table (floating) views.
        if (auto* c = qobject_cast<ContainerWidget*>(catEntry.widget)) {
            connect(c, &ContainerWidget::dockModeChanged, m_catControlApplet,
                    [this](ContainerWidget::DockMode mode) {
                        // Canvas = the full-table floating view (see the
                        // VU handler above): the operator sized the rect,
                        // so the simple rail page wastes it.
                        m_catControlApplet->setFloating(
                            mode != ContainerWidget::DockMode::PanelDocked);
                    });
        }
    }

    m_daxApplet = new DaxApplet;
    m_appletOrder.append(makeEntry("DAX", "DAX Audio", m_daxApplet, false, m_drawer, m_drawerLayout));

    m_tciApplet = new TciApplet;
    m_appletOrder.append(makeEntry("TCI", "TCI Server", m_tciApplet, false, m_drawer, m_drawerLayout));

    m_daxIqApplet = new DaxIqApplet;
    m_appletOrder.append(makeEntry("IQ", "DAX IQ", m_daxIqApplet, false, m_drawer, m_drawerLayout));

    m_meterApplet = new MeterApplet;
    m_appletOrder.append(makeEntry("MTR", "Radio Vitals", m_meterApplet, false, m_drawer, m_drawerLayout));

    m_profApplet = new ProfileSwitcherApplet;
    m_appletOrder.append(makeEntry("PROF", "Profile Switcher", m_profApplet, false, m_drawer, m_drawerLayout));

    m_kiwiSdrApplet = new KiwiSdrApplet;
    m_appletOrder.append(makeEntry("KSDR", "KiwiSDR", m_kiwiSdrApplet, false,
                                   m_drawer, m_drawerLayout));

#ifdef HAVE_RADE_V2
    m_radeApplet = new RadeApplet;
    m_appletOrder.append(makeEntry("RADE", "RADE Status", m_radeApplet, false, m_drawer, m_drawerLayout));
#endif

    m_healthApplet = new HealthApplet;
    m_appletOrder.append(makeEntry("HLTH", "Antenna Health", m_healthApplet, false, m_drawer, m_drawerLayout));

    m_satelliteApplet = new SatelliteApplet;
    // Fetched orbit elements and the user's own satellites.json live beside the settings.
    m_satelliteApplet->setFolder(
        QFileInfo(AppSettings::instance().filePath()).absoluteDir().filePath(QStringLiteral("satellites")));
    m_appletOrder.append(makeEntry("SAT", "Satellite Passes", m_satelliteApplet, false,
                                   m_drawer, m_drawerLayout));

    m_agApplet = new AntennaGeniusApplet;
    {
        auto entry = makeEntry("AG", "Antenna Genius", m_agApplet, false,
                               m_drawer, m_drawerLayout);
        m_agBtn = entry.btn;
        m_agSettingsBtn = static_cast<ContainerTitleBar*>(entry.titleBar)
                              ->addSettingsButton(tr("Open Antenna Genius setup"));
        m_agStatusLight = static_cast<ContainerTitleBar*>(entry.titleBar)->addStatusLight();
        const auto updateLight = [this]() {
            const auto source = m_agApplet->connectionSource();
            m_agStatusLight->setSource(source,
                PeripheralConnectionSource::describe(source, QStringLiteral("Antenna Genius"), true),
                m_agApplet->connectionLost());
        };
        connect(m_agApplet, &AntennaGeniusApplet::connectionSourceChanged, this, updateLight);
        connect(m_agApplet, &AntennaGeniusApplet::deviceAnswered,
                m_agStatusLight, &ContainerStatusLight::pulse);
        updateLight();
        markHardwareConditional("AG");
        m_appletOrder.append(entry);
    }

    // ShackSwitch applet — shown instead of/alongside AG for ShackSwitch devices.
    // Button starts hidden (mirroring AG) and is shown only when a ShackSwitch
    // is actually connected or discovered, so a fresh install with no SS
    // configured does not display a stray SS button in the top right.
    m_ssApplet = new ShackSwitchApplet;
    {
        auto entry = makeEntry("SS", "ShackSwitch", m_ssApplet, false, m_drawer, m_drawerLayout);
        m_ssBtn = entry.btn;
        markHardwareConditional("SS");
        m_appletOrder.append(entry);
    }

    // Green Heron Everyware antenna switch.  NOT markHardwareConditional()
    // like AG/SS: the Everyware server has no discovery path, so there is
    // nothing to detect and nothing to condition the button on — the operator
    // types the server's address into the tile itself, which they cannot do
    // if the tile is hidden until the device is found.  Same shape as KSDR:
    // always in the bar, closed until opened.
    m_greenHeronApplet = new GreenHeronApplet;
    {
        AppletEntry gheEntry = makeEntry("GHE", "Green Heron", m_greenHeronApplet,
                                         false, m_drawer, m_drawerLayout);
        if (auto* c = qobject_cast<ContainerWidget*>(gheEntry.widget)) {
            // Deliberately NO setDefaultFloatingSize(). The compass is inside
            // the rotor section, so it enters and leaves the layout with the
            // rotator itself, and the floating window follows: measured on a
            // real RT-21, the window went 346 -> 538 px the moment the section
            // appeared, saved geometry notwithstanding. A fixed default would
            // only bind in the other case — a first float with no rotator
            // reporting — where it would open a tall window mostly empty of
            // the dial it was reserving room for.
            connect(c, &ContainerWidget::dockModeChanged, m_greenHeronApplet,
                    [this](ContainerWidget::DockMode mode) {
                        // Canvas counts as floating: like the CAT tile above,
                        // the operator sized that rect themselves.
                        m_greenHeronApplet->setFloating(
                            mode != ContainerWidget::DockMode::PanelDocked);
                    });
        }
        m_appletOrder.append(gheEntry);
    }

#ifdef HAVE_MQTT
    m_mqttApplet = new MqttApplet;
    m_appletOrder.append(makeEntry("MQTT", "MQTT", m_mqttApplet, false, m_drawer, m_drawerLayout));
#endif

    // Place the drawer toggle into the favorites row, then apply the
    // saved (or default) favorites layout to populate both strips.
    loadButtonLayout();
    setWfmAvailable(m_wfmApplet->isAvailable());
    setPureSignalAvailable(m_pureSignalApplet->isAvailable());
    setTxProcAvailable(m_txProcApplet->isAvailable());
    applyBarLayout();

    // Restore drawer open/closed state (default closed).  Signals blocked
    // to skip the AppSettings::save() roundtrip during init.
    const bool drawerOpen =
        AppSettings::instance().value("ButtonBarDrawerOpen", "False").toString() == "True";
    {
        QSignalBlocker b(m_drawerToggleBtn);
        m_drawerToggleBtn->setChecked(drawerOpen);
    }
    m_drawer->setVisible(drawerOpen);
    m_drawerToggleBtn->setText(drawerOpen
        ? QString::fromUtf8("\xe2\x96\xb2")
        : QString::fromUtf8("\xe2\x96\xbc"));

    // ── Restore saved order ─────────────────────────────────────────────────
    QString savedOrder = settings.value("AppletOrder").toString();
    if (!savedOrder.isEmpty()) {
        QStringList ids = savedOrder.split(',');
        QVector<AppletEntry> reordered;
        for (const auto& id : ids) {
            for (int i = 0; i < m_appletOrder.size(); ++i) {
                if (m_appletOrder[i].id == id) {
                    reordered.append(m_appletOrder[i]);
                    m_appletOrder.remove(i);
                    break;
                }
            }
        }

        // One-shot migration for saved layouts from before WAVE existed:
        // place WAVE immediately after EQ instead of letting the generic
        // "new applets" append path put it at the very end.
        bool migratedWaveOrder = false;
        if (ids.contains("EQ") && !ids.contains("WAVE")) {
            int waveIdx = -1;
            for (int i = 0; i < m_appletOrder.size(); ++i) {
                if (m_appletOrder[i].id == "WAVE") {
                    waveIdx = i;
                    break;
                }
            }
            if (waveIdx >= 0) {
                const AppletEntry waveEntry = m_appletOrder[waveIdx];
                m_appletOrder.remove(waveIdx);
                for (int i = 0; i < reordered.size(); ++i) {
                    if (reordered[i].id == "EQ") {
                        reordered.insert(i + 1, waveEntry);
                        migratedWaveOrder = true;
                        break;
                    }
                }
            }
        }

        // Append any remaining (new applets not in saved order)
        reordered.append(m_appletOrder);
        m_appletOrder = reordered;
        if (migratedWaveOrder)
            saveOrder();
    }

    rebuildStackOrder();

    // Float-state restore for individual applets happens per-entry in
    // makeEntry via the legacy FloatingApplet_<id>_IsFloating migration;
    // no separate loop needed.
}

CrossNeedleMeterWidget* AppletPanel::crossNeedleMeterWidget() const
{
    return m_crossNeedleApplet ? m_crossNeedleApplet->meterWidget() : nullptr;
}

void AppletPanel::setMeterTxValues(float forwardWatts, float swr, bool swrMeasured)
{
    setStandardMeterTxValues(forwardWatts, swr, swrMeasured);
    m_crossNeedleApplet->setTxMeters(forwardWatts, swr);
}

void AppletPanel::setStandardMeterTxValues(float forwardWatts, float swr, bool swrMeasured)
{
    m_sMeter->setTxMeters(forwardWatts, swr, swrMeasured);
}

void AppletPanel::setStandardRadioMeterTxValues(
    float forwardWatts, float forwardWattsInstant, float swr, bool swrMeasured)
{
    m_sMeter->setRadioTxMeters(forwardWatts, forwardWattsInstant, swr, swrMeasured);
}

void AppletPanel::setCrossNeedleDirectionalValues(
    float forwardWatts, float reflectedWatts, float swr,
    bool reflectedPowerMeasured)
{
    if (reflectedPowerMeasured) {
        m_crossNeedleApplet->setTxPowers(forwardWatts, reflectedWatts);
    } else {
        m_crossNeedleApplet->setTxMeters(forwardWatts, swr);
    }
}

void AppletPanel::setMeterTransmitting(bool transmitting)
{
    m_sMeter->setTransmitting(transmitting);
    m_crossNeedleApplet->setTransmitting(transmitting);
}

void AppletPanel::meterSourceChanged()
{
    if (CrossNeedleMeterWidget* meter = crossNeedleMeterWidget()) {
        meter->meterSourceChanged();
    }
}

void AppletPanel::setMeterPowerScale(int maxWatts, bool amplifierActive, int fittedRedStartWatts)
{
    m_sMeter->setPowerScale(maxWatts, amplifierActive, fittedRedStartWatts);
    m_crossNeedleApplet->setPowerScale(maxWatts, amplifierActive);
}

void AppletPanel::setMeterTxPowerQualifier(TxPowerQualifier qualifier)
{
    m_sMeter->setTxPowerQualifier(qualifier);
    if (CrossNeedleMeterWidget* meter = crossNeedleMeterWidget()) {
        meter->setTxPowerQualifier(qualifier);
    }
}

void AppletPanel::persistVuMeterSettings() const
{
    AppSettings& appSettings = AppSettings::instance();
    appSettings.setValue(MeterSettings::kSettingsKey,
                         MeterSettings::encode(m_vuSettings));
    appSettings.save();
}

void AppletPanel::openSMeterSettings()
{
    if (!m_sMeterSettings) {
        m_sMeterSettings = new SMeterSettingsDialog(m_vuSettings, m_sMeter, window());
        connect(m_sMeterSettings, &SMeterSettingsDialog::settingsChanged, this,
                [this](const MeterSettings::Snapshot& settings) {
                    m_vuSettings = settings;
                    SMeterSettingsDialog::applyTo(m_sMeter, m_vuSettings);
                    persistVuMeterSettings();
                });
        connect(m_sMeterSettings, &SMeterSettingsDialog::resetPeakRequested,
                m_sMeter, &SMeterWidget::resetPeak);
    }
    m_sMeterSettings->showAndActivate();
}

void AppletPanel::rebuildStackOrder()
{
    // Remove all items from layout without reparenting (avoids visibility issues)
    while (m_stack->count() > 0) {
        auto* item = m_stack->takeAt(0);
        delete item;  // deletes the layout item, NOT the widget
    }
    // Re-add in current order.  Skip containers the panel does not currently
    // own: floating ones live in their own window, and canvas ones are
    // children of a WorkspaceCanvas (RFC #4887 phase 3).  Adding either here
    // would steal it back out of its placement mid-rebuild.
    for (const auto& entry : m_appletOrder) {
        auto* cw = qobject_cast<ContainerWidget*>(entry.widget);
        if (cw && (cw->isFloating() || cw->isOnCanvas()))
            continue;
        m_stack->addWidget(entry.widget);
    }
    m_stack->addStretch(1);  // factor 1: absorb all surplus, pin tiles to sizeHint (#3461)
}

QList<AppletPanel::AppletCatalogEntry> AppletPanel::appletCatalog() const
{
    // THE category taxonomy — a starting point, deliberately one flat table
    // so re-homing an applet is a one-line edit.  Order here is category
    // FIRST-SEEN order and becomes the palette's menu order; applets within
    // a category keep panel order.
    static const QMap<QString, QString> kCategory = {
        {QStringLiteral("RX"),    QStringLiteral("Receive")},
        {QStringLiteral("WFM"),   QStringLiteral("Receive")},
        {QStringLiteral("BAND"),  QStringLiteral("Receive")},
        {QStringLiteral("MPAN"),  QStringLiteral("Receive")},
        {QStringLiteral("KSDR"),  QStringLiteral("Receive")},
        {QStringLiteral("DEMO"),  QStringLiteral("Receive")},
        {QStringLiteral("TX"),    QStringLiteral("Transmit")},
        {QStringLiteral("PHNE"),  QStringLiteral("Transmit")},
        {QStringLiteral("P/CW"),  QStringLiteral("Transmit")},
        {QStringLiteral("TUN"),   QStringLiteral("Transmit")},
        {QStringLiteral("AMP"),   QStringLiteral("Amplifiers")},
        {QStringLiteral("ACOM"),  QStringLiteral("Amplifiers")},
        {QStringLiteral("SPE"),   QStringLiteral("Amplifiers")},
        {QStringLiteral("KPA500"), QStringLiteral("Amplifiers")},
        {QStringLiteral("KAT500"), QStringLiteral("Transmit")},
        {QStringLiteral("KXPA100"), QStringLiteral("Transmit")},
        {QStringLiteral("VKAMP"), QStringLiteral("Amplifiers")},
        {QStringLiteral("PAMP"),  QStringLiteral("Amplifiers")},
        {QStringLiteral("KPA1500"), QStringLiteral("Amplifiers")},
        {QStringLiteral("RFKIT"), QStringLiteral("Amplifiers")},
        {QStringLiteral("EQ"),    QStringLiteral("Audio & DSP")},
        {QStringLiteral("TXDSP"), QStringLiteral("Audio & DSP")},
        {QStringLiteral("WAVE"),  QStringLiteral("Audio & DSP")},
        {QStringLiteral("PWR"),   QStringLiteral("Metering")},
        {QStringLiteral("MTR"),   QStringLiteral("Metering")},
        {QStringLiteral("LP100"), QStringLiteral("Metering")},
        {QStringLiteral("LP500"), QStringLiteral("Metering")},
        {QStringLiteral("HLTH"),  QStringLiteral("Antennas & Switching")},
        {QStringLiteral("AG"),    QStringLiteral("Antennas & Switching")},
        {QStringLiteral("SS"),    QStringLiteral("Antennas & Switching")},
        {QStringLiteral("GHE"),   QStringLiteral("Antennas & Switching")},
        {QStringLiteral("CAT"),   QStringLiteral("Integration")},
        {QStringLiteral("DAX"),   QStringLiteral("Integration")},
        {QStringLiteral("IQ"),    QStringLiteral("Integration")},
        {QStringLiteral("TCI"),   QStringLiteral("Integration")},
        {QStringLiteral("MQTT"),  QStringLiteral("Integration")},
        {QStringLiteral("RADE"),  QStringLiteral("Integration")},
        {QStringLiteral("CLOCK"), QStringLiteral("Station")},
        {QStringLiteral("SAT"),   QStringLiteral("Station")},
        {QStringLiteral("PROF"),  QStringLiteral("Station")},
    };

    QList<AppletCatalogEntry> out;
    out.reserve(m_appletOrder.size() + 1);
    // The VU/S-Meter container is created directly on the manager rather
    // than through makeEntry (it predates the m_appletOrder plumbing), so
    // the iteration below never sees it — the one applet that needs an
    // explicit row (8600 field report: "where is the VU meter?").
    if (m_sMeterContainer) {
        out.append({QStringLiteral("VU"), m_sMeterContainer->title(),
                    QStringLiteral("Metering")});
    }
    // Every applet, ALWAYS — the catalog is the recall universe (red-team
    // B1) and the palette's taxonomy, and FILTERING here was the 8600
    // amplifier regression: the catalog is snapshotted at construction,
    // before any radio connects, so hardware detected later (TGXL/PGXL
    // discovery is post-connect) stayed missing from the palette — and
    // from workspace recall — forever.  Availability is a LIVE question,
    // answered per menu-open through appletHardwareAvailable().
    for (const auto& entry : m_appletOrder) {
        AppletCatalogEntry e;
        e.id = entry.id;
        if (auto* c = qobject_cast<ContainerWidget*>(entry.widget)) {
            e.title = c->title();
        }
        if (e.title.isEmpty()) {
            e.title = entry.id;
        }
        e.category = kCategory.value(entry.id, QStringLiteral("Other"));
        out.append(e);
    }
    return out;
}

bool AppletPanel::appletHardwareAvailable(const QString& id) const
{
    // The bar's own record — BarButton::hardwareAvailable, driven by
    // markHardwareConditional()/updateHardwareAvailability() — read LIVE,
    // so the palette greys exactly what the bar currently hides (review
    // M3) and recovers the moment detection flips it.
    for (const auto& bb : m_barButtons) {
        if (bb.id == id) {
            return bb.hardwareAvailable;
        }
    }
    return true;   // no bar record: not hardware-conditional
}

QStringList AppletPanel::appletIds() const
{
    QStringList ids;
    ids.reserve(m_appletOrder.size());
    for (const auto& entry : m_appletOrder)
        ids.append(entry.id);
    return ids;
}

void AppletPanel::saveOrder()
{
    QStringList ids;
    for (const auto& entry : m_appletOrder)
        ids.append(entry.id);
    AppSettings::instance().setValue("AppletOrder", ids.join(","));
    AppSettings::instance().save();
}

void AppletPanel::setAppletVisible(const QString& id, bool visible)
{
    for (const auto& entry : m_appletOrder) {
        if (entry.id != id) continue;
        if (auto* c = qobject_cast<ContainerWidget*>(entry.widget)) {
            // A popped-out tile hides its window, not its content: the re-enable path
            // (the toggled handler) only shows window(), so hiding the container inside
            // the floating window would leave it empty for good (#4508).
            if (c->isFloating()) {
                if (auto* w = c->window())
                    w->setVisible(visible);
                // Keep the container itself shown: it is the window's content,
                // and the window is what visibility means for a floating tile.
                c->setContainerVisible(c->isPresentationManaged() ? visible : true);
                if (entry.btn) {
                    QSignalBlocker b(entry.btn);
                    entry.btn->setChecked(visible);
                }
                return;
            }
            c->setContainerVisible(visible);
        } else if (entry.widget) {
            entry.widget->setVisible(visible);
        }
        if (entry.btn) {
            QSignalBlocker b(entry.btn);
            entry.btn->setChecked(visible);
        }
        return;
    }

    // Fall through to the container manager — some applets
    // (CEQ, CMP, CHAIN since #1713 Phase 4b) live as sub-containers
    // inside a composite tile rather than as standalone AppletEntry
    // instances, so the legacy id lookup misses them.  Try case-
    // insensitively since MainWindow calls use upper-case while the
    // container IDs are lower-case.
    if (m_containerMgr) {
        if (auto* c = m_containerMgr->container(id.toLower())) {
            c->setContainerVisible(visible);
        }
    }
}

void AppletPanel::setPooDooActiveSide(PooDooSide side)
{
    if (!m_containerMgr) return;
    // Containers tagged as TX-only or RX-only.  CEQ has dedicated
    // tiles per side ("ceq" = TX, "ceq-rx" = RX), as do GATE / CMP /
    // TUBE / PUDU once Phases 7.2-7.5 ship (their RX siblings will
    // join this list as they're added).  DESS and REVERB are TX-only
    // — they hide entirely on RX and reappear on TX.
    static const QStringList kTxOnly{
        QStringLiteral("ceq"),
        QStringLiteral("cmp"),
        QStringLiteral("tube"),
        QStringLiteral("pudu"),
        QStringLiteral("reverb"),
        QStringLiteral("cfc"),
        QStringLiteral("multiband"),
    };
    static const QStringList kRxOnly{
        QStringLiteral("ceq-rx"),
        QStringLiteral("gate-rx"),
        QStringLiteral("cmp-rx"),
        QStringLiteral("tube-rx"),
        QStringLiteral("pudu-rx"),
        QStringLiteral("dsp-rx"),
    };
    const bool txActive = (side == PooDooSide::Tx);

    auto applyVisibility = [this](const QStringList& ids, bool visible) {
        for (const auto& id : ids) {
            if (auto* c = m_containerMgr->container(id)) {
                // Force the underlying QWidget visibility too — insertChildWidget
                // calls show() directly which can leave m_visible=true while the
                // user's saved tab says hide.  setContainerVisible() short-circuits
                // when m_visible already matches, so call QWidget::setVisible
                // unconditionally to reconcile.
                c->setContainerVisible(visible);
                c->setVisible(visible);
            }
        }
    };
    applyVisibility(kTxOnly, txActive && !m_txAudioPathBlocked);
    applyVisibility(kRxOnly, !txActive);

    // If the parent tx_dsp container is currently floating, the set of
    // visible children just changed — its sizeHint shrank or grew but
    // the floating window won't refit on its own.  Defer one event-loop
    // tick so child layouts (e.g. ClientChainWidget, which dynamically
    // setFixedHeight()s itself based on row count) finish recalculating
    // before we read sizeHint.
    if (auto* parent = m_containerMgr->container("tx_dsp")) {
        if (parent->isFloating()) {
            if (QWidget* win = parent->window()) {
                QTimer::singleShot(0, win, [win]() {
                    win->adjustSize();
                });
            }
        }
    }
}

void AppletPanel::setTxAudioPathBlocked(bool blocked)
{
    if (m_txAudioPathBlocked == blocked) return;
    m_txAudioPathBlocked = blocked;
    if (!m_clientChainApplet) return;
    setPooDooActiveSide(m_clientChainApplet->activeTab() == ClientChainApplet::ChainMode::Tx
        ? PooDooSide::Tx : PooDooSide::Rx);
}

void AppletPanel::setScrollBarOnLeft(bool onLeft)
{
    if (!m_scrollArea) return;
    // Flip the QScrollArea's layout direction — vertical scroll bar moves
    // to the opposite edge.  Force the inner content widget back to LTR
    // so the applets themselves don't mirror.
    m_scrollArea->setLayoutDirection(onLeft ? Qt::RightToLeft : Qt::LeftToRight);
    if (auto* content = m_scrollArea->widget())
        content->setLayoutDirection(Qt::LeftToRight);
}

void AppletPanel::resetOrder()
{
    // Reorder m_appletOrder to match kDefaultOrder
    QVector<AppletEntry> reordered;
    for (const auto& id : kDefaultOrder) {
        for (int i = 0; i < m_appletOrder.size(); ++i) {
            if (m_appletOrder[i].id == id) {
                reordered.append(m_appletOrder[i]);
                m_appletOrder.remove(i);
                break;
            }
        }
    }
    reordered.append(m_appletOrder);
    m_appletOrder = reordered;
    rebuildStackOrder();
    AppSettings::instance().remove("AppletOrder");
    AppSettings::instance().save();
}

int AppletPanel::dropIndexFromY(int localY) const
{
    int idx = 0;
    for (int i = 0; i < m_appletOrder.size(); ++i) {
        auto* w = m_appletOrder[i].widget;
        if (!w) continue;
        if (auto* cw = qobject_cast<ContainerWidget*>(w); cw && cw->isFloating()) continue;
        if (!w->isVisible()) continue;
        int mid = w->mapTo(m_scrollArea->widget(), QPoint(0, w->height() / 2)).y();
        if (localY > mid) idx = i + 1;
    }
    return idx;
}

// Conditional-presence setters for hardware-dependent tiles (tuner,
// amplifier, Antenna Genius).  MainWindow calls these when the
// corresponding device is discovered / lost; the tray button shows
// and the container becomes available.  Float state is restored
// automatically by the one-shot legacy migration in makeEntry.

// Mark a bar button as hardware-available / unavailable and propagate
// the change to the applet's checked state.  Show/hide of the button
// itself is left to applyBarLayout() so the combined (hardware-available
// ∧ ¬user-hidden) decision lives in one place.
void AppletPanel::updateHardwareAvailability(const QString& id,
                                             const QString& appletKey,
                                             bool hardwareVisible)
{
    for (auto& bb : m_barButtons) {
        if (bb.id != id) continue;
        if (!bb.btn) return;
        const bool wasAvailable = bb.hardwareAvailable;
        bb.hardwareAvailable = hardwareVisible;
        if (hardwareVisible) {
            // First-time hardware-detect for a button the user hasn't
            // placed yet → append to Active so the picker shows it and
            // the bar can render it.  If the user has explicitly hidden
            // it (m_hiddenButtons), respect that.
            if (!wasAvailable
                && !m_buttonOrder.contains(id)
                && !m_hiddenButtons.contains(id)) {
                m_buttonOrder.append(id);
                saveButtonLayout();
            }
            // Default to this applet's own default when Applet_<id> is unset, not "True":
            // the key is only written by toggle handlers, and the unblocked setChecked
            // below would otherwise open and persist every never-opened tile (#4508).
            const bool savedOn =
                AppSettings::instance()
                    .value(appletKey, bb.defaultOn ? "True" : "False")
                    .toString() == "True";
            if (savedOn && !bb.btn->isChecked()) bb.btn->setChecked(true);
        } else {
            // Preserve the saved checked state (so a later reconnect
            // restores the user's preference) — flip the live button
            // off without rewriting Applet_<id>.
            if (bb.btn->isChecked()) {
                QSignalBlocker block(bb.btn);
                bb.btn->setChecked(false);
            }
        }
        return;
    }
}

void AppletPanel::applyCapabilityVisibility(const QString& id,
                                            const QString& appletKey,
                                            bool available)
{
    // updateHardwareAvailability() unchecks the button with signals blocked (to
    // keep Applet_<id> for reconnect), so the container is never hidden; hide it
    // explicitly. That persists Applet_<id>=False via visibilityChanged, so
    // capture the stored value first and restore it.
    auto& s = AppSettings::instance();
    const bool hadKey = s.contains(appletKey);
    const QVariant saved = hadKey ? s.value(appletKey) : QVariant{};

    updateHardwareAvailability(id, appletKey, available);
    if (!available) {
        setAppletVisible(id, false);
        if (hadKey) {
            s.setValue(appletKey, saved);
        } else {
            // No stored preference before this call, so leave none behind: a
            // fabricated "False" would read as an explicit operator choice and
            // keep the applet closed after reconnecting to a radio that has it.
            s.remove(appletKey);
        }
        s.save();
    }
    applyBarLayout();
}

void AppletPanel::setWfmAvailable(bool available)
{
    setPresentationAvailable(QStringLiteral("WFM"), available);
}

void AppletPanel::setPureSignalAvailable(bool available)
{
    setPresentationAvailable(QStringLiteral("PS"), available);
}

void AppletPanel::setTxProcAvailable(bool available)
{
    setPresentationAvailable(QStringLiteral("TXP"), available);
}

void AppletPanel::setPresentationAvailable(const QString& id, bool available)
{
    // Availability suppresses presentation, never workspace membership or the
    // requested open state. Generic capability hiding emits visibilityChanged
    // and would incorrectly mark this temporarily unavailable tile as closed
    // in the active workspace. The container/window gate also survives recall.
    for (BarButton& button : m_barButtons) {
        if (button.id != id) {
            continue;
        }
        button.hardwareAvailable = available;
        if (available && !m_buttonOrder.contains(button.id)
            && !m_hiddenButtons.contains(button.id)) {
            m_buttonOrder.append(button.id);
            saveButtonLayout();
        }
        break;
    }
    if (ContainerWidget* container = m_containerMgr->container(id)) {
        container->setPresentationAvailable(available);
    }
    applyBarLayout();
}

void AppletPanel::setRadioFilterWidths(const QList<int>& widthsHz)
{
    if (m_rxApplet)
        m_rxApplet->setRadioFilterWidths(widthsHz);
}

void AppletPanel::setRadioFilterControl(const RxFilterControl& control)
{
    if (m_rxApplet) {
        m_rxApplet->setRadioFilterControl(control);
    }
}

void AppletPanel::setMicLevelMeterState(MicMeterSessionState session,
                                        bool available)
{
    if (m_phoneCwApplet)
        m_phoneCwApplet->setMicLevelMeterState(session, available);
}

void AppletPanel::setSelectableMicInputs(bool selectable, const QStringList& inputs)
{
    if (m_phoneCwApplet)
        m_phoneCwApplet->setSelectableMicInputs(selectable, inputs);
}

void AppletPanel::setProfilesVisible(bool visible)
{
    applyCapabilityVisibility(QStringLiteral("PROF"),
                              QStringLiteral("Applet_PROF"), visible);
}

void AppletPanel::setDaxStreamsVisible(bool visible, bool nativeReceive)
{
    // A native slice PCM export provides audio only; IQ and radio-side DAX
    // selectors retain their separate radio stream capability.
    applyCapabilityVisibility(QStringLiteral("DAX"),
                              QStringLiteral("Applet_DAX"), visible || nativeReceive);
    applyCapabilityVisibility(QStringLiteral("IQ"),
                              QStringLiteral("Applet_IQ"), visible);
    // The AetherClock applet is NOT a DAX tile — it stays visible on every
    // radio — but its DAX chooser and no-DAX banner are the same capability.
    // Forwarded directly rather than through applyCapabilityVisibility, which
    // persists an Applet_* preference and hides a whole tile.
    if (m_aetherClockApplet)
        m_aetherClockApplet->setDaxControlsVisible(visible);
    if (m_phoneCwApplet)
        m_phoneCwApplet->setDaxVisible(visible);
}

void AppletPanel::setHardwareEqVisible(bool visible)
{
    // Note this applet defaults OPEN (makeEntry's defaultOn=true), unlike PROF
    // and DAX. That makes the preference round-trip in
    // applyCapabilityVisibility() load-bearing rather than merely tidy: hiding
    // the container would otherwise persist Applet_EQ=False, and the operator
    // would reconnect a Flex to find the EQ closed for the first time ever.
    applyCapabilityVisibility(QStringLiteral("EQ"),
                              QStringLiteral("Applet_EQ"), visible);
}

void AppletPanel::setTunerVisible(bool visible)
{
    updateHardwareAvailability("TUN", "Applet_TUN", visible);
    applyBarLayout();
}

void AppletPanel::setAmpVisible(bool visible)
{
    updateHardwareAvailability("AMP", "Applet_AMP", visible);
    applyBarLayout();
}

void AppletPanel::setAcomVisible(bool visible)
{
    updateHardwareAvailability("ACOM", "Applet_ACOM", visible);
    applyBarLayout();
}

void AppletPanel::setSpeVisible(bool visible)
{
    updateHardwareAvailability("SPE", "Applet_SPE", visible);
    applyBarLayout();
}

void AppletPanel::setVkampVisible(bool visible)
{
    updateHardwareAvailability("VKAMP", "Applet_VKAMP", visible);
    applyBarLayout();
}

void AppletPanel::setPassiveAmpVisible(bool visible)
{
    updateHardwareAvailability("PAMP", "Applet_PAMP", visible);
    applyBarLayout();
}

void AppletPanel::setKat500Visible(bool visible)
{
    updateHardwareAvailability("KAT500", "Applet_KAT500", visible);
    applyBarLayout();
}

void AppletPanel::setKxpa100Visible(bool visible)
{
    updateHardwareAvailability("KXPA100", "Applet_KXPA100", visible);
    applyBarLayout();
}

void AppletPanel::setKpa500Visible(bool visible)
{
    updateHardwareAvailability("KPA500", "Applet_KPA500", visible);
    applyBarLayout();
}

void AppletPanel::setKpa1500Visible(bool visible)
{
    updateHardwareAvailability("KPA1500", "Applet_KPA1500", visible);
    applyBarLayout();
}

void AppletPanel::setRfkitVisible(bool visible)
{
    updateHardwareAvailability("RFKIT", "Applet_RFKIT", visible);
    applyBarLayout();
}

void AppletPanel::setLpMeterVisible(bool visible)
{
    updateHardwareAvailability("LP100", "Applet_LP100", visible);
    applyBarLayout();
}

void AppletPanel::setLp500Visible(bool visible)
{
    updateHardwareAvailability("LP500", "Applet_LP500", visible);
    applyBarLayout();
}

void AppletPanel::setAgVisible(bool visible)
{
    updateHardwareAvailability("AG", "Applet_AG", visible);
    applyBarLayout();
}

void AppletPanel::setShackSwitchVisible(bool visible)
{
    updateHardwareAvailability("SS", "Applet_SS", visible);
    applyBarLayout();
}

void AppletPanel::setDemoVisible(bool visible)
{
    // DEMO's "hardware" is the connected radio being the simulator — a
    // live connection edge exactly like the six detected-device setters
    // above.  Availability must ride this edge or the palette greys
    // Demo Noise forever (#4968 red-team B1): markHardwareConditional
    // set the bit false at construction and nothing else ever wrote it,
    // so on the one radio the applet exists for it was refused at the
    // door and a workspace switch could close it with no way back.
    updateHardwareAvailability("DEMO", "Applet_DEMO", visible);
    applyBarLayout();
    // The tile additionally auto-opens with the demo connection and
    // auto-closes when it drops (RFC #4288) — unchanged.
    setAppletVisible(QStringLiteral("DEMO"), visible);
}

bool AppletPanel::controlsLocked() const
{
    return ControlsLock::isLocked();
}

void AppletPanel::setControlsLocked(bool locked)
{
    ControlsLock::setLocked(locked);
    m_lockBtn->setText("LOCK");
    m_lockBtn->setChecked(locked);
}

void AppletPanel::setSlice(SliceModel* slice)
{
    m_rxApplet->setSlice(slice);
    if (m_wfmApplet) {
        m_wfmApplet->setSlice(slice);
    }
    if (m_bandApplet)
        m_bandApplet->setSlice(slice);
    if (m_aetherClockApplet)
        m_aetherClockApplet->setSlice(slice);

    // The mode connection used to be made here with no prior disconnect, and
    // MainWindow calls setSlice on every active-slice change — so returning to
    // a slice already visited stacked another handler and setMode fired N
    // times per mode change.  PhoneCwApplet::setSlice now owns both edges of
    // the binding and disconnects the outgoing slice first (#4879).
    m_phoneCwApplet->setSlice(slice);
}

void AppletPanel::setAntennaList(const QStringList& ants)
{
    m_rxApplet->setAntennaList(ants);
}

void AppletPanel::setMaxSlices(int maxSlices)
{
    m_rxApplet->setMaxSlices(maxSlices);
}

void AppletPanel::clearSliceButtons()
{
    m_rxApplet->clearSliceButtons();
}

void AppletPanel::updateSliceButtons(const QList<SliceModel*>& slices, int activeSliceId)
{
    m_rxApplet->updateSliceButtons(slices, activeSliceId);
}

void AppletPanel::setRxDspChainOrder(
    const QVector<AudioEngine::RxChainStage>& stages)
{
    if (!m_containerMgr) return;
    auto* parent = m_containerMgr->container("tx_dsp");
    if (!parent) return;

    auto idFor = [](AudioEngine::RxChainStage s) -> QString {
        switch (s) {
            case AudioEngine::RxChainStage::Eq:    return "ceq-rx";
            case AudioEngine::RxChainStage::Gate:  return "gate-rx";
            case AudioEngine::RxChainStage::Comp:  return "cmp-rx";
            case AudioEngine::RxChainStage::Tube:  return "tube-rx";
            case AudioEngine::RxChainStage::Pudu:  return "pudu-rx";
            case AudioEngine::RxChainStage::None:  return {};
        }
        return {};
    };

    for (auto s : stages) {
        const QString id = idFor(s);
        if (id.isEmpty()) continue;
        auto* child = m_containerMgr->container(id);
        if (!child) continue;
        parent->removeChildWidget(child);
        parent->insertChildWidget(-1, child);
    }
}

void AppletPanel::setTxDspChainOrder(
    const QVector<AudioEngine::TxChainStage>& stages)
{
    if (!m_containerMgr) return;
    auto* parent = m_containerMgr->container("tx_dsp");
    if (!parent) return;

    // Map enum → child-container id.  Stages not present in the chain
    // are ignored (they stay wherever they currently sit; their tiles
    // should have been hidden via stageEnabledChanged anyway).
    auto idFor = [](AudioEngine::TxChainStage s) -> QString {
        switch (s) {
            case AudioEngine::TxChainStage::Gate:   return {};  // retired
            case AudioEngine::TxChainStage::Eq:     return "ceq";
            case AudioEngine::TxChainStage::DeEss:  return {};  // retired
            case AudioEngine::TxChainStage::Comp:   return "cmp";
            case AudioEngine::TxChainStage::Tube:   return "tube";
            case AudioEngine::TxChainStage::Enh:    return "pudu";
            case AudioEngine::TxChainStage::Reverb: return "reverb";
            case AudioEngine::TxChainStage::Cfc:    return "cfc";
            case AudioEngine::TxChainStage::Multiband: return "multiband";
            case AudioEngine::TxChainStage::None:   return {};
        }
        return {};
    };

    // Pluck each ordered child out of its current position and re-
    // insert at the end.  Walking the list in chain order rebuilds the
    // parent body in the desired order without touching CHAIN itself —
    // CHAIN lives at index 0 and isn't in the ordered set, so it stays
    // put as the earlier siblings migrate to the end around it.
    for (auto s : stages) {
        const QString id = idFor(s);
        if (id.isEmpty()) continue;
        auto* child = m_containerMgr->container(id);
        if (!child) continue;
        parent->removeChildWidget(child);
        parent->insertChildWidget(-1, child);
    }
}

bool AppletPanel::eventFilter(QObject* obj, QEvent* ev)
{
    if (m_scrollArea && obj == m_scrollArea->verticalScrollBar()) {
        switch (ev->type()) {
        case QEvent::Enter:
        case QEvent::MouseButtonPress:
            if (m_scrollDimTimer) m_scrollDimTimer->stop();
            setScrollHandleActive(true);
            break;
        case QEvent::Leave:
        case QEvent::MouseButtonRelease:
            if (m_scrollDimTimer) m_scrollDimTimer->start();
            break;
        default:
            break;
        }
    }
    return QWidget::eventFilter(obj, ev);
}

void AppletPanel::setScrollHandleActive(bool active)
{
    if (!m_scrollArea) return;
    auto* sb = m_scrollArea->verticalScrollBar();
    if (!sb) return;
    if (sb->property("active").toBool() == active) return;
    sb->setProperty("active", active);
    sb->style()->unpolish(sb);
    sb->style()->polish(sb);
}

// ── Button-bar (active + drawer + hidden) ──────────────────────────────────

void AppletPanel::registerBarButton(const QString& id, const QString& label,
                                    const QString& tooltip, QPushButton* btn,
                                    bool defaultOn)
{
    if (!btn) return;
    btn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    btn->setFixedHeight(20);
    btn->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(btn, &QWidget::customContextMenuRequested, this,
            [this](const QPoint&) { openFavoritesPicker(); });
    m_barButtons.append(BarButton{id, label, tooltip, btn,
                                  /*hardwareAvailable=*/true, defaultOn});
}

QStringList AppletPanel::defaultButtonOrder() const
{
    // First kFavoriteCount entries are the bar favourites; the rest follow
    // canonical registration order. IDs are persistence keys and differ from some
    // labels (WAVE→"WAV", PHNE→"PHN", TXDSP→"VUDU"). TUN/AMP/AG are omitted:
    // updateHardwareAvailability() adds them when the hardware appears, and the
    // user's Hidden choice is respected after that.
    // BAND sits right after the visible five: first in the drawer (RFC #5234).
    QStringList out = {"VU", "PWR", "RX", "TX", "P/CW", "BAND"};
    const QStringList rest = {
        "LCK", "PHNE", "EQ", "WAVE", "TXDSP",
        "CAT", "DAX", "TCI", "IQ", "MTR", "PROF", "SS", "MQTT"
    };
    for (const auto& id : rest)
        if (!out.contains(id)) out.append(id);
    return out;
}

void AppletPanel::loadButtonLayout()
{
    m_buttonOrder.clear();
    m_hiddenButtons.clear();

    // New canonical key: ButtonBarLayout = {"order":[...], "hidden":[...]}.
    const QString rawLayout =
        AppSettings::instance().value("ButtonBarLayout").toString();
    if (!rawLayout.isEmpty()) {
        QJsonParseError err{};
        const QJsonDocument doc = QJsonDocument::fromJson(rawLayout.toUtf8(), &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            const QJsonObject obj = doc.object();
            for (const auto& v : obj.value("order").toArray())
                if (v.isString()) m_buttonOrder.append(v.toString());
            for (const auto& v : obj.value("hidden").toArray())
                if (v.isString()) m_hiddenButtons.insert(v.toString());
            return;
        }
    }

    // Migration: legacy ButtonBarFavorites (5-item array of canonical
    // favourite IDs) → ButtonBarLayout.  We adopt the saved favourites
    // as the head of the order list; applyBarLayout()'s sanitize pass
    // fills in the rest from defaultButtonOrder() and persists.
    const QString rawFavs =
        AppSettings::instance().value("ButtonBarFavorites").toString();
    if (!rawFavs.isEmpty()) {
        QJsonParseError err{};
        const QJsonDocument doc = QJsonDocument::fromJson(rawFavs.toUtf8(), &err);
        if (err.error == QJsonParseError::NoError && doc.isArray()) {
            for (const auto& v : doc.array())
                if (v.isString()) m_buttonOrder.append(v.toString());
        }
        AppSettings::instance().remove("ButtonBarFavorites");
        return;
    }

    // First launch — use defaults.
    m_buttonOrder = defaultButtonOrder();
}

void AppletPanel::saveButtonLayout()
{
    QJsonArray orderArr;
    for (const auto& id : m_buttonOrder) orderArr.append(id);
    // QSet has no guaranteed iteration order; the hidden list doesn't
    // need ordering since hidden buttons aren't displayed.
    QJsonArray hiddenArr;
    for (const auto& id : m_hiddenButtons) hiddenArr.append(id);
    QJsonObject obj;
    obj["order"] = orderArr;
    obj["hidden"] = hiddenArr;
    const QString json = QString::fromUtf8(
        QJsonDocument(obj).toJson(QJsonDocument::Compact));
    AppSettings::instance().setValue("ButtonBarLayout", json);
    AppSettings::instance().save();
}

void AppletPanel::markHardwareConditional(const QString& id)
{
    // Mark a bar button as hardware-conditional: it defaults to invisible
    // in the bar and won't be auto-appended to Active by applyBarLayout()'s
    // sanitize pass.  When MainWindow later confirms the hardware is
    // present, updateHardwareAvailability() flips hardwareAvailable=true
    // and adds the button to Active.
    for (auto& bb : m_barButtons) {
        if (bb.id != id) continue;
        bb.hardwareAvailable = false;
        if (bb.btn) bb.btn->hide();
        return;
    }
}

void AppletPanel::disableAppletForButton(const QString& id)
{
    for (const auto& bb : m_barButtons) {
        if (bb.id != id) continue;
        if (bb.btn && bb.btn->isChecked()) {
            // Triggers the existing toggled handler — sets
            // Applet_<id>=False and hides the container.  Works for
            // LCK/VU via their own handlers too.
            bb.btn->setChecked(false);
        }
        break;
    }
}

void AppletPanel::applyBarLayout()
{
    if (!m_favLayout || !m_drawerLayout || !m_drawerToggleBtn) return;

    // Batch all reparent + addWidget calls so Qt does a single layout
    // pass and style polish at the end.  Without this, ~19 individual
    // setParent() calls each trigger a cascading invalidation — visible
    // as a startup delay when MainWindow's hardware-presence setters
    // fire applyBarLayout() several times in a row.
    const bool favWasUpdating = m_favRow->updatesEnabled();
    const bool drawerWasUpdating = m_drawer->updatesEnabled();
    m_favRow->setUpdatesEnabled(false);
    m_drawer->setUpdatesEnabled(false);
    auto restoreUpdates = qScopeGuard([&] {
        m_favRow->setUpdatesEnabled(favWasUpdating);
        m_drawer->setUpdatesEnabled(drawerWasUpdating);
    });

    // Sanitize: drop unknown IDs from both lists, then append any
    // newly-registered buttons (e.g. a freshly added applet in a future
    // build) to the active list so they appear.
    {
        QSet<QString> registered;
        for (const auto& bb : m_barButtons) registered.insert(bb.id);

        QStringList validOrder;
        for (const auto& id : m_buttonOrder)
            if (registered.contains(id) && !validOrder.contains(id))
                validOrder.append(id);

        QSet<QString> validHidden;
        for (const auto& id : m_hiddenButtons)
            if (registered.contains(id)) validHidden.insert(id);

        // Buttons known to the build but missing from both lists →
        // default to Active (visible).  Skip hardware-conditional
        // buttons (TUN/AMP/AG/SS) until the corresponding device is
        // detected — updateHardwareAvailability() adds them on first
        // hardware-present transition.
        for (const auto& bb : m_barButtons) {
            if (validOrder.contains(bb.id) || validHidden.contains(bb.id)) continue;
            if (!bb.hardwareAvailable) continue;
            validOrder.append(bb.id);
        }

        if (validOrder != m_buttonOrder || validHidden != m_hiddenButtons) {
            m_buttonOrder = validOrder;
            m_hiddenButtons = validHidden;
            saveButtonLayout();
        }
    }

    auto detach = [](QLayout* layout, QWidget* widget) {
        if (!widget || !layout) return;
        layout->removeWidget(widget);
    };

    // Detach every registered bar button + the drawer toggle from
    // whichever container they're in.  They keep their parent (we
    // re-parent below) so signal connections survive.
    for (const auto& bb : m_barButtons) {
        if (auto* l = bb.btn->parentWidget() ? bb.btn->parentWidget()->layout() : nullptr)
            detach(l, bb.btn);
    }
    if (auto* l = m_drawerToggleBtn->parentWidget()
                      ? m_drawerToggleBtn->parentWidget()->layout()
                      : nullptr) {
        detach(l, m_drawerToggleBtn);
    }

    // Both the favorites strip and the drawer use the same column
    // count so cell widths match exactly across the two grids.
    constexpr int kCols = 6;

    auto findButton = [this](const QString& id) -> BarButton* {
        for (auto& bb : m_barButtons)
            if (bb.id == id) return &bb;
        return nullptr;
    };

    // Walk m_buttonOrder, placing each visible button first into the
    // favourites row (positions 0..kFavoriteCount-1) and then into the
    // drawer grid.  Hidden buttons and hardware-unavailable buttons get
    // parked + hidden — they consume no slot.
    int favSlot = 0;
    int drawerIdx = 0;
    for (const auto& id : m_buttonOrder) {
        BarButton* bb = findButton(id);
        if (!bb || !bb->btn) continue;

        const bool wantsVisible =
            bb->hardwareAvailable && !m_hiddenButtons.contains(bb->id);
        if (!wantsVisible) {
            bb->btn->setParent(m_drawer);
            bb->btn->hide();
            continue;
        }

        if (favSlot < kFavoriteCount) {
            bb->btn->setParent(m_favRow);
            m_favLayout->addWidget(bb->btn, 0, favSlot);
            bb->btn->setVisible(true);
            ++favSlot;
        } else {
            bb->btn->setParent(m_drawer);
            m_drawerLayout->addWidget(bb->btn, drawerIdx / kCols, drawerIdx % kCols);
            bb->btn->setVisible(true);
            ++drawerIdx;
        }
    }

    // User-hidden buttons (not in m_buttonOrder) — defensively park them.
    for (auto& bb : m_barButtons) {
        if (!m_hiddenButtons.contains(bb.id)) continue;
        bb.btn->setParent(m_drawer);
        bb.btn->hide();
    }

    // Equal-stretch on both grids so favourite cell width tracks drawer
    // cell width even when the favourites row isn't fully populated.
    for (int c = 0; c < kCols; ++c) {
        m_favLayout->setColumnStretch(c, 1);
        m_drawerLayout->setColumnStretch(c, 1);
    }

    // Drawer-toggle is always the last slot of the favorites row.
    m_drawerToggleBtn->setParent(m_favRow);
    m_favLayout->addWidget(m_drawerToggleBtn, 0, kCols - 1);
    m_drawerToggleBtn->show();
}

void AppletPanel::setDrawerOpen(bool open)
{
    if (!m_drawer || !m_drawerToggleBtn) return;
    m_drawer->setVisible(open);
    // Full-size triangle: ▼ closed, ▲ open
    m_drawerToggleBtn->setText(open
        ? QString::fromUtf8("\xe2\x96\xb2")
        : QString::fromUtf8("\xe2\x96\xbc"));
    AppSettings::instance().setValue(
        "ButtonBarDrawerOpen", open ? "True" : "False");
    AppSettings::instance().save();
}

void AppletPanel::openFavoritesPicker()
{
    // Lazy-construct + raise pattern per docs/style/dialog-patterns.md.
    // The dialog is non-modal, WA_DeleteOnClose'd, and frameless-aware
    // via its PersistentDialog base.  Subsequent right-clicks while the
    // picker is open just raise it.
    if (!m_favoritesPicker) {
        QList<FavoritesPickerDialog::Entry> entries;
        for (const auto& bb : m_barButtons)
            entries.append({bb.id, bb.label, bb.tooltip});

        const QStringList hiddenList(m_hiddenButtons.cbegin(),
                                     m_hiddenButtons.cend());

        auto* dlg = new FavoritesPickerDialog(
            entries, m_buttonOrder, hiddenList, kFavoriteCount, window());
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        connect(dlg, &FavoritesPickerDialog::layoutAccepted, this,
                [this](const QStringList& activeOrder,
                       const QStringList& hidden) {
                    const QSet<QString> newHidden(hidden.cbegin(),
                                                  hidden.cend());
                    // Newly-hidden buttons: disable their applets so a
                    // hidden tile doesn't keep occupying screen real
                    // estate after the user hides its toggle.
                    for (const auto& id : newHidden) {
                        if (m_hiddenButtons.contains(id)) continue;
                        disableAppletForButton(id);
                    }
                    m_buttonOrder = activeOrder;
                    m_hiddenButtons = newHidden;
                    saveButtonLayout();
                    applyBarLayout();
                });
        m_favoritesPicker = dlg;
    }
    m_favoritesPicker->show();
    m_favoritesPicker->raise();
    m_favoritesPicker->activateWindow();
}

} // namespace AetherSDR

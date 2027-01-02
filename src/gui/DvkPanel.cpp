#include "DvkPanel.h"
#include "core/VoiceKeyerSettings.h"
#include "models/VoiceKeyer.h"
#include <QAccessible>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QShortcut>
#include <QPainter>
#include <QFrame>
#include <QMargins>
#include <QScrollArea>
#include <QSplitter>
#include <QMenu>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QFileDialog>
#include <QDir>
#include <QRegularExpression>
#include <QHash>
#include <QPointer>
#include <QStyle>
#include "CanonScrollBarStyle.h"
#include "RoundedMenu.h"
#include "TileGlass.h"
#include "core/ThemeManager.h"
#include "core/TxKeyingMarker.h"

#include <algorithm>

namespace AetherSDR {

namespace {

// The panel on the AetherSDR style guide (RFC #6226), in the title bar's
// vocabulary (#6198): canon surfaces and secondary controls, the title bar's
// active-tab pair for the selected slot, and MOX amber for the one control
// that keys the radio. Widgets carry state as properties (dvkRole, selected,
// empty, live, mode, state, tone) so one tracked sheet styles the panel.
constexpr const char* kPanelStyle =
    "#dvkPanel { background: {{color.canon.raised}}; border-right: 1px solid {{color.canon.line}}; }"

    "QLabel#dvkTitle { color: {{color.canon.ink}}; font-size: 13px; font-weight: bold; background: transparent; }"
    "QPushButton#dvkSettings { background: transparent; color: {{color.canon.muted}};"
    " border: 1px solid transparent; border-radius: 4px; font-size: 16px; padding: 0px; }"
    "QPushButton#dvkSettings:hover { background: {{color.canon.nested}}; color: {{color.canon.aqua}}; }"
    "QPushButton#dvkSettings:focus { border-color: {{color.canon.aqua}}; }"
    "QLabel#dvkStatus { color: {{color.canon.muted}}; font-size: 11px; background: transparent; }"
    "QLabel#dvkStatus[tone=\"error\"] { color: {{color.accent.danger}}; }"
    "QLabel#dvkStatusDot { border-radius: 4px; background: {{color.titlebar.status.available}}; }"
    "QLabel#dvkStatusDot[state=\"live\"] { background: {{color.canon.cyan}}; }"
    "QLabel#dvkStatusDot[state=\"air\"] { background: {{color.tx.mox.border}}; }"
    "QFrame#dvkHeaderRule { background: {{color.canon.line}}; border: none; }"
    "QScrollArea#dvkSlotsScroll { background: transparent; border: none; }"
    "QWidget#dvkSlotsGrid { background: transparent; }"

    "QFrame[dvkRole=\"slot\"] { background: {{color.canon.nested}}; border: 1px solid {{color.canon.line}};"
    " border-radius: 8px; }"
    "QFrame[dvkRole=\"slot\"]:hover { border-color: {{color.canon.lineHi}}; }"
    "QFrame[dvkRole=\"slot\"][selected=\"true\"] { background: {{color.titlebar.tab.active.background}};"
    " border-color: {{color.titlebar.tab.active.border}}; }"

    "QPushButton[dvkRole=\"fkey\"] { background: {{color.canon.control}}; color: {{color.canon.cyan}};"
    " border: 1px solid {{color.canon.lineHi}}; border-radius: 4px; font-size: 11px; font-weight: bold;"
    " padding: 0px; }"
    "QPushButton[dvkRole=\"fkey\"]:hover { background: {{color.canon.nested}}; color: {{color.canon.aqua}}; }"
    // A recorded slot's F-key is cyan; disabled (the keyer unavailable, or no
    // radio connected) it must read as off, as the transport buttons do.
    "QPushButton[dvkRole=\"fkey\"]:disabled { background: transparent; color: {{color.canon.muted}};"
    " border-color: {{color.canon.line}}; }"
    "QPushButton[dvkRole=\"fkey\"]:focus { border-color: {{color.canon.aqua}}; }"
    "QPushButton[dvkRole=\"fkey\"][empty=\"true\"] { color: {{color.canon.muted}}; border-color: {{color.canon.line}}; }"
    "QPushButton[dvkRole=\"fkey\"][live=\"live\"] { background: {{color.titlebar.tab.active.background}};"
    " color: {{color.canon.aqua}}; border-color: {{color.canon.cyan}}; }"
    "QPushButton[dvkRole=\"fkey\"][live=\"air\"] { background: {{color.background.tx}};"
    " color: {{color.tx.mox.text}}; border-color: {{color.tx.mox.border}}; }"

    "QLabel[dvkRole=\"name\"] { color: {{color.canon.inkSoft}}; font-size: 12px; background: transparent; border: none; }"
    "QLabel[dvkRole=\"name\"][empty=\"true\"] { color: {{color.canon.muted}}; }"
    "QLabel[dvkRole=\"length\"] { color: {{color.canon.muted}}; font-size: 11px; background: transparent; border: none; }"

    "QProgressBar[dvkRole=\"progress\"] { background: {{color.canon.line}}; border: none; border-radius: 1px; }"
    "QProgressBar[dvkRole=\"progress\"]::chunk { background: {{color.canon.cyan}}; border-radius: 1px; }"
    "QProgressBar[dvkRole=\"progress\"][mode=\"air\"]::chunk { background: {{color.tx.mox.border}}; }"

    "QLineEdit[dvkRole=\"rename\"] { background: {{color.canon.control}}; color: {{color.canon.ink}};"
    " border: 1px solid {{color.canon.cyan}}; border-radius: 4px; padding: 0px 4px; font-size: 12px;"
    " selection-background-color: {{color.canon.cyan}}; selection-color: {{color.canon.onAccent}}; }"

    "QPushButton[dvkRole=\"transport\"] { background: {{color.canon.control}}; color: {{color.canon.cyan}};"
    " border: 1px solid {{color.canon.lineHi}}; border-radius: 4px; padding: 0px 6px;"
    " font-size: 11px; font-weight: bold; }"
    "QPushButton[dvkRole=\"transport\"]:hover { background: {{color.canon.nested}}; color: {{color.canon.aqua}}; }"
    "QPushButton[dvkRole=\"transport\"]:focus { border-color: {{color.canon.aqua}}; }"
    "QPushButton[dvkRole=\"transport\"]:checked { background: {{color.titlebar.tab.active.background}};"
    " color: {{color.canon.aqua}}; border-color: {{color.canon.cyan}}; }"
    "QPushButton#dvkPlay:checked { background: {{color.background.tx}}; color: {{color.tx.mox.text}};"
    " border-color: {{color.tx.mox.border}}; }"
    "QPushButton[dvkRole=\"transport\"]:disabled { background: transparent; color: {{color.canon.muted}};"
    " border-color: {{color.canon.line}}; }";

// Put after it on a theme with glass tiles.
constexpr const char* kGlassStyle =
    "#dvkPanel { background: {{color.tile.clear}}; }"
    "QFrame[dvkRole=\"slot\"] { background: {{color.tile.well}}; }"
    "QFrame[dvkRole=\"slot\"][selected=\"true\"] { background: {{color.tile.on}}; border-color: {{color.tile.onEdge}}; }"
    "QPushButton[dvkRole=\"fkey\"]:enabled, QPushButton[dvkRole=\"transport\"]:enabled {"
    " background: {{color.tile.key}}; color: {{color.tile.keyInk}}; border-color: {{color.tile.keyEdge}}; }"
    "QPushButton[dvkRole=\"fkey\"]:enabled:hover, QPushButton[dvkRole=\"transport\"]:enabled:hover {"
    " background: {{color.tile.keyHover}}; }"
    "QPushButton[dvkRole=\"fkey\"][empty=\"true\"]:enabled { color: {{color.tile.muted}}; }"
    "QPushButton[dvkRole=\"fkey\"]:enabled:focus, QPushButton[dvkRole=\"transport\"]:enabled:focus {"
    " border-color: {{color.canon.aqua}}; }"
    "QPushButton[dvkRole=\"fkey\"][live=\"live\"]:enabled, QPushButton[dvkRole=\"transport\"]:enabled:checked {"
    " background: {{color.tile.on}}; color: {{color.tile.onInk}}; border-color: {{color.tile.onEdge}}; }"
    // On the air stays MOX amber.
    "QPushButton[dvkRole=\"fkey\"][live=\"air\"]:enabled, QPushButton#dvkPlay:enabled:checked {"
    " background: {{color.background.tx}}; color: {{color.tx.mox.text}}; border-color: {{color.tx.mox.border}}; }";

// Property changes do not restyle a widget until it is re-polished.
void setStyleProperty(QWidget* widget, const char* name, const QVariant& value)
{
    if (widget->property(name) == value) {
        return;
    }
    widget->setProperty(name, value);
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
}

}  // namespace

DvkPanel::DvkPanel(VoiceKeyer* keyer, QWidget* parent)
    : QWidget(parent), m_model(keyer)
{
    theme::setContainer(this, QStringLiteral("applet/dvk"));
    setObjectName(QStringLiteral("dvkPanel"));
    setAttribute(Qt::WA_StyledBackground);
    setAccessibleName(QStringLiteral("Digital Voice Keyer"));
    auto* outerVbox = new QVBoxLayout(this);
    outerVbox->setContentsMargins(8, 8, 8, 8);
    outerVbox->setSpacing(6);

    // Header, laid out like a title-bar radio tab: name over a status line
    // led by a status dot. The dot is decoration; the words carry the state.
    // The settings button ends the title row, as on the Copy Assist panel.
    auto* titleRow = new QHBoxLayout;
    titleRow->setContentsMargins(0, 0, 0, 0);
    titleRow->setSpacing(6);
    m_titleLabel = new QLabel("Digital Voice Keyer");
    m_titleLabel->setObjectName(QStringLiteral("dvkTitle"));
    titleRow->addWidget(m_titleLabel, 1);
    // The keyer source (Automatic, Radio DVK or Local) is chosen here and
    // nowhere else. It stays enabled when the bound keyer is unavailable,
    // because that is when the operator needs it.
    m_settingsBtn = new QPushButton(QString::fromUtf8("\u2699"));
    m_settingsBtn->setObjectName(QStringLiteral("dvkSettings"));
    m_settingsBtn->setFixedSize(22, 22);
    // Return and Enter press it as well as Space. A QPushButton outside a
    // dialog answers Return only when auto-default, and an operator with Space
    // bound to PTT (the default) has no other key that presses it.
    m_settingsBtn->setAutoDefault(true);
    m_settingsBtn->setAccessibleName(QStringLiteral("Voice keyer settings"));
    m_settingsBtn->setAccessibleDescription(
        QStringLiteral("Choose the keyer: automatic, the radio's DVK, or recordings on this computer"));
    m_settingsBtn->setToolTip(QStringLiteral("Keyer source: Automatic, Radio DVK or Local"));
    connect(m_settingsBtn, &QPushButton::clicked, this, &DvkPanel::settingsRequested);
    titleRow->addWidget(m_settingsBtn, 0, Qt::AlignVCenter);
    outerVbox->addLayout(titleRow);

    auto* statusRow = new QHBoxLayout;
    statusRow->setContentsMargins(0, 0, 0, 0);
    statusRow->setSpacing(6);
    m_statusDot = new QLabel;
    m_statusDot->setObjectName(QStringLiteral("dvkStatusDot"));
    m_statusDot->setFixedSize(8, 8);
    statusRow->addWidget(m_statusDot, 0, Qt::AlignTop);
    m_statusLabel = new QLabel("Idle");
    m_statusLabel->setObjectName(QStringLiteral("dvkStatus"));
    // A QLabel with no accessible name announces every setText(). This one's
    // name carries the last announced state, so the 10 Hz elapsed-time text is
    // silent and each state change is one NameChanged (announceStatus).
    m_statusLabel->setAccessibleName(QStringLiteral("Idle"));
    m_statusLabel->setWordWrap(true);
    m_statusLabel->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    // Two lines are reserved so a wrapped refusal never shifts the slots.
    m_statusLabel->setFixedHeight(2 * m_statusLabel->fontMetrics().lineSpacing() + 2);
    statusRow->addWidget(m_statusLabel, 1);
    outerVbox->addLayout(statusRow);

    auto* headerRule = new QFrame;
    headerRule->setObjectName(QStringLiteral("dvkHeaderRule"));
    headerRule->setFixedHeight(1);
    outerVbox->addWidget(headerRule);

    // Grid of slots — each row gets equal stretch when the panel has room.
    // The scroll area below preserves each row's readable content height when
    // the panel is shorter than all 12 rows.
    auto* slotsWidget = new QWidget;
    slotsWidget->setObjectName(QStringLiteral("dvkSlotsGrid"));
    auto* grid = new QGridLayout(slotsWidget);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setSpacing(4);

    for (int i = 0; i < 12; ++i) {
        int id = i + 1;
        grid->setRowStretch(i, 1);

        // Inset container per row: VBox with content row + progress bar
        auto* rowFrame = new QFrame;
        rowFrame->setObjectName(QString("dvkSlot%1").arg(id));
        rowFrame->setProperty("dvkRole", QStringLiteral("slot"));
        rowFrame->setAttribute(Qt::WA_Hover);
        rowFrame->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        auto* rowVbox = new QVBoxLayout(rowFrame);
        rowVbox->setContentsMargins(6, 3, 8, 3);
        rowVbox->setSpacing(2);

        auto* rowLayout = new QHBoxLayout;
        rowLayout->setContentsMargins(0, 0, 0, 0);
        rowLayout->setSpacing(8);

        auto* fkeyBtn = new QPushButton(QString("F%1").arg(id));
        fkeyBtn->setObjectName(QString("dvkPlaySlot%1").arg(id));
        fkeyBtn->setProperty("dvkRole", QStringLiteral("fkey"));
        fkeyBtn->setProperty("empty", true);
        fkeyBtn->setFixedSize(34, 22);
        fkeyBtn->setToolTip(QString("Play recording %1 on-air (F%1)").arg(id));
        markTxKeying(fkeyBtn);   // plays the slot on air → keys TX
        // The keyboard path to the slot's menu: the Menu key or Shift+F10 on
        // the focused F-key opens what a right-click on the row does (#7152);
        // see eventFilter() for which platform delivers which key how.
        fkeyBtn->setProperty("dvkMenuSlot", id);
        fkeyBtn->installEventFilter(this);
        rowLayout->addWidget(fkeyBtn);

        auto* nameLabel = new QLabel(QString("Recording %1").arg(id));
        nameLabel->setObjectName(QString("dvkSlotName%1").arg(id));
        nameLabel->setProperty("dvkRole", QStringLiteral("name"));
        nameLabel->setProperty("empty", true);
        // Names shrink within their column so a long recording name cannot
        // push the F-key or duration outside the scroll area's viewport.
        nameLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        rowLayout->addWidget(nameLabel, 1);

        auto* durLabel = new QLabel("Empty");
        durLabel->setObjectName(QString("dvkSlotLength%1").arg(id));
        durLabel->setProperty("dvkRole", QStringLiteral("length"));
        durLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        durLabel->setFixedWidth(40);
        rowLayout->addWidget(durLabel);

        rowVbox->addLayout(rowLayout, 1);

        auto* progressBar = new QProgressBar;
        progressBar->setObjectName(QString("dvkSlotProgress%1").arg(id));
        progressBar->setAccessibleName(QString("Slot %1 progress").arg(id));
        progressBar->setProperty("dvkRole", QStringLiteral("progress"));
        progressBar->setFixedHeight(2);
        progressBar->setTextVisible(false);
        progressBar->setRange(0, 100);
        progressBar->setValue(0);
        // Hidden but laid out, so a row keeps its height when the bar appears.
        QSizePolicy keepSpace = progressBar->sizePolicy();
        keepSpace.setRetainSizeWhenHidden(true);
        progressBar->setSizePolicy(keepSpace);
        progressBar->hide();
        rowVbox->addWidget(progressBar);

        // Keep the F-key, labels and retained progress-bar space readable;
        // the containing scroll area handles a panel shorter than 12 rows.
        const QMargins rowMargins = rowVbox->contentsMargins();
        rowFrame->setMinimumHeight(fkeyBtn->height() + progressBar->height()
                                   + rowVbox->spacing() + rowMargins.top()
                                   + rowMargins.bottom());

        grid->addWidget(rowFrame, i, 0);

        m_rowFrames.append(rowFrame);
        m_fkeyBtns.append(fkeyBtn);
        m_nameLabels.append(nameLabel);
        m_durLabels.append(durLabel);
        m_progressBars.append(progressBar);
        updateSlotAccessibility(id, m_model->defaultSlotName(id), 0);

        // Right-click context menu on row
        rowFrame->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(rowFrame, &QFrame::customContextMenuRequested, this, [this, id](const QPoint& pos) {
            openSlotMenu(id, m_rowFrames[id - 1]->mapToGlobal(pos));
        });

        // Left-click row to select, double-click name label to rename
        rowFrame->installEventFilter(this);
        rowFrame->setProperty("slotId", id);
        nameLabel->installEventFilter(this);
        nameLabel->setProperty("slotId", id);

        // F-key button click → playback toggle (only if slot has a recording)
        connect(fkeyBtn, &QPushButton::clicked, this, [this, id]() {
            selectSlot(id);
            togglePlayback(id);
        });
    }

    auto* slotsScroll = new QScrollArea;
    slotsScroll->setObjectName(QStringLiteral("dvkSlotsScroll"));
    slotsScroll->viewport()->setAutoFillBackground(false);
    slotsScroll->setWidget(slotsWidget);
    slotsWidget->setAutoFillBackground(false);
    slotsScroll->setWidgetResizable(true);
    slotsScroll->setFrameShape(QFrame::NoFrame);
    slotsScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    outerVbox->addWidget(slotsScroll, 1);

    // Control buttons: REC | STOP | PLAY | PREV (matches SmartSDR layout)
    auto* btnRow = new QHBoxLayout;
    btnRow->setSpacing(4);

    // The glyph prefixes would be read aloud, so each button carries a plain name.
    m_recBtn = new QPushButton(QString::fromUtf8("\u25CF REC"));
    m_recBtn->setObjectName(QStringLiteral("dvkRecord"));
    m_recBtn->setAccessibleName(QStringLiteral("Record"));
    // Its accessible description names the bound keyer's own limit, so
    // refreshFromKeyer() writes it.
    m_recBtn->setCheckable(true);
    btnRow->addWidget(m_recBtn);

    m_stopBtn = new QPushButton(QString::fromUtf8("\u25A0 STOP"));
    m_stopBtn->setObjectName(QStringLiteral("dvkStop"));
    m_stopBtn->setAccessibleName(QStringLiteral("Stop"));
    m_stopBtn->setAccessibleDescription(
        QStringLiteral("Stops the recording, preview or playback in progress."));
    btnRow->addWidget(m_stopBtn);

    m_playBtn = new QPushButton(QString::fromUtf8("\u25B6 PLAY"));
    m_playBtn->setObjectName(QStringLiteral("dvkPlay"));
    m_playBtn->setAccessibleName(QStringLiteral("Play on air"));
    m_playBtn->setAccessibleDescription(
        QStringLiteral("Transmits the selected slot on the transmit slice."));
    m_playBtn->setCheckable(true);
    markTxKeying(m_playBtn);   // plays the selected slot on air → keys TX
    btnRow->addWidget(m_playBtn);

    m_prevBtn = new QPushButton(QString::fromUtf8("\u25C0 PREV"));
    m_prevBtn->setObjectName(QStringLiteral("dvkPreview"));
    m_prevBtn->setAccessibleName(QStringLiteral("Preview"));
    m_prevBtn->setAccessibleDescription(
        QStringLiteral("Plays the selected slot to your speakers without transmitting."));
    m_prevBtn->setCheckable(true);
    btnRow->addWidget(m_prevBtn);

    for (QPushButton* button : {m_recBtn, m_stopBtn, m_playBtn, m_prevBtn}) {
        button->setProperty("dvkRole", QStringLiteral("transport"));
        button->setFixedHeight(24);
        button->setMinimumWidth(0);
    }

    outerVbox->addLayout(btnRow);

    const auto applySheet = [this] {
        ThemeManager::instance().applyStyleSheet(this, tileglass::active(this)
            ? styleTemplate() + QLatin1String(kGlassStyle) + canonScrollBarRules() : styleTemplate());
    };
    applySheet();
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, applySheet);

    // Wire buttons
    // A button that cannot start re-syncs to the current status, so it never
    // latches "checked" for an operation that was not sent.
    connect(m_recBtn, &QPushButton::clicked, this, [this](bool checked) {
        if (m_selectedSlot < 1) return;
        if (!checked) {
            m_model->recStop(activeOrSelected());
        } else if (canStart()) {
            m_model->recStart(m_selectedSlot);
        } else {
            onStatusChanged(static_cast<int>(m_model->status()), m_model->activeId());
        }
    });

    connect(m_stopBtn, &QPushButton::clicked, this, &DvkPanel::stopActiveOperation);

    connect(m_playBtn, &QPushButton::clicked, this, [this](bool checked) {
        if (m_selectedSlot < 1) return;
        if (!checked) {
            m_model->playbackStop(activeOrSelected());
        } else if (canStart() && durationForSlot(m_selectedSlot) > 0) {
            m_model->playbackStart(m_selectedSlot);
        } else {
            onStatusChanged(static_cast<int>(m_model->status()), m_model->activeId());
        }
    });

    connect(m_prevBtn, &QPushButton::clicked, this, [this](bool checked) {
        if (m_selectedSlot < 1) return;
        if (!checked) {
            m_model->previewStop(activeOrSelected());
        } else if (canStart() && durationForSlot(m_selectedSlot) > 0) {
            m_model->previewStart(m_selectedSlot);
        } else {
            onStatusChanged(static_cast<int>(m_model->status()), m_model->activeId());
        }
    });

    connectKeyer();

    // F1-F12 hotkeys (only play if slot has a recording).  Registered as
    // Qt::ApplicationShortcut on window() and created disabled — MainWindow
    // flips enable state based on the active slice's mode (mutually
    // exclusive with CwxPanel's F1-F12 set) so the keys fire regardless of
    // panel visibility while Qt still sees at most one enabled shortcut
    // per key and never emits activatedAmbiguously. (#2464, #2582)
    for (int i = 0; i < 12; ++i) {
        auto* sc = new QShortcut(QKeySequence(Qt::Key_F1 + i), window());
        sc->setContext(Qt::ApplicationShortcut);
        sc->setEnabled(false);
        m_shortcuts.append(sc);
        connect(sc, &QShortcut::activated, this, [this, i]() {
            int id = i + 1;
            selectSlot(id);
            togglePlayback(id);
        });
    }

    // Escape: cancel rename if active, otherwise stop DVK operation.
    m_escShortcut = new QShortcut(QKeySequence(Qt::Key_Escape), window());
    m_escShortcut->setContext(Qt::ApplicationShortcut);
    m_escShortcut->setEnabled(false);
    connect(m_escShortcut, &QShortcut::activated, this, [this]() {
        if (m_sendingRecording) {
            emit stopSendingRequested();
            return;
        }
        if (m_renameEdit) {
            cancelRename();
            return;
        }
        stopActiveOperation();
    });

    // Elapsed timer for recording/playback/preview progress
    m_elapsedTimer = new QTimer(this);
    m_elapsedTimer->setInterval(100);
    connect(m_elapsedTimer, &QTimer::timeout, this, &DvkPanel::onElapsedTick);

    m_selectedSlot = 1;
    selectSlot(1);

    // Last: this reaches onStatusChanged(), which drives m_elapsedTimer, so it
    // must run after that timer exists. It is what puts the keyer's source in
    // the title and its recordings in the rows on a freshly built panel.
    refreshFromKeyer();
}

QString DvkPanel::keyerChangedNotice()
{
    return QStringLiteral("The voice keyer changed while the file dialog was open, so nothing "
                          "was transferred — try again.");
}

QString DvkPanel::recordDescription(int maxRecordingMs)
{
    return QStringLiteral("Records your transmit audio into the selected slot, up to %1 "
                          "seconds. Does not transmit.").arg(maxRecordingMs / 1000);
}

QString DvkPanel::verbLabel(const QString& verb)
{
    static const QHash<QString, QString> kLabels{
        {QStringLiteral("rec_start"), QStringLiteral("Record")},
        {QStringLiteral("rec_stop"), QStringLiteral("Stop recording")},
        {QStringLiteral("preview_start"), QStringLiteral("Preview")},
        {QStringLiteral("preview_stop"), QStringLiteral("Stop preview")},
        {QStringLiteral("playback_start"), QStringLiteral("Play")},
        {QStringLiteral("playback_stop"), QStringLiteral("Stop playback")},
        {QStringLiteral("set_name"), QStringLiteral("Rename")},
        {QStringLiteral("clear"), QStringLiteral("Clear")},
    };
    return kLabels.value(verb, verb);
}

QString DvkPanel::styleTemplate()
{
    return QString::fromLatin1(kPanelStyle);
}

void DvkPanel::updateSlotAccessibility(int id, const QString& name, int durationMs)
{
    const int idx = id - 1;
    const QString length = durationMs > 0 ? formatDuration(durationMs) : QStringLiteral("empty");
    // setAccessibleName() emits NameChanged itself, so names are set only when
    // they change: a rename is one event, and a reload of unchanged slots none.
    const auto setName = [](QWidget* widget, const QString& name) {
        if (widget->accessibleName() != name) {
            widget->setAccessibleName(name);
        }
    };
    setName(m_rowFrames[idx], QString("Slot %1: %2, %3").arg(id).arg(name, length));

    auto* play = m_fkeyBtns[idx];
    setName(play, QString("Play slot %1: %2").arg(id).arg(name));
    play->setAccessibleDescription(durationMs > 0
        ? QString("%1 recording. Transmits on the transmit slice (F%2).").arg(length).arg(id)
        : QStringLiteral("Empty slot, nothing to play."));
}

void DvkPanel::setVoxHeldOff(bool held)
{
    m_voxHeldOff = held;
}

void DvkPanel::setPendingSourceNotice(const QString& text)
{
    if (m_pendingSourceNotice == text)
        return;
    m_pendingSourceNotice = text;
    // Idle shows it on its own; an operation in flight carries it as a suffix
    // from the next tick, which is 100 ms away at most.
    if (!text.isEmpty() && m_model && m_model->status() == VoiceKeyer::Idle)
        announceStatus(text);
}

QString DvkPanel::statusSuffix() const
{
    QString suffix;
    if (m_voxHeldOff)
        suffix += QStringLiteral(" · VOX held off");
    if (!m_pendingSourceNotice.isEmpty())
        suffix += QStringLiteral(" · ") + m_pendingSourceNotice;
    return suffix;
}

void DvkPanel::showNotice(const QString& text, bool error)
{
    announceStatus(text, error);
}

void DvkPanel::announceStatus(const QString& text, bool error)
{
    setStyleProperty(m_statusLabel, "tone", error ? QStringLiteral("error") : QString());
    if (m_statusLabel->text() == text) {
        return;
    }
    m_statusLabel->setText(text);
    m_statusLabel->setAccessibleName(text);  // emits the one NameChanged
}

void DvkPanel::togglePlayback(int id)
{
    if (m_model->status() == VoiceKeyer::Playback && m_model->activeId() == id) {
        m_model->playbackStop(id);
    } else if (slotStartable(id)) {
        // An empty slot can leave the radio keyed, so only a recorded one plays.
        m_model->playbackStart(id);
    }
}

void DvkPanel::stopActiveOperation()
{
    // Before the radio has echoed a start (or before any status at all), stop
    // what we asked for: STOP must never be weaker than the start it follows.
    const int stopId = activeOrSelected();
    VoiceKeyer::Status active = m_model->status();
    if (active != VoiceKeyer::Recording && active != VoiceKeyer::Playback
        && active != VoiceKeyer::Preview) {
        active = m_model->pendingOperation();
    }
    switch (active) {
    case VoiceKeyer::Recording: m_model->recStop(stopId); break;
    case VoiceKeyer::Playback:  m_model->playbackStop(stopId); break;
    case VoiceKeyer::Preview:   m_model->previewStop(stopId); break;
    default: break;
    }
}

void DvkPanel::setShortcutsEnabled(bool enabled, bool stopKeysAllowed)
{
    m_shortcutsWanted = enabled;
    m_stopKeysAllowed = stopKeysAllowed;
    refreshTransport();
}

void DvkPanel::setSendingRecording(bool sending)
{
    m_sendingRecording = sending;
    refreshTransport();
}

bool DvkPanel::slotsEditable() const
{
    return m_unavailableReason.isEmpty() || m_slotsEditableWhileUnavailable;
}

bool DvkPanel::operationInFlight() const
{
    const auto isOperation = [](VoiceKeyer::Status s) {
        return s == VoiceKeyer::Recording || s == VoiceKeyer::Playback
            || s == VoiceKeyer::Preview;
    };
    return isOperation(m_model->status()) || isOperation(m_model->pendingOperation());
}

void DvkPanel::selectSlot(int id)
{
    m_selectedSlot = id;
    for (int i = 0; i < m_rowFrames.size(); ++i) {
        setStyleProperty(m_rowFrames[i], "selected", i + 1 == id);
    }
    refreshTransport();
}

void DvkPanel::refreshTransport()
{
    // Only what can act now is enabled: a start control while idle (PLAY and
    // PREV need audio in the selected slot), the running one to stop itself,
    // and STOP while something runs.
    // An unavailable keyer starts nothing, but STOP and the running control
    // still end an operation already in flight.
    const VoiceKeyer::Status s = m_model->status();
    const bool idle = m_model->canStartOperation();
    const bool startable = canStart() && m_unavailableReason.isEmpty();
    const bool canPreview = canStart() && slotsEditable();   // the speakers need no radio
    const bool hasAudio = durationForSlot(m_selectedSlot) > 0;
    m_recBtn->setEnabled(startable || s == VoiceKeyer::Recording);
    m_playBtn->setEnabled((startable && hasAudio) || s == VoiceKeyer::Playback);
    m_prevBtn->setEnabled((canPreview && hasAudio) || s == VoiceKeyer::Preview);
    m_stopBtn->setEnabled(!idle);

    // The F-key of a playing slot stops it, so it stays live with the keyer
    // unavailable, like the running transport control; the others start
    // playback and go dark. Their shortcuts follow, and Escape stays armed
    // while anything runs: a license report or refusal mid-message must not
    // take the keyboard's way to stop it (Principle VI). In-flight arming
    // needs the TX slice in a voice mode, where the CWX shortcuts are off.
    const bool available = m_unavailableReason.isEmpty();
    const bool stopKeys = m_stopKeysAllowed && operationInFlight();
    for (int i = 0; i < m_fkeyBtns.size(); ++i) {
        const bool stopsPlayback = s == VoiceKeyer::Playback && m_model->activeId() == i + 1;
        m_fkeyBtns[i]->setEnabled((available && !m_sendingRecording) || stopsPlayback);
        if (i < m_shortcuts.size()) {
            m_shortcuts[i]->setEnabled(m_shortcutsWanted || (stopKeys && stopsPlayback));
        }
    }
    if (m_escShortcut) {
        m_escShortcut->setEnabled(m_shortcutsWanted || stopKeys || m_sendingRecording);
    }
}

int DvkPanel::selectedSlot() const
{
    return m_selectedSlot;
}

void DvkPanel::onStatusChanged(int status, int id)
{
    auto s = static_cast<VoiceKeyer::Status>(status);

    m_recBtn->blockSignals(true);
    m_playBtn->blockSignals(true);
    m_prevBtn->blockSignals(true);

    m_recBtn->setChecked(s == VoiceKeyer::Recording);
    m_playBtn->setChecked(s == VoiceKeyer::Playback);
    m_prevBtn->setChecked(s == VoiceKeyer::Preview);

    m_recBtn->blockSignals(false);
    m_playBtn->blockSignals(false);
    m_prevBtn->blockSignals(false);

    bool isActive = (s == VoiceKeyer::Recording || s == VoiceKeyer::Playback || s == VoiceKeyer::Preview);
    // On air is MOX amber; recording and preview are live but not keyed.
    const QString live = !isActive ? QString()
                       : (s == VoiceKeyer::Playback ? QStringLiteral("air") : QStringLiteral("live"));

    for (int i = 0; i < m_fkeyBtns.size(); ++i) {
        setStyleProperty(m_fkeyBtns[i], "live", i + 1 == id ? live : QString());
    }
    setStyleProperty(m_statusDot, "state", live);
    refreshTransport();

    if (isActive) {
        // Start or restart elapsed timer
        if (m_timerSlotId != id || m_timerStatus != status) {
            m_elapsedMs = 0;
            m_timerSlotId = id;
            m_timerStatus = status;

            // Hide any previous progress bar
            for (auto* bar : m_progressBars) bar->hide();

            // Show and configure progress bar on active slot
            if (id >= 1 && id <= 12) {
                auto* bar = m_progressBars[id - 1];
                int totalMs = durationForSlot(id);

                setStyleProperty(bar, "mode", live);

                if (s == VoiceKeyer::Recording) {
                    // The radio stops recording on its own at the limit.
                    bar->setRange(0, m_model->maxRecordingMs());
                    bar->setValue(0);
                    bar->show();
                } else if (totalMs > 0) {
                    bar->setRange(0, totalMs);
                    bar->setValue(0);
                    bar->show();
                } else {
                    bar->setRange(0, 0);
                    bar->show();
                }
            }

            if (!m_elapsedTimer->isActive())
                m_elapsedTimer->start();

            // Announce the new operation once; the 100 ms tick that follows
            // only rewrites the visible elapsed time.
            setStyleProperty(m_statusLabel, "tone", QString());
            onElapsedTick();
            m_statusLabel->setAccessibleName(m_statusLabel->text());
        } else {
            onElapsedTick();
        }
    } else {
        // Stop timer and hide progress bars
        m_elapsedTimer->stop();
        m_timerSlotId = -1;
        m_timerStatus = 0;
        m_elapsedMs = 0;
        for (auto* bar : m_progressBars) bar->hide();

        if (!m_unavailableReason.isEmpty()) {
            announceStatus(m_unavailableReason);
            return;
        }
        switch (s) {
        case VoiceKeyer::Disabled: announceStatus("Disabled · not licensed (SmartSDR+)"); break;
        default:                 announceStatus("Idle"); break;
        }
    }
}

void DvkPanel::onRecordingChanged(int id)
{
    if (id < 1 || id > 12) return;
    int idx = id - 1;
    // A slot the model no longer holds (deleted, or the connection reset)
    // shows as the radio's default empty slot, not its last known contents.
    QString name = m_model->defaultSlotName(id);
    int durationMs = 0;
    for (const auto& r : m_model->recordings()) {
        if (r.id == id) {
            name = r.name;
            durationMs = r.durationMs;
            break;
        }
    }
    m_nameLabels[idx]->setText(name);
    m_durLabels[idx]->setText(durationMs > 0 ? formatDuration(durationMs) : "Empty");
    updateSlotAccessibility(id, name, durationMs);
    setStyleProperty(m_nameLabels[idx], "empty", durationMs <= 0);
    setStyleProperty(m_fkeyBtns[idx], "empty", durationMs <= 0);
    if (id == m_selectedSlot) {
        refreshTransport();
    }
}

void DvkPanel::onElapsedTick()
{
    m_elapsedMs += 100;

    auto s = static_cast<VoiceKeyer::Status>(m_timerStatus);
    QString elapsed = formatDuration(m_elapsedMs);
    int totalMs = durationForSlot(m_timerSlotId);

    switch (s) {
    case VoiceKeyer::Recording:
        m_statusLabel->setText(QString("Recording · slot %1 · %2 of %3%4")
            .arg(m_timerSlotId).arg(elapsed, formatDuration(m_model->maxRecordingMs()),
                 statusSuffix()));
        break;
    case VoiceKeyer::Playback:
    case VoiceKeyer::Preview: {
        const QString label = (s == VoiceKeyer::Playback) ? "On air" : "Previewing";
        const QString of = totalMs > 0 ? QString(" of %1").arg(formatDuration(totalMs)) : QString();
        m_statusLabel->setText(QString("%1 · slot %2 · %3%4%5")
            .arg(label).arg(m_timerSlotId).arg(elapsed, of, statusSuffix()));
        break;
    }
    default: break;
    }

    // Update progress bar
    if (m_timerSlotId >= 1 && m_timerSlotId <= 12) {
        if (s == VoiceKeyer::Recording) {
            m_progressBars[m_timerSlotId - 1]->setValue(
                qMin(m_elapsedMs, m_model->maxRecordingMs()));
        } else if (totalMs > 0) {
            m_progressBars[m_timerSlotId - 1]->setValue(qMin(m_elapsedMs, totalMs));
        }
    }
}

int DvkPanel::durationForSlot(int id) const
{
    for (const auto& r : m_model->recordings())
        if (r.id == id) return r.durationMs;
    return 0;
}

QString DvkPanel::formatDuration(int ms)
{
    int secs = ms / 1000;
    int frac = (ms % 1000) / 100;
    return QString("%1.%2s").arg(secs).arg(frac);
}

// ── Event filter (double-click name label → rename) ────────────────────────

bool DvkPanel::eventFilter(QObject* obj, QEvent* event)
{
    // Menu key or Shift+F10 on a slot's F-key: that slot's menu, under the key.
    // Only where the key arrives as a key press: Shift+F10 on Linux and macOS,
    // the Menu key on Windows and macOS. Where the platform turns the key into a
    // keyboard context-menu event instead (the Menu key on Linux, Shift+F10 on
    // Windows), Qt sends that to the focused F-key, which ignores it, so it
    // reaches the row's custom context menu and the same slot menu.
    if (event->type() == QEvent::KeyPress) {
        const int menuSlot = obj->property("dvkMenuSlot").toInt();
        auto* key = static_cast<QKeyEvent*>(event);
        const bool menuKey = key->key() == Qt::Key_Menu
                             || (key->key() == Qt::Key_F10
                                 && key->modifiers().testFlag(Qt::ShiftModifier));
        if (menuSlot >= 1 && menuSlot <= 12 && menuKey) {
            auto* fkey = m_fkeyBtns[menuSlot - 1];
            openSlotMenu(menuSlot, fkey->mapToGlobal(QPoint(0, fkey->height())));
            return true;
        }
    }

    int id = obj->property("slotId").toInt();
    if (id < 1 || id > 12)
        return QWidget::eventFilter(obj, event);

    if (event->type() == QEvent::MouseButtonPress) {
        auto* me = static_cast<QMouseEvent*>(event);
        if (me->button() == Qt::LeftButton) {
            selectSlot(id);
            return false;  // don't consume — let double-click still work
        }
    }

    if (event->type() == QEvent::MouseButtonDblClick) {
        // Only name labels trigger rename (not the row frame itself)
        if (qobject_cast<QLabel*>(obj) && slotsEditable()) {
            selectSlot(id);
            startRename(id);
            return true;
        }
    }

    return QWidget::eventFilter(obj, event);
}

// ── Context menu ───────────────────────────────────────────────────────────

int DvkPanel::activeOrSelected() const
{
    const int active = m_model->activeId();
    return active >= 1 ? active : m_selectedSlot;
}

void DvkPanel::connectKeyer()
{
    connect(m_model, &VoiceKeyer::statusChanged, this, &DvkPanel::onStatusChanged);
    connect(m_model, &VoiceKeyer::recordingChanged, this, &DvkPanel::onRecordingChanged);
    connect(m_model, &VoiceKeyer::recordingsLoaded, this, &DvkPanel::refreshFromKeyer);
    connect(m_model, &VoiceKeyer::admissionChanged, this, &DvkPanel::refreshTransport);

    // Surface refusals instead of silently toggling buttons.  Without this the
    // REC button latched "checked" on a rejected rec_start. (#3377)
    connect(m_model, &VoiceKeyer::commandFailed, this,
            [this](const QString& verb, int id, uint /*code*/, const QString& message) {
        // Re-drive the buttons from the current (unchanged) status so the
        // failed momentary press is visually released.  This must run *first*:
        // onStatusChanged() rewrites m_statusLabel ("Idle"), so set the
        // failure text afterwards or it gets clobbered before the event loop
        // returns and the user never sees the rejection. (#3377)
        onStatusChanged(static_cast<int>(m_model->status()), m_model->activeId());
        announceStatus(QString("%1 failed (slot %2): %3")
                           .arg(verbLabel(verb)).arg(id).arg(message), true);
    });

    // Import/export progress. The transfer itself is the keyer's business —
    // for the radio DVK it is DvkWavTransfer, wired to these signals by
    // MainWindow — so the panel never names it.
    connect(m_model, &VoiceKeyer::transferStatusChanged, this, [this](const QString& text) {
        setStyleProperty(m_statusLabel, "tone", QString());
        m_statusLabel->setText(text);
    });
    connect(m_model, &VoiceKeyer::transferFinished,
            this, [this](bool success, const QString& msg) {
        announceStatus(success ? msg : QString("Transfer failed: %1").arg(msg), !success);
    });
}

void DvkPanel::setKeyer(VoiceKeyer* keyer)
{
    if (!keyer || keyer == m_model) {
        return;
    }
    // An inline rename belongs to the keyer it was started on; committed after
    // the swap it would name the other keyer's slot — a local edit landing on
    // the radio's shared one. End it here, before the swap.
    cancelRename();
    // Drop every connection from the outgoing keyer first: left in place, its
    // status would keep driving this panel after the swap.
    disconnect(m_model, nullptr, this, nullptr);
    m_model = keyer;
    connectKeyer();
    refreshFromKeyer();
}

void DvkPanel::setSourceQualifier(const QString& text)
{
    if (text == m_sourceQualifier) {
        return;
    }
    m_sourceQualifier = text;
    refreshFromKeyer();
}

void DvkPanel::setUnavailableReason(const QString& reason, bool slotsEditable)
{
    slotsEditable = slotsEditable && !reason.isEmpty();
    if (reason == m_unavailableReason && slotsEditable == m_slotsEditableWhileUnavailable) {
        return;
    }
    m_unavailableReason = reason;
    m_slotsEditableWhileUnavailable = slotsEditable;
    if (!this->slotsEditable()) {
        cancelRename();
    }
    // Mid-operation only the controls change: re-running onStatusChanged()
    // would tick the elapsed time on by 100 ms. The reason shows on the status
    // line once the operation ends.
    if (operationInFlight()) {
        refreshTransport();
        return;
    }
    onStatusChanged(static_cast<int>(m_model->status()), m_model->activeId());
}

QPoint DvkPanel::settingsMenuAnchor() const
{
    return m_settingsBtn->mapToGlobal(QPoint(0, m_settingsBtn->height()));
}

void DvkPanel::restorePaneWidth(QSplitter* splitter, QWidget* centre)
{
    QList<int> sizes = splitter->sizes();
    int available = 0;
    for (int i = 0; i < sizes.size(); ++i) {
        const QWidget* pane = splitter->widget(i);
        if (pane == this || pane == centre || pane->isHidden()) {
            available += sizes[i];
            sizes[i] = 0;
        }
    }
    const int own = splitter->indexOf(this);
    const int centreIndex = splitter->indexOf(centre);
    if (own < 0 || centreIndex < 0) {
        return;
    }
    sizes[own] = std::min(VoiceKeyerSettings::panelWidth(), available);
    sizes[centreIndex] = available - sizes[own];
    splitter->setSizes(sizes);
}

void DvkPanel::savePaneWidth()
{
    if (isVisible() && width() != VoiceKeyerSettings::panelWidth()) {
        VoiceKeyerSettings::setPanelWidth(width());
    }
}

void DvkPanel::refreshFromKeyer()
{
    m_titleLabel->setText(QStringLiteral("Digital Voice Keyer (%1)")
                              .arg(m_sourceQualifier.isEmpty()
                                       ? m_model->sourceLabel()
                                       : m_model->sourceLabel() + QStringLiteral(" · ")
                                             + m_sourceQualifier));
    m_recBtn->setAccessibleDescription(recordDescription(m_model->maxRecordingMs()));
    for (int id = 1; id <= 12; ++id) {
        onRecordingChanged(id);
    }
    onStatusChanged(static_cast<int>(m_model->status()), m_model->activeId());
}

void DvkPanel::openSlotMenu(int id, const QPoint& globalPos)
{
    // A keyer the radio cannot serve offers nothing to rename, clear or move.
    if (!slotsEditable()) {
        return;
    }
    selectSlot(id);
    showContextMenu(id, globalPos);
}

void DvkPanel::showContextMenu(int id, const QPoint& globalPos)
{
    QMenu menu;
    const QPointer<DvkPanel> self(this);
    const QPointer<VoiceKeyer> owner = m_model;
    if (!owner) { return; }
    const quint64 revision = owner->transferRevision();
    const auto ownerIsCurrent = [this, self, owner, revision] {
        if (!self) { return false; }
        // The menu and the file dialogs run nested event loops, in which the
        // bound keyer can change or become unavailable.
        if (owner && owner == m_model && owner->transferRevision() == revision) {
            if (slotsEditable()) {
                return true;
            }
            showNotice(m_unavailableReason, true);
            return false;
        }
        showNotice(QStringLiteral("The voice keyer changed while the slot menu was open, "
                                  "so nothing was changed — try again."), true);
        return false;
    };

    auto* renameAct = menu.addAction("Rename…");
    menu.addSeparator();
    auto* clearAct = menu.addAction("Clear");
    menu.addSeparator();
    auto* importAct = menu.addAction("Import WAV…");
    auto* exportAct = menu.addAction("Export WAV…");

    int dur = durationForSlot(id);
    bool hasRecording = dur > 0;
    bool notBusy = m_model->canTransferWav() && !m_model->isTransferring();
    // Clearing or loading a slot mid-operation can leave the DVK inconsistent.
    const bool idle = m_model->canStartOperation();
    clearAct->setEnabled(hasRecording && idle && notBusy);
    importAct->setEnabled(notBusy && idle);
    exportAct->setEnabled(notBusy && hasRecording);

    connect(renameAct, &QAction::triggered, this, [this, id, ownerIsCurrent]() {
        if (ownerIsCurrent()) {
            startRename(id);
        }
    });
    connect(clearAct, &QAction::triggered, this, [owner, id, ownerIsCurrent]() {
        if (ownerIsCurrent()) {
            owner->clear(id);
        }
    });

    // The file dialogs run a nested event loop, in which the bound keyer can
    // change; the transfer belongs to the keyer the menu was opened on.
    connect(importAct, &QAction::triggered, this, [this, self, id, owner, ownerIsCurrent]() {
        if (!ownerIsCurrent()) {
            return;
        }
        QString path = QFileDialog::getOpenFileName(this,
            "Import WAV to DVK Slot",
            QDir::homePath(),
            "WAV Files (*.wav)");
        if (!self || path.isEmpty() || !ownerIsCurrent()) { return; }

        m_model->importWav(id, path);
    });

    connect(exportAct, &QAction::triggered, this, [this, self, id, owner, ownerIsCurrent]() {
        if (!ownerIsCurrent()) {
            return;
        }
        QString name;
        for (const auto& r : m_model->recordings()) {
            if (r.id == id) { name = r.name; break; }
        }
        if (name.isEmpty()) name = QString("Recording_%1").arg(id);
        name.replace(QRegularExpression("[^\\w\\s-]"), "_");

        QString path = QFileDialog::getSaveFileName(this,
            "Export DVK Recording",
            QDir::homePath() + "/" + name + ".wav",
            "WAV Files (*.wav)");
        if (!self || path.isEmpty() || !ownerIsCurrent()) { return; }

        m_model->exportWav(id, path);
    });

    // The title bar's menu, so every menu in the canon reads the same. Its
    // shared rules give disabled items no colour of their own, and Clear and
    // Export are routinely disabled here.
    AetherSDR::ThemeManager::instance().applyStyleSheet(&menu,
        kRoundedMenuRules + QStringLiteral("QMenu::item:disabled { color: {{color.canon.muted}}; }"));
    roundMenuTree(&menu);

    menu.exec(globalPos);
}

// ── Inline rename ──────────────────────────────────────────────────────────

void DvkPanel::startRename(int id)
{
    if (m_renameEdit) cancelRename();

    int idx = id - 1;
    auto* label = m_nameLabels[idx];
    auto* rowLayout = qobject_cast<QHBoxLayout*>(
        m_rowFrames[idx]->layout()->itemAt(0)->layout());
    if (!rowLayout) return;

    m_renameSlot = id;
    m_renameEdit = new QLineEdit;
    m_renameEdit->setProperty("dvkRole", QStringLiteral("rename"));
    m_renameEdit->setFixedHeight(22);
    m_renameEdit->setText(label->text());
    m_renameEdit->selectAll();
    m_renameEdit->setMaxLength(m_model->maxNameBytes());
    m_renameEdit->setAccessibleName(QString("Slot %1 name").arg(id));
    m_renameEdit->setAccessibleDescription(QStringLiteral(
        "Up to 61 UTF-8 bytes (61 plain letters, fewer with accents or symbols). "
        "Quotes and | are removed. Enter saves, Escape cancels."));

    // Swap label out, edit in (same layout position)
    int labelIdx = rowLayout->indexOf(label);
    label->hide();
    rowLayout->insertWidget(labelIdx, m_renameEdit, 1);
    m_renameEdit->setFocus();

    connect(m_renameEdit, &QLineEdit::returnPressed, this, &DvkPanel::commitRename);
    connect(m_renameEdit, &QLineEdit::editingFinished, this, &DvkPanel::commitRename);
}

void DvkPanel::commitRename()
{
    if (!m_renameEdit || m_renameSlot < 1) return;

    int idx = m_renameSlot - 1;
    m_model->setName(m_renameSlot, m_renameEdit->text());

    m_nameLabels[idx]->show();
    m_renameEdit->deleteLater();
    m_renameEdit = nullptr;
    m_renameSlot = -1;
}

void DvkPanel::cancelRename()
{
    if (!m_renameEdit || m_renameSlot < 1) return;

    int idx = m_renameSlot - 1;
    m_nameLabels[idx]->show();
    m_renameEdit->deleteLater();
    m_renameEdit = nullptr;
    m_renameSlot = -1;
}

bool DvkPanel::fKeysArmed() const
{
    return !m_shortcuts.isEmpty() && m_shortcuts.first()->isEnabled();
}

bool DvkPanel::stopSlotIfPlaying(int id)
{
    if (m_model->status() == VoiceKeyer::Playback && m_model->activeId() == id) {
        m_model->playbackStop(id);
        return true;
    }
    return false;
}

// Not while AetherTX's SEND has the transmitter: the radio's own keyer would
// start in the same transmission and keep it keyed.
bool DvkPanel::canStart() const
{
    return m_model->canStartOperation() && !m_sendingRecording;
}

bool DvkPanel::slotStartable(int id) const
{
    return canStart() && m_unavailableReason.isEmpty() && durationForSlot(id) > 0;
}

} // namespace AetherSDR

#include "CwxPanel.h"
#include "CanonIndicators.h"
#include "TileGlass.h"
#include "ControlAvailabilityRegistry.h"
#include "core/AppSettings.h"
#include "VoiceModeGate.h"   // isCwMode() — one CW-mode list, not thirteen
#include "core/TxKeyingMarker.h"
#include "models/CwxModel.h"
#include "models/RadioModel.h"

#include <QContextMenuEvent>
#include <QDateTime>
#include <QFont>
#include <QFontMetrics>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QPushButton>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTextEdit>
#include <QTimer>
#include <QVBoxLayout>
#include "core/ThemeManager.h"

#include <optional>

namespace {

constexpr const char* kCwxPanelSettingsKey = "CwxPanel";
constexpr const char* kSpeedStepField = "speedStep";

QJsonObject readCwxPanelSettings()
{
    const QString json = AetherSDR::AppSettings::instance()
        .value(kCwxPanelSettingsKey, QString{}).toString();
    if (json.isEmpty())
        return {};
    const QJsonDocument doc = QJsonDocument::fromJson(json.toUtf8());
    return doc.isObject() ? doc.object() : QJsonObject{};
}

void writeCwxPanelSettings(const QJsonObject& obj)
{
    auto& s = AetherSDR::AppSettings::instance();
    s.setValue(kCwxPanelSettingsKey,
        QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact)));
    s.save();
}

int readSpeedStep()
{
    return qBound(1, readCwxPanelSettings().value(kSpeedStepField).toInt(3), 20);
}

void writeSpeedStep(int step)
{
    QJsonObject obj = readCwxPanelSettings();
    obj[kSpeedStepField] = step;
    writeCwxPanelSettings(obj);
}

// Returns bubble-display text for a CW transmission: the text actually keyed
// (speed modifier prefixes stripped, joined from expansion segments).
QString bubbleTextFor(const QString& rawText, int baseWpm, int step)
{
    const auto segs = AetherSDR::CwxModel::expandSpeedModifiers(rawText, baseWpm, step);
    QString result;
    for (const auto& s : segs)
        result += s.text;
    return result.isEmpty() ? rawText : result;
}

} // namespace

namespace AetherSDR {

// ── Painted chat bubble widget ──────────────────────────────────────────
// CwxBubble's class declaration lives in CwxPanel.h so the test target
// can dynamic_cast bubbles out of the history container and verify the
// strikeout state set by ESC abort (#3146).
CwxBubble::CwxBubble(const QString& displayText, const QString& time,
                     const QString& rawText, QWidget* parent)
    : QWidget(parent), m_text(displayText), m_rawText(rawText), m_time(time)
{
    recalcSize();
}

void CwxBubble::resizeEvent(QResizeEvent*) { recalcSize(); }

void CwxBubble::recalcSize()
{
    QFont textFont("monospace", 12);
    QFont timeFont("monospace", 8);
    QFontMetrics tfm(textFont);
    QFontMetrics sfm(timeFont);
    int availW = (parentWidget() ? parentWidget()->width() : 240) - 28;
    QRect textBound = tfm.boundingRect(QRect(0, 0, availW, 10000),
                                       Qt::TextWordWrap | Qt::AlignLeft, m_text);
    int h = textBound.height() + sfm.height() + 18;
    setFixedHeight(h);
}

void CwxBubble::setSentCount(int n)
{
    n = qBound(0, n, m_text.length());
    if (n == m_sentCount) return;
    m_sentCount = n;
    // While the bubble is in-flight (not aborted) the full text already
    // renders normally — no repaint needed.  After abort the strikeout
    // boundary depends on sentCount, so a paint is required.
    if (m_aborted) update();
}

void CwxBubble::markAborted()
{
    if (m_aborted) return;
    m_aborted = true;
    update();
}

void CwxBubble::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);

    QRect r(4, 2, width() - 12, height() - 4);
    if (tileglass::active(this)) {
        p.setPen(tileglass::color(this, "onEdge", {}));
        p.setBrush(ThemeManager::instance().brush(this, QStringLiteral("color.tile.on"), r));
    } else {
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0x00, 0xb4, 0xd8));
    }
    p.drawRoundedRect(r, 10, 10);

    // CW text — 12pt, left aligned, word wrap
    QFont textFont("monospace", 12);
    p.setFont(textFont);
    p.setPen(tileglass::color(this, "ink", QColor(0, 0, 0)));
    QFontMetrics tfm(textFont);
    QRect textRect = r.adjusted(10, 4, -10, 0);
    QRect textBound = tfm.boundingRect(textRect, Qt::TextWordWrap | Qt::AlignLeft, m_text);
    QRect drawRect = textRect.adjusted(0, 0, 0, textBound.height());

    if (!m_aborted) {
        p.drawText(drawRect, Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop, m_text);
    } else {
        const int sent = qBound(0, m_sentCount, m_text.length());
        const QString sentPart   = m_text.left(sent);
        const QString unsentPart = m_text.mid(sent);

        p.drawText(drawRect, Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop, sentPart);

        if (!unsentPart.isEmpty()) {
            // Two-pass paint: sent prefix at the bubble's text origin,
            // unsent suffix offset by the prefix's horizontal advance
            // with QFont::setStrikeOut(true) — exactly the AC #3 syntax
            // the #3146 issue called out.  Correct for the single-line
            // case (callsign + RST + serial fits the 250px panel width);
            // multi-line wrapped strikeout would need a QTextDocument
            // layout pass and is out of #3146 v1 scope.
            QFont strikeFont = textFont;
            strikeFont.setStrikeOut(true);
            p.setFont(strikeFont);
            int prefixW = tfm.horizontalAdvance(sentPart);
            QRect strikeRect = drawRect.adjusted(prefixW, 0, 0, 0);
            p.drawText(strikeRect, Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop, unsentPart);
        }
    }

    // Timestamp — 8pt, right aligned, below text
    QFont timeFont("monospace", 8);
    p.setFont(timeFont);
    p.setPen(tileglass::color(this, "inkSoft", QColor(0x00, 0x30, 0x40)));
    QRect timeRect = r.adjusted(10, textBound.height() + 6, -6, -2);
    p.drawText(timeRect, Qt::AlignRight | Qt::AlignTop, m_time);
}

static const char* kBtnStyle =
    "QPushButton { background: {{color.tile.key|#1a2a3a}}; border: 1px solid {{color.tile.keyEdge|#304050}}; "
    "border-radius: {{sizing.key.radius|3}}px; color: {{color.tile.keyInk|#c8d8e8}}; font-size: 11px; font-weight: bold; "
    "padding: 4px 10px; }"
    "QPushButton:checked { background: {{color.tile.on|#00b4d8}}; color: {{color.tile.onInk|#000000}}; border: 1px solid {{color.tile.onEdge|#00d4f8}}; }"
    "QPushButton:hover { background: {{color.tile.keyHover|#203040}}; }";

static const char* kTextStyle =
    "QTextEdit { background: {{color.tile.well|#0a0a14}}; color: {{color.tile.ink|#c8d8e8}}; border: none; "
    "font-family: monospace; font-size: 13px; padding: 8px; }";

// The glass themes need painted arrows: a styled spin box loses Qt's own.
static void applySpinStyle(const QWidget* panel, QSpinBox* spin, const QString& sheet)
{
    const auto apply = [panel, spin, sheet] {
        AetherSDR::ThemeManager::instance().applyStyleSheet(
            spin, tileglass::active(panel) ? sheet + canonSpinArrowRules() : sheet);
    };
    apply();
    QObject::connect(&AetherSDR::ThemeManager::instance(), &AetherSDR::ThemeManager::themeChanged, spin, apply);
}

int CwxPanel::macroRowMinimumHeight(const QFont& baseFont)
{
    // Floor for each of the 12 Expanding macro rows (#4945). The QScrollArea in
    // buildSetupView() is what prevents the squeeze; this keeps rows readable
    // independent of QTextEdit's size hint. Built from an explicit 11 px QFont
    // (the stylesheet's size) because .font() is unreliable before polish.
    QFont macroFont = baseFont;
    macroFont.setPixelSize(11);
    const int oneLine = QFontMetrics(macroFont).height();
    // ~2 lines + 8px. That 8 is QTextDocument's default documentMargin
    // (4px, top and bottom) -- not the stylesheet's "padding: 2px" above,
    // which is a QTextEdit frame margin and a separate, smaller
    // contributor (review on #5125, credit NF0T for the correction).
    return oneLine * 2 + 8;
}

CwxPanel::CwxPanel(CwxModel* model, QWidget* parent)
    : QWidget(parent), m_model(model)
{
    theme::setContainer(this, QStringLiteral("applet/cwx"));
    setFixedWidth(250);
    AetherSDR::ThemeManager::instance().applyStyleSheet(this, "QWidget { background: {{color.tile.clear|color.background.0}}; }");

    auto* vbox = new QVBoxLayout(this);
    vbox->setContentsMargins(0, 0, 0, 0);
    vbox->setSpacing(0);

    // Title
    // Title row: the keyer's name, then the DX call that fills {CALL}. It
    // sits above the stack so it shows in the Send and the Setup view.
    auto* titleRow = new QWidget;
    AetherSDR::ThemeManager::instance().applyStyleSheet(titleRow, "QWidget { background: {{color.tile.clear|color.background.0}}; }");
    auto* titleLayout = new QHBoxLayout(titleRow);
    titleLayout->setContentsMargins(0, 0, 4, 0);
    titleLayout->setSpacing(4);

    m_titleLabel = new QLabel("CWX");
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_titleLabel, "QLabel { color: {{color.accent}}; font-size: 14px; font-weight: bold; "
                         "padding: 6px 8px; background: {{color.tile.clear|color.background.0}}; }");
    titleLayout->addWidget(m_titleLabel);
    titleLayout->addStretch(1);

    auto* dxCallLabel = new QLabel(tr("DX call"));
    AetherSDR::ThemeManager::instance().applyStyleSheet(dxCallLabel, "QLabel { color: {{color.text.primary}}; font-size: 11px; }");
    titleLayout->addWidget(dxCallLabel);

    m_dxCallEdit = new QLineEdit;
    m_dxCallEdit->setObjectName(QStringLiteral("cwxDxCallEdit"));
    m_dxCallEdit->setAccessibleName(tr("DX call"));
    m_dxCallEdit->setAccessibleDescription(tr("Type a callsign using letters, digits and slashes."));
    m_dxCallEdit->setMaxLength(CwxModel::kMaxDxCallLength);
    m_dxCallEdit->setValidator(new QRegularExpressionValidator(
        QRegularExpression(QStringLiteral("[A-Za-z0-9/]*")), m_dxCallEdit));
    m_dxCallEdit->setFixedWidth(92);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_dxCallEdit, "QLineEdit { background: {{color.background.1}}; color: {{color.text.primary}}; border: 1px solid {{color.background.2}}; "
        "border-radius: 2px; font-size: 11px; padding: 2px; }");
    dxCallLabel->setBuddy(m_dxCallEdit);
    titleLayout->addWidget(m_dxCallEdit);

    m_dxCallClearBtn = new QPushButton(QStringLiteral("\u2715"));
    m_dxCallClearBtn->setObjectName(QStringLiteral("cwxDxCallClear"));
    m_dxCallClearBtn->setAccessibleName(tr("Clear DX call"));
    m_dxCallClearBtn->setToolTip(tr("Clear the DX call"));
    m_dxCallClearBtn->setFixedWidth(20);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_dxCallClearBtn, "QPushButton { background: {{color.tile.key|color.background.1}}; color: {{color.text.secondary}}; border: 1px solid {{color.tile.keyEdge|color.background.2}}; "
        "border-radius: {{sizing.key.radius|2}}px; font-size: 9px; font-weight: bold; padding: 2px; }");
    titleLayout->addWidget(m_dxCallClearBtn);
    vbox->addWidget(titleRow);

    // The model keeps capitals, digits and '/'; the box shows what it kept.
    connect(m_dxCallEdit, &QLineEdit::textChanged, this, [this](const QString& text) {
        if (m_model) { m_model->setDxCall(text); }
        syncDxCallEdit();
    });
    connect(m_dxCallClearBtn, &QPushButton::clicked, this, [this]() {
        if (m_model) { m_model->setDxCall(QString()); }
        syncDxCallEdit();
    });

    // Stacked widget for Send/Live vs Setup
    m_stack = new QStackedWidget;
    vbox->addWidget(m_stack, 1);

    buildSendView();
    buildSetupView();

    m_stack->addWidget(m_sendPage);
    m_stack->addWidget(m_setupPage);
    m_stack->setCurrentWidget(m_sendPage);

    // ── Bottom bar ─────────────────────────────────────────────
    auto* bar = new QWidget;
    AetherSDR::ThemeManager::instance().applyStyleSheet(bar, "QWidget { background: {{color.tile.clear|color.background.0}}; }");
    auto* barLayout = new QHBoxLayout(bar);
    barLayout->setContentsMargins(4, 4, 4, 4);
    barLayout->setSpacing(4);

    m_sendBtn = new QPushButton("Send");
    markTxKeying(m_sendBtn);   // sends CW → keys TX; label "Send" matches no keyword (#3646 review)
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_sendBtn, kBtnStyle);
    barLayout->addWidget(m_sendBtn);

    m_liveBtn = new QPushButton("Live");
    m_liveBtn->setCheckable(true);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_liveBtn, kBtnStyle);
    barLayout->addWidget(m_liveBtn);

    m_practiceBtn = new QPushButton("Practice");
    m_practiceBtn->setObjectName(QStringLiteral("cwxPracticeBtn"));
    m_practiceBtn->setCheckable(true);
    m_practiceBtn->setToolTip(tr("Practice: CWX plays local sidetone only. Nothing is sent to the radio."));
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_practiceBtn, kBtnStyle);
    m_practiceBtn->setText(tr("Practice: sidetone only, no TX"));

    m_setupBtn = new QPushButton("Setup");
    m_setupBtn->setCheckable(true);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_setupBtn, QString(kBtnStyle) +
        " QPushButton { padding: 4px 6px; }");
    barLayout->addWidget(m_setupBtn);

    auto* speedLabel = new QLabel("Speed:");
    AetherSDR::ThemeManager::instance().applyStyleSheet(speedLabel, "QLabel { color: {{color.text.primary}}; font-size: 11px; }");
    barLayout->addWidget(speedLabel);

    m_speedSpin = new QSpinBox;
    m_speedSpin->setObjectName(QStringLiteral("cwxSpeedSpin"));
    m_speedSpin->setRange(5, 100);
    m_speedSpin->setValue(20);
    m_speedSpin->setFixedWidth(50);
    applySpinStyle(this, m_speedSpin, "QSpinBox { background: {{color.background.1}}; color: {{color.text.primary}}; border: 1px solid {{color.background.2}}; "
        "border-radius: 2px; font-size: 11px; padding: 2px; }");
    barLayout->addWidget(m_speedSpin);

    // Own row: the panel is a fixed 250 px, too narrow for a fourth bar button.
    vbox->addWidget(m_practiceBtn);
    vbox->addWidget(bar);

    // ── Connections ─────────────────────────────────────────────

    // Send submits the buffer when Live is off.  If Live is on, it first
    // returns the panel to safe non-live typing without retransmitting text
    // that may already have been keyed character-by-character.
    connect(m_sendBtn, &QPushButton::clicked, this, [this]() {
        sendButtonClicked();
    });
    registerTxKeyingAction(m_sendBtn, [this](const std::shared_ptr<TxController>& controller,
        const QString& action, const QString&) -> TxKeyingAction::Prepared {
        if (!m_model || !m_textEdit
            || (action != QLatin1String("click") && action != QLatin1String("toggle"))) {
            return {};
        }
        const TxController::Input input = controller->capture(TxController::Activity::Cwx);
        if (!input.belongsTo(m_model)) {
            return {};
        }
        const QString text = m_textEdit->toPlainText().trimmed();
        return [this, input, text] { sendButtonClicked(&input, text); };
    });
    connect(m_liveBtn, &QPushButton::clicked, this, [this](bool on) {
        m_setupBtn->setChecked(false);
        if (m_model) m_model->setLive(on);
        showSendView();
    });
    connect(m_practiceBtn, &QPushButton::clicked, this, [this](bool on) {
        if (m_model) m_model->setPracticeMode(on);
    });
    connect(m_setupBtn, &QPushButton::clicked, this, [this]() {
        if (m_model)
            m_model->setLive(false);
        else
            m_liveBtn->setChecked(false);
        m_setupBtn->setChecked(true);
        showSetupView();
    });

    // Speed
    connect(m_speedSpin, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int v) { if (m_model) m_model->setSpeed(v); });

    // Wire model signals
    // F1-F12 hotkeys, app-wide while the TX slice is in CW/CWL (CWX keys the TX
    // slice) (#1552, #4173). Created disabled; MainWindow enables them by TX
    // mode, mutually exclusive with DvkPanel's set, so at most one enabled
    // ApplicationShortcut exists per key and activatedAmbiguously never fires
    // (#2464, #2582).
    for (int i = 0; i < 12; ++i) {
        auto* sc = new QShortcut(Qt::Key_F1 + i, window());
        sc->setContext(Qt::ApplicationShortcut);
        sc->setEnabled(false);
        m_shortcuts.append(sc);
        connect(sc, &QShortcut::activated, this, [this, i]() {
            const std::shared_ptr<TxController> controller = m_txControllerProvider ? m_txControllerProvider() : nullptr;
            const TxController::Input input = controller ? controller->capture(TxController::Activity::Cwx)
                                                        : TxController::Input{};
            if (!m_model) return;
            if (m_txModeProvider) {
                const QString mode = m_txModeProvider();
                if (!isCwMode(mode))
                    return;
            }
            // TUNE active: the model would refuse the macro, so paint no
            // bubble (it would latch m_pendingBubble against nothing). (#5422)
            if (!m_model->canSend()) {
                return;
            }
            // Log the macro text to the history feed BEFORE firing the
            // command so the snapshot of m_model->sentIndex() lines up
            // with the chars about to be keyed for this bubble. (#3146)
            sendMacro(i, controller ? &input : nullptr);
        });
    }

    // ── ESC — abort CW transmission.  Fires unconditionally: during a CW
    //    macro the interlock state flickers TRANSMITTING↔READY every
    //    dit/dah (~150ms), so gating on "is the radio TXing right now"
    //    misses most key-presses.  clearBuffer() on an idle CWX is a
    //    harmless no-op, and Qt's widget-level ESC handling (dialog
    //    reject, text unfocus) runs before our ApplicationShortcut
    //    anyway, so normal UI ESC behavior is preserved. (#1552)
    auto* esc = new QShortcut(QKeySequence(Qt::Key_Escape), window());
    esc->setContext(Qt::ApplicationShortcut);
    esc->setEnabled(false);
    m_shortcuts.append(esc);
    connect(esc, &QShortcut::activated, this, [this]() {
        if (m_model)
            m_model->clearBuffer();
    });

    if (m_model) setModel(m_model);
}

CwxPanel::CwxPanel(RadioModel& radio, QWidget* parent)
    : CwxPanel(&radio.cwxModel(), parent)
{
    m_availability = new ControlAvailabilityRegistry(radio, this);
    m_availability->registerRestriction(m_liveBtn, tr("This radio does not support live CW typing."),
        [](bool, const RadioCapabilities& caps) { return caps.cwTextSupportsLive; });
    m_availability->registerRestriction(m_setupBtn, tr("This radio has no stored CW memories."),
        [](bool, const RadioCapabilities& caps) { return caps.cwTextHasStoredMacros; });

    const auto delay = [](bool, const RadioCapabilities& caps) {
        return !caps.cwStoredMacrosControl || caps.cwStoredMacrosControl->supportsDelay;
    };
    const auto step = [](bool, const RadioCapabilities& caps) {
        return !caps.cwStoredMacrosControl || caps.cwStoredMacrosControl->supportsSpeedStep;
    };
    const QString noDelay = tr("This radio does not offer break-in delay in the text keyer.");
    const QString noStep = tr("This radio does not support speed changes within a CW message.");
    m_availability->registerRestriction(m_delayLabel, noDelay, delay);
    m_availability->registerRestriction(m_delaySpin, noDelay, delay);
    m_availability->registerRestriction(m_stepLabel, noStep, step);
    m_availability->registerRestriction(m_speedStepSpin, noStep, step);
    m_availability->registerRestriction(m_qskBtn, tr("This radio does not offer QSK in the text keyer."),
        [](bool, const RadioCapabilities& caps) {
            return !caps.cwStoredMacrosControl || caps.cwStoredMacrosControl->supportsQsk;
        });

    for (int i = 0; i < 12; ++i) {
        const QString missing = tr("This radio has no CW memory for F%1.").arg(i + 1);
        const auto supported = [i](bool, const RadioCapabilities& caps) {
            return caps.cwTextHasStoredMacros
                && (!caps.cwStoredMacrosControl || i < caps.cwStoredMacrosControl->slotCount);
        };
        const auto reason = [this, i](const RadioCapabilities&) {
            return m_model ? m_model->macroReadOnlyReason(i) : QString();
        };
        m_availability->registerRestriction(m_macroButtons[i], missing,
            [this, i, supported](bool connected, const RadioCapabilities& caps) {
                // An unread slot can still be requested with its button.
                return supported(connected, caps) && m_model
                    && (!m_model->macroLoaded(i) || m_model->macroReadOnlyReason(i).isEmpty());
            }, reason);
        m_availability->registerRestriction(m_macroEdits[i], missing,
            [this, i, supported](bool connected, const RadioCapabilities& caps) {
                return supported(connected, caps) && m_model
                    && (!m_model->lazyMacroLoad() || m_model->macroLoaded(i));
            }, reason);
    }
}

void CwxPanel::setDisplayName(const QString& name)
{
    if (m_titleLabel)
        m_titleLabel->setText(name);
}

QString CwxPanel::displayName() const
{
    return m_titleLabel ? m_titleLabel->text() : QString{};
}

void CwxPanel::configureTextKeyer(const QString& name, int minWpm, int maxWpm,
                                  bool supportsLive, bool supportsStoredMacros,
                                  int macroSlotCount, int maxMacroChars,
                                  bool supportsSpeedStep)
{
    setDisplayName(name);
    m_macroSlotCount = supportsStoredMacros ? qBound(0, macroSlotCount, 12) : 0;
    m_supportsSpeedStep = supportsSpeedStep;
    if (m_speedSpin) {
        const QSignalBlocker blocker(m_speedSpin);
        m_speedSpin->setRange(minWpm, maxWpm);
        m_speedSpin->setValue(qBound(minWpm, m_model ? m_model->speed() : 20,
                                     maxWpm));
    }
    if (m_liveBtn && !supportsLive) {
        m_liveBtn->setChecked(false);
        if (m_model) {
            m_model->setLive(false);
        }
    }
    if (m_setupBtn && m_macroSlotCount == 0) {
        m_setupBtn->setChecked(false);
        // A radio-driven change must not grab focus from another control.
        if (m_stack->currentWidget() != m_sendPage) {
            m_stack->setCurrentWidget(m_sendPage);
        }
    }
    if (m_setupLegend) {
        if (supportsSpeedStep) {
            m_setupLegend->setText(
                "Prosigns: = (BT)  + (AR)  ( (KN)  & (BK)  $ (SK)\n"
                "Speed: +word (faster)  -word (slower)  ++/-- (2\xc3\x97 step)\n"
                "  + or - at word-start only; standalone + remains AR\n"
                "{CALL}: the DX call from the box at the top");
        } else {
            QString legend = QStringLiteral("Prosigns: ^BT (no inter-character space)\n");
            if (maxMacroChars > 0) {
                legend += tr("M1\u2013M%2 allow %1 characters. Longer memories are read-only.\n")
                    .arg(maxMacroChars).arg(m_macroSlotCount);
            }
            legend += tr("{CALL}: the DX call from the box at the top");
            m_setupLegend->setText(legend);
        }
    }
    setShortcutsEnabled(m_shortcutsEnabled);
    // A panel may remain open across a reconnect without another toggle.
    if (m_reloadOnConnect && m_model && m_model->lazyMacroLoad() && isVisible()) {
        m_reloadOnConnect = false;
        if (!m_model->macrosLoaded()) {
            m_model->refreshMacros();
        }
    }
}

void CwxPanel::setModel(CwxModel* model)
{
    m_model = model;
    syncDxCallEdit();
    if (!m_model) return;

    if (m_liveBtn) {
        QSignalBlocker b(m_liveBtn);
        m_liveBtn->setChecked(m_model->isLive());
    }

    if (m_practiceBtn) {
        QSignalBlocker b(m_practiceBtn);
        m_practiceBtn->setChecked(m_model->practiceMode());
    }
    connect(m_model, &CwxModel::practiceModeChanged, this, [this](bool on) {
        if (m_practiceBtn) {
            QSignalBlocker b(m_practiceBtn);
            m_practiceBtn->setChecked(on);
        }
        applyPracticeTint(on);
    });
    applyPracticeTint(m_model->practiceMode());

    connect(m_model, &CwxModel::charSent, this, &CwxPanel::onCharSent);
    connect(m_model, &CwxModel::speedChanged, this, &CwxPanel::onSpeedChanged);
    connect(m_model, &CwxModel::transmissionCancelled,
            this, &CwxPanel::onTransmissionCancelled);
    // The radio also reports erases out-of-band via `erase=start,stop`;
    // route those through the same abort slot so an ESC during a macro
    // marks the bubble's unsent suffix struck-out even when the cancel
    // path went radio-side rather than client-side. (#3146)
    connect(m_model, &CwxModel::erased, this,
            [this](int, int) { onTransmissionCancelled(); });
    connect(m_model, &CwxModel::macrosCleared, this, [this] {
        m_reloadOnConnect = true;
        for (QTextEdit* edit : m_macroEdits) {
            const QSignalBlocker blocker(edit);
            edit->clear();
            if (edit->isReadOnly()) {
                edit->setReadOnly(false);
                ThemeManager::instance().setWidgetForegroundToken(edit, {});
                edit->setToolTip({});
                edit->setAccessibleDescription({});
            }
        }
        if (m_availability) { m_availability->refreshEngaged(); }
    });
    connect(m_model, &CwxModel::macroChanged, this, [this](int idx, const QString& text) {
        if (idx < 0 || idx >= 12) { return; }
        if (m_availability) { m_availability->refreshEngaged(); }
        QTextEdit* edit = m_macroEdits[idx];
        const QString reason = m_model->macroReadOnlyReason(idx);
        // A long memory must remain scrollable and selectable even when
        // the radio cannot send it through the text keyer.
        const bool readOnly = !reason.isEmpty();
        if (edit->isReadOnly() != readOnly) {
            edit->setReadOnly(readOnly);
            ThemeManager::instance().setWidgetForegroundToken(
                edit, edit->isReadOnly() ? QStringLiteral("color.control.unavailable") : QString());
        }
        edit->setToolTip(reason);
        edit->setAccessibleDescription(reason);
        if ((!edit->hasFocus() || edit->isReadOnly()) && edit->toPlainText() != text) {
            const QSignalBlocker blocker(edit);
            edit->setPlainText(text);
        }
    });
    connect(m_model, &CwxModel::dxCallChanged, this, [this](const QString&) { syncDxCallEdit(); });
    connect(m_model, &CwxModel::delayChanged, this, [this](int ms) {
        if (m_delaySpin) {
            QSignalBlocker b(m_delaySpin);
            m_delaySpin->setValue(ms);
        }
    });
    connect(m_model, &CwxModel::speedStepChanged, this, [this](int step) {
        if (m_speedStepSpin) {
            QSignalBlocker b(m_speedStepSpin);
            m_speedStepSpin->setValue(step);
        }
    });
    // The persisted speed step was loaded into the spin (readSpeedStep) in
    // buildSetupView, before the model was attached — so the spin, not the
    // model's default, holds the saved value. Push it INTO the model so the
    // persisted step drives +/- expansion. The old direction (model → spin)
    // overwrote the spin with the model default and discarded the saved value
    // on every launch. (#3949 review)
    if (m_speedStepSpin && m_model->speedStep() != m_speedStepSpin->value()) {
        m_model->setSpeedStep(m_speedStepSpin->value());
    }
    connect(m_model, &CwxModel::qskChanged, this, [this](bool on) {
        if (m_qskBtn) {
            QSignalBlocker b(m_qskBtn);
            m_qskBtn->setChecked(on);
        }
    });
    connect(m_model, &CwxModel::liveChanged, this, [this](bool on) {
        if (m_liveBtn) {
            QSignalBlocker b(m_liveBtn);
            m_liveBtn->setChecked(on);
        }
        if (on) {
            if (m_setupBtn)
                m_setupBtn->setChecked(false);
            showSendView();
        }
    });
}

void CwxPanel::buildSendView()
{
    m_sendPage = new QWidget;
    auto* vbox = new QVBoxLayout(m_sendPage);
    vbox->setContentsMargins(0, 0, 0, 0);
    vbox->setSpacing(2);

    // History — scroll area with painted bubbles, scrolls from bottom up
    m_historyScroll = new QScrollArea;
    m_historyScroll->setWidgetResizable(true);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_historyScroll, "QScrollArea { background: {{color.tile.clear|color.background.0}}; border: none; }");
    m_historyScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_historyContainer = new QWidget;
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_historyContainer, "QWidget { background: {{color.tile.clear|color.background.0}}; }");
    m_historyLayout = new QVBoxLayout(m_historyContainer);
    m_historyLayout->setContentsMargins(0, 0, 0, 4);
    m_historyLayout->setSpacing(4);
    m_historyLayout->addStretch(1);  // push bubbles to bottom
    m_historyScroll->setWidget(m_historyContainer);
    m_historyContainer->setAutoFillBackground(false);   // its sheet paints the ground
    vbox->addWidget(m_historyScroll, 1);

    // Input area at the bottom (editable, where user types)
    m_textEdit = new QTextEdit;
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_textEdit, kTextStyle +
        QString(" QTextEdit { border-top: 1px solid {{color.tile.line|#304050}}; }"));
    m_textEdit->setPlaceholderText("Type CW message...");
    m_textEdit->setAcceptRichText(false);
    m_textEdit->setFixedHeight(60);
    m_textEdit->installEventFilter(this);
    vbox->addWidget(m_textEdit, 0);
}

void CwxPanel::applyPracticeTint(bool on)
{
    if (!m_textEdit) { return; }
    QString style = kTextStyle + QString(" QTextEdit { border-top: 1px solid {{color.background.2}}; }");
    if (on) {
        // Mode confusion is the hazard: make practice unmistakable.
        style += QStringLiteral(" QTextEdit { border: 2px solid {{color.accent.warning}}; }");
    }
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_textEdit, style);
    m_textEdit->setPlaceholderText(on ? tr("PRACTICE: no TX, sidetone only")
                                      : tr("Type CW message..."));
}

void CwxPanel::buildSetupView()
{
    m_setupPage = new QWidget;
    auto* vbox = new QVBoxLayout(m_setupPage);
    vbox->setContentsMargins(4, 4, 4, 4);
    vbox->setSpacing(4);

    // Delay + QSK + Speed Step
    auto* topRow = new QHBoxLayout;
    m_delayLabel = new QLabel("Delay:");
    topRow->addWidget(m_delayLabel);
    m_delaySpin = new QSpinBox;
    m_delaySpin->setRange(0, 2000);
    m_delaySpin->setValue(5);
    m_delaySpin->setFixedWidth(52);
    applySpinStyle(this, m_delaySpin, "QSpinBox { background: {{color.background.1}}; color: {{color.text.primary}}; border: 1px solid {{color.background.2}}; "
        "border-radius: 2px; font-size: 11px; }");
    topRow->addWidget(m_delaySpin);

    m_qskBtn = new QPushButton("QSK");
    m_qskBtn->setCheckable(true);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_qskBtn, kBtnStyle);
    topRow->addWidget(m_qskBtn);

    m_stepLabel = new QLabel("Step:");
    topRow->addWidget(m_stepLabel);
    m_speedStepSpin = new QSpinBox;
    m_speedStepSpin->setObjectName("cwxSpeedStepSpin");  // addressable via automation bridge
    m_speedStepSpin->setRange(1, 20);
    m_speedStepSpin->setValue(readSpeedStep());
    m_speedStepSpin->setSuffix(" wpm");
    m_speedStepSpin->setFixedWidth(60);
    m_speedStepSpin->setToolTip("WPM delta applied by each + or - speed modifier prefix");
    applySpinStyle(this, m_speedStepSpin, "QSpinBox { background: {{color.background.1}}; color: {{color.text.primary}}; border: 1px solid {{color.background.2}}; "
        "border-radius: 2px; font-size: 11px; }");
    topRow->addWidget(m_speedStepSpin);
    topRow->addStretch(1);
    vbox->addLayout(topRow);

    connect(m_delaySpin, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int v) { if (m_model) m_model->setDelay(v); });
    connect(m_qskBtn, &QPushButton::toggled,
            this, [this](bool on) { if (m_model) m_model->setQsk(on); });
    // Apply every change immediately and coalesce disk writes during a sweep.
    connect(m_speedStepSpin, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int v) {
                m_pendingSpeedStepWrite.schedule(QStringLiteral("speedStep"),
                                                 [v] { writeSpeedStep(v); });
                if (m_model) m_model->setSpeedStep(v);
            });
    connect(m_speedStepSpin, &QSpinBox::editingFinished, this, [this]() {
        m_pendingSpeedStepWrite.flush();
    });

    // Style labels
    for (auto* lbl : m_setupPage->findChildren<QLabel*>())
        AetherSDR::ThemeManager::instance().applyStyleSheet(lbl, "QLabel { color: {{color.text.primary}}; font-size: 11px; }");

    // F1-F12 macro slots — each stretches to fill available height
    auto* macroWidget = new QWidget;
    auto* macroGrid = new QGridLayout(macroWidget);
    macroGrid->setContentsMargins(0, 0, 0, 0);
    macroGrid->setSpacing(2);

    for (int i = 0; i < 12; ++i) {
        auto* label = new QPushButton(QString("F%1").arg(i + 1));
        m_macroButtons[i] = label;
        label->setFixedWidth(28);
        label->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
        AetherSDR::ThemeManager::instance().applyStyleSheet(label, "QPushButton { background: {{color.tile.key|color.background.1}}; border: 1px solid {{color.tile.keyEdge|color.background.2}}; "
            "border-radius: {{sizing.key.radius|2}}px; color: {{color.text.primary}}; font-size: 10px; font-weight: bold; "
            "padding: 2px; }"
            "QPushButton:hover { background: {{color.tile.keyHover|color.background.1}}; }");
        macroGrid->addWidget(label, i, 0);

        m_macroEdits[i] = new QTextEdit;
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_macroEdits[i], "QTextEdit { background: {{color.tile.well|color.text.primary}}; color: {{color.tile.ink|color.background.spectrum}}; border: 1px solid {{color.background.2}}; "
            "border-radius: 2px; padding: 2px; font-size: 11px; }");
        m_macroEdits[i]->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        // See macroRowMinimumHeight() above (#4945/#5121 review) for why
        // this exists and why it's derived from font metrics.
        m_macroEdits[i]->setMinimumHeight(macroRowMinimumHeight(m_macroEdits[i]->font()));
        m_macroEdits[i]->setPlaceholderText(QString("F%1 macro...").arg(i + 1));
        m_macroEdits[i]->setAcceptRichText(false);
        m_macroEdits[i]->setLineWrapMode(QTextEdit::WidgetWidth);
        m_macroEdits[i]->installEventFilter(this);
        macroGrid->addWidget(m_macroEdits[i], i, 1);

        macroGrid->setRowStretch(i, 1);

        // Click F-key label → log macro text to history, then send. (#3146)
        connect(label, &QPushButton::clicked, this, [this, i]() {
            sendMacro(i);
        });
        registerTxKeyingAction(label, [this, i](const std::shared_ptr<TxController>& controller,
            const QString& action, const QString&) -> TxKeyingAction::Prepared {
            if (!m_model || i >= m_macroSlotCount || action != QLatin1String("click")) { return {}; }
            const TxController::Input input = controller->capture(TxController::Activity::Cwx);
            if (!input.belongsTo(m_model)) { return {}; }
            const QString macro = m_model->macro(i);
            return [this, input, macro, i] {
                if (!input.belongsTo(m_model) || m_model->macro(i) != macro) { return; }
                sendMacro(i, &input);
            };
        });

        connect(m_macroEdits[i], &QTextEdit::textChanged, this, [this, i]() {
            if (m_model && m_macroEdits[i]) {
                m_model->saveMacro(i, m_macroEdits[i]->toPlainText().trimmed());
            }
        });
    }

    // #4945: scroll the grid instead of letting the outer layout squeeze
    // every row's height when the panel is shorter than 12 readable rows
    // need. setWidgetResizable(true) lets macroWidget still grow to fill
    // available width/height when there's room, matching the pre-fix look
    // at a normal window size.
    auto* macroScroll = new QScrollArea;
    macroScroll->setWidget(macroWidget);
    macroWidget->setAutoFillBackground(false);
    macroScroll->setWidgetResizable(true);
    macroScroll->setFrameShape(QFrame::NoFrame);
    macroScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    vbox->addWidget(macroScroll, 1);

    // Prosign, speed-modifier and placeholder legend
    m_setupLegend = new QLabel(
        "Prosigns: = (BT)  + (AR)  ( (KN)  & (BK)  $ (SK)\n"
        "Speed: +word (faster)  -word (slower)  ++/-- (2\xc3\x97 step)\n"
        "  + or - at word-start only; standalone + remains AR\n"
        "{CALL}: the DX call from the box at the top");
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_setupLegend, "QLabel { color: {{color.text.label}}; font-size: 9px; padding: 4px; }");
    m_setupLegend->setWordWrap(true);
    vbox->addWidget(m_setupLegend);
}

void CwxPanel::showSendView()
{
    m_stack->setCurrentWidget(m_sendPage);
    m_textEdit->setFocus();
}

void CwxPanel::showSetupView()
{
    m_stack->setCurrentWidget(m_setupPage);
    if (m_model && m_model->lazyMacroLoad()) {
        m_model->refreshMacros();
    }
}

void CwxPanel::sendButtonClicked(const TxController::Input* input, const QString& capturedText)
{
    if (!input && m_txControllerProvider) {
        const auto controller = m_txControllerProvider();
        const TxController::Input native = controller ? controller->capture(TxController::Activity::Cwx)
                                                     : TxController::Input{};
        sendButtonClicked(&native, m_textEdit ? m_textEdit->toPlainText().trimmed() : QString{});
        return;
    }
    const bool wasLive = m_model ? m_model->isLive() : (m_liveBtn && m_liveBtn->isChecked());
    if (m_model) {
        m_model->setLive(false);
    } else if (m_liveBtn) {
        m_liveBtn->setChecked(false);
    }
    m_setupBtn->setChecked(false);
    showSendView();
    if (!wasLive) {
        sendBuffer(input, capturedText);
    }
}

void CwxPanel::sendBuffer(const TxController::Input* input, const QString& capturedText)
{
    if (!input && m_txControllerProvider) {
        const auto controller = m_txControllerProvider();
        const TxController::Input native = controller ? controller->capture(TxController::Activity::Cwx)
                                                     : TxController::Input{};
        sendBuffer(&native, m_textEdit ? m_textEdit->toPlainText().trimmed() : QString{});
        return;
    }
    if (!m_model || !m_textEdit) return;
    const QString text = input ? capturedText : m_textEdit->toPlainText().trimmed();
    if (text.isEmpty()) return;
    // TUNE active: the model would refuse the send, so touch nothing — the
    // text stays in the editor and no "sent" bubble is painted. (#5422)
    if (!m_model->canSend()) {
        return;
    }
    // {CALL} is filled here, so the bubble shows the text as keyed. Text that
    // cannot be filled stays in the editor and paints no bubble.
    const std::optional<QString> resolved = m_model->resolveForSend(text);
    if (!resolved) {
        return;
    }
    const QString keyed = *resolved;
    if (input) {
        if (!input->belongsTo(m_model)) {
            return;
        }
        const QPointer<CwxPanel> guard(this);
        (void)input->send(keyed, [guard, text, keyed] {
            if (guard) {
                // Commit the editor/history only after engine admission, but
                // before send replies advance the global sent index.
                guard->appendHistoryBubble(keyed);
                if (guard->m_textEdit->toPlainText().trimmed() == text) {
                    guard->m_textEdit->clear();
                }
            }
        });
        return;
    }

    // appendHistoryBubble paints the modifier-stripped text (so the bubble's
    // char count matches the radio's sent=N counter) while retaining the raw
    // text for Resend. (#272)
    appendHistoryBubble(keyed);
    m_textEdit->clear();

    m_model->send(keyed);
}

bool CwxPanel::fireMacro(int index, const TxController::Input& input)
{
    if (!m_model || index < 0 || index >= m_macroSlotCount) return false;
    if (m_txModeProvider && !isCwMode(m_txModeProvider())) return false;
    if (!m_model->canSend()) return false;
    sendMacro(index, &input);
    return true;
}

void CwxPanel::sendMacro(int index, const TxController::Input* input)
{
    if (!input && m_txControllerProvider) {
        const auto controller = m_txControllerProvider();
        const TxController::Input native = controller ? controller->capture(TxController::Activity::Cwx)
                                                     : TxController::Input{};
        sendMacro(index, &native);
        return;
    }
    if (!m_model || index < 0 || index >= m_macroSlotCount || !m_model->canSend()) { return; }
    const std::optional<QString> resolved = m_model->resolveMacroForSend(index);
    if (!resolved) { return; }
    const QString text = *resolved;
    if (!input) {
        appendHistoryBubble(text);
        m_model->sendMacro(index + 1);
        return;
    }
    if (!input->belongsTo(m_model)) { return; }
    const QPointer<CwxPanel> guard(this);
    const auto admitted = [guard, text] { if (guard) { guard->appendHistoryBubble(text); } };
    if (!text.isEmpty()) { (void)input->send(text, admitted); }
    else { (void)input->sendMacro(index + 1, admitted); }
}

void CwxPanel::appendHistoryBubble(const QString& rawText)
{
    if (!m_historyLayout || rawText.isEmpty()) return;
    // Paint the modifier-stripped text (so its length aligns with the radio's
    // `sent=N` counter) but keep the raw text on the bubble so a later Resend
    // re-expands the per-word speed modifiers instead of keying at base WPM. (#272)
    const int baseWpm = m_model ? m_model->speed() : 0;
    const int step    = m_model ? m_model->speedStep() : 0;
    const QString displayText = m_supportsSpeedStep
        ? bubbleTextFor(rawText, baseWpm, step) : rawText;
    const QString ts = QDateTime::currentDateTime().toString("HH:mm:ss");
    auto* bubble = new CwxBubble(displayText, ts, rawText, m_historyContainer);
    bubble->installEventFilter(this);
    m_historyLayout->addWidget(bubble);
    // Snapshot the radio's global cumulative sent index at append time —
    // onCharSent() subtracts it to recover this bubble's per-message
    // progress.  `sent=N` in CWX.cs is global, not per-block. (#3146)
    m_pendingBubble     = bubble;
    m_pendingStartIndex = m_model ? m_model->sentIndex() : -1;
    m_pendingText       = displayText;
    QTimer::singleShot(10, this, [this]() {
        if (m_historyScroll) {
            auto* sb = m_historyScroll->verticalScrollBar();
            sb->setValue(sb->maximum());
        }
    });
}

int CwxPanel::historyBubbleCount() const
{
    if (!m_historyContainer) return 0;
    int n = 0;
    const auto kids = m_historyContainer->findChildren<QWidget*>();
    for (auto* child : kids) {
        if (dynamic_cast<CwxBubble*>(child)) ++n;
    }
    return n;
}

void CwxPanel::setShortcutsEnabled(bool enabled)
{
    m_shortcutsEnabled = enabled;
    for (int i = 0; i < m_shortcuts.size(); ++i) {
        if (i < 12) {
            m_shortcuts[i]->setEnabled(enabled && i < m_macroSlotCount);
        } else {
            m_shortcuts[i]->setEnabled(enabled);
        }
    }
}

void CwxPanel::onCharSent(int index)
{
    if (!m_pendingBubble) return;
    const int n = index - m_pendingStartIndex;
    m_pendingBubble->setSentCount(n);
    if (n >= m_pendingText.length()) {
        // Transmission complete — release ownership so a later ESC
        // doesn't strike out a message that already finished. (#3146)
        m_pendingBubble     = nullptr;
        m_pendingStartIndex = -1;
        m_pendingText.clear();
    }
}

void CwxPanel::onTransmissionCancelled()
{
    if (!m_pendingBubble) return;
    m_pendingBubble->markAborted();
    m_pendingBubble     = nullptr;
    m_pendingStartIndex = -1;
    m_pendingText.clear();
}

void CwxPanel::onSpeedChanged(int wpm)
{
    QSignalBlocker b(m_speedSpin);
    m_speedSpin->setValue(wpm);
}

} // namespace AetherSDR

// Event filter for text edit — handle Enter and per-key sending
bool AetherSDR::CwxPanel::eventFilter(QObject* obj, QEvent* event)
{
    if (event->type() == QEvent::FocusOut && m_model) {
        for (int i = 0; i < 12; ++i) {
            if (obj == m_macroEdits[i]) {
                const QString stored = m_model->macro(i);
                if (m_macroEdits[i]->toPlainText() != stored) {
                    QSignalBlocker b(m_macroEdits[i]);
                    m_macroEdits[i]->setPlainText(stored);
                }
                break;
            }
        }
    }
    if (obj == m_textEdit && event->type() == QEvent::KeyPress) {
        auto* ke = static_cast<QKeyEvent*>(event);

        if (ke->key() == Qt::Key_Escape) {
            if (m_model) m_model->clearBuffer();
            m_textEdit->clear();
            return true;
        }

        if (m_model && m_model->isLive()) {
            // Live mode: send each character immediately
            QString text = ke->text();
            if (!text.isEmpty() && ke->key() != Qt::Key_Return && ke->key() != Qt::Key_Enter) {
                if (ke->key() == Qt::Key_Backspace) {
                    m_model->erase(1);
                } else {
                    if (m_txControllerProvider) {
                        const auto controller = m_txControllerProvider();
                        if (controller) { (void)controller->capture(TxController::Activity::Cwx).sendChar(text); }
                    } else {
                        m_model->sendChar(text);
                    }
                }
            }
            // Still let the text edit display the character
            return false;
        }

        // Send mode: Enter sends the buffer
        if (ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) {
            sendBuffer();
            return true;
        }
    }
    // Context menu on history bubbles
    if (auto* bubble = dynamic_cast<CwxBubble*>(obj)) {
        if (event->type() == QEvent::ContextMenu) {
            auto* ce = static_cast<QContextMenuEvent*>(event);
            // History can be cleared while the nested menu loop runs.
            const QString resend = bubble->rawText();
            const QPointer<CwxPanel> guard(this);
            const auto controller = m_txControllerProvider ? m_txControllerProvider() : nullptr;
            const TxController::Input input = controller ? controller->capture(TxController::Activity::Cwx)
                                                        : TxController::Input{};
            // Unparented scoped ownership survives deletion of the panel from
            // the nested menu loop. All follow-up work checks its receiver.
            auto menu = std::make_unique<QMenu>();
            AetherSDR::ThemeManager::instance().applyStyleSheet(menu.get(), "QMenu { background: {{color.background.1}}; color: {{color.text.primary}}; border: 1px solid {{color.background.2}}; }"
                "QMenu::item:selected { background: palette(highlight); color: palette(highlighted-text); }"
                "QMenu::separator { height: 1px; background: {{color.background.2}}; margin: 4px 8px; }");
            QAction* resendAction = menu->addAction("Resend");
            menu->addSeparator();
            QAction* clearAction  = menu->addAction("Clear History");
            connect(this, &QObject::destroyed, menu.get(), &QMenu::close);
            QAction* chosen = menu->exec(ce->globalPos());
            if (!guard) { return true; }
            if (chosen == resendAction) {
                // Resend the raw text (modifiers intact) so per-word speeds
                // are preserved rather than re-keyed at base WPM. (#272)
                if (controller) {
                    (void)input.send(resend, [guard, resend] {
                        if (guard) { guard->appendHistoryBubble(resend); }
                    });
                } else {
                    resendText(resend);
                }
            } else if (chosen == clearAction) {
                clearHistory();
            }
            return true;
        }
    }

    return QWidget::eventFilter(obj, event);
}

void AetherSDR::CwxPanel::syncDxCallEdit()
{
    if (!m_dxCallEdit) { return; }
    const QString call = m_model ? m_model->dxCall() : QString();
    m_dxCallEdit->setToolTip(call.isEmpty()
        ? tr("Fills {CALL} in macros and sent text. Double-click a callsign in the CW decoder to set it.")
        : call);
    if (m_dxCallEdit->text() == call) { return; }
    const int cursor = m_dxCallEdit->cursorPosition();
    const QSignalBlocker blocker(m_dxCallEdit);
    m_dxCallEdit->setText(call);
    m_dxCallEdit->setCursorPosition(qMin(cursor, static_cast<int>(call.size())));
}

void AetherSDR::CwxPanel::resendText(const QString& text)
{
    if (!m_model || !m_historyLayout || text.isEmpty()) { return; }
    if (!m_model->canSend()) { return; }   // TUNE active (#5422)
    appendHistoryBubble(text);
    m_model->send(text);
}

void AetherSDR::CwxPanel::clearHistory()
{
    if (!m_historyLayout) { return; }
    // Index 0 is the stretch spacer added in buildSendView(); indices 1+ are bubbles.
    while (m_historyLayout->count() > 1) {
        QLayoutItem* item = m_historyLayout->takeAt(1);
        delete item->widget();
        delete item;
    }
}

bool AetherSDR::CwxPanel::fKeysArmed() const
{
    return !m_shortcuts.isEmpty() && m_shortcuts.first()->isEnabled();
}

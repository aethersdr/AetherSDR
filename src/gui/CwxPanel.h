#pragma once

#include "DeferredSettingsWrites.h"
#include <QWidget>
#include <QString>
#include <QVector>
#include <functional>
#include "models/TxController.h"

class QPushButton;
class QTextEdit;
class QSpinBox;
class QLabel;
class QLineEdit;
class QStackedWidget;
class QScrollArea;
class QGridLayout;
class QVBoxLayout;
class QShortcut;
class QResizeEvent;
class QPaintEvent;
class QFont;

namespace AetherSDR {

class CwxModel;

// Painted history bubble for one outgoing CW message.  Both manual sends
// and F-key macro fires produce one; the panel tracks the most recent
// in-flight bubble so `sent=N` status updates advance its sent count
// and an ESC abort flips it to render the unsent suffix with strikeout
// (#3146).
class CwxBubble : public QWidget {
public:
    // `displayText` is the modifier-stripped text that is painted and whose
    // length the `sent=N` counter advances against; `rawText` is the original
    // input (with `+`/`-` speed modifiers intact) so Resend can re-expand it
    // at the correct per-word speeds rather than flattening to base WPM. (#272)
    CwxBubble(const QString& displayText, const QString& time,
              const QString& rawText, QWidget* parent = nullptr);

    QString text() const { return m_text; }
    QString rawText() const { return m_rawText; }
    int     sentCount() const { return m_sentCount; }
    bool    isAborted() const { return m_aborted; }

    void setSentCount(int n);
    void markAborted();

protected:
    void resizeEvent(QResizeEvent*) override;
    void paintEvent(QPaintEvent*) override;

private:
    void recalcSize();

    QString m_text;
    QString m_rawText;
    QString m_time;
    int     m_sentCount{0};
    bool    m_aborted{false};
};

class CwxPanel : public QWidget {
    Q_OBJECT
public:
    explicit CwxPanel(CwxModel* model, QWidget* parent = nullptr);

    // The Setup page's F1-F12 macro row floor (#4945/#5121 review) — ~2
    // text lines derived from font metrics rather than a bare pixel count,
    // so it moves with the theme's font. Public and static so a test can
    // call the SAME function buildSetupView() uses instead of keeping its
    // own copy of the derivation, which is exactly how the two drifted
    // apart the first time (#5125 review, credit NF0T): production moved
    // to a font-metrics formula and the test kept its old hardcoded number.
    static int macroRowMinimumHeight(const QFont& baseFont);

    void setModel(CwxModel* model);
    void setTxControllerProvider(std::function<std::shared_ptr<TxController>()> provider)
    {
        m_txControllerProvider = std::move(provider);
    }
    void setDisplayName(const QString& name);
    QString displayName() const;
    void configureTextKeyer(const QString& name, int minWpm, int maxWpm,
                            bool supportsLive, bool supportsStoredMacros,
                            int macroSlotCount = 12, int maxMacroChars = 0,
                            bool supportsDelay = true, bool supportsQsk = true,
                            bool supportsSpeedStep = true);

    // Optional providers used to guard the global F1-F12 / ESC shortcuts
    // so they don't fire in modes/states where they'd be surprising (#1552).
    //  - txModeProvider returns the TX slice's mode ("CW", "CWL", ...) — CWX
    //    keys the TX slice, so the guard follows it, not the selected RX slice
    //    (matches indicator availability; #4173)
    //  - transmittingProvider returns true when the radio is actively TXing
    // When unset, the shortcuts fire unconditionally (legacy behavior).
    void setTxModeProvider(std::function<QString()> provider) {
        m_txModeProvider = std::move(provider);
    }
    void setTransmittingProvider(std::function<bool()> provider) {
        m_transmittingProvider = std::move(provider);
    }

    // Enable/disable the F1-F12 and Esc ApplicationShortcuts. Driven by
    // the active slice's mode in MainWindow, so the keys fire whether
    // the panel is visible or not. (#2582)
    void setShortcutsEnabled(bool enabled);

    // Inspection accessors for the in-flight bubble — used by tests to
    // verify the macro-history + ESC-strikeout behavior wired in #3146
    // without re-walking the history container ourselves.
    CwxBubble* pendingBubble() const { return m_pendingBubble; }
    int        historyBubbleCount() const;

    // Fire macro F1..F12 (index 0..11) on the given TX input under the
    // panel's own F-key rules: only while the TX slice is in a CW mode and the
    // keyer can send. History bubble included. False when those rules refuse
    // it; a macro the model then refuses ({CALL} with no DX call) is still true.
    bool fireMacro(int index, const TxController::Input& input);
    // True while the panel's F1-F12 keys are armed (a CW TX slice whose
    // radio stores CWX macros): the mode a "Macro N" action follows.
    bool fKeysArmed() const;

protected:
    bool eventFilter(QObject* obj, QEvent* event) override;

private slots:
    void onCharSent(int index);
    void applyPracticeTint(bool on);
    void onSpeedChanged(int wpm);
    void onTransmissionCancelled();

private:
    void buildSendView();
    void buildSetupView();
    void showSendView();
    void showSetupView();
    void sendBuffer(const TxController::Input* input = nullptr, const QString& capturedText = {});
    void sendButtonClicked(const TxController::Input* input = nullptr, const QString& capturedText = {});
    void resendText(const QString& text);
    void clearHistory();
    void appendHistoryBubble(const QString& rawText);
    void onKeyPress(const QString& text);
    void sendMacro(int index, const TxController::Input* input = nullptr);
    void syncDxCallEdit();
    std::function<std::shared_ptr<TxController>()> m_txControllerProvider;

    CwxModel*       m_model{nullptr};
    QLabel*         m_titleLabel{nullptr};
    QLineEdit*      m_dxCallEdit{nullptr};
    QPushButton*    m_dxCallClearBtn{nullptr};

    QStackedWidget* m_stack{nullptr};

    // Send/Live view
    QWidget*        m_sendPage{nullptr};
    QScrollArea*    m_historyScroll{nullptr};
    QWidget*        m_historyContainer{nullptr};
    QVBoxLayout*    m_historyLayout{nullptr};
    QTextEdit*      m_textEdit{nullptr};     // input area at bottom
    int             m_sendStartIndex{0};     // cumulative index offset for highlighting

    // In-flight bubble tracking — manual sends and macro fires both
    // populate these.  A single pending pointer is the v1 scope; the
    // queue-based <radio_index>,<block> mapping from CWX.cs:54-83 is
    // out of scope for the contest workflow (one macro at a time). (#3146)
    CwxBubble*      m_pendingBubble{nullptr};
    int             m_pendingStartIndex{-1};
    QString         m_pendingText;

    // Setup view
    QWidget*        m_setupPage{nullptr};
    QWidget*        m_setupTopRowWidget{nullptr};
    QLabel*         m_delayLabel{nullptr};
    QLabel*         m_stepLabel{nullptr};
    QGridLayout*    m_macroGrid{nullptr};
    QPushButton*    m_macroButtons[12]{};
    QTextEdit*      m_macroEdits[12]{};
    QLabel*         m_setupLegend{nullptr};
    QSpinBox*       m_delaySpin{nullptr};
    QSpinBox*       m_speedStepSpin{nullptr};
    DeferredSettingsWrites m_pendingSpeedStepWrite;
    QPushButton*    m_qskBtn{nullptr};
    int             m_macroSlotCount{12};
    int             m_maxMacroChars{0};
    bool            m_supportsSpeedStep{true};
    bool            m_shortcutsEnabled{false};

    // Bottom bar
    QPushButton*    m_sendBtn{nullptr};
    QPushButton*    m_liveBtn{nullptr};
    QPushButton*    m_practiceBtn{nullptr};
    QPushButton*    m_setupBtn{nullptr};
    QSpinBox*       m_speedSpin{nullptr};

    std::function<QString()> m_txModeProvider;
    std::function<bool()>    m_transmittingProvider;

    // F1-F12 + ESC shortcuts — enabled by MainWindow based on the active
    // slice's mode so they fire regardless of panel visibility, while
    // staying mutually exclusive with DvkPanel's F1-F12 set to avoid Qt
    // shortcut ambiguity (#2464, #2582).
    QVector<QShortcut*> m_shortcuts;
};

} // namespace AetherSDR

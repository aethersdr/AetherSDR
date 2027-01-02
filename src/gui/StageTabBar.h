#pragma once

#include <QFrame>
#include <QVector>

#include <functional>

class QButtonGroup;
class QCheckBox;
class QEvent;
class QHBoxLayout;
class QObject;
class QPushButton;
class QVBoxLayout;

namespace AetherSDR {

// Vertical stage column shared by AetherRX and AetherTX: per row a drag grip,
// a page tab and an enable checkbox. Audio-agnostic; the host declares stages
// and answers enabled/order queries. Non-chain rows (NR ahead, output meter
// after) have no grip, optionally no checkbox, and keep their declared position.
// Neighboring ones share a pair of bars where the grips would be.
class StageTabBar : public QFrame {
    Q_OBJECT

public:
    // What the host must answer for the bar to do its job. All are called on
    // the GUI thread, and may be called often — the enable poll runs at a few
    // hertz while the window is visible.
    struct Host {
        // Is `id` part of the reorderable chain? False pins the row where it
        // was declared and gives it no grip.
        std::function<bool(int)>                   isChainStage;
        // Current enable state, and how to change it. A null setter means the
        // row shows no checkbox at all.
        std::function<bool(int)>                   stageEnabled;
        std::function<void(int, bool)>             setStageEnabled;
        // The chain order as ids, and how to commit a new one.
        std::function<QVector<int>()>              chainOrder;
        std::function<void(const QVector<int>&)>   commitChainOrder;
    };

    // `objectPrefix` namespaces every row's object and accessible names —
    // "aetherRx" gives aetherRxTabGate, aetherRxEnableGate, aetherRxGripGate.
    // Both windows carry tabs called Gate, EQ, Tube and so on, so without a
    // prefix the automation bridge resolves a name to whichever window it
    // finds first and refuses it as hidden.
    explicit StageTabBar(const QString& objectPrefix, QWidget* parent = nullptr);

    void setHost(Host host);

    // Declare a stage. `id` is the host's own enum value; the bar only ever
    // hands it back. Order of calls is the initial top-to-bottom order.
    void addStage(int id, const QString& label, bool wantsCheckbox = true);

    // Park a widget at the foot of the column, above the footer button. The
    // bar takes no interest in what it is — the transmit window puts its MIC
    // and TX indicators here.
    void addFooterWidget(QWidget* w);

    // Park a checkable button at the foot of the column, in call order with
    // the other footer entries. Drawn as a stage tab so the column keeps one
    // look, but checked means "engaged" rather than "selected", so it is not
    // in the tab group and carries its own checked colour. The caller owns
    // what it means — both windows put BYPASS here, beside the Settings gear.
    // Returns the button for wiring and for mirroring state.
    QPushButton* addFooterToggle(const QString& label, const QString& objectName,
                                 const QString& tooltip);

    // Several such toggles side by side on one row, sharing its width
    // equally — the REC / PLAY pair in both windows. Returned in call order.
    //
    // The accent is the toggle's colour family: amber is the warning look
    // BYPASS wears, red and green are the docked chain applet's record and
    // play, so the same state looks the same wherever it appears.
    enum class Accent { Amber, Red, Green };
    struct FooterToggle {
        QString label;
        QString objectName;
        QString tooltip;
        Accent  accent{Accent::Amber};
    };
    QVector<QPushButton*> addFooterToggleRow(const QVector<FooterToggle>& toggles);

    // The gear that opens Settings, in both windows. Icon-only, one tab
    // high and square, and it leads the most recent toggle row -- BYPASS's,
    // in both windows -- so the two share a line with the gear on the left;
    // with no toggle row yet it gets a row of its own, left-aligned.
    // `accessibleName` is what a screen reader says for it, since the glyph
    // says nothing.
    void addFooterGearButton(const QString& accessibleName, const QString& objectName,
                             const QString& tooltip);

    // The drag payload type this column emits and accepts. Private to the
    // window: see the note in StageTabBar.cpp. Exposed so a test can cross
    // the two bars' real types rather than a copy of the formula, which
    // would pass whether or not they are actually distinct.
    QString dragMimeType() const { return m_mime; }

    // Mark a stage as run elsewhere (AetherTX: by the radio's own modulator).
    // The row stays where it is, dimmed, with `note` as its second line and
    // `reason` on the accessible channel of the tab; `boxHint` describes what
    // its enable box would do. The box stays usable. Empty `note` restores it.
    void setStageNote(int id, const QString& note, const QString& reason,
                      const QString& boxHint);
    [[nodiscard]] QString stageNote(int id) const;
    // What the stage does, in a line, where the label does not say it: the
    // tab's tooltip, and its accessible description while no note stands.
    void setStageHint(int id, const QString& hint);
    // Dim and lock a stage's enable box. Its reason goes in setStageNote().
    void setStageAvailable(int id, bool available);
    // Takes a stage's row away, for a radio that hasn't got it.
    void setStageShown(int id, bool shown);
    [[nodiscard]] bool isStageShown(int id) const;

    // Keep `entries` stage rows and the footer inside the column at any height:
    // where it is too short for rows of the usual height they become lower, all
    // alike. Counts more than are declared, to leave room for a stage to come.
    // Without it, rows keep their height.
    void fitRows(int entries);

    void setCurrentStage(int id);
    int  currentStage() const;

    // Pull every checkbox from the host, and re-lay the rows out if the host's
    // chain order has changed behind the bar's back (the chain strip can
    // reorder too). Cheap enough to call on a timer; no-ops when nothing moved.
    void refreshFromHost();

signals:
    void stageSelected(int id);
    void footerButtonClicked();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    bool event(QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

private:
    void beginFooter();
    void dropStageAt(int movedId, int y);
    void moveStageBy(int id, int direction);
    void relayoutRows();
    [[nodiscard]] QString sheet() const;
    void refitRows();

    QString       m_prefix;
    // Drag payload type, private to this window -- see stageMimeFor().
    QString       m_mime;
    bool          m_footerStarted{false};
    Host          m_host;
    QButtonGroup* m_group{nullptr};
    QVBoxLayout*  m_rows{nullptr};
    // The most recent toggle row's layout, for the gear to join.
    QHBoxLayout*  m_lastToggleRow{nullptr};
    QPushButton*  m_gear{nullptr};
    QVector<QWidget*> m_footerWidgets;
    int           m_toggleRows{0};
    int           m_fitEntries{0};    // 0: rows keep their height
    int           m_rowHeight{0};     // 0: as the chrome sheet has it

    struct Row {
        int        id{-1};
        QWidget*   row{nullptr};
        QCheckBox* check{nullptr};
        QWidget*   grip{nullptr};
        QWidget*   indent{nullptr};   // stands in for an absent grip
        QString    label;
        QString    note;
        QString    hint;
    };
    QVector<Row> m_stages;
    QVector<int> m_laidOut;
    bool         m_syncing{false};
};

} // namespace AetherSDR

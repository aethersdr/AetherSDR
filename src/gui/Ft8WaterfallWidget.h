// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#pragma once
// FT8/FT4 tool: the FT8 window's audio waterfall.
// The configured range (default 100-3100 Hz) across, time running down (newest at the top), a dashed line and
// the UTC time at each 15 s slot boundary, and each decoded sender's callsign
// drawn on its signal once jt9 has decoded it. A busy slot has more calls than
// fit side by side, so labels stack in rows down the slot's traces (calls to
// me first, then CQs, then the strongest); a signal left without room gets a
// tick, and hovering over any signal lists the calls on it. A bracket on the
// frequency scale strip above the plot mark the Rx audio offset (green). A click on the strip or the plot sets it.

#include "models/Ft8Mode.h"
#include "models/Ft8ToolConfig.h"

#include <QColor>
#include <QImage>
#include <QString>
#include <QVector>
#include <QMap>
#include <QWidget>

#include <array>
#include <deque>
#include <vector>

namespace AetherSDR {

class Ft8WaterfallWidget : public QWidget {
    Q_OBJECT
public:
    explicit Ft8WaterfallWidget(QWidget* parent = nullptr);

    enum class LabelKind { Other, Cq, ToMe };

    // One spectrum line from Ft8ReceiveModel::spectrumLine (bins at binHz).
    void addLine(qint64 utcMs, const QVector<float>& db, double binHz);
    // A decoded sender, drawn on its signal: the slot it was sent in and its
    // audio offset (the lowest tone; an FT8 signal is 50 Hz wide). `kind` only
    // decides which labels the filter keeps and their order; the label is drawn
    // in `color` (the highlight classifier's), or in the plain color if invalid.
    // `color` and `rule` (its name, for the tooltip) are the highlight rule's; both empty without one.
    void addLabel(qint64 slotStartMs, int hz, int snr, const QString& call, LabelKind kind,
                  const QColor& color = QColor(), const QString& rule = QString());
    // A label's color: the rule's, made readable on the label's box; with no rule, the decode tables' text color
    // (color.canon.ink), so a decode no rule matched reads alike in Band activity and here.
    static QColor labelColor(const QColor& ruleColor);
    // An SNR as every part of the window shows it: +12, 0, -7. WSJT-X shows no plus sign.
    static QString snrText(int snr) { return (snr > 0 ? QStringLiteral("+") : QString()) + QString::number(snr); }
    void clear();
    void clearLabels();   // the callsign labels only, the image stays
    // Range, time span, palette, levels and label options. A change of range
    // or span clears the image (the labels stay). A palette recolors the whole
    // history at once (the image holds colormap indices); a levels change
    // applies to new rows only, as in WSJT-X.
    void setConfig(const Ft8ToolConfig::Waterfall& config);

    // FT8 (15 s slots, a 50 Hz signal) or FT4 (7.5 s slots, 83 Hz): the slot lines, the labels'
    // band in the slot and the Rx bracket's width follow it. A new mode drops the labels.
    void setMode(Ft8Mode mode);
    // The band the slice is on now (empty: none). Each slot keeps the band it started on, drawn above its time.
    void setBand(const QString& band);
    QString slotBand(qint64 slotStartMs) const { return m_slotBands.value(slotStartMs); }
    Ft8Mode mode() const { return m_mode; }

    // The Rx offset marker, drawn on the frequency scale strip: a bracket one signal wide (50 Hz FT8, 83 Hz FT4) from `hz`.
    void setRxOffset(int hz);
    int rxOffset() const { return m_rxHz; }
    // When off, a click does nothing (WSJT-X's "Disable clicks on waterfall");
    // Alt+click still sets the offset, as in WSJT-X.
    void setClicksEnabled(bool enabled);

    QSize sizeHint() const override { return {620, 320}; }

    // A line was left out because we were transmitting. The time until the next line is cut out of the time scale, not drawn as blank rows,
    // so the waterfall carries on where it stopped and slot lines, times and labels stay true.
    void pauseForTransmit() { m_pausePending = true; }
    // How far back from the newest row a time is drawn, in ms of the time scale (paused time left out).
    qint64 shownMs(qint64 utcMs) const;
    qint64 msForShown(qint64 shown) const;   // the inverse: the time drawn `shown` ms of time scale back
signals:
    // A click on the plot: the audio offset under the pointer, rounded to a whole Hz and kept inside the
    // range.
    void rxOffsetClicked(int hz);

protected:
    bool event(QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    QRect plotRect() const;
    double xForHz(double hz) const;
    double yForMs(qint64 utcMs) const;
    void pushRow(const QVector<float>* db, double binHz);
    void rebuildLut();

    bool labelShown(LabelKind kind) const;

    static constexpr double kColumnHz = 3.125;
    static constexpr qint64 kRowMs = 160;

    Ft8ToolConfig::Waterfall m_cfg;
    int m_lowHz = 100;
    int m_highHz = 3100;
    int m_rxHz = 1500;
    bool m_clicksEnabled = true;
    Ft8Mode m_mode = Ft8Mode::Ft8;
    int m_columns = 960;                      // kColumnHz each
    QString m_band;
    QMap<qint64, QString> m_slotBands;        // slot start (ms) -> the band it started on
    int m_rows = 750;                         // kRowMs each: 120 s, eight slots
    double m_floorAlpha = 0.05;               // per row

    QImage m_image;                           // Indexed8 colormap indices, row 0 = newest
    qint64 m_newestMs = 0;                    // time of row 0
    double m_floorDb = -100.0;                // running noise floor
    bool m_haveFloor = false;
    std::array<QRgb, 256> m_lut{};

    struct Label {
        qint64 slotStartMs;
        int hz;
        int snr;
        QString call;
        LabelKind kind;
        QColor color;
        QString rule;
        mutable QRect box;   // where it was last drawn; null for a tick
    };
    std::deque<Label> m_labels;
    bool m_pausePending = false;       // a line was left out for a transmission
    std::vector<std::pair<qint64, qint64>> m_pauses;   // paused (start, end] spans, oldest first   // the release that ends a label double-click is not an Rx click
};

} // namespace AetherSDR

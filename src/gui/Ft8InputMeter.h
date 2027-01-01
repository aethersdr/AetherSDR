// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#pragma once
// FT8/FT4 tool: the input level meter, WSJT-X's signal meter (widgets/meterwidget.cpp,
// signalmeter.cpp) drawn horizontally. It shows the level of the audio the decoder is fed: a bar from 0 to 90 dB, a
// marker at the highest of the last 10 readings, and the reading as text. The bar is red when the peak may clip, yellow
// when the level is too low and green otherwise. The bar moves with AetherSDR's meter ballistics (MeterSmoother); the
// text, the marker and the color go by the readings themselves.

#include "MeterSmoother.h"

#include <QColor>
#include <QElapsedTimer>
#include <QString>
#include <QTimer>
#include <QWidget>

#include <array>

namespace AetherSDR {

class Ft8InputMeter : public QWidget {
    Q_OBJECT
public:
    enum class Level { Good, TooLow, Clipping };

    explicit Ft8InputMeter(QWidget* parent = nullptr);

    // One reading from the model: the block's mean level and its peak, in dB (WSJT-X's px and pxmax).
    void setLevel(float pxDb, float pxMaxDb);

    float reading() const { return m_px; }
    // The highest of the last 10 readings: where the marker is, and what "too low" judges.
    float peakHold() const;
    // WSJT-X's rule: red above 85 dB peak (clipping), yellow while the 10-reading peak is under 15 dB, else green.
    static Level levelFor(float peakHoldDb, float pxMaxDb);
    Level state() const { return levelFor(peakHold(), m_pxMax); }
    QColor barColor() const;
    QColor markerColor() const;
    // "%d dB" of the reading rounded to the nearest dB.
    static QString readingText(float pxDb);
    QString readingText() const
    {
        const QString db = readingText(m_px);
        if (state() == Level::Clipping) { return tr("%1 CLIP").arg(db); }
        if (state() == Level::TooLow) { return tr("%1 LOW").arg(db); }
        return db;
    }

    static constexpr float kMaxDb = 90.0f;
    static constexpr int kPeakCount = 10;

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    float m_px = 0.0f;
    float m_pxMax = 0.0f;
    std::array<float, kPeakCount> m_recent{};
    int m_next = 0;
    MeterSmoother m_smooth;   // the bar's length, 0 to 1
    QTimer m_animTimer;
    QElapsedTimer m_animElapsed;
};

} // namespace AetherSDR

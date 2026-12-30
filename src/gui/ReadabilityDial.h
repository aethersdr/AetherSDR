#pragma once

#include "GuardedSlider.h"
#include "core/dsp/ClarityLive.h"

#include <QElapsedTimer>
#include <QPixmap>
#include <QPolygonF>

#include <array>
#include <functional>

class QTimer;

namespace AetherSDR {

// AetherTX Readability's control: a slider from Natural to Pile-up drawn as an
// arc, around a live view of what the stage does to the voice. The ribbon is
// one point per band, its height the gain on that band now, its light the
// band's own voice; the outer ring is the SSB envelope against the stage's
// ceiling. Nothing moves that is not a reading (Source): without speech it
// settles into a still arc.
//
// To the keyboard, the wheel and a screen reader it is a slider and nothing
// else. It repaints at most every kFrameMs, only while visible, running and
// hearing speech; otherwise it looks for speech every kWatchMs, unpainted, and
// while hidden or not running it has no timer.
class ReadabilityDial : public GuardedSlider {
    Q_OBJECT

public:
    static constexpr int kFrameMs = 33;
    static constexpr int kWatchMs = 200;

    struct Source {
        std::function<bool(ClarityLive&)> live;
        std::function<float()> takeEnvelopeDb;  // highest since the last call, 0 at the ceiling
    };

    explicit ReadabilityDial(QWidget* parent = nullptr);

    void setSource(Source source);
    // Whether the stage is in the audio. Not running, the dial is dormant.
    void setRunning(bool running);
    // The audio band the frequency scale spans until the first reading.
    void setBand(int lowHz, int highHz);
    // Reduced motion shows the readings without trails or glides. Follows the
    // OS; public so a test can apply one the platform does not report.
    void setMotionPreference(Qt::MotionPreference preference);

    // "75 percent, toward Pile-up"
    [[nodiscard]] QString spokenValue() const;
    [[nodiscard]] bool isPolling() const;    // a timer runs
    [[nodiscard]] bool isAnimating() const;  // it repaints

    // Takes a reading at `nowMs`; the timer calls it.
    void frame(qint64 nowMs);

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void changeEvent(QEvent* event) override;
    void focusInEvent(QFocusEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void sliderChange(SliderChange change) override;

private:
    static constexpr int kTrail = 7;

    struct Geometry {
        QPointF center;
        double radius{0.0};
        [[nodiscard]] QPointF at(double degrees, double r) const;
        [[nodiscard]] QRectF circle(double r) const;
    };
    struct Palette;

    [[nodiscard]] Geometry geometryFor(const QSizeF& size) const;
    [[nodiscard]] Palette palette() const;
    [[nodiscard]] double angleForHz(double hz) const;
    [[nodiscard]] int samplesPerBand() const;
    [[nodiscard]] QPolygonF ribbon(const Geometry& g) const;
    [[nodiscard]] bool lit() const { return m_running && isEnabled(); }
    void setValueFromPoint(const QPointF& point);
    void updateTimer();
    void settle();
    void renderBackdrop();
    void renderGlow(const Palette& c, double radius);
    void paintField(QPainter& p, const Geometry& g, const Palette& c);
    void paintEnvelope(QPainter& p, const Geometry& g, const Palette& c) const;

    Source m_source;
    QTimer* m_timer{nullptr};
    QElapsedTimer m_clock;
    bool m_running{false};
    bool m_motionReduced{false};
    bool m_hearing{false};

    std::uint32_t m_hops{0};
    qint64 m_lastSpeechMs{-1};
    int m_bands{0};
    int m_lowHz{0};
    int m_highHz{0};
    std::array<float, ClarityLive::kMaxBands> m_hz{};
    std::array<float, ClarityLive::kMaxBands> m_gainDb{};
    std::array<float, ClarityLive::kMaxBands> m_light{};  // 0..1
    float m_envelope{0.0f};                               // 0..1 of the ring
    float m_peak{0.0f};
    qint64 m_peakMs{0};
    std::array<QPolygonF, kTrail> m_trail;
    int m_trailAt{0};

    // Everything that does not move, for one size, value and state.
    QPixmap m_backdrop;
    QPixmap m_glow;
    bool m_backdropStale{true};
};

}  // namespace AetherSDR

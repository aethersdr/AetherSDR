#pragma once

#include "StageLight.h"

#include <QElapsedTimer>
#include <QList>
#include <QPixmap>
#include <QWidget>

#include <span>

class QTimer;

namespace AetherSDR {

// The picture on a stage page of AetherTX or AetherRX: what the stage is doing to the voice
// right now. The base owns what the pictures share: when they move, what is
// drawn once and kept, the colors, and the few strokes of light they are made
// of. A subclass reads its stage in advance() and draws in paintStill() and
// paintLive().
//
// It repaints only while visible, running (see listensWhenOff()) and hearing audio, at most every
// kFrameMs. Resting, it looks for audio as often but paints nothing, so that
// the first sound after a silence shows at once; covered, every kWatchMs; and
// otherwise it has no timer.
//
// Cyan is what goes into the stage, mint what comes out, gold a peak.
class StageView : public QWidget {
    Q_OBJECT

public:
    static constexpr int kFrameMs = 33;
    static constexpr int kWatchMs = 200;

    // What stands above a picture's field, so that the meters beside it line up.
    static constexpr int kTopInset = 17;

    explicit StageView(QWidget* parent = nullptr);

    // Whether the stage is in the audio. Not running, the picture is dormant.
    void setRunning(bool running);
    [[nodiscard]] bool isRunning() const { return m_running; }
    // The stage works on received audio, not on the operator's voice.
    virtual void setReceiving(bool receiving);
    [[nodiscard]] bool isReceiving() const { return m_receiving; }
    // Reduced motion shows the readings without trails or glides. Follows the
    // OS; public so a test can apply one the platform does not report.
    void setMotionPreference(Qt::MotionPreference preference);

    [[nodiscard]] bool isPolling() const;    // a timer runs
    [[nodiscard]] bool isAnimating() const;  // it repaints

    // Takes a reading at `nowMs`; the timer calls it.
    void frame(qint64 nowMs);
    // Redraws if the stage's settings changed. The page's tick calls it.
    void syncSettings();

    // What the picture shows, in words, for a screen reader.
    [[nodiscard]] virtual QString spokenState() const = 0;

protected:
    using Palette = stagelight::Palette;

    // Takes a reading. True while there is something to show: audio, or a
    // picture on its way back to rest. At rest it is asked just as often: look
    // at the level (sounds()) before computing anything from it.
    virtual bool advance(qint64 nowMs) = 0;
    // Whether the picture still shows the voice while the stage is off.
    [[nodiscard]] virtual bool listensWhenOff() const { return false; }
    // Whether frames are wanted now. A picture of sound has to look for it; one
    // that is told when it changes wants frames only while it moves, and calls
    // updateTimer() when it starts.
    [[nodiscard]] virtual bool wantsFrames() const { return true; }
    void updateTimer();
    // Back to the resting picture.
    virtual void settle() = 0;
    // True, once, when a setting that shows in the picture changed.
    virtual bool takeSettingsChange() = 0;
    // What only a setting, the size or the theme changes. Drawn once and kept.
    virtual void paintStill(QPainter& p, const Palette& c) = 0;
    virtual void paintLive(QPainter& p, const Palette& c) = 0;

    // Whether these samples can put anything above `floorDb` in a spectrum of
    // them.
    [[nodiscard]] static bool sounds(std::span<const float> samples, float floorDb);

    void invalidateStill();
    [[nodiscard]] bool isHearing() const { return m_hearing; }
    [[nodiscard]] bool isMotionReduced() const { return m_motionReduced; }
    // From one reading toward the next, by `up` or `down` of the way; there at
    // once from rest, so that a picture starts at what is measured, and with
    // reduced motion.
    [[nodiscard]] float toward(float from, float to, float up, float down) const;

    // The dark field a picture sits in, its light around `bloomAt`.
    void drawField(QPainter& p, const Palette& c, const QRectF& rect, const QPointF& bloomAt) const;
    // A soft dot of light.
    void drawGlow(QPainter& p, const QPointF& at, double opacity, bool output = false) const;
    // A large number with its unit, and what it counts under it. `box` is
    // filled from the left.
    void drawNumeral(QPainter& p, const Palette& c, const QRectF& box, const QString& number,
                     const QString& unit, const QString& caption) const;

    // Names lines of light in place: each with a stroke of its color, side by
    // side in the middle of `rect`. Where they do not fit, the short names.
    struct Key {
        QString text;
        QString brief;
        QColor color;
        double width{2.0};  // as its line is drawn
    };
    void drawKeys(QPainter& p, const Palette& c, const QRectF& rect,
                  const QList<Key>& keys) const;

    void paintEvent(QPaintEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void changeEvent(QEvent* event) override;

private:
    void renderStill(const Palette& c);

    QTimer* m_timer{nullptr};
    QElapsedTimer m_clock;
    bool m_running{false};
    bool m_receiving{false};
    bool m_hearing{false};
    bool m_motionReduced{false};

    QPixmap m_still;
    QPixmap m_glowIn;
    QPixmap m_glowOut;
    bool m_stillStale{true};
};

}  // namespace AetherSDR

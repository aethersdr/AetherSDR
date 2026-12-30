#pragma once

#include "ClientCfcCurveWidget.h"
#include "StageView.h"

#include "core/ClientCfc.h"

#include <QPixmap>

#include <array>
#include <vector>

namespace AetherSDR {

class LightCfcCurve;

// The picture on AetherTX's CFC page. The white curve is how far quiet sound
// is lifted at each pitch, the mint one the EQ that follows. The voice stands
// under the 0 line, which is where the CFC holds it, and the pale light above
// it is what the curve and Pre-comp make of it. Gold hangs from the curve by
// as much of the lift as is being held back there, on the curves' dB scale.
//
// The voice is measured, and the gold is the stage's own rule applied to it,
// never more than the stage reports. The points are grabbed on the curve widget the
// docked applet uses, which lies over the picture and paints nothing.
class CfcView final : public StageView {
    Q_OBJECT

public:
    explicit CfcView(QWidget* parent = nullptr);
    ~CfcView() override;

    [[nodiscard]] ClientCfcCurveWidget* curve() const;
    void setCfc(ClientCfc* cfc);

    // What the picture shows at `hz`: the voice against the level loud sound
    // is held to, and how much of the lift is held back, both in dB.
    [[nodiscard]] float voiceDb(double hz) const;
    [[nodiscard]] float heldDb(double hz) const;
    [[nodiscard]] double xFor(double hz) const;
    [[nodiscard]] double yForGain(double db) const;
    [[nodiscard]] double yForVoice(double db) const;

    [[nodiscard]] QString spokenState() const override;
    QSize sizeHint() const override { return {420, 220}; }
    QSize minimumSizeHint() const override { return {160, 110}; }

protected:
    bool advance(qint64 nowMs) override;
    void settle() override;
    bool takeSettingsChange() override;
    void paintStill(QPainter& p, const Palette& c) override;
    void paintLive(QPainter& p, const Palette& c) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    struct Settings {
        std::vector<ClientCfc::Band> bands;
        int selected{-1};
        bool postEq{false};
        float precompDb{0.0f};
        bool operator==(const Settings&) const = default;
    };

    [[nodiscard]] QRectF plot() const;
    // The point of the live readings at `hz`.
    [[nodiscard]] static std::size_t pointAt(double hz);
    // How far quiet sound comes up at `hz`: the curve and Pre-comp.
    [[nodiscard]] double liftDb(double hz) const;
    void paintCurves(QPainter& p, const Palette& c) const;

    ClientCfc* m_cfc{nullptr};
    LightCfcCurve* m_curve{nullptr};
    Settings m_set;
    QPixmap m_front;  // the curves, over what moves

    std::array<float, CfcLive::kPoints> m_voice;
    std::array<float, CfcLive::kPoints> m_held;
    std::uint32_t m_frames{0};
    qint64 m_flowMs{0};
    qint64 m_numberMs{0};
    float m_number{0.0f};  // the most held back, as printed
    float m_highest{0.0f};
    int m_numberAt{0};     // and at which point
    int m_highestAt{0};
};

}  // namespace AetherSDR

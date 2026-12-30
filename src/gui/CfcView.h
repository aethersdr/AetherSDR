#pragma once

#include "ClientCfcCurveWidget.h"
#include "StageView.h"

#include "core/ClientCfc.h"

#include <array>
#include <vector>

namespace AetherSDR {

class LightCfcCurve;

// The picture on AetherTX's CFC page: on top what the stage makes of the voice,
// under it the two curves that say how.
//
// On top, cyan is the voice going in and mint the voice coming out, pitch by
// pitch on one scale. The dashed line is where holding back starts: 0 less the
// compression curve and Pre-comp. What rises over it is gold, and as high as
// it is held back. Under the line the voice only moves by all of the gains
// together, so mint runs beside cyan there and along the line above.
//
// The voice going in is measured; the rest is the stage's own rule applied to
// it, the gold never more than the stage reports. The points are grabbed on
// the curve widget the docked applet uses, which lies over the lower part and
// paints nothing.
class CfcView final : public StageView {
    Q_OBJECT

public:
    explicit CfcView(QWidget* parent = nullptr);
    ~CfcView() override;

    [[nodiscard]] ClientCfcCurveWidget* curve() const;
    void setCfc(ClientCfc* cfc);

    // What the picture shows at `hz`, in dB: the voice in and out, what is
    // held back of it, and the level where that starts.
    [[nodiscard]] float voiceDb(double hz) const;
    [[nodiscard]] float outputDb(double hz) const;
    [[nodiscard]] float heldDb(double hz) const;
    [[nodiscard]] double limitDb(double hz) const;
    // How far sound under that level comes up, or down.
    [[nodiscard]] double quietDb(double hz) const;
    [[nodiscard]] double xFor(double hz) const;
    [[nodiscard]] double yForGain(double db) const;
    [[nodiscard]] double yForVoice(double db) const;

    [[nodiscard]] QString spokenState() const override;
    QSize sizeHint() const override { return {420, 220}; }
    QSize minimumSizeHint() const override { return {160, 150}; }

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
        float postDb{0.0f};
        bool operator==(const Settings&) const = default;
    };

    [[nodiscard]] QRectF result() const;  // the upper part
    [[nodiscard]] QRectF curves() const;  // the lower
    [[nodiscard]] float heldAt(std::size_t point) const;
    // The quiet sound's gain over the voice's range, as printed.
    [[nodiscard]] QString quietText(bool* up, bool* down) const;
    // The point of the live readings at `hz`.
    [[nodiscard]] static std::size_t pointAt(double hz);
    void paintCurves(QPainter& p, const Palette& c) const;

    ClientCfc* m_cfc{nullptr};
    LightCfcCurve* m_curve{nullptr};
    Settings m_set;

    std::array<float, CfcLive::kPoints> m_voice;
    std::array<float, CfcLive::kPoints> m_reported;  // the most the stage held back lately
    std::uint32_t m_frames{0};
    qint64 m_flowMs{0};
    qint64 m_numberMs{0};
    float m_number{0.0f};  // the most held back, as printed
    float m_highest{0.0f};
    int m_numberAt{0};     // and at which point
    int m_highestAt{0};
};

}  // namespace AetherSDR

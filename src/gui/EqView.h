#pragma once

#include "ClientEqEditorCanvas.h"
#include "ClientEqFftAnalyzer.h"
#include "ClientEqOutputFader.h"
#include "EqRowColors.h"
#include "StageView.h"

#include "core/ClientEq.h"

#include <QPixmap>

#include <vector>

namespace AetherSDR {

class LightEqCanvas;

// The picture on AetherTX's EQ page: the response as a ribbon of light, each
// band's share in its color, over the spectrum of the voice before and after.
// Both spectra are measured, from the same process() calls.
//
// The bands are grabbed on the editor canvas AetherRX and the docked applet
// use, which lies over the picture and paints nothing.
//
// While the EQ is off the voice alone still shows, in the resting colors, so
// that an operator can look at it before switching the EQ on.
class EqView final : public StageView {
    Q_OBJECT

public:
    explicit EqView(QWidget* parent = nullptr);
    ~EqView() override;

    [[nodiscard]] ClientEqEditorCanvas* canvas() const;
    void setEq(ClientEq* eq);
    void setReceiving(bool receiving) override;

    // The latest kFftSize samples at the EQ's place in the chain, for while it
    // is off and has no readings of its own.
    void offerVoice(const std::vector<float>& samples, double rate);

    // The response at `hz`, without the output gain.
    [[nodiscard]] float ribbonDb(float hz) const;
    // The spectrum drawn at `hz`, in dB.
    [[nodiscard]] float voiceInDb(float hz) const;
    [[nodiscard]] float voiceOutDb(float hz) const;

    [[nodiscard]] QString spokenState() const override;
    QSize minimumSizeHint() const override { return {160, 100}; }

    // The colors the rows above and below the picture share with it.
    [[nodiscard]] static EqRowColors rowColors(const stagelight::Palette& c);

protected:
    bool advance(qint64 nowMs) override;
    void settle() override;
    [[nodiscard]] bool listensWhenOff() const override { return true; }
    bool takeSettingsChange() override;
    void paintStill(QPainter& p, const Palette& c) override;
    void paintLive(QPainter& p, const Palette& c) override;
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    struct Settings {
        int count{0};
        std::array<ClientEq::BandParams, ClientEq::kMaxBands> bands;
        ClientEq::FilterFamily family{ClientEq::FilterFamily::Butterworth};
        int selected{-1};
        int filterLowHz{0};
        int filterHighHz{0};
        QString reference;
        bool holdsPeaks{false};
    };

    // The part above the band plan.
    [[nodiscard]] QRectF plot() const;
    [[nodiscard]] QPolygonF spectrum(const std::vector<float>& bins) const;
    bool advanceWhileOff(qint64 nowMs);
    [[nodiscard]] bool showsVoice() const;
    void paintRibbon(QPainter& p, const Palette& c) const;
    void paintNodes(QPainter& p, const Palette& c) const;
    void paintFrequencies(QPainter& p, const Palette& c) const;

    ClientEq* m_eq{nullptr};
    LightEqCanvas* m_canvas{nullptr};
    Settings m_set;
    QPixmap m_front;   // the ribbon and the nodes, over the spectra
    bool m_rebuilt{false};

    ClientEqFftAnalyzer m_in;
    ClientEqFftAnalyzer m_out;
    std::vector<float> m_inBins;    // smoothed as the operator chose
    std::vector<float> m_ordered;   // one snapshot, oldest sample first
    bool m_offered{false};          // m_ordered came through offerVoice()
    double m_rate{48000.0};
    double m_offeredRate{48000.0};
    quint32 m_frames{0};
    qint64 m_flowMs{0};
    float m_inDb{-120.0f};
    float m_outDb{-120.0f};
};

// The output fader in the picture's light: the level on the meter's scale, the
// gain as the handle.
class LightEqOutputFader final : public ClientEqOutputFader {
public:
    using ClientEqOutputFader::ClientEqOutputFader;

protected:
    void paintEvent(QPaintEvent* event) override;
};

}  // namespace AetherSDR

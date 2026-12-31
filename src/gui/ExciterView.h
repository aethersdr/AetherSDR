#pragma once

#include "ClientEqFftAnalyzer.h"
#include "StageView.h"

#include "core/ClientPudu.h"

#include <array>
#include <memory>
#include <vector>

namespace AetherSDR {

// The picture on AetherTX's Exciter page: the voice hangs under a line, and
// what the exciter adds rises over it, frequency for frequency and on the same
// scale. The two marks on the line are where Body ends and Clarity begins;
// they can be dragged.
//
// Both spectra are measured: the exciter hands over the dry signal and its two
// bands as it adds them.
class ExciterView final : public StageView {
    Q_OBJECT

public:
    explicit ExciterView(QWidget* parent = nullptr);

    void setExciter(ClientPudu* exciter);
    void setReceiving(bool receiving) override;

    // What is added, as a share of the voice, in percent of its level.
    [[nodiscard]] float addedPercent() const { return m_added; }
    [[nodiscard]] float bodyPercent() const { return m_body; }
    [[nodiscard]] float clarityPercent() const { return m_clarity; }
    // The bars at `hz`, in dB.
    [[nodiscard]] float voiceDb(double hz) const;
    [[nodiscard]] float addedDb(double hz) const;
    [[nodiscard]] double xFor(double hz) const;

    [[nodiscard]] QString spokenState() const override;
    QSize sizeHint() const override { return {420, 220}; }
    QSize minimumSizeHint() const override { return {160, 90}; }

signals:
    void bodyTuneChanged(float hz);
    void clarityTuneChanged(float hz);

protected:
    bool advance(qint64 nowMs) override;
    void settle() override;
    bool takeSettingsChange() override;
    void paintStill(QPainter& p, const Palette& c) override;
    void paintLive(QPainter& p, const Palette& c) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    static constexpr int kBars = 80;   // eight to an octave
    enum class Mark { None, Body, Clarity };

    struct Settings {
        float bodyHz{0.0f};
        float clarityHz{0.0f};
        bool operator==(const Settings&) const = default;
    };

    [[nodiscard]] QRectF field() const;
    [[nodiscard]] double lineY() const;
    [[nodiscard]] Mark markAt(const QPointF& pos) const;
    void readBars(const std::vector<float>& bins, std::array<float, kBars>& bars) const;

    ClientPudu* m_exciter{nullptr};
    Settings m_set;
    Mark m_drag{Mark::None};

    std::unique_ptr<ExciterLive> m_live;
    std::vector<float> m_ordered;
    ClientEqFftAnalyzer m_voiceFft;
    ClientEqFftAnalyzer m_addedFft;
    std::array<float, kBars> m_voiceBars;
    std::array<float, kBars> m_addedBars;
    double m_rate{48000.0};
    quint32 m_frames{0};
    qint64 m_flowMs{0};
    float m_added{0.0f};
    float m_body{0.0f};
    float m_clarity{0.0f};
};

}  // namespace AetherSDR

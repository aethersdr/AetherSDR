#pragma once

#include "StageView.h"

#include "core/txlinearity/TxLinearityTypes.h"

namespace AetherSDR {

// The two-tone test: two tones from the radio, and the distortion products
// that grow out of the noise beside them. Each product stands at its own
// frequency and level, with its number and the published limit for its order.
// The colors do not judge; the verdict is the page's sentence. While the test
// transmits, the picture is the time that is left.
class TxLinearitySpectrumView : public StageView {
    Q_OBJECT

public:
    explicit TxLinearitySpectrumView(QWidget* parent = nullptr);

    // Show a completed measurement. An invalid result clears the plot and
    // displays the refusal reason, because a stale trace next to a failed
    // measurement is how an operator ends up reading last run's numbers.
    void setResult(const txlin::LinearityResult& result);
    void clear();

    // The test without predistortion, behind the one with it.
    void setReferenceResult(const txlin::LinearityResult& result);
    void clearReferenceResult();

    struct Run {
        bool transmitting{false};
        qint64 remainingMs{0};   // of the time limit
        qint64 limitMs{0};
        int averages{0};
        int targetAverages{0};
        bool measured{false};    // the result shown is of this test

        bool operator==(const Run&) const = default;
    };
    void setRun(const Run& run);

    [[nodiscard]] QString spokenState() const override;
    QSize minimumSizeHint() const override { return {180, 130}; }

    // Where the picture puts things: Hz as in the result, dB from one tone.
    [[nodiscard]] double xFor(double hz) const;
    [[nodiscard]] double yFor(double db) const;

protected:
    bool advance(qint64) override { return false; }   // moves only when told
    void settle() override {}
    bool takeSettingsChange() override { return false; }
    void paintStill(QPainter& p, const Palette& c) override;
    void paintLive(QPainter& p, const Palette& c) override;

private:
    [[nodiscard]] QRectF plot() const;
    [[nodiscard]] double toneDb(const txlin::LinearityResult& result) const;
    void paintMessage(QPainter& p, const Palette& c, const QString& text) const;
    void paintSpectrum(QPainter& p, const Palette& c) const;
    void paintBeams(QPainter& p, const Palette& c) const;
    void paintRun(QPainter& p, const Palette& c) const;
    // Keyed, with nothing measured yet.
    [[nodiscard]] bool waiting() const { return m_run.transmitting && !m_run.measured; }

    txlin::LinearityResult m_result;
    txlin::LinearityResult m_reference;
    Run m_run;
    bool m_hasResult{false};
    bool m_hasReference{false};
    double m_centerHz{0.0};
    double m_spanHz{5000.0};    // to each side
    double m_floorDb{-90.0};    // the foot of the scale, from one tone
};

}  // namespace AetherSDR

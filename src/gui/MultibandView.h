#pragma once

#include "StageView.h"

#include "core/ClientMultiband.h"

#include <array>

namespace AetherSDR {

// The picture on AetherTX's Multiband page: the voice in its four parts, side
// by side over pitch. In each the voice stands up from the floor, and gold
// comes down on it from the top by as much as the band holds back, with the
// number over it.
//
// The voice is the level the band compares with its threshold, and the gold
// the compression it applied, Amount included; both are measured. They have a
// scale each: the voice -60 to 0 dB, the gold one that opens up the first few
// dB.
//
// The crossovers and the thresholds can be dragged; a click selects a band.
class MultibandView final : public StageView {
    Q_OBJECT

public:
    static constexpr int kBands = ClientMultiband::kBands;

    explicit MultibandView(QWidget* parent = nullptr);

    [[nodiscard]] static QString bandName(int band);

    void setMultiband(ClientMultiband* multiband);
    void setSelectedBand(int band);
    [[nodiscard]] int selectedBand() const { return m_selected; }

    // What the picture shows for a band, in dB.
    [[nodiscard]] float voiceDb(int band) const;
    [[nodiscard]] float heldDb(int band) const;
    // The held dB as the picture prints them.
    [[nodiscard]] float heldNumberDb(int band) const;
    // The level after the output gain, for the meter beside it.
    [[nodiscard]] float outputDb() const { return m_outputDb; }
    // Whether the band is in what REC and PLAY give to the operator.
    [[nodiscard]] bool isHeard(int band) const;

    // Where things are: a band's cell under its number, and a level in it.
    [[nodiscard]] QRectF cell(int band) const;
    [[nodiscard]] double crossoverX(int index) const;
    [[nodiscard]] double yForLevel(double db) const;
    [[nodiscard]] double yForHeld(double db) const;

    [[nodiscard]] QString spokenState() const override;
    QSize sizeHint() const override { return {420, 110}; }
    QSize minimumSizeHint() const override { return {160, 110}; }

signals:
    void bandPicked(int band);
    void crossoverDragged(int index, double hz);
    void thresholdDragged(int band, double db);
    // The picture prints new held dB.
    void numbersChanged();
    // The lines between the bands stand elsewhere.
    void linesMoved();

protected:
    bool advance(qint64 nowMs) override;
    void settle() override;
    bool takeSettingsChange() override;
    void paintStill(QPainter& p, const Palette& c) override;
    void paintLive(QPainter& p, const Palette& c) override;
    void resizeEvent(QResizeEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    // Solo as it is now, for the picture and for a screen reader.
    enum class Solo {
        Off,
        Listening,  // REC and PLAY give the soloed bands only
        OnAir,      // transmitting: every band goes out all the same
        StageOff,
    };
    struct Settings {
        std::array<float, ClientMultiband::kCrossovers> crossoverHz{};
        std::array<ClientMultiband::Band, kBands> bands{};
        std::array<bool, kBands> solo{};
        int selected{0};
        bool onAir{false};
        bool operator==(const Settings&) const = default;
    };
    struct Grab {
        enum What { Nothing, Crossover, Threshold, Cell } what{Nothing};
        int index{0};
        double off{0.0};  // from the mouse to the line
    };

    [[nodiscard]] QRectF field() const;
    [[nodiscard]] double xFor(double hz) const;
    [[nodiscard]] Grab grabAt(const QPointF& pos) const;
    [[nodiscard]] Solo solo() const;
    // A sentence about it, or nothing.
    [[nodiscard]] QString soloText(bool brief) const;
    void paintSolo(QPainter& p, const Palette& c) const;
    void paintKeys(QPainter& p, const Palette& c) const;

    ClientMultiband* m_multiband{nullptr};
    Settings m_set;
    int m_selected{0};
    Grab m_drag;

    struct Shown {
        float voiceDb{-120.0f};
        float heldDb{0.0f};
        float number{0.0f};  // the held dB as printed: steady enough to read
        float highest{0.0f};
    };
    std::array<Shown, kBands> m_shown;
    std::uint32_t m_hops{0};
    qint64 m_flowMs{0};
    qint64 m_numberMs{0};
    float m_outputDb{-120.0f};
    int m_unsoloed{0};  // readings in a row that a solo did nothing
    bool m_onAir{false};
};

}  // namespace AetherSDR

#pragma once

#include "StageView.h"

#include <array>
#include <cstdint>

namespace AetherSDR {

class ClientGate;

// The picture on AetherRX's Gate page: the received level of the last seconds
// against what the gate let through, and beside it, on the same scale, the
// curve that decides. The threshold can be dragged.
class GateView final : public StageView {
    Q_OBJECT

public:
    explicit GateView(QWidget* parent = nullptr);

    void setGate(ClientGate* gate);

    // The level that leaves for `inDb` while the gate is closed.
    [[nodiscard]] float passedDb(float inDb) const;

    [[nodiscard]] QString spokenState() const override;
    QSize minimumSizeHint() const override { return {220, 100}; }
    QSize sizeHint() const override { return {420, 190}; }

signals:
    void thresholdChanged(float db);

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
    static constexpr int kColumns = 120;  // four seconds
    static constexpr float kMinDb = -80.0f;

    struct Column {
        float in{kMinDb};
        float out{kMinDb};
    };
    struct Settings {
        float threshold{-40.0f};
        float hysteresis{2.0f};
        float ratio{2.0f};
        float floor{-15.0f};
        bool operator==(const Settings&) const = default;
    };

    [[nodiscard]] QRectF past() const;    // the last seconds
    [[nodiscard]] QRectF curve() const;   // input to output
    [[nodiscard]] double yOf(float db) const;
    [[nodiscard]] double xOf(float db) const;  // in the curve
    [[nodiscard]] bool overThreshold(const QPointF& pos) const;

    ClientGate* m_gate{nullptr};
    Settings m_set;
    std::uint32_t m_blocks{0};
    qint64 m_flowMs{0};
    std::array<Column, kColumns> m_columns{};
    int m_newest{kColumns - 1};
    int m_quietColumns{kColumns};
    float m_inDb{kMinDb};
    float m_outDb{kMinDb};
    float m_heldDb{0.0f};     // the most since the reading last changed
    float m_shownDb{0.0f};
    qint64 m_shownMs{0};
    bool m_open{false};
    bool m_drag{false};
};

}  // namespace AetherSDR

#pragma once

#include "StageView.h"

#include <array>
#include <cstdint>

namespace AetherSDR {

class AudioEngine;

// The picture on AetherRX's AGC page for AetherAGC: the received level of the
// last 12 seconds, what the AGC made of it, and the threshold as it stood.
class AetherAgcView final : public StageView {
    Q_OBJECT

public:
    explicit AetherAgcView(AudioEngine* audio, QWidget* parent = nullptr);

    [[nodiscard]] QString spokenState() const override;
    [[nodiscard]] float gainDb() const { return m_shownDb; }
    QSize minimumSizeHint() const override { return {220, 100}; }
    QSize sizeHint() const override { return {420, 190}; }

protected:
    bool advance(qint64 nowMs) override;
    void settle() override;
    bool takeSettingsChange() override { return false; }
    void paintStill(QPainter& p, const Palette& c) override;
    void paintLive(QPainter& p, const Palette& c) override;

private:
    static constexpr int kColumns = 240;  // 12 s of AetherAgcLive::kColumnMs
    static constexpr float kMinDb = -110.0f;

    struct Column {
        float in{kMinDb};
        float out{kMinDb};
        float threshold{kMinDb};
        bool heard{false};
    };
    [[nodiscard]] QRectF field() const;
    [[nodiscard]] double yOf(float db) const;

    AudioEngine* m_audio;
    std::array<Column, kColumns> m_columns{};
    int m_newest{kColumns - 1};
    std::uint32_t m_seen{0};
    qint64 m_flowMs{0};
    qint64 m_shownMs{0};
    float m_shownDb{0.0f};
};

}  // namespace AetherSDR

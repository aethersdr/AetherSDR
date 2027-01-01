#pragma once

#include "core/ClientMultiband.h"

#include <QDoubleSpinBox>
#include <QWidget>

#include <array>

class QEvent;
class QKeyEvent;

namespace AetherSDR {

// A crossover's frequency under its line in the picture: a figure to read that
// takes a number when it is clicked. Enter sets it, Esc gives the old one
// back, the arrows step it. Understands "900", "900 Hz", "2.4k" and "2,4k";
// what is out of range becomes the nearest frequency that is allowed.
class CrossoverField final : public QDoubleSpinBox {
    Q_OBJECT

public:
    explicit CrossoverField(QWidget* parent = nullptr);

    QString textFromValue(double hz) const override;
    double valueFromText(const QString& text) const override;
    QValidator::State validate(QString& text, int& pos) const override;

protected:
    bool event(QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void focusInEvent(QFocusEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    [[nodiscard]] bool isEdited() const;
};

// The three of them in a row, each under its line as far as there is room.
class CrossoverStrip final : public QWidget {
    Q_OBJECT

public:
    explicit CrossoverStrip(QWidget* parent = nullptr);

    [[nodiscard]] CrossoverField* field(int index) const
    {
        return m_fields[static_cast<std::size_t>(index)];
    }
    // Where the lines are, in this widget's pixels.
    void setLines(const std::array<double, ClientMultiband::kCrossovers>& x);

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    void place();

    std::array<CrossoverField*, ClientMultiband::kCrossovers> m_fields{};
    std::array<double, ClientMultiband::kCrossovers> m_lines{};
};

}  // namespace AetherSDR

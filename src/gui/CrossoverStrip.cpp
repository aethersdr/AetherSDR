#include "CrossoverStrip.h"

#include "MultibandView.h"
#include "core/ThemeManager.h"

#include <QKeyEvent>
#include <QLineEdit>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <optional>

namespace AetherSDR {

namespace {

constexpr int kFieldWidth = 56;
constexpr int kFieldHeight = 20;

std::optional<double> hertz(const QString& text)
{
    static const QRegularExpression form(
        QStringLiteral("^\\s*(\\d+(?:[.,]\\d*)?|[.,]\\d+)\\s*(k?)\\s*(?:hz)?\\s*$"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch match = form.match(text);
    if (!match.hasMatch()) {
        return std::nullopt;
    }
    const double number = match.captured(1).replace(QLatin1Char(','), QLatin1Char('.')).toDouble();
    return match.captured(2).isEmpty() ? number : number * 1000.0;
}

}  // namespace

CrossoverField::CrossoverField(QWidget* parent)
    : QDoubleSpinBox(parent)
{
    setDecimals(0);
    setSingleStep(10.0);
    setKeyboardTracking(false);
    setAlignment(Qt::AlignCenter);
    setFixedSize(kFieldWidth, kFieldHeight);
    lineEdit()->setCursor(Qt::PointingHandCursor);
    lineEdit()->installEventFilter(this);
    setToolTip(tr("Click to type a frequency"));
    // Its buttons take no room (with NoButtons a style sheet leaves the figure
    // none either). A plain figure until the mouse or the keyboard is on it.
    ThemeManager::instance().applyStyleSheet(this, QStringLiteral(
        "QAbstractSpinBox { background: transparent; color: {{color.canon.inkSoft}}; "
        "border: 1px solid transparent; border-bottom: 1px dotted {{color.canon.lineHi}}; "
        "font-size: 10px; font-weight: 600; "
        "selection-background-color: {{color.canon.cyan}}; "
        "selection-color: {{color.canon.onAccent}}; }"
        "QAbstractSpinBox:hover { color: {{color.canon.cyan}}; border: 1px solid {{color.canon.cyan}}; "
        "border-radius: 5px; }"
        "QAbstractSpinBox::up-button, QAbstractSpinBox::down-button { width: 0; border: none; }"
        "QAbstractSpinBox:focus { background: {{color.canon.control}}; color: {{color.canon.ink}}; "
        "border: 1px solid {{color.canon.cyan}}; border-radius: 5px; }"));
}

QString CrossoverField::textFromValue(double hz) const
{
    return hz < 1000.0 ? tr("%1 Hz").arg(qRound(hz))
                       : tr("%1 kHz").arg(QString::number(hz / 1000.0, 'g', 3));
}

double CrossoverField::valueFromText(const QString& text) const
{
    // What stands there is shortened: read back untouched it changes nothing.
    if (text.trimmed() == textFromValue(value())) {
        return value();
    }
    return std::clamp(hertz(text).value_or(value()), minimum(), maximum());
}

QValidator::State CrossoverField::validate(QString& text, int&) const
{
    return hertz(text) ? QValidator::Acceptable : QValidator::Intermediate;
}

bool CrossoverField::isEdited() const
{
    return lineEdit()->text() != textFromValue(value());
}

bool CrossoverField::event(QEvent* event)
{
    // Esc is the field's while there is something to take back.
    if (event->type() == QEvent::ShortcutOverride && isEdited()
        && static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
        event->accept();
        return true;
    }
    return QDoubleSpinBox::event(event);
}

void CrossoverField::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Escape && isEdited()) {
        lineEdit()->setText(textFromValue(value()));
        lineEdit()->selectAll();
        event->accept();
        return;
    }
    QDoubleSpinBox::keyPressEvent(event);
}

void CrossoverField::focusInEvent(QFocusEvent* event)
{
    QDoubleSpinBox::focusInEvent(event);
    selectAll();
}

bool CrossoverField::eventFilter(QObject* watched, QEvent* event)
{
    // Until something is typed, a click takes the whole figure, so that typing
    // replaces it, also when the keyboard was there already.
    if (watched == lineEdit() && !isEdited()) {
        if (event->type() == QEvent::MouseButtonPress) {
            setFocus(Qt::MouseFocusReason);
            selectAll();
            return true;
        }
        if (event->type() == QEvent::MouseMove) {
            return true;
        }
    }
    return QDoubleSpinBox::eventFilter(watched, event);
}

CrossoverStrip::CrossoverStrip(QWidget* parent)
    : QWidget(parent)
{
    setFixedHeight(kFieldHeight);
    for (int i = 0; i < ClientMultiband::kCrossovers; ++i) {
        const auto at = static_cast<std::size_t>(i);
        auto* field = new CrossoverField(this);
        field->setRange(static_cast<double>(ClientMultiband::kMinCrossoverHz[at]),
                        static_cast<double>(ClientMultiband::kMaxCrossoverHz[at]));
        field->setAccessibleName(tr("%1 / %2 crossover")
                                     .arg(MultibandView::bandName(i), MultibandView::bandName(i + 1)));
        m_fields[at] = field;
    }
}

void CrossoverStrip::setLines(const std::array<double, ClientMultiband::kCrossovers>& x)
{
    if (m_lines != x) {
        m_lines = x;
        place();
    }
}

void CrossoverStrip::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    place();
}

void CrossoverStrip::place()
{
    // Lines close together push their figures apart, from the middle out.
    const auto left = [this](int i) {
        return qRound(m_lines[static_cast<std::size_t>(i)] - kFieldWidth / 2.0);
    };
    const int mid = std::clamp(left(1), kFieldWidth, std::max(kFieldWidth, width() - 2 * kFieldWidth));
    m_fields[1]->move(mid, 0);
    m_fields[0]->move(std::clamp(left(0), 0, mid - kFieldWidth), 0);
    m_fields[2]->move(std::max(mid + kFieldWidth, std::min(left(2), width() - kFieldWidth)), 0);
}

}  // namespace AetherSDR

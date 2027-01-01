#include "TuningIndicatorBar.h"

#include "DecoderInputHint.h"
#include "core/ThemeManager.h"

#include <QAccessible>
#include <QAccessibleWidget>
#include <QPaintEvent>
#include <QPainter>
#include <QPolygonF>

#include <algorithm>
#include <cstdlib>

namespace AetherSDR {

namespace {

constexpr int kSegmentWidth = 5;
constexpr int kSegmentGap = 2;
constexpr int kSegmentHeight = 8;
constexpr int kPointerHeight = 4;
constexpr int kMaxSegmentsPerSide = 3; // +/-150 Hz (CwDecoder::kPitchHalfWidthHz) in 40 Hz steps

class TuningIndicatorBarAccessible : public QAccessibleWidget {
public:
    explicit TuningIndicatorBarAccessible(QWidget* widget)
        : QAccessibleWidget(widget, QAccessible::Indicator)
    {
    }

    // Outside CW and RTTY, and on other slices, there is nothing to read.
    QAccessible::State state() const override
    {
        QAccessible::State s = QAccessibleWidget::state();
        const auto* bar = qobject_cast<const TuningIndicatorBar*>(widget());
        s.invisible = s.invisible || !bar || !bar->isShown();
        return s;
    }

    QString text(QAccessible::Text textType) const override
    {
        const auto* bar = qobject_cast<const TuningIndicatorBar*>(widget());
        if (bar && bar->isShown() && textType == QAccessible::Value) {
            return bar->accessibleValueText();
        }
        return QAccessibleWidget::text(textType);
    }
};

QAccessibleInterface* tuningIndicatorBarFactory(const QString& key, QObject* object)
{
    if (key == QLatin1String("AetherSDR::TuningIndicatorBar")) {
        return new TuningIndicatorBarAccessible(qobject_cast<QWidget*>(object));
    }
    return nullptr;
}

} // namespace

TuningIndicatorBar::TuningIndicatorBar(QWidget* parent)
    : QWidget(parent)
{
    static const bool factoryInstalled = [] {
        QAccessible::installFactory(tuningIndicatorBarFactory);
        return true;
    }();
    Q_UNUSED(factoryInstalled);
    setObjectName(QStringLiteral("tuningIndicatorBar"));
    setAccessibleName(tr("Tuning indicator"));
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    setAttribute(Qt::WA_TranslucentBackground);
    m_descriptionUpdate.setSingleShot(true);
    m_descriptionUpdate.setInterval(100);
    connect(&m_descriptionUpdate, &QTimer::timeout, this, [this] {
        setAccessibleDescription(toolTip());
    });
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, qOverload<>(&QWidget::update));
}

void TuningIndicatorBar::setReading(const TuningIndicatorModel::Reading& reading)
{
    if (reading == m_reading) {
        return;
    }
    const bool wasShown = isShown();
    const bool routeChanged = m_reading.routeStatus != reading.routeStatus;
    const bool paintingChanged = m_reading.state != reading.state || m_reading.segment != reading.segment
        || m_reading.segmentsPerSide != reading.segmentsPerSide || m_reading.rtty != reading.rtty
        || m_reading.lower != reading.lower || m_reading.upper != reading.upper;
    m_reading = reading;
    const bool visibilityChanged = wasShown != isShown();
    if (visibilityChanged) {
        updateGeometry();
    }
    const QString text = describedText();
    setToolTip(text);
    if (visibilityChanged || routeChanged) {
        m_descriptionUpdate.stop();
        setAccessibleDescription(text);
    } else if (!m_descriptionUpdate.isActive() && text != accessibleDescription()) {
        m_descriptionUpdate.start();
    }
    if (paintingChanged) {
        update();
    }
}

void TuningIndicatorBar::setSuppressed(bool suppressed)
{
    if (suppressed == m_suppressed) {
        return;
    }
    const bool wasShown = isShown();
    m_suppressed = suppressed;
    if (wasShown == isShown()) {
        return;
    }
    updateGeometry();
    const QString text = describedText();
    setToolTip(text);
    m_descriptionUpdate.stop();
    setAccessibleDescription(text);
    update();
}

QString TuningIndicatorBar::describedText() const
{
    if (!isShown()) {
        return {};
    }
    using Status = DecoderAudioModel::RouteStatus;
    const QString text = accessibleValueText();
    const DecoderInputHint hint = decoderInputHint(m_reading.routeStatus == Status::SharedRxAudio,
                                                   m_reading.routeStatus == Status::DaxTransportUnavailable);
    return hint.text.isEmpty() ? text : tr("%1. %2. %3").arg(text, hint.text, hint.reason);
}

QString TuningIndicatorBar::stateText(TuningIndicatorModel::State state, int offsetHz) const
{
    using State = TuningIndicatorModel::State;
    switch (state) {
    case State::Centered:
        return tr("centered");
    case State::Off:
        return offsetHz > 0 ? tr("tuned %1 Hz high").arg(offsetHz) : tr("tuned %1 Hz low").arg(std::abs(offsetHz));
    case State::NoSignal:
        return tr("no signal");
    case State::Hidden:
        break;
    }
    return {};
}

QString TuningIndicatorBar::accessibleValueText() const
{
    using State = TuningIndicatorModel::State;
    const TuningIndicatorModel::Tone& lower = m_reading.lower;
    const TuningIndicatorModel::Tone& upper = m_reading.upper;
    // RTTY: one statement when both blocks share a box (the offset is then the
    // two tones' mean), else each tone by RF.
    const bool oneStatement = !m_reading.rtty || m_reading.state == State::NoSignal
        || (lower.state != State::NoSignal && upper.state != State::NoSignal && lower.segment == upper.segment);
    if (oneStatement) {
        return stateText(m_reading.state, m_reading.offsetHz);
    }
    return tr("lower tone %1, upper tone %2")
        .arg(stateText(lower.state, lower.offsetHz), stateText(upper.state, upper.offsetHz));
}

QSize TuningIndicatorBar::sizeHint() const
{
    const int height = kPointerHeight + 1 + kSegmentHeight;
    if (!isShown()) {
        return {0, height};
    }
    const int segments = 2 * kMaxSegmentsPerSide + 1;
    return {segments * kSegmentWidth + (segments - 1) * kSegmentGap, height};
}

void TuningIndicatorBar::paintEvent(QPaintEvent*)
{
    using State = TuningIndicatorModel::State;
    if (!isShown()) {
        return;
    }
    const ThemeManager& theme = ThemeManager::instance();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const int pitch = kSegmentWidth + kSegmentGap;
    const double centerX = width() / 2.0;
    const int top = kPointerHeight + 1;
    const QColor pointerColor = theme.color(this, QStringLiteral("color.accent.bright"));
    const QColor dim = theme.color(this, QStringLiteral("color.accent.dim"));
    p.setPen(Qt::NoPen);

    // A pointer (a small down-triangle) over the target's center segment, and
    // segments -perSide..perSide around it with the block at `segment`.
    const auto drawScale = [&](double x, int perSide, State state, int segment) {
        const QPolygonF pointer{QPointF(x - kSegmentWidth / 2.0, 0.0), QPointF(x + kSegmentWidth / 2.0, 0.0),
                                QPointF(x, static_cast<double>(kPointerHeight))};
        p.setBrush(pointerColor);
        p.drawPolygon(pointer);
        const bool hasBlock = state == State::Centered || state == State::Off;
        const QColor block = theme.color(this, state == State::Centered ? QStringLiteral("color.accent.success")
                                                                        : QStringLiteral("color.accent.warning"));
        for (int i = -perSide; i <= perSide; ++i) {
            const QRectF r(x - kSegmentWidth / 2.0 + i * pitch, top, kSegmentWidth, kSegmentHeight);
            p.setBrush(hasBlock && i == segment ? block : dim);
            p.drawRect(r);
        }
    };

    if (m_reading.rtty) {
        // Lower RF tone left, upper right; the middle slot stays empty.
        drawScale(centerX - 2 * pitch, 1, m_reading.lower.state, m_reading.lower.segment);
        drawScale(centerX + 2 * pitch, 1, m_reading.upper.state, m_reading.upper.segment);
        return;
    }
    drawScale(centerX, std::clamp(m_reading.segmentsPerSide, 1, kMaxSegmentsPerSide), m_reading.state,
              m_reading.segment);
}

} // namespace AetherSDR

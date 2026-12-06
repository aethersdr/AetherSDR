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

    // Outside CW, and on other slices, there is nothing to read.
    QAccessible::State state() const override
    {
        QAccessible::State s = QAccessibleWidget::state();
        const auto* bar = qobject_cast<const TuningIndicatorBar*>(widget());
        s.invisible = s.invisible || !bar || bar->reading().state == TuningIndicatorModel::State::Hidden;
        return s;
    }

    QString text(QAccessible::Text textType) const override
    {
        const auto* bar = qobject_cast<const TuningIndicatorBar*>(widget());
        if (bar && textType == QAccessible::Value) {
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
    using State = TuningIndicatorModel::State;
    const bool visibilityChanged = (m_reading.state == State::Hidden) != (reading.state == State::Hidden);
    const bool routeChanged = m_reading.routeStatus != reading.routeStatus;
    const bool paintingChanged = m_reading.state != reading.state || m_reading.segment != reading.segment
        || m_reading.segmentsPerSide != reading.segmentsPerSide;
    m_reading = reading;
    if (visibilityChanged) {
        updateGeometry();
    }
    QString text = accessibleValueText();
    if (reading.state != State::Hidden) {
        using Status = DecoderAudioModel::RouteStatus;
        const DecoderInputHint hint = decoderInputHint(reading.routeStatus == Status::SharedRxAudio,
                                                       reading.routeStatus == Status::DaxTransportUnavailable);
        if (!hint.text.isEmpty()) {
            text = tr("%1. %2. %3").arg(text, hint.text, hint.reason);
        }
    }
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

QString TuningIndicatorBar::accessibleValueText() const
{
    using State = TuningIndicatorModel::State;
    switch (m_reading.state) {
    case State::Centered:
        return tr("centered");
    case State::Off:
        return m_reading.offsetHz > 0 ? tr("tuned %1 Hz high").arg(m_reading.offsetHz)
                                      : tr("tuned %1 Hz low").arg(std::abs(m_reading.offsetHz));
    case State::NoSignal:
        return tr("no signal");
    case State::Hidden:
        break;
    }
    return {};
}

QSize TuningIndicatorBar::sizeHint() const
{
    const int height = kPointerHeight + 1 + kSegmentHeight;
    if (m_reading.state == TuningIndicatorModel::State::Hidden) {
        return {0, height};
    }
    const int segments = 2 * kMaxSegmentsPerSide + 1;
    return {segments * kSegmentWidth + (segments - 1) * kSegmentGap, height};
}

void TuningIndicatorBar::paintEvent(QPaintEvent*)
{
    using State = TuningIndicatorModel::State;
    if (m_reading.state == State::Hidden) {
        return;
    }
    const ThemeManager& theme = ThemeManager::instance();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const int perSide = std::clamp(m_reading.segmentsPerSide, 1, kMaxSegmentsPerSide);
    const int pitch = kSegmentWidth + kSegmentGap;
    const double centerX = width() / 2.0;
    const int top = kPointerHeight + 1;

    // The pointer: a small down-triangle over the center segment (the pitch).
    const QPolygonF pointer{QPointF(centerX - kSegmentWidth / 2.0, 0.0),
                            QPointF(centerX + kSegmentWidth / 2.0, 0.0),
                            QPointF(centerX, static_cast<double>(kPointerHeight))};
    p.setPen(Qt::NoPen);
    p.setBrush(theme.color(this, QStringLiteral("color.accent.bright")));
    p.drawPolygon(pointer);

    const QColor dim = theme.color(this, QStringLiteral("color.accent.dim"));
    const QColor block = theme.color(this, m_reading.state == State::Centered
                                               ? QStringLiteral("color.accent.success")
                                               : QStringLiteral("color.accent.warning"));
    const bool hasBlock = m_reading.state == State::Centered || m_reading.state == State::Off;
    for (int i = -perSide; i <= perSide; ++i) {
        const QRectF r(centerX - kSegmentWidth / 2.0 + i * pitch, top, kSegmentWidth, kSegmentHeight);
        p.setBrush(hasBlock && i == m_reading.segment ? block : dim);
        p.drawRect(r);
    }
}

} // namespace AetherSDR

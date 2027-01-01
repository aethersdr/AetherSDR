#include "MultiScaleMeterFace.h"

#include "core/ThemeManager.h"

#include <QFontMetricsF>
#include <QPainter>
#include <QPointF>
#include <QPolygonF>
#include <QRectF>
#include <QtMath>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {

using Scale = MultiScaleMeterFace::Scale;
using State = MultiScaleMeterFace::State;

// Design space, in design pixels.
constexpr QSizeF kFace(280.0, 140.0);
constexpr QPointF kPivot(140.0, 227.0);
constexpr double kHalfSweepDegrees = 34.5;

constexpr double kSRadius = 208.0;
constexpr double kPowerRadius = 201.0;
constexpr double kSwrRadius = 180.0;
constexpr double kCurrentRadius = 161.0;
constexpr double kCompressionRadius = 142.0;
constexpr double kBottomRadius = 123.0;     // ALC on the left, Vd on the right

constexpr double kAlcStart = 0.12;
constexpr double kAlcEnd = 0.45;
constexpr double kVoltageStart = 0.56;
constexpr double kVoltageEnd = 0.80;

constexpr double kTick = 4.5;
constexpr double kMinorTick = 2.5;
constexpr double kNumberGap = 10.5;         // arc to the centre of its numbers
constexpr int kNumberPixels = 9;
constexpr int kReadoutPixels = 12;
constexpr QRectF kReadoutRow(5.0, 3.0, 270.0, 16.0);

constexpr double kSubduedOpacity = 0.55;
constexpr double kSubduedOnLightOpacity = 0.65;
constexpr double kUnsupportedOpacity = 0.2;
constexpr double kUnsupportedOnLightOpacity = 0.42;

constexpr double kS0Dbm = -127.0;
constexpr double kS9Dbm = -73.0;
constexpr double kDbPerSUnit = 6.0;
constexpr double kMaximumDbm = -13.0;
constexpr double kMaximumCompressionDb = 30.0;
constexpr double kS9Fraction = 0.5;

QColor token(const char* name, const State& state)
{
    return ThemeManager::instance().color(
        (state.lightFace ? QStringLiteral("color.meter.multiscale.onLight.")
                         : QStringLiteral("color.meter.multiscale."))
        + QLatin1String(name));
}

QColor needleColor(Scale scale, const State& state)
{
    switch (scale) {
    case Scale::S:           return token("needle", state);
    case Scale::Power:       return token("needlePower", state);
    case Scale::Swr:         return token("needleSwr", state);
    case Scale::Current:     return token("needleCurrent", state);
    case Scale::Compression: return token("needleCompression", state);
    case Scale::Alc:         return token("needleAlc", state);
    case Scale::Voltage:     return token("needleVoltage", state);
    }
    return token("needle", state);
}

// Each scale's name is the key to its needle.
QColor nameColor(Scale scale, const State& state)
{
    return state.allNeedles ? needleColor(scale, state) : token("ink", state);
}

double scaleRadius(Scale scale)
{
    switch (scale) {
    case Scale::S:           return kSRadius;
    case Scale::Power:       return kPowerRadius;
    case Scale::Swr:         return kSwrRadius;
    case Scale::Current:     return kCurrentRadius;
    case Scale::Compression: return kCompressionRadius;
    case Scale::Alc:
    case Scale::Voltage:     return kBottomRadius;
    }
    return kSRadius;
}

bool isRead(Scale scale, const State& state)
{
    if (!state.allNeedles) {
        return scale == state.active;
    }
    // The PA voltage is measured on receive too.
    return scale == Scale::Voltage || (scale == Scale::S) != state.transmitting;
}

double angleDegrees(double fraction)        // from straight up, clockwise
{
    return (2.0 * fraction - 1.0) * kHalfSweepDegrees;
}

QPointF at(double radius, double fraction)
{
    const double angle = qDegreesToRadians(angleDegrees(fraction));
    return kPivot + radius * QPointF(std::sin(angle), -std::cos(angle));
}

void arc(QPainter& p, double radius, double from, double to, const QColor& color, double width)
{
    const QRectF circle(kPivot.x() - radius, kPivot.y() - radius, 2.0 * radius, 2.0 * radius);
    p.setPen(QPen(color, width, Qt::SolidLine, Qt::FlatCap));
    p.drawArc(circle, qRound((90.0 - angleDegrees(from)) * 16.0),
              qRound((angleDegrees(from) - angleDegrees(to)) * 16.0));
}

void tick(QPainter& p, double radius, double fraction, double length, const QColor& color)
{
    p.setPen(QPen(color, 1.0));
    p.drawLine(at(radius, fraction), at(radius + length, fraction));
}

void text(QPainter& p, const QPointF& centre, const QString& value, const QColor& color)
{
    p.setPen(color);
    p.drawText(QRectF(centre.x() - 30.0, centre.y() - 8.0, 60.0, 16.0), Qt::AlignCenter, value);
}

// The scale's name, left of its arc.
void rowName(QPainter& p, double radius, const QString& name, const QColor& color,
             double down = 0.0)
{
    const QPointF end = at(radius, 0.0);
    p.setPen(color);
    p.drawText(QRectF(end.x() - 45.0, end.y() - 8.0 + down, 40.0, 16.0),
               Qt::AlignRight | Qt::AlignVCenter, name);
}

double designScale(const QSizeF& size)
{
    return std::min(size.width() / kFace.width(), size.height() / kFace.height());
}

QPointF designOrigin(const QSizeF& size)
{
    const double scale = designScale(size);
    return QPointF((size.width() - kFace.width() * scale) / 2.0,
                   (size.height() - kFace.height() * scale) / 2.0);
}

QFont readoutFont(QFont font)
{
    font.setPixelSize(kReadoutPixels);
    font.setBold(true);
    return font;
}

void fitDesign(QPainter& p, const QSizeF& size)
{
    const double scale = designScale(size);
    p.translate(designOrigin(size));
    p.scale(scale, scale);
    QFont font = p.font();
    font.setPixelSize(kNumberPixels);
    font.setWeight(QFont::DemiBold);
    p.setFont(font);
}

// The step, from 1, 2 and 5 times a power of ten, giving at most `most` steps.
double roundStep(double span, int most)
{
    const double raw = span / most;
    const double decade = std::pow(10.0, std::floor(std::log10(raw)));
    for (const double step : {1.0, 2.0, 5.0}) {
        if (step * decade >= raw * 0.999) {
            return step * decade;
        }
    }
    return 10.0 * decade;
}

QString wattsText(double watts)
{
    return watts >= 1000.0 ? QStringLiteral("%1k").arg(watts / 1000.0) : QString::number(watts);
}

void drawS(QPainter& p, const State& state)
{
    const QColor ink = token("ink", state);
    const QColor over = token("over", state);
    if (state.relativeRf) {
        arc(p, kSRadius, 0.0, 1.0, ink, 1.6);
        for (int db = -120; db <= 0; db += 20) {
            const double f = MultiScaleMeterFace::fraction(Scale::S, db, state);
            tick(p, kSRadius, f, kTick, ink);
            text(p, at(kSRadius + kNumberGap, f), QString::number(db), ink);
        }
        rowName(p, kSRadius, QStringLiteral("dBFS"), nameColor(Scale::S, state), -3.0);
        return;
    }
    arc(p, kSRadius, 0.0, kS9Fraction, ink, 1.6);
    arc(p, kSRadius, kS9Fraction, 1.0, over, 1.6);
    for (int s = 1; s <= 9; ++s) {
        const double f = MultiScaleMeterFace::fraction(Scale::S, kS0Dbm + s * kDbPerSUnit, state);
        tick(p, kSRadius, f, s % 2 ? kTick : kMinorTick, ink);
        if (s % 2) {
            text(p, at(kSRadius + kNumberGap, f), QString::number(s), ink);
        }
    }
    for (int db = 10; db <= 60; db += 10) {
        const double f = MultiScaleMeterFace::fraction(Scale::S, kS9Dbm + db, state);
        tick(p, kSRadius, f, db % 20 ? kMinorTick : kTick, over);
        if (db % 20 == 0) {
            text(p, at(kSRadius + kNumberGap, f), QStringLiteral("+%1").arg(db), over);
        }
    }
    rowName(p, kSRadius, QStringLiteral("S"), nameColor(Scale::S, state), -3.0);
}

void drawPower(QPainter& p, const State& state)
{
    const QColor ink = token("ink", state);
    const QColor over = token("over", state);
    const double red = state.powerRedStart / state.powerMax;
    arc(p, kPowerRadius, 0.0, red, ink, 1.6);
    arc(p, kPowerRadius, red, 1.0, over, 1.6);
    const double step = roundStep(state.powerMax, 6);
    const int steps = static_cast<int>(std::floor(state.powerMax / step + 0.001));
    for (int i = 0; i <= steps; ++i) {
        const double watts = i * step;
        const double f = MultiScaleMeterFace::fraction(Scale::Power, watts, state);
        const QColor& color = watts >= state.powerRedStart ? over : ink;
        tick(p, kPowerRadius, f, -kTick, color);
        text(p, at(kPowerRadius - kNumberGap, f), wattsText(watts), color);
    }
    rowName(p, kPowerRadius, QStringLiteral("PO"), nameColor(Scale::Power, state), 4.0);
}

void drawSwr(QPainter& p, const State& state)
{
    const QColor ink = token("ink", state);
    const auto f = [&state](double swr) {
        return MultiScaleMeterFace::fraction(Scale::Swr, swr, state);
    };
    arc(p, kSwrRadius, 0.0, f(2.0), token("good", state), 1.8);
    arc(p, kSwrRadius, f(2.0), f(3.0), token("caution", state), 1.8);
    arc(p, kSwrRadius, f(3.0), 1.0, token("over", state), 1.8);
    for (int i = 0; i <= 10; ++i) {
        tick(p, kSwrRadius, f(1.0 + i * 0.1), i % 5 ? -kMinorTick : -kTick, token("good", state));
    }
    tick(p, kSwrRadius, f(2.5), -kMinorTick, token("caution", state));
    tick(p, kSwrRadius, f(3.0), -kTick, token("caution", state));
    for (const double swr : {1.0, 1.5, 2.0, 3.0}) {
        text(p, at(kSwrRadius - kNumberGap, f(swr)), QString::number(swr), ink);
    }
    // Outside the arc's end: below it, this would read as part of the Id scale.
    text(p, at(kSwrRadius, 1.0) + QPointF(7.0, 4.0), QStringLiteral("∞"), ink);
    rowName(p, kSwrRadius, QStringLiteral("SWR"), nameColor(Scale::Swr, state));
}

// An evenly divided white arc with a number at every step.
void drawPlain(QPainter& p, const State& state, double radius, double low, double high, double step,
               double from, double to, const QString& unit, const QColor& unitColor)
{
    const QColor ink = token("ink", state);
    const auto f = [=](double value) {
        return from + (to - from) * (value - low) / (high - low);
    };
    arc(p, radius, from, to, ink, 1.6);
    const int steps = static_cast<int>(std::floor((high - low) / step + 0.001));
    for (int i = 0; i <= steps; ++i) {
        const double value = low + i * step;
        tick(p, radius, f(value), -kTick, ink);
        text(p, at(radius - kNumberGap, f(value)), QString::number(value), ink);
        if (i < steps) {
            tick(p, radius, f(value + step / 2.0), -kMinorTick, ink);
        }
    }
    const QPointF end = at(radius, to);
    p.setPen(unitColor);
    p.drawText(QRectF(end.x() + 4.0, end.y() - 8.0, 30.0, 16.0),
               Qt::AlignLeft | Qt::AlignVCenter, unit);
}

// ALC has no units on the face: a wedge that thickens to the right.
void drawAlc(QPainter& p, const State& state)
{
    const QColor over = token("over", state);
    arc(p, kBottomRadius, kAlcStart, kAlcEnd, over, 1.6);
    constexpr int kSteps = 24;
    QPolygonF wedge;
    for (int i = 0; i <= kSteps; ++i) {
        wedge << at(kBottomRadius, kAlcStart + (kAlcEnd - kAlcStart) * i / kSteps);
    }
    for (int i = kSteps; i >= 0; --i) {
        const double along = static_cast<double>(i) / kSteps;
        wedge << at(kBottomRadius - 1.0 - 4.0 * along, kAlcStart + (kAlcEnd - kAlcStart) * along);
    }
    p.setPen(Qt::NoPen);
    p.setBrush(over);
    p.drawPolygon(wedge);
    p.setBrush(Qt::NoBrush);
    text(p, at(kBottomRadius - 12.0, (kAlcStart + kAlcEnd) / 2.0), QStringLiteral("ALC"),
         state.allNeedles ? nameColor(Scale::Alc, state) : over);
}

} // namespace

double MultiScaleMeterFace::fraction(Scale scale, double value, const State& state)
{
    double f = 0.0;
    switch (scale) {
    case Scale::S:
        if (state.relativeRf) {
            f = (value + 120.0) / 120.0;
        } else if (value <= kS9Dbm) {
            f = kS9Fraction * (value - kS0Dbm) / (kS9Dbm - kS0Dbm);
        } else {
            f = kS9Fraction + (1.0 - kS9Fraction) * (value - kS9Dbm) / (kMaximumDbm - kS9Dbm);
        }
        break;
    case Scale::Power:
        f = value / state.powerMax;
        break;
    case Scale::Swr:
        // The reflection coefficient, (s-1)/(s+1), is 0 at 1:1, a half at 3:1
        // and 1 at infinity: the spacing a hardware SWR scale has.
        f = value <= 1.0 ? 0.0 : (value - 1.0) / (value + 1.0);
        break;
    case Scale::Current:
        f = value / state.support.currentFullScaleAmps;
        break;
    case Scale::Compression:
        f = value / kMaximumCompressionDb;
        break;
    case Scale::Alc:
        return kAlcStart + (kAlcEnd - kAlcStart) * std::clamp(value, 0.0, 1.0);
    case Scale::Voltage:
        f = (value - state.support.voltageLow)
            / (state.support.voltageHigh - state.support.voltageLow);
        return kVoltageStart + (kVoltageEnd - kVoltageStart) * std::clamp(f, 0.0, 1.0);
    }
    return std::clamp(f, 0.0, 1.0);
}

void MultiScaleMeterFace::drawFace(QPainter& painter, const QSizeF& size, const State& state)
{
    painter.save();
    fitDesign(painter, size);

    const auto show = [&painter, &state](Scale scale, bool supported) {
        painter.setOpacity(!supported
                               ? (state.lightFace ? kUnsupportedOnLightOpacity : kUnsupportedOpacity)
                           : isRead(scale, state) ? 1.0
                           : state.lightFace ? kSubduedOnLightOpacity : kSubduedOpacity);
    };
    const MeterScaleSupport& support = state.support;

    show(Scale::S, true);
    drawS(painter, state);
    show(Scale::Power, true);
    drawPower(painter, state);
    show(Scale::Swr, true);
    drawSwr(painter, state);

    show(Scale::Current, support.current);
    drawPlain(painter, state, kCurrentRadius, 0.0, support.currentFullScaleAmps,
              roundStep(support.currentFullScaleAmps, 5), 0.0, 1.0, QStringLiteral("A"),
              token("ink", state));
    rowName(painter, kCurrentRadius, QStringLiteral("Id"), nameColor(Scale::Current, state));

    show(Scale::Compression, support.compression);
    drawPlain(painter, state, kCompressionRadius, 0.0, kMaximumCompressionDb, 10.0, 0.0, 1.0,
              QStringLiteral("dB"), token("ink", state));
    rowName(painter, kCompressionRadius, QStringLiteral("COMP"),
            nameColor(Scale::Compression, state));

    show(Scale::Alc, support.alc);
    drawAlc(painter, state);

    show(Scale::Voltage, support.voltage);
    drawPlain(painter, state, kBottomRadius, support.voltageLow, support.voltageHigh,
              support.voltageHigh - support.voltageLow, kVoltageStart, kVoltageEnd,
              QStringLiteral("Vd"), nameColor(Scale::Voltage, state));
    painter.restore();
}

void MultiScaleMeterFace::drawNeedle(QPainter& painter, const QSizeF& size, const State& state,
                                     double fraction)
{
    painter.save();
    fitDesign(painter, size);
    painter.setClipRect(QRectF(QPointF(), kFace), Qt::IntersectClip);
    painter.setPen(QPen(token("needle", state), 1.6, Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(kPivot, at(kSRadius + 6.0, fraction));
    painter.restore();
}

void MultiScaleMeterFace::drawScaleNeedle(QPainter& painter, const QSizeF& size, const State& state,
                                          Scale scale, double fraction)
{
    painter.save();
    fitDesign(painter, size);
    painter.setClipRect(QRectF(QPointF(), kFace), Qt::IntersectClip);
    painter.setPen(QPen(needleColor(scale, state), 1.8, Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(kPivot, at(scaleRadius(scale) + 2.0, fraction));
    painter.restore();
}

void MultiScaleMeterFace::drawPeakLine(QPainter& painter, const QSizeF& size, const State& state,
                                       double fraction)
{
    painter.save();
    fitDesign(painter, size);
    painter.setPen(QPen(token("caution", state), 2.0));
    painter.drawLine(at(kSRadius - 3.0, fraction), at(kSRadius + 6.0, fraction));
    painter.restore();
}

void MultiScaleMeterFace::drawReadout(QPainter& painter, const QSizeF& size, const State& state,
                                      const QString& left, const QString& right,
                                      const QString& leftMark)
{
    painter.save();
    fitDesign(painter, size);
    const QFont font = readoutFont(painter.font());
    painter.setFont(font);
    State corner = state;
    corner.lightFace = state.lightFace && !state.darkCorners;
    if (state.transmitting && state.allNeedles) {
        painter.setPen(needleColor(state.active, corner));
    } else {
        painter.setPen(token("ink", state));
    }
    painter.drawText(kReadoutRow, Qt::AlignLeft | Qt::AlignVCenter, left);
    painter.drawText(kReadoutRow, Qt::AlignRight | Qt::AlignVCenter, right);
    if (!leftMark.isEmpty()) {
        const QFontMetricsF metrics(font);
        const double x = metrics.horizontalAdvance(left + QLatin1Char(' '));
        painter.setPen(state.allNeedles ? needleColor(Scale::Power, corner) : token("ink", state));
        painter.drawText(kReadoutRow.adjusted(x, 0.0, 0.0, 0.0), Qt::AlignLeft | Qt::AlignVCenter,
                         leftMark);
    }
    painter.restore();
}

MultiScaleMeterFace::ReadoutText MultiScaleMeterFace::readoutText(
    const QFont& base, const QSizeF& size, bool right, const QString& before, const QString& text)
{
    ReadoutText out;
    out.font = readoutFont(base);
    out.scale = designScale(size);
    const QFontMetricsF metrics(out.font);
    const double width = metrics.horizontalAdvance(text);
    const double x = right ? kReadoutRow.right() - width
                           : kReadoutRow.left() + metrics.horizontalAdvance(before + QLatin1Char(' '));
    const QRectF design(x, kReadoutRow.center().y() - metrics.height() / 2.0, width, metrics.height());
    out.box = QRectF(designOrigin(size) + design.topLeft() * out.scale, design.size() * out.scale);
    return out;
}

} // namespace AetherSDR

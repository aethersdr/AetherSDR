#include "Lp500Protocol.h"

#include <algorithm>

namespace AetherSDR::Lp500 {

namespace {

int word(const QByteArray& r, int hi, int lo)
{
    return (static_cast<std::uint8_t>(r.at(hi)) << 8) | static_cast<std::uint8_t>(r.at(lo));
}

}  // namespace

QByteArray commandReport(Command command)
{
    QByteArray report(kReportSize + 1, '\0');
    report[1] = static_cast<char>(command);
    return report;
}

std::optional<Reading> decode(const QByteArray& report)
{
    if (report.size() != kReportSize) {
        return std::nullopt;
    }
    const auto byteAt = [&report](int i) { return static_cast<std::uint8_t>(report.at(i)); };

    Reading r;
    r.range = byteAt(Offset::kRange);
    r.channel = byteAt(Offset::kChannel);
    r.mode = byteAt(Offset::kMode);
    if (r.range > kRangeAuto || r.channel > kMaxChannel) {
        return std::nullopt;
    }

    // The full-scale word is twice the range's full scale in watts.
    const int fullScaleWord = word(report, Offset::kFullScaleHi, Offset::kFullScaleLo);
    if (fullScaleWord % 2 != 0) {
        return std::nullopt;
    }
    r.fullScaleW = fullScaleWord / 2;
    if (std::find(kRangeFullScaleW.begin(), kRangeFullScaleW.end(), r.fullScaleW)
        == kRangeFullScaleW.end()) {
        return std::nullopt;
    }
    // A fixed range must agree with the full scale the meter reports for it.
    if (r.range != kRangeAuto && kRangeFullScaleW[static_cast<std::size_t>(r.range)] != r.fullScaleW) {
        return std::nullopt;
    }

    // Power words count 0.2 W.
    r.peakW = word(report, Offset::kPeakHi, Offset::kPeakLo) * 0.2;
    r.heldW = word(report, Offset::kHeldHi, Offset::kHeldLo) * 0.2;
    r.avgW = word(report, Offset::kAvgHi, Offset::kAvgLo) * 0.2;

    // SWR x100. The meter reports 1.00 with no carrier, never less.
    const int swrWord = word(report, Offset::kSwrHi, Offset::kSwrLo);
    if (swrWord < 100) {
        return std::nullopt;
    }
    r.swr = swrWord / 100.0;
    return r;
}

QString wattsLabel(int watts)
{
    if (watts >= 1000) {
        const double kw = watts / 1000.0;
        return QStringLiteral("%1 kW").arg(kw, 0, 'g', 3);
    }
    return QStringLiteral("%1 W").arg(watts);
}

QString rangeName(int range)
{
    if (range == kRangeAuto) {
        return QStringLiteral("Auto");
    }
    if (range < 0 || range >= kRangeCount) {
        return QStringLiteral("?");
    }
    return wattsLabel(kRangeFullScaleW[static_cast<std::size_t>(range)]);
}

QString channelName(int channel)
{
    if (channel == 0) {
        return QStringLiteral("Auto");
    }
    if (channel < 0 || channel > kMaxChannel) {
        return QStringLiteral("?");
    }
    return QString::number(channel);
}

QString modeName(int mode)
{
    switch (static_cast<DisplayMode>(mode)) {
    case DisplayMode::PeakHold:
        return QStringLiteral("Peak Hold");
    case DisplayMode::Average:
        return QStringLiteral("Average");
    case DisplayMode::Tune:
        return QStringLiteral("Tune");
    }
    return QStringLiteral("?");
}

bool isTelePostMeter(const QString& manufacturer, const QString& product)
{
    if (manufacturer.isEmpty())
        return product.startsWith(QStringLiteral("LP-"), Qt::CaseInsensitive);
    return manufacturer.contains(QStringLiteral("TelePost"), Qt::CaseInsensitive);
}

}  // namespace AetherSDR::Lp500

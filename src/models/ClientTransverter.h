#pragma once

#include <QJsonObject>
#include <QString>
#include <QVector>

#include <optional>

namespace AetherSDR {

// A transverter the CLIENT owns, for a backend whose radio keeps no transverter
// list of its own and declares RadioCapabilities::clientTransverters. A Flex
// holds its transverters as radio-side `xvtr` objects and is never routed
// through this.
//
// The radio only ever tunes the IF. Operating (RF) frequency = IF + LO, with a
// separate transmit LO for split converters such as a QO-100 station: one
// 28.5 MHz IF, 10461 MHz LO down, 2371.5 MHz LO up. Low-side injection only
// (LO below RF), so the spectrum is not mirrored.
struct ClientTransverter {
    QString name;
    double ifLowMhz{0.0};
    double ifHighMhz{0.0};
    double rxLoMhz{0.0};
    double txLoMhz{0.0};   // 0 = same as rxLoMhz
    bool   enabled{true};
    // The most RF power, in percent of the radio's own power setting, the
    // transverter's input takes. 0 = not set, and the transverter is
    // receive-only: the radio's full output would reach its input.
    int    maxPowerPercent{0};

    bool   canTransmit() const { return maxPowerPercent > 0; }
    // A Max Power outside 1..100 is no cap the radio can hold (500 may mean
    // milliwatts), so it is receive-only rather than full power.
    static int maxPowerFromInt(int percent) { return percent >= 1 && percent <= 100 ? percent : 0; }
    double txLo() const { return txLoMhz > 0.0 ? txLoMhz : rxLoMhz; }
    double rfLowMhz() const { return ifLowMhz + rxLoMhz; }
    double rfHighMhz() const { return ifHighMhz + rxLoMhz; }
    // Complete, enabled, and bounded: nothing above kMaxRfMhz is a real band,
    // and an unbounded LO would overflow the Hz conversions downstream.
    bool   isUsable() const;
    static constexpr double kMaxRfMhz = 3.0e5;   // 300 GHz

    QJsonObject toJson() const;
    static ClientTransverter fromJson(const QJsonObject& o);
};

// The one RF<->IF translation point between RadioModel and a non-Flex backend.
// A transverter is ACTIVE once the operator tunes into its RF window (typed
// frequency, band button, spot click) and stays active while the radio's IF
// stays inside its IF window. RadioModel adopts a native selection after the
// radio reports that it has left the IF window.
class ClientTransverterSet {
public:
    void setTransverters(const QVector<ClientTransverter>& list);
    // The radio's own tuning range (0/0 = unknown). A request outside it is
    // not a native frequency, so while a transverter is active it is held at
    // the transverter's band edge rather than sent raw to a radio that would
    // refuse it (a VFO wheel step off the bottom of the QO-100 window).
    void setNativeRangeMhz(double minMhz, double maxMhz);
    const QVector<ClientTransverter>& transverters() const { return m_list; }

    // Outbound: the frequency the operator asked for (RF or native) to the
    // frequency the radio must tune. Selects the proposed transverter, if any.
    // Empty when the radio cannot reach the request at all: outside its own
    // range, outside every RF window, and further than kEdgeHoldReachMhz past
    // the active window (a wheel step or drag off the edge is held; a tune to
    // an unrelated band is refused). Nothing changes on a refusal.
    std::optional<double> toRadioMhz(double requestedMhz);
    static constexpr double kEdgeHoldReachMhz = 1.0;

    // Inbound: a receive frequency the radio reports, to what the operator sees.
    // Clears the active transverter when the IF leaves its window.
    double toDisplayMhz(double radioMhz);

    // Inbound without changing state, for pan centres and other geometry that
    // may legitimately sit outside the IF window (a scope half a span away).
    double shiftToDisplayMhz(double radioMhz) const;
    double shiftToRadioMhz(double displayMhz) const;

    // The transmit frequency for a radio IF (TX LO), native when none is active.
    double toDisplayTxMhz(double radioMhz) const;

    const ClientTransverter* active() const;
    int  activeIndex() const { return m_active; }
    void setActiveIndex(int index);

private:
    int indexForRf(double mhz) const;
    bool isNative(double mhz) const;

    QVector<ClientTransverter> m_list;
    double m_nativeMinMhz{0.0};
    double m_nativeMaxMhz{0.0};
    int m_active{-1};
};

} // namespace AetherSDR

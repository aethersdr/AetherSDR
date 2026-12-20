// #7702: a repeater duplex left on a radio whose duplex is VFO-wide still moves
// the transmit frequency outside FM. An IC-705 brought from a DUP+ repeater to
// 14.200 USB transmits on 14.700 and inhibits RF. Covers the TX-offset helper the
// amplifier/tuner follow sites use, and radiocert's simplex-for-the-run guard.

#include "core/RadioCertification.h"
#include "models/SliceModel.h"

#include <QCoreApplication>

#include <cmath>
#include <cstdio>
#include <optional>

namespace AetherSDR {

class RadioCertificationTestAccess {
public:
    using Held = RadioCertification::LingeringDuplex;
    static std::optional<Held> clear(SliceModel* slice, bool movesTx)
    {
        return RadioCertification::clearLingeringDuplex(slice, movesTx);
    }
    static void restore(SliceModel* slice, const Held& held)
    {
        RadioCertification::restoreLingeringDuplex(slice, held);
    }
};

} // namespace AetherSDR

using namespace AetherSDR;

namespace {

int g_failures = 0;

void check(bool ok, const char* what)
{
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) {
        ++g_failures;
    }
}

bool near(double a, double b) { return std::abs(a - b) < 1e-9; }

void effectiveOffsetTable()
{
    // Flex shape: the offset belongs to an FM slice and nothing else.
    check(near(SliceModel::effectiveTxOffsetMhz("FM", "up", 0.6, false), 0.6),
          "Flex FM with +600 kHz transmits 600 kHz up");
    check(near(SliceModel::effectiveTxOffsetMhz("USB", "up", 0.6, false), 0.0),
          "Flex USB ignores a repeater offset left on the slice");
    check(near(SliceModel::effectiveTxOffsetMhz("USB", "down", 0.6, true), -0.6),
          "a direction reversal takes effect before the signed offset arrives");
    // Icom shape: duplex is VFO-wide and applies in every mode.
    check(near(SliceModel::effectiveTxOffsetMhz("USB", "up", 0.5, true), 0.5),
          "Icom USB with DUP+ left on transmits 500 kHz up (14.200 -> 14.700)");
    check(near(SliceModel::effectiveTxOffsetMhz("DIGU", "down", -0.5, true), -0.5),
          "Icom DIGU with DUP- left on transmits 500 kHz down (7.074 -> 6.574)");
    check(near(SliceModel::effectiveTxOffsetMhz("FM", "down", -0.6, true), -0.6),
          "Icom FM keeps its repeater offset");
    check(near(SliceModel::effectiveTxOffsetMhz("USB", "simplex", 0.5, true), 0.0),
          "Icom USB in simplex adds nothing, even with a stale offset value");
    check(near(SliceModel::effectiveTxOffsetMhz("CW", "", 0.5, true), 0.0),
          "an unknown duplex direction adds nothing");
}

void radiocertClearsAndRestores()
{
    SliceModel slice(0);
    slice.setRepeaterOffsetDir("up");
    slice.setTxOffsetFreq(0.5);
    check(slice.repeaterOffsetDir() == "up" && near(slice.txOffsetFreq(), 0.5),
          "fixture: slice holds DUP+ with +0.5 MHz");
    check(near(slice.effectiveTxOffsetMhz(true), 0.5),
          "fixture: USB slice on a VFO-wide duplex radio is 500 kHz off");

    const auto none = RadioCertificationTestAccess::clear(&slice, false);
    check(!none && slice.repeaterOffsetDir() == "up",
          "duplex that does not move the keyed stages is left alone");

    const auto held = RadioCertificationTestAccess::clear(&slice, true);
    check(held.has_value() && held->direction == "up" && near(held->txOffsetMhz, 0.5),
          "radiocert records the operator's DUP+ and offset");
    check(slice.repeaterOffsetDir() == "simplex" && near(slice.txOffsetFreq(), 0.0),
          "radiocert sets simplex before any keyed stage");
    check(near(slice.effectiveTxOffsetMhz(true), 0.0),
          "after the clear the keyed stages transmit on their own frequency");

    check(!RadioCertificationTestAccess::clear(&slice, true),
          "a second clear finds simplex and records nothing");

    RadioCertificationTestAccess::restore(&slice, *held);
    check(slice.repeaterOffsetDir() == "up" && near(slice.txOffsetFreq(), 0.5),
          "radiocert gives the operator's DUP+ and offset back after the run");
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    effectiveOffsetTable();
    radiocertClearsAndRestores();
    std::printf("%s: %d failure(s)\n", g_failures ? "FAILED" : "ALL PASSED", g_failures);
    return g_failures ? 1 : 0;
}

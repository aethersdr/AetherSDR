#include "core/control/RemoteDisplayCodec.h"
#include <QFile>
#include <cstdio>
#include <limits>

using namespace AetherSDR::control;
using Frame = RemoteDisplayFrame;

namespace {
int errors = 0;
void check(bool pass, const char* what)
{
    if (!pass) {
        std::fprintf(stderr, "FAIL %s\n", what);
        ++errors;
    }
}
}

int main(int argc, char** argv)
{
    if (argc != 2) { return 1; }
    QFile file(QString::fromLocal8Bit(argv[1]));
    if (!file.open(QIODevice::ReadOnly)) { return 1; }
    for (bool waterfall : {false, true}) {
        const QByteArray wire = QByteArray::fromHex(file.readLine().trimmed());
        const auto decoded = Frame::decode(wire);
        if (!decoded) { return 1; }
        Frame f = *decoded;
        check(f.encode() == wire && f.waterfall == waterfall && f.binding == 27 && f.epoch == 1
              && f.ordinal == (1ULL << 54) + 1 && f.data.emittedNs == 55
              && f.data.binsDbm == QVector<float>{-100.5f, -57}, "golden vector");
        check(!Frame::decode(wire.chopped(1)) && !Frame::decode(wire + 'x'), "length");
        for (int i : {0, 4, 5, 7, 8, 16}) {
            QByteArray corrupt = wire;
            corrupt[i] ^= char(0x80);
            check(!Frame::decode(corrupt), "header");
        }
        if (waterfall) {
            check((f.flags & Frame::Black) && !f.black && f.low < 0 && f.timecode == UINT32_MAX, "native");
            f.flags = Frame::Coherent | Frame::Geometry;
            f.timecode = 0;
            check(!f.encode().isEmpty(), "coherent wrap");
            f.flags |= Frame::Black;
            check(f.encode().isEmpty(), "ambiguous row");
        } else {
            check(f.data.decodeScale.valid() && f.data.sequence == 5, "scale and sequence");
            f.height = 0;
            check(f.encode().isEmpty(), "unknown height cannot calibrate");
            f.flags &= ~Frame::Calibrated;
            check(!f.encode().isEmpty(), "unknown height");
            f.binding++;
            check(f.encode().isEmpty(), "alias mismatch");
            f.binding--;
        }
        f.flags &= ~(Frame::Projected | Frame::Black);
        f.original = waterfall ? Frame::kMaxSamples : Frame::kMaxBins;
        f.data.binsDbm.fill(-80.f, f.original);
        check(f.encode().size() == 262144 && Frame::decode(f.encode()).has_value(), "maximum");
        ++f.original;
        f.data.binsDbm.append(-80);
        check(f.encode().isEmpty(), "oversize");
    }
    QVector<float> bins(65535, -120.f);
    bins[0] = -12;
    bins[65534] = -11;
    check(Frame::project(bins, 3) == QVector<float>{-12,-120,-11}, "edge peaks");
    check(Frame::project({1,3,2,4,6,0,7}, 3) == QVector<float>{3,4,7}, "fractional buckets");
    bins[3] = std::numeric_limits<float>::quiet_NaN();
    check(Frame::project(bins, 3).isEmpty(), "reject nonfinite before projection");
    check(Frame::project({1,2}, 1024).size() == 2, "no padding");
    DisplayCredit credit;
    for (int i = 0; i < 4; ++i) { check(credit.commit(262144), "fill credit"); }
    check(!credit.commit(1) && !credit.acknowledge(5), "full and future");
    check(credit.acknowledge(1) && credit.acknowledge(1) && credit.bytes() == 786432, "refund once");
    check(credit.acknowledge(4) && !credit.bytes(), "retired bytes");
    for (int i = 0; i < 256; ++i) { check(credit.commit(128), "bounded ledger"); }
    check(!credit.commit(128) && credit.acknowledge(260), "ordinal budget");
    for (int i = 0; i < 8; ++i) {
        check(credit.commit(32896) && credit.commit(65648), "one wide pair, 250 ms");
    }
    check(RemoteView::parse(RemoteView{}.json()) == RemoteView{} && !RemoteView::parse({}), "view");
    return errors != 0;
}

// TCI 2.1 §3.2.2 CW message parsing, as a logger's contest window sends it.
// Pure: no radio, no socket.
#include "core/TciProtocol.h"

#include <QStringList>
#include <cstdio>

using AetherSDR::TciProtocol;

namespace {
int failures = 0;
void check(bool ok, const char* message)
{
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", message);
    failures += !ok;
}

QString msg(const QString& wireArgs, int trxCount = 2)
{
    return TciProtocol::cwMsgTextFromArgs(wireArgs.split(QLatin1Char(',')), trxCount);
}
} // namespace

int main()
{
    check(msg(QStringLiteral("0,_,VU2TMP, 5NN22 ")) == QStringLiteral("VU2TMP 5NN22"),
          "«_» is an empty prefix and the parts join with one space (an ESM send)");
    check(msg(QStringLiteral("0,TU,RA6LH,599 004")) == QStringLiteral("TU RA6LH 599 004"),
          "the spec example keys «TU RA6LH 599 004»");
    check(msg(QStringLiteral("0,TU,RA6LH$2,599 004")) == QStringLiteral("TU RA6LH RA6LH 599 004"),
          "«CALL$2» keys the callsign twice");
    check(msg(QStringLiteral("0,TU,RA6LH$10,599")).isEmpty(),
          "a repeat count past 9 fails closed instead of keying «$10»");
    check(msg(QStringLiteral("0,TU,RA6LH$X,599")).isEmpty(),
          "a non-numeric repeat fails closed instead of keying «$X»");
    check(msg(QStringLiteral("0,TU,RA6LH$,599")).isEmpty(), "a bare «$» fails closed");
    check(msg(QStringLiteral("0,TU,$2,599")).isEmpty(), "a repeat of an empty callsign fails closed");
    check(msg(QStringLiteral("0,TU,K1ABC$X$2,599")).isEmpty(), "a trailing repeat cannot hide a bad repeat");
    check(msg(QStringLiteral("0,TU,K1ABC$2$3,599")).isEmpty(), "two repeats fail closed");
    check(msg(QStringLiteral("0,TU,K1ABC$$2,599")).isEmpty(), "a doubled repeat marker fails closed");
    check(msg(QStringLiteral("0,_,K1ABC$9,")).count(QStringLiteral("K1ABC")) == 9,
          "a single repeat of nine is valid");
    check(msg(QStringLiteral("0,TU,RA6LH$0,599")).isEmpty(), "a repeat count of 0 fails closed");
    check(msg(QStringLiteral("0,TU ,RA6LH, 599")) == QStringLiteral("TU RA6LH 599"),
          "a space the client already put at a joint is not doubled");
    check(msg(QStringLiteral("1,_,VU2CPL,")) == QStringLiteral("VU2CPL"),
          "the second receiver is a valid address and an empty suffix adds nothing");
    check(msg(QStringLiteral("0,_,5NN~TU,R^ 73*")) == QStringLiteral("5NN,TU R: 73;"),
          "reserved characters arrive escaped and are turned back");
    check(msg(QStringLiteral("VU2ABS")).isEmpty(),
          "the one-argument callsign correction never yields text to key");
    check(msg(QStringLiteral("2,_,VU2CPL,5NN")).isEmpty(),
          "a receiver index past the advertised count fails closed");
    check(msg(QStringLiteral("-1,_,VU2CPL,5NN")).isEmpty(), "a negative receiver index fails closed");
    check(msg(QStringLiteral("X,_,VU2CPL,5NN")).isEmpty(),
          "a non-numeric receiver slot is not keyed as text");
    check(msg(QStringLiteral("0,_,,")).isEmpty(), "a message with nothing in it keys nothing");
    check(msg(QStringLiteral("0,_,VU2CPL")) == QStringLiteral("VU2CPL"),
          "a message without a suffix field still keys its callsign");
    check(TciProtocol::decodeCwTextEscapes(QStringLiteral("A^B~C*D")) == QStringLiteral("A:B,C;D"),
          "the escape decoder maps ^ ~ * back to : , ;");

    if (failures) {
        std::printf("FAILED (%d failure%s)\n", failures, failures == 1 ? "" : "s");
        return 1;
    }
    std::printf("ALL PASSED\n");
    return 0;
}

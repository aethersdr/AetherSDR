// A panadapter added after the first one must show the RF gain its model
// already holds (#7816).
//
// Part 1 is behavioural, at the model layer: a Flex pan is published with its
// first status (rfgain= included) already applied, and the change-only
// rfGainChanged signal does not fire again for a repeat of that value. So a
// display wired inside panadapterAdded learns the gain only by reading
// pan->rfGain() there, never from the signal.
//
// Part 2 is a source-text pin, for the one claim no behavioural seam reaches:
// the panadapterAdded handler in MainWindow_Session.cpp (MainWindow cannot be
// constructed in a test, and SpectrumWidget links into none) seeds the
// spectrum widget and its overlay menu from pan->rfGain().
#include "TestSettingsProfile.h"
#include "PanControlTestFixture.h"

#include <QCoreApplication>
#include <QPointer>

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

using namespace AetherSDR;

namespace {
int failures = 0;

void check(bool condition, const char* message)
{
    std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
    failures += !condition;
}

const QString panId = QStringLiteral("0x40000001");
const QString panObject = QStringLiteral("display pan 0x40000001");

void publishedPanAlreadyHoldsItsGain()
{
    PanControlFixture f;
    // The radio reports the pan's gain before this client claims it.
    f.status(panObject, {{QStringLiteral("rfgain"), QStringLiteral("8")}});
    check(!f.radio.panadapter(panId), "an unclaimed pan's status is deferred");

    int gainAtPublication = -1;
    int changesAfterWiring = 0;
    QObject::connect(&f.radio, &RadioModel::panadapterAdded, &f.radio,
                     [&](PanadapterModel* pan) {
        gainAtPublication = pan->rfGain();
        // What MainWindow connects in its panadapterAdded handler.
        QObject::connect(pan, &PanadapterModel::rfGainChanged, pan,
                         [&](int) { ++changesAfterWiring; });
    });

    QPointer<PanadapterModel> pan = f.publish(panId);
    check(pan, "the claim publishes the pan");
    if (!pan) { return; }
    check(gainAtPublication == 8,
          "the pan's first rfgain= is in the model before panadapterAdded fires");
    check(changesAfterWiring == 0,
          "rfGainChanged has already fired before panadapterAdded wiring exists");

    f.status(panObject, {{QStringLiteral("rfgain"), QStringLiteral("8")}});
    check(changesAfterWiring == 0,
          "a repeat of the same gain does not fire rfGainChanged, so only a seed shows it");

    f.status(panObject, {{QStringLiteral("rfgain"), QStringLiteral("16")}});
    check(changesAfterWiring == 1 && pan->rfGain() == 16,
          "a new gain fires rfGainChanged once wiring exists");
}

std::string readFile(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

void panadapterAddedSeedsTheGain()
{
    const std::string src =
        readFile(std::string(AETHER_SOURCE_DIR) + "/src/gui/MainWindow_Session.cpp");
    check(!src.empty(), "MainWindow_Session.cpp was read");
    const size_t begin = src.find("&RadioModel::panadapterAdded,");
    check(begin != std::string::npos, "the panadapterAdded handler was found");
    if (begin == std::string::npos) { return; }
    // The handler ends before the next RadioModel connection in the file.
    const size_t end = src.find("connect(&m_radioModel,", begin);
    const std::string handler = src.substr(begin, end == std::string::npos
                                                       ? std::string::npos
                                                       : end - begin);
    check(handler.find("applet->spectrumWidget()->setRfGain(pan->rfGain());")
              != std::string::npos,
          "panadapterAdded seeds the spectrum widget's RF gain from the model");
    check(handler.find("applet->spectrumWidget()->overlayMenu()->setRfGain(pan->rfGain());")
              != std::string::npos,
          "panadapterAdded seeds the overlay menu's RF gain from the model");
}
} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile settings(QStringLiteral("pan-rf-gain-seed"));
    QCoreApplication app(argc, argv);
    publishedPanAlreadyHoldsItsGain();
    panadapterAddedSeedsTheGain();
    std::printf("%s\n", failures == 0 ? "all checks passed" : "checks failed");
    return failures == 0 ? 0 : 1;
}

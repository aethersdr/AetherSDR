#include "core/backends/icom/IcomCivBackend.h"
#include "models/MeterModel.h"

#include <QCoreApplication>

#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace AetherSDR;
using namespace AetherSDR::icom;

namespace AetherSDR::icom {

struct IcomCivBackendTestAccess {
    static void startKeyed(IcomCivBackend& backend, const IcomModel& model)
    {
        backend.m_connected = true;
        backend.m_sessionGeneration = 1;
        backend.m_model = &model;
        backend.m_frequencyHz = 14'100'000ULL;
        backend.publishMeterDefs();
        backend.m_keyed = true;
        backend.m_meters.setTransmitting(true);
    }

    static void deliver(IcomCivBackend& backend, const CivFrame& frame)
    {
        backend.onCivFrame(frame, 1);
    }
};

}

namespace {

int failures = 0;

void check(bool condition, const std::string& message)
{
    std::cout << (condition ? "ok: " : "FAIL: ") << message << '\n';
    if (!condition) {
        ++failures;
    }
}

struct Fixture {
    explicit Fixture(std::uint8_t civAddress)
        : address(civAddress)
    {
        QObject::connect(&backend, &IRadioBackend::meterDefined, &meters,
                         [this](const MeterDef& def) { meters.defineMeter(def); });
        QObject::connect(&backend, &IRadioBackend::meterUpdate, &meters,
                         [this](const QString& id, double value) {
            QString source;
            QString name;
            int sourceIndex = -1;
            if (MeterModel::splitMeterId(id, &source, &name, &sourceIndex)) {
                meters.updateValueByName(source, name, static_cast<float>(value), sourceIndex);
            }
        });
        const IcomModel* model = modelForId(civAddress);
        check(model != nullptr, "the fixture resolves its model");
        if (model) {
            IcomCivBackendTestAccess::startKeyed(backend, *model);
        }
    }

    void read(std::uint8_t sub, std::vector<std::uint8_t> bcd)
    {
        CivFrame frame;
        frame.to = kControllerAddress;
        frame.from = address;
        frame.cmd = cmd::kMeter;
        frame.hasSub = true;
        frame.sub = sub;
        frame.data = std::move(bcd);
        IcomCivBackendTestAccess::deliver(backend, frame);
    }

    std::uint8_t address;
    IcomCivBackend backend;
    MeterModel meters;
};

void checkReading(float actual, double expected, const std::string& message)
{
    check(std::fabs(actual - expected) < 0.05,
          message + " (got " + std::to_string(actual) + ")");
}

void testDocumentedModel(std::uint8_t address, const std::string& name,
                         std::vector<std::uint8_t> fullPowerBcd, double ratedWatts)
{
    Fixture radio(address);
    radio.read(meter::kPower, {0x01, 0x43});
    checkReading(radio.meters.fwdPowerInstant(), ratedWatts / 2.0,
                 name + " raw 143 reaches the meters as half of rated power");
    radio.read(meter::kPower, std::move(fullPowerBcd));
    checkReading(radio.meters.fwdPowerInstant(), ratedWatts,
                 name + " reaches rated power at its documented full-scale raw");
    radio.read(meter::kPower, {0x00, 0x00});
    checkReading(radio.meters.fwdPowerInstant(), 0.0, name + " raw 0 is 0 W");

    radio.read(meter::kComp, {0x02, 0x41});
    checkReading(radio.meters.value(radio.meters.findMeter(QStringLiteral("TX"),
                                                           QStringLiteral("COMPPEAK"))),
                 30.0, name + " raw 241 is 30 dB of compression");
    checkReading(radio.backend.capabilities().compressionMaximumDb, 30.0,
                 name + " declares a 30 dB compression face");
}

void testUncalibratedModel()
{
    Fixture radio(0xAC);
    const int power = radio.meters.findMeter(QStringLiteral("TX"), QStringLiteral("FWDPWR"));
    const MeterDef* def = radio.meters.meterDef(power);
    check(def && def->unit == QStringLiteral("Percent"),
          "a model with no Po curve declares relative power");
    radio.read(meter::kPower, {0x01, 0x43});
    radio.read(meter::kSwr, {0x00, 0x48});
    checkReading(radio.meters.fwdPowerInstant(), 0.0,
                 "relative power never becomes watts");
    check(!radio.meters.fwdPowerIfLive(), "relative power is not a live watt reading");
    check(radio.meters.swrIfLive() && std::fabs(*radio.meters.swrIfLive() - 1.5f) < 0.01f,
          "SWR stays live while relative power is present");
    radio.read(meter::kPower, {0x00, 0x00});
    check(!radio.meters.swrIfLive(), "SWR is withdrawn when relative power is zero");
}

}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    testDocumentedModel(0x98, "IC-7610", {0x02, 0x12}, 100.0);
    testDocumentedModel(0xB2, "IC-7760", {0x02, 0x12}, 200.0);
    testDocumentedModel(0x8E, "IC-7851", {0x02, 0x13}, 200.0);
    testUncalibratedModel();
    return failures == 0 ? 0 : 1;
}

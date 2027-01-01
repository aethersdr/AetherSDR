#include "PanControlTestFixture.h"
#include "TestSettingsProfile.h"
#include "models/HeadlessPanSizing.h"

#include <QCoreApplication>
#include <cstdio>

namespace AetherSDR {
class HeadlessPanSizingTestAccess {
public:
    static HeadlessPanSizing& enable(RadioModel& radio)
    {
        radio.enableHeadlessPanSizing();
        return *radio.m_headlessSizing;
    }
    static bool eligible(HeadlessPanSizing& sizing, quint32 id)
    {
        const auto e = sizing.m_pans.value(id);
        return e && sizing.eligible(*e);
    }
};
}

using namespace AetherSDR;
namespace {
using Access = HeadlessPanSizingTestAccess;
constexpr quint32 kPan = 0x40000001;
const QString kId = QStringLiteral("0x40000001");
const QString kObject = QStringLiteral("display pan 0x40000001");
int failures = 0;

void check(bool ok, const char* message)
{
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", message);
    failures += !ok;
}

void startup()
{
    for (bool enabled : {false, true}) {
        PanControlFixture f;
        f.backend->onRadioSessionEstablished();
        HeadlessPanSizing* sizing = enabled ? &Access::enable(f.radio) : nullptr;
        int hints = 0;
        QObject::connect(&f.radio, &RadioModel::panDimensionsNeeded, &f.radio,
                         [&](const QString&) { ++hints; });
        f.status(kObject, {{"client_handle", "0x71"}, {"center", "14.1"}, {"bandwidth", "0.2"},
                           {"x_pixels", "50"}, {"y_pixels", "20"}});
        check(hints && f.backend->commands().filter("xpixels").isEmpty(),
              "a startup hint alone sends no dimensions");
        if (!sizing) { continue; }
        const auto initial = sizing->snapshot(kPan);
        check(initial && initial->x == 50 && initial->y == 20 && !Access::eligible(*sizing, kPan),
              "early reports survive publication without authorizing a write");
        TxOperationIntegrationTestAccess::acceptGuiRegistration(f.radio);
        sizing->registered();
        check(Access::eligible(*sizing, kPan), "local registration admits a published owned stream");
        f.remove(kId);
        check(!sizing->snapshot(kPan), "removal retires the observation");
    }
}
}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("headless-pan-sizing"));
    if (!profile.isValid()) { return 1; }
    QCoreApplication app(argc, argv);
    startup();
    return failures ? 1 : 0;
}

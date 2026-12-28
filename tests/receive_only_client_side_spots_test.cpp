#include "TestSettingsProfile.h"
#include "core/SpotCommandPolicy.h"
#include "core/backends/RadioCapabilities.h"
#include "core/backends/anan/AnanBackend.h"
#ifdef AETHER_BACKEND_RTL
#include "core/backends/rtl/RtlSdrBackend.h"
#endif

#include <QCoreApplication>
#include <QString>

#include <cstdio>

using namespace AetherSDR;

namespace {

int failures = 0;

void check(bool condition, const char* backend, const char* label)
{
    std::printf("%s %s: %s\n", condition ? "[ OK ]" : "[FAIL]", backend, label);
    if (!condition) {
        ++failures;
    }
}

void checkSpotsStayInClient(const RadioCapabilities& caps, const char* backend)
{
    check(!caps.spotControl.has_value(), backend, "has no radio-side spot service");
    check(caps.alwaysUseClientSideSpots, backend, "declares client-side spots");
    check(!SpotCommandPolicy::shouldSendSpotAddCommands(caps.alwaysUseClientSideSpots),
          backend, "spots stay in the client with Passive off");
}

}

int main(int argc, char** argv)
{
    TestSettingsProfile settingsProfile(QStringLiteral("receive-only-client-side-spots-test"));
    if (!settingsProfile.isValid()) {
        std::fprintf(stderr, "FAIL: could not create an isolated settings profile\n");
        return 1;
    }
    QCoreApplication app(argc, argv);

    check(!SpotCommandPolicy::passiveSpotsModeEnabled(), "profile", "Passive starts off");

    const anan::AnanBackend ananBackend;
    checkSpotsStayInClient(ananBackend.capabilities(), "ANAN");
#ifdef AETHER_BACKEND_RTL
    const rtl::RtlSdrBackend rtlBackend;
    checkSpotsStayInClient(rtlBackend.capabilities(), "RTL-SDR");
#endif

    return failures == 0 ? 0 : 1;
}

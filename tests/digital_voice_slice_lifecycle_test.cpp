#include "core/DigitalVoiceFeature.h"
#include "models/SliceModel.h"

#include <QCoreApplication>
#include <QSignalSpy>

#include <iostream>
#include <memory>

namespace {

bool expect(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
    }
    return condition;
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    bool ok = true;

    using namespace AetherSDR;
    DigitalVoiceModeRegistry& registry = DigitalVoiceModeRegistry::instance();
    registry.deactivateMode(DigitalVoiceModeId::DStar);
    registry.activateMode(DigitalVoiceModeId::DStar);
    QSignalSpy activeSliceSpy(&registry,
                              &DigitalVoiceModeRegistry::activeSliceChanged);

    SliceModel first(1);
    first.setMode(QStringLiteral("LSB"));
#ifndef AETHER_ENABLE_RADE_V2
    first.setMode(QStringLiteral("RAD2"));
    ok &= expect(first.mode() == "LSB" && !modeActionModes().contains("RAD2")
                 && !digitalVoiceModeSelectable("RAD2"), "provider absent");
#endif
    first.setMode(QStringLiteral("DSTR"));
    const std::optional<DigitalVoiceSliceClaim> initialClaim = registry.activeClaim();
    ok &= expect(initialClaim.has_value()
                 && initialClaim->sliceId == 1
                 && initialClaim->previousMode == QStringLiteral("LSB"),
                 "slice claim retains the operator's previous mode");
    ok &= expect(activeSliceSpy.size() == 1
                 && activeSliceSpy.takeFirst().at(0).toInt() == 1,
                 "slice claim announces the controlled slice");

    SliceModel second(2);
    int correctionCount = 0;
    QString correctionMode;
    QObject::connect(&second, &SliceModel::modeChangeRequested,
                     [&correctionCount, &correctionMode](const QString& mode) {
        ++correctionCount;
        correctionMode = mode;
    });
    SliceDelta conflictingStatus;
    conflictingStatus.mode = QStringLiteral("DSTR");
    second.applyChanges(conflictingStatus);
    ok &= expect(second.mode() == QStringLiteral("USB"),
                 "rejected radio claim does not enter DSTR locally");
    ok &= expect(correctionCount == 1 && correctionMode == QStringLiteral("USB"),
                 "rejected radio claim requests a radio-side mode correction");

    QObject::connect(&second, &SliceModel::digitalVoiceSliceDisplaced,
                     [&first](int sliceId, const QString& previousMode) {
        if (sliceId == first.sliceId()) {
            first.setMode(previousMode);
        }
    });
    second.setMode(QStringLiteral("FM"));
    second.setMode(QStringLiteral("DSTR"));
    const std::optional<DigitalVoiceSliceClaim> transferredClaim =
        registry.activeClaim();
    ok &= expect(first.mode() == QStringLiteral("LSB"),
                 "operator transfer restores the previous D-STAR slice");
    ok &= expect(second.mode() == QStringLiteral("DSTR")
                 && transferredClaim.has_value()
                 && transferredClaim->sliceId == 2
                 && transferredClaim->previousMode == QStringLiteral("FM"),
                 "operator transfer moves the D-STAR claim to the selected slice");

    const std::optional<DigitalVoiceSliceClaim> stoppedClaim =
        registry.deactivateMode(DigitalVoiceModeId::DStar);
    ok &= expect(stoppedClaim.has_value()
                 && stoppedClaim->sliceId == 2
                 && stoppedClaim->previousMode == QStringLiteral("FM"),
                 "service stop returns the controlled slice and restore mode");
    second.setMode(stoppedClaim->previousMode);
    ok &= expect(second.mode() == QStringLiteral("FM"),
                 "controlled slice restores without being removed");
    ok &= expect(!activeSliceSpy.isEmpty()
                 && activeSliceSpy.constLast().at(0).toInt() == -1,
                 "service stop announces that no slice is controlled");

    registry.activateMode(DigitalVoiceModeId::DStar);
    first.setMode(QStringLiteral("DSTR"));
    registry.deactivateMode(DigitalVoiceModeId::DStar);
    ok &= expect(first.mode() == QStringLiteral("DSTR"),
                 "fixture retains restored DSTR while registry is inactive");

    registry.activateMode(DigitalVoiceModeId::DStar);
    first.setMode(QStringLiteral("DSTR"));
    ok &= expect(registry.activeSliceId() == 1,
                 "unchanged restored DSTR reclaims its slice");

    registry.deactivateMode(DigitalVoiceModeId::DStar);
    first.setMode(QStringLiteral("LSB"));

    // D-STAR needs its helper: with it stopped, a slice in DSTR has no codec
    // anywhere, unlike RAD2, which another client may provide.
    correctionCount = 0;
    second.applyChanges(conflictingStatus);
    ok &= expect(second.mode() == QStringLiteral("FM")
                 && correctionCount == 1 && correctionMode == QStringLiteral("FM"),
                 "DSTR reported while the helper is stopped is still corrected");
    registry.activateMode(DigitalVoiceModeId::DStar);
    auto old = std::make_unique<SliceModel>(0);
    old->setMode(QStringLiteral("USB"));
    old->setMode(QStringLiteral("DSTR"));
    registry.deactivateMode(DigitalVoiceModeId::DStar);
    registry.activateMode(DigitalVoiceModeId::DStar);
    SliceModel replacement(0);
    replacement.setMode(QStringLiteral("FM"));
    replacement.setMode(QStringLiteral("DSTR"));
    old.reset();
    ok &= expect(registry.activeSliceId(DigitalVoiceModeId::DStar) == 0,
                 "late destruction cannot release a replacement with the same ID");
    SliceModel unrelated(0);
    unrelated.setMode(QStringLiteral("LSB"));
    unrelated.applyChanges(conflictingStatus);
    ok &= expect(unrelated.mode() != QStringLiteral("DSTR"),
                 "a radio report cannot adopt another instance's D-STAR claim");
    replacement.retireDigitalVoiceClaim();
    ok &= expect(registry.activeSliceId() == -1, "retirement promptly releases its own claim");
    replacement.setMode(QStringLiteral("DSTR"));
    ok &= expect(registry.activeClaim() && registry.activeClaim()->instance == replacement.digitalVoiceInstance(),
                 "reclaimed slice gets a fresh identity");
    registry.deactivateMode(DigitalVoiceModeId::DStar);
    return ok ? 0 : 1;
}

// RTTY decoder enable state (#5353) — the operator's explicit "I want this
// pane" flag, stored in the feature's own nested object (Principle V).
//
// The bug this pins: RTTY pane visibility used to be derived entirely from
// slice mode, so the ✕ button lasted only until the next refresh — a slice
// switch, an active-pan change, or the rtty_mark echo the radio sends on a
// band change all recomputed `mode == "RTTY"` and put the pane back up.
// This test covers the persisted enable flag and its shared settings object.
// MainWindow's close signal, slice refreshes and Radio Setup re-enable wiring
// require separate UI validation; reading this flag does not exercise them.
//
// The other assertion is the one the shared blob makes easy to get wrong:
// `enabled` and `sensitivity` live in the same object, so writing either must
// never drop the other (Principle XIV — the object is written whole).
//
// Runs in its own process: AppSettings is a process-wide singleton.

#include "TestSettingsProfile.h"

#include "core/AppSettings.h"
#include "gui/RttyDecodeSettings.h"
#include "models/RttyRxModel.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>

#include <cstdio>

using namespace AetherSDR;

static int g_failures = 0;
static void check(bool ok, const char* what)
{
    std::printf("[%s] %s\n", ok ? " OK " : "FAIL", what);
    if (!ok) {
        ++g_failures;
    }
}

int main(int argc, char** argv)
{
    // BEFORE QCoreApplication and before the first AppSettings touch — the
    // profile redirects the settings home, and Qt caches those paths.
    TestSettingsProfile profile(QStringLiteral("rtty-decode-settings-test"));
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();

    // ---- default on an empty document --------------------------------------
    check(RttyDecodeSettings::enabled(),
          "defaults to enabled: a session that never closes the pane behaves "
          "exactly as it did before #5353");
    check(RttyDecodeSettings::sensitivity() == kRttySensitivityDefault,
          "sensitivity default is unchanged by the new field");

    // ---- persisted dismissal state ----------------------------------------
    RttyDecodeSettings::setEnabled(false);
    check(!RttyDecodeSettings::enabled(), "disabled state round-trips");

    // Survives a full reload of the settings document too — the operator's
    // choice outlives the session, like the CW decode toggles.
    AppSettings::instance().load();
    check(!RttyDecodeSettings::enabled(), "disabled state persists across reload");

    // ---- the re-enable control ---------------------------------------------
    RttyDecodeSettings::setEnabled(true);
    check(RttyDecodeSettings::enabled(),
          "enabled state round-trips");

    // ---- neither field clobbers the other ----------------------------------
    RttyDecodeSettings::setSensitivity(38);
    RttyDecodeSettings::setEnabled(false);
    check(RttyDecodeSettings::sensitivity() == 38,
          "setEnabled() preserves the sibling sensitivity field");
    RttyDecodeSettings::setSensitivity(72);
    check(!RttyDecodeSettings::enabled(),
          "setSensitivity() preserves the sibling enabled field");
    check(RttyDecodeSettings::sensitivity() == 72, "sensitivity round-trips");

    // ---- REV: the flat key's old meaning is not carried over (#7408) ---------
    AppSettings::instance().setValue("RttyDecoderReverse", "true");
    check(!RttyDecodeSettings::reverse(), "a saved RttyDecoderReverse is ignored: REV defaults to off");
    RttyDecodeSettings::setReverse(true);
    check(RttyDecodeSettings::reverse() && !RttyDecodeSettings::enabled()
              && RttyDecodeSettings::sensitivity() == 72,
          "setReverse() round-trips and preserves the sibling fields");

    // ---- stored shape: one nested object, not loose flat keys (Principle V) --
    {
        const QJsonObject o = QJsonDocument::fromJson(
            AppSettings::instance().value("RttyDecoder").toString().toUtf8()).object();
        check(o.value("enabled").toString() == QStringLiteral("False"),
              "enabled is a field of the RttyDecoder object");
        check(o.value("sensitivity").toInt() == 72,
              "sensitivity is a field of the same object");
        check(!AppSettings::instance().contains("RttyDecodeEnabled"),
              "no loose flat key was added alongside the owned object");
    }

    // ---- hand-edited / out-of-range values fail safe ------------------------
    RttyDecodeSettings::setSensitivity(-5);
    check(RttyDecodeSettings::sensitivity() == 0, "clamped below");
    RttyDecodeSettings::setSensitivity(250);
    check(RttyDecodeSettings::sensitivity() == 100, "clamped above");

    // ---- the receive decoder and each decoder's own Sens (#7680) -------------
    check(RttyDecodeSettings::backend() == QStringLiteral("aethersdr"),
          "the receive decoder defaults to the in-tree one");
    RttyDecodeSettings::setBackend(QStringLiteral("fldigi"));
    check(RttyDecodeSettings::backend() == QStringLiteral("fldigi"), "backend round-trips");
    RttyDecodeSettings::setSensitivity(40);
    RttyDecodeSettings::setSensitivity(QStringLiteral("fldigi"), 65);
    check(RttyDecodeSettings::sensitivity(QStringLiteral("aethersdr")) == 40
              && RttyDecodeSettings::sensitivity() == 40,
          "the in-tree decoder's Sens is the sensitivity field, untouched by another's");
    check(RttyDecodeSettings::sensitivity(QStringLiteral("fldigi")) == 65,
          "another decoder keeps its own Sens");
    check(RttyDecodeSettings::sensitivity(QStringLiteral("deeprtty")) == kRttySensitivityDefault,
          "a decoder with no saved Sens starts at the default");
    {
        const QJsonObject o = QJsonDocument::fromJson(
            AppSettings::instance().value("RttyDecoder").toString().toUtf8()).object();
        check(o.value("backend").toString() == QStringLiteral("fldigi")
                  && o.value("sensitivity").toInt() == 40
                  && o.value("sensitivityByBackend").toObject().value("fldigi").toInt() == 65
                  && !o.value("enabled").toString().isEmpty(),
              "backend and per-decoder Sens are fields of the same object, beside enabled");
    }
    RttyDecodeSettings::setSensitivity(QStringLiteral("aethersdr"), 33);
    check(RttyDecodeSettings::sensitivity() == 33
              && !QJsonDocument::fromJson(
                      AppSettings::instance().value("RttyDecoder").toString().toUtf8())
                      .object().value("sensitivityByBackend").toObject().contains("aethersdr"),
          "saving the in-tree decoder's Sens by key writes the sensitivity field");
    RttyDecodeSettings::setOptions(QStringLiteral("fldigi"),
                                   {{QStringLiteral("afc"), false}, {QStringLiteral("squelchLevel"), 7.5}});
    {
        const QVariantMap options = RttyDecodeSettings::options(QStringLiteral("fldigi"));
        const QJsonObject o = QJsonDocument::fromJson(
            AppSettings::instance().value("RttyDecoder").toString().toUtf8()).object();
        check(options.value(QStringLiteral("afc")).toBool() == false
                  && options.value(QStringLiteral("squelchLevel")).toDouble() == 7.5
                  && o.value("optionsByBackend").toObject().value("fldigi").toObject().size() == 2
                  && o.value("sensitivity").toInt() == 33,
              "a decoder's own settings round-trip in optionsByBackend, beside the other fields");
        check(RttyDecodeSettings::options(QStringLiteral("deeprtty")).isEmpty(),
              "a decoder with no saved settings reads none");
    }
    {
        // The gear menu hands over every setting; only the ones off their default are saved.
        const QVariantMap defaults = RttyRxModel::defaultOptions(QStringLiteral("fldigi"));
        QVariantMap menu = defaults;
        menu[QStringLiteral("afc")] = false;
        menu[QStringLiteral("afcSpeed")] = 1.0;   // a number read back from the saved JSON
        RttyDecodeSettings::setOptions(QStringLiteral("fldigi"), menu, defaults);
        const QJsonObject saved = QJsonDocument::fromJson(
            AppSettings::instance().value("RttyDecoder").toString().toUtf8())
            .object().value("optionsByBackend").toObject().value("fldigi").toObject();
        check(saved.size() == 1 && saved.value("afc") == QJsonValue(false),
              "one changed gear-menu setting saves that setting alone, not every default");
        menu[QStringLiteral("afc")] = true;
        RttyDecodeSettings::setOptions(QStringLiteral("fldigi"), menu, defaults);
        check(RttyDecodeSettings::options(QStringLiteral("fldigi")).isEmpty()
                  && !QJsonDocument::fromJson(
                          AppSettings::instance().value("RttyDecoder").toString().toUtf8())
                          .object().contains("optionsByBackend")
                  && RttyDecodeSettings::sensitivity() == 33,
              "setting it back to its default leaves nothing saved for the decoder");
    }
    RttyDecodeSettings::setSensitivity(QStringLiteral("fldigi"), 250);
    check(RttyDecodeSettings::sensitivity(QStringLiteral("fldigi")) == 100,
          "another decoder's Sens is clamped too");

    std::printf("%s (%d failures)\n", g_failures ? "FAIL" : "OK", g_failures);
    return g_failures ? 1 : 0;
}

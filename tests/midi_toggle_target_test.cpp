#include "gui/MidiToggleTarget.h"

#include <QFile>
#include <QRegularExpression>
#include <QString>

#include <cstdio>

using AetherSDR::midiToggleTarget;

namespace {

int failures = 0;

void check(bool ok, const QString& what)
{
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", qPrintable(what));
    failures += ok ? 0 : 1;
}

struct Slice {};

QString source(const char* name)
{
    QFile file(QStringLiteral(AETHER_SOURCE_DIR "/src/gui/") + QLatin1String(name));
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
}

int checkToggles(const QString& text, const QString& start, const QString& end)
{
    int count = 0;
    const QRegularExpression from(start, QRegularExpression::MultilineOption);
    const QRegularExpression to(end, QRegularExpression::MultilineOption);
    auto it = from.globalMatch(text);
    while (it.hasNext()) {
        const auto match = it.next();
        const auto stop = to.match(text, match.capturedEnd());
        const QString block = text.mid(match.capturedStart(),
            (stop.hasMatch() ? stop.capturedStart() : text.size()) - match.capturedStart());
        check(!block.contains(QLatin1String("activeSlice()"))
                  && !block.contains(QLatin1String("activePanadapter()")),
              block.section(QLatin1Char('\n'), 0, 0).trimmed()
                  + QStringLiteral(" does not read the active slice directly"));
        ++count;
    }
    return count;
}

}  // namespace

int main()
{
    Slice a;
    Slice b;
    Slice* const none = nullptr;
    check(midiToggleTarget(&a, &b, false) == &b, QStringLiteral("no split: the TX slice"));
    check(midiToggleTarget(&a, &b, true) == &a, QStringLiteral("split shown: the active slice"));
    check(midiToggleTarget(&a, &a, false) == &a, QStringLiteral("one slice is both"));
    check(midiToggleTarget(&a, none, false) == &a, QStringLiteral("no TX slice: the active slice"));
    check(midiToggleTarget(none, &b, false) == &b, QStringLiteral("no active slice: the TX slice"));
    check(midiToggleTarget(none, none, false) == nullptr, QStringLiteral("no slices: nothing"));

    const QString controllers = source("MainWindow_Controllers.cpp");
    const QString actions = source("MainWindow_ControlActions.cpp");
    check(checkToggles(controllers, QStringLiteral("^    reg\\(\"[^\"]+\", \"[^\"]+\", \"[^\"]+\", P::Toggle"),
                       QStringLiteral("^    (?=reg\\(|//|struct|const|auto|\\{)|^#|^\\}")) >= 25,
          QStringLiteral("the MIDI toggles were found"));
    check(checkToggles(actions, QStringLiteral("^ +reg\\.add\\(A::toggle\\("),
                       QStringLiteral("^    (?:\\}|reg\\.add|struct|//|const)")) >= 10,
          QStringLiteral("the shared toggles were found"));

    const qsizetype handler = controllers.indexOf(QLatin1String("&MidiControlManager::paramActionTrace"));
    const qsizetype pick = controllers.indexOf(
        QLatin1String("midiToggleTarget(activeSlice(), m_radioModel.txSlice(), splitBadgeShown())"), handler);
    const qsizetype read = controllers.indexOf(QLatin1String("m_midiGetters.find(paramId)"), handler);
    check(handler >= 0 && pick > handler && read > pick,
          QStringLiteral("a MIDI toggle picks its slice before it reads or writes"));
    return failures ? 1 : 0;
}

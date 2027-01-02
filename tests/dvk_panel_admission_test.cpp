// #6244 review — the DVK panel admits one operation at a time from the moment
// a start is sent, not from the radio's echo, and none during a WAV transfer.
// A real DvkPanel and DvkModel; commands are captured, nothing reaches a radio.
#include "FlexTransmitServiceStatusTestSupport.h"
#include "TestSettingsProfile.h"
#include "core/TxKeyingMarker.h"
#include "core/backends/flex/CommandParser.h"
#include "gui/DvkPanel.h"
#include "models/DvkModel.h"

#include <QAccessible>
#include <QApplication>
#include <QElapsedTimer>
#include <QHash>
#include <QLabel>
#include <QPushButton>
#include <QStringList>

#include <cstdio>

using namespace AetherSDR;

namespace {

int g_failed = 0;
int g_total = 0;

void report(const char* label, bool ok)
{
    ++g_total;
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", label);
    if (!ok) {
        ++g_failed;
    }
}

void feed(DvkModel& model, const QString& line)
{
    const ParsedMessage msg = CommandParser::parseLine(line);
    applyDvkStatus(model, msg.object, msg.kvs);
}

// NameChanged events per widget, through Qt's accessibility update hook.
QHash<QObject*, int> g_nameChanges;
void countNameChanges(QAccessibleEvent* event)
{
    if (event->type() == QAccessible::NameChanged) {
        ++g_nameChanges[event->object()];
    }
}

void spin(int ms)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        QApplication::processEvents(QEventLoop::AllEvents, 20);
    }
}

void seed(DvkModel& model)
{
    feed(model, QStringLiteral("S1|dvk status=idle enabled=1"));
    for (int id = 1; id <= 12; ++id) {
        feed(model, QStringLiteral("S1|dvk added id=%1 name=\"Recording %1\" duration=%2")
                        .arg(id).arg(id == 1 ? 2000 : 0));
    }
}

}  // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("dvk-panel-admission-test"));
    if (!profile.isValid()) {
        return 1;
    }
    QApplication app(argc, argv);

    {
        // The reviewer's probe: PREV, then REC, with no status in between.
        DvkModel model;
        DvkPanel panel(&model);
        QList<DvkRequest> sent;
        QObject::connect(&model, &DvkModel::controlRequested, &model,
                         [&sent](const DvkRequest& request, quint64) { sent << request; });
        seed(model);
        auto* rec = panel.findChild<QPushButton*>(QStringLiteral("dvkRecord"));
        auto* prev = panel.findChild<QPushButton*>(QStringLiteral("dvkPreview"));
        auto* f1 = panel.findChild<QPushButton*>(QStringLiteral("dvkPlaySlot1"));
        auto* stop = panel.findChild<QPushButton*>(QStringLiteral("dvkStop"));
        if (!rec || !prev || !f1 || !stop) {
            std::fprintf(stderr, "Missing panel controls\n");
            return 1;
        }

        prev->click();
        rec->click();
        f1->click();
        report("two starts before the first echo send one command",
               sent == QList<DvkRequest>{{DvkRequest::Operation::PreviewStart, 1, {}}});
        report("the refused REC press does not stay checked", !rec->isChecked());

        stop->click();
        report("STOP before the echo stops the pending start",
               sent.size() == 2 && sent.last().operation == DvkRequest::Operation::PreviewStop);
    }

    {
        // AetherTX's SEND has the transmitter: no message starts beside it.
        DvkModel model;
        DvkPanel panel(&model);
        QList<DvkRequest> sent;
        QObject::connect(&model, &DvkModel::controlRequested, &model,
                         [&sent](const DvkRequest& request, quint64) { sent << request; });
        seed(model);
        auto* f1 = panel.findChild<QPushButton*>(QStringLiteral("dvkPlaySlot1"));
        const bool before = panel.slotStartable(1);
        panel.setSendingRecording(true);
        f1->click();
        report("no keyer message starts while SEND transmits",
               before && sent.isEmpty() && !f1->isEnabled() && !panel.slotStartable(1));
        panel.setSendingRecording(false);
        f1->click();
        report("and it starts again afterwards", sent.size() == 1);
    }

    {
        // A running import or export blocks every start control.
        DvkModel model;
        DvkPanel panel(&model);
        QList<DvkRequest> sent;
        QObject::connect(&model, &DvkModel::controlRequested, &model,
                         [&sent](const DvkRequest& request, quint64) { sent << request; });
        seed(model);
        model.setTransferActive(true);
        panel.findChild<QPushButton*>(QStringLiteral("dvkRecord"))->click();
        panel.findChild<QPushButton*>(QStringLiteral("dvkPlaySlot1"))->click();
        report("REC and an F-key during a WAV transfer send nothing", sent.isEmpty());
        model.setTransferActive(false);
        panel.findChild<QPushButton*>(QStringLiteral("dvkRecord"))->click();
        report("the transfer's end admits REC again",
               sent == QList<DvkRequest>{{DvkRequest::Operation::RecordStart, 1, {}}});
    }

    {
        // Review #6262: setAccessibleName() and QLabel::setText() emit their own
        // NameChanged. The panel adds none of its own, so each real change is
        // one event, unchanged reloads are none, and the elapsed tick is silent.
        QAccessible::setActive(true);
        QAccessible::installUpdateHandler(countNameChanges);
        DvkModel model;
        DvkPanel panel(&model);
        panel.show();
        auto* f3 = panel.findChild<QPushButton*>(QStringLiteral("dvkPlaySlot3"));
        auto* status = panel.findChild<QLabel*>(QStringLiteral("dvkStatus"));

        g_nameChanges.clear();
        seed(model);
        int fkeyEvents = 0;
        for (int id = 1; id <= 12; ++id) {
            fkeyEvents += g_nameChanges.value(
                panel.findChild<QPushButton*>(QStringLiteral("dvkPlaySlot%1").arg(id)));
        }
        report("loading slots whose names did not change emits no F-key NameChanged",
               fkeyEvents == 0);

        g_nameChanges.clear();
        feed(model, QStringLiteral("S1|dvk id=3 name=\"CQ Contest\" duration=4210"));
        spin(300);  // past any deferred announcement
        report("a rename emits exactly one NameChanged on its F-key",
               g_nameChanges.value(f3) == 1);

        g_nameChanges.clear();
        feed(model, QStringLiteral("S1|dvk status=preview id=3 enabled=1"));
        spin(550);  // five elapsed-time ticks
        report("a state change is one status NameChanged; the elapsed tick adds none",
               g_nameChanges.value(status) == 1);

        g_nameChanges.clear();
        feed(model, QStringLiteral("S0|dvk status=idle enabled=1"));
        model.reset();
        report("disconnect announces the state once and only the renamed slot's F-key",
               g_nameChanges.value(status) == 1 && g_nameChanges.value(f3) == 1);
        QAccessible::installUpdateHandler(nullptr);
    }

    {
        // The bridge refuses controls marked as keying TX.
        DvkModel model;
        DvkPanel panel(&model);
        bool allMarked = panel.findChild<QPushButton*>(QStringLiteral("dvkPlay"))
                             ->property(kTxKeyingProperty).toBool();
        for (int id = 1; id <= 12; ++id) {
            allMarked = allMarked
                && panel.findChild<QPushButton*>(QStringLiteral("dvkPlaySlot%1").arg(id))
                       ->property(kTxKeyingProperty).toBool();
        }
        report("PLAY and every F-key are marked as keying TX", allMarked);
        report("REC and PREV are not (they never key the radio)",
               !panel.findChild<QPushButton*>(QStringLiteral("dvkRecord"))->property(kTxKeyingProperty).toBool()
                   && !panel.findChild<QPushButton*>(QStringLiteral("dvkPreview"))->property(kTxKeyingProperty).toBool());
    }

    std::printf("\n%d/%d passed\n", g_total - g_failed, g_total);
    return g_failed == 0 ? 0 : 1;
}

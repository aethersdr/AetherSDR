#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/SliceDelta.h"
#include "gui/RxApplet.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"

#include <QApplication>
#include <QPushButton>
#include <QSignalSpy>
#include <QtTest>

#include <memory>

using namespace AetherSDR;

namespace {

using Edges = std::pair<int, int>;

class PresetBackend final : public IRadioBackend {
public:
    RadioCapabilities caps;
    QList<int> selectedPresets;
    RadioCapabilities capabilities() const override { return caps; }
    bool isConnected() const override { return true; }
    void connectRadio(const RadioConnectRequest&) override {}
    void disconnectRadio() override {}
    void setSliceFrequency(int, double) override {}
    void setSliceMode(int, const QString&) override {}
    void setSliceFilter(int, int, int) override {}
    void setSliceFilterPreset(int, int presetId) override { selectedPresets.append(presetId); }
    void setSliceAgc(int, const QString&, int) override {}
    void setPanCenter(const QString&, double, PanCenterIntent) override {}
    void setKeying(bool, const TxCoordinator::Operation&,
                   const TxCoordinator::Completion&) override {}
    void invokeExtension(const QString&, const QString&, quint64, const QVariant&) override {}
};

void setReceiver(SliceModel& slice, const QString& mode, Edges edges)
{
    SliceDelta delta;
    delta.mode = mode;
    delta.filterLow = edges.first;
    delta.filterHigh = edges.second;
    slice.applyChanges(delta);
}

Edges edgesOf(const SliceModel& slice)
{
    return {slice.filterLow(), slice.filterHigh()};
}

QPushButton* presetButton(const RxApplet& rx, const QString& text)
{
    for (QPushButton* candidate : rx.findChildren<QPushButton*>()) {
        if (candidate->text() == text) {
            return candidate;
        }
    }
    return nullptr;
}

}

class RxFilterPresetCycleTest : public QObject {
    Q_OBJECT
private slots:
    void defaultPresetsMatchTheButtonsAndWrap_data()
    {
        QTest::addColumn<QString>("mode");
        QTest::newRow("USB") << QStringLiteral("USB");
        QTest::newRow("LSB") << QStringLiteral("LSB");
    }

    void defaultPresetsMatchTheButtonsAndWrap()
    {
        QFETCH(QString, mode);
        SliceModel slice(0);
        setReceiver(slice, mode, {0, 0});
        RxApplet rx;
        rx.setSlice(&slice);

        QList<Edges> clicked;
        for (const char* label : {"1.8K", "2.1K", "2.4K", "2.7K", "2.9K", "3.3K"}) {
            QPushButton* preset = presetButton(rx, QString::fromLatin1(label));
            QVERIFY2(preset, label);
            preset->click();
            clicked.append(edgesOf(slice));
        }
        QCOMPARE(clicked.first().second - clicked.first().first, 1800);
        QCOMPARE(clicked.first().first < 0, mode == QStringLiteral("LSB"));

        for (const Edges& expected : clicked) {
            rx.cycleFilterPreset();
            QCOMPARE(edgesOf(slice), expected);
        }
    }

    void savedCustomEdgesAreKept_data()
    {
        QTest::addColumn<QString>("mode");
        QTest::addColumn<QString>("saved");
        QTest::addColumn<QList<Edges>>("expected");
        QTest::newRow("USB equal widths")
            << QStringLiteral("USB") << QStringLiteral("100:2500,300:2700,200:3200")
            << QList<Edges>{{100, 2500}, {300, 2700}, {200, 3200}};
        QTest::newRow("LSB equal widths")
            << QStringLiteral("LSB") << QStringLiteral("-2500:-100,-2700:-300,-3200:-200")
            << QList<Edges>{{-2500, -100}, {-2700, -300}, {-3200, -200}};
        QTest::newRow("repeated preset")
            << QStringLiteral("USB") << QStringLiteral("100:2500,100:2500,200:3200")
            << QList<Edges>{{100, 2500}, {200, 3200}};
        QTest::newRow("repeated preset, not adjacent")
            << QStringLiteral("USB")
            << QStringLiteral("100:2500,200:3200,100:2500,300:2700")
            << QList<Edges>{{100, 2500}, {200, 3200}, {300, 2700}};
    }

    void savedCustomEdgesAreKept()
    {
        QFETCH(QString, mode);
        QFETCH(QString, saved);
        QFETCH(QList<Edges>, expected);
        const QString key = QStringLiteral("FilterPresets_%1").arg(mode);
        AppSettings::instance().setValue(key, saved);
        SliceModel slice(0);
        setReceiver(slice, mode, expected.last());
        RxApplet rx;
        rx.setSlice(&slice);
        for (int press = 0; press < 2 * expected.size(); ++press) {
            rx.cycleFilterPreset();
            QCOMPARE(edgesOf(slice), expected.at(press % expected.size()));
        }
        AppSettings::instance().remove(key);
    }

    void modeWithoutPresetsDoesNothing()
    {
        SliceModel slice(0);
        setReceiver(slice, QStringLiteral("FM"), {-8000, 8000});
        RxApplet rx;
        rx.setSlice(&slice);
        QSignalSpy intents(&slice, &SliceModel::receiveFilterRequested);
        rx.cycleFilterPreset();
        QCOMPARE(intents.count(), 0);
        QCOMPARE(edgesOf(slice), Edges(-8000, 8000));

        rx.setSlice(nullptr);
        rx.cycleFilterPreset();
        QCOMPARE(intents.count(), 0);
    }

    void radioOwnedPresetsAreSelectedById()
    {
        RadioModel model;
        auto backend = std::make_unique<PresetBackend>();
        PresetBackend* radio = backend.get();
        RxFilterControl control;
        control.presets = {{3, QStringLiteral("FIL3"), 1800},
                           {2, QStringLiteral("FIL2"), 2400},
                           {1, QStringLiteral("FIL1"), 2400}};
        control.selectedPresetId = 1;
        radio->caps.rxFilterControl = control;
        model.setBackendForTest(std::move(backend), QStringLiteral("test"));
        SliceDelta initial;
        initial.mode = QStringLiteral("USB");
        initial.filterLow = 100;
        initial.filterHigh = 2500;
        emit radio->sliceChanged(0, initial);
        QVERIFY(model.slice(0));
        RxApplet rx;
        rx.setRadioModel(&model);
        rx.setSlice(model.slice(0));
        rx.setRadioFilterControl(control);
        QSignalSpy widthEdits(model.slice(0), &SliceModel::receiveFilterRequested);

        rx.cycleFilterPreset();
        control.selectedPresetId = 2;
        rx.setRadioFilterControl(control);
        rx.cycleFilterPreset();

        QCOMPARE(radio->selectedPresets, (QList<int>{3, 1}));
        QCOMPARE(widthEdits.count(), 0);
    }
};

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("rx-filter-preset-cycle"));
    if (!profile.isValid()) {
        return 1;
    }
    QApplication app(argc, argv);
    AppSettings::instance().load();
    RxFilterPresetCycleTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "rx_filter_preset_cycle_test.moc"

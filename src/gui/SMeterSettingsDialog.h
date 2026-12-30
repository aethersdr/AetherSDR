#pragma once

#include "CanonWindow.h"
#include "MultiScaleMeterFace.h"
#include "VuMeterSettings.h"

#include <QPointer>
#include <QTimer>
#include <QVector>

#include <functional>

class QRadioButton;

namespace AetherSDR {

class SMeterWidget;

// The S-Meter applet's settings, opened from the gear in its title bar.
// Non-modal; every choice applies to the meter at once.
//
// Each choice carries a preview: a real SMeterWidget mirroring the live meter's
// readings, showing the current settings with only that choice changed.
class SMeterSettingsDialog : public CanonWindow {
    Q_OBJECT

public:
    using Settings = VuMeterSettingsCodec::Snapshot;

    SMeterSettingsDialog(const Settings& settings, const SMeterWidget* live,
                         QWidget* parent = nullptr);

    // Set up a meter, live or preview, as the settings say.
    static void applyTo(SMeterWidget* meter, const Settings& settings);

signals:
    void settingsChanged(const AetherSDR::VuMeterSettingsCodec::Snapshot& settings);
    void resetPeakRequested();

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    using Change = std::function<void(Settings&)>;

    // What a preview shows. The transmit scales rest until the radio transmits.
    enum class Readings { Live, Receive, Transmit };

    struct Choice {
        QString id;
        QString label;
        bool selected{false};
        Change change;            // what choosing it does to the settings
    };

    struct Preview {
        SMeterWidget* meter{nullptr};
        Change change;
        Readings readings{Readings::Live};
    };

    // One titled row of radio buttons, a preview under each. `previewWith`
    // also applies to the row's previews, but not to the settings.
    QWidget* buildGroup(const QString& title, const QString& id, const QVector<Choice>& choices,
                        Readings readings, const Change& previewWith = {});
    void refreshPreviews();
    void updateAvailability();
    void mirrorLiveMeter();

    Settings m_settings;
    QPointer<const SMeterWidget> m_live;
    MeterScaleSupport m_support;     // which transmit scales the radio feeds
    QVector<QRadioButton*> m_txButtons;   // as VuMeterSettingsCodec::txMeterItems()
    QVector<Preview> m_previews;
    QTimer m_mirrorTimer;
};

} // namespace AetherSDR

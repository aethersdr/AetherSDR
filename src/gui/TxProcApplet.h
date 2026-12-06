#pragma once

#include "core/TxProcessingOwnerView.h"
#include "core/TxProcessingSettings.h"

#include <QMetaObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QVariant>
#include <QVariantMap>
#include <QVector>
#include <QWidget>

#include <array>
#include <optional>

class QFrame;
class QLabel;
class QPushButton;
class QSlider;
class QVBoxLayout;

namespace AetherSDR {

class HGauge;
class IRadioBackend;
struct RadioCapabilities;

// The CFC's compression curve, read only: one point per CFC band, compression
// in dB over frequency. The same points as text are its accessible
// description and the label under it (docs/a11y.md: a painted curve needs a
// text equivalent).
class TxProcCfcCurve : public QWidget {
    Q_OBJECT
public:
    explicit TxProcCfcCurve(QWidget* parent = nullptr);
    void showCurve(const std::vector<TxProcessingSettings::CfcPoint>& points);
    [[nodiscard]] static QString describe(const std::vector<TxProcessingSettings::CfcPoint>& points);
    QSize sizeHint() const override { return {220, 64}; }
    QSize minimumSizeHint() const override { return {120, 48}; }
protected:
    void paintEvent(QPaintEvent*) override;
private:
    std::vector<TxProcessingSettings::CfcPoint> m_points;
};

// "TX proc": the radio's own transmit voice stages on a Hermes-Lite 2, in
// the order the modulator runs them (phase rotator, EQ, leveler, CFC,
// compressor, CESSB). Shown only while an HL2 is bound, as PureSignal is;
// AppletPanel owns the tile's visibility. Every control writes this radio's
// TxProcessing feature document through the "hl2" extension's txprocessing.*
// verbs; the backend refuses a change while keyed, and the modulator takes a
// stored change from the next over. Each row's owner chip says who runs the
// function in a voice over (Radio, AetherTX or Off) in words.
class TxProcApplet : public QWidget {
    Q_OBJECT
public:
    explicit TxProcApplet(QWidget* parent = nullptr);
    ~TxProcApplet() override;

    // Binds when the backend advertises hl2.txprocessing; anything else unbinds.
    void setBackend(IRadioBackend* backend);
    [[nodiscard]] static bool supports(const RadioCapabilities& caps);
    [[nodiscard]] bool isAvailable() const { return !m_backend.isNull(); }

    // While transmitting nothing can be changed (the backend refuses too).
    void setTransmitting(bool on);
    // What the AetherTX strip runs on microphone audio now
    // (aetherTxRunningMask, TxProcessingOwnerView.h); decides the owner chips.
    void setAetherTxRunning(quint8 mask);
    // The EQ applet's transmit bands (EqualizerModel order, dB). The radio's EQ
    // uses them: there is one EQ surface. setEqBands() is the OPERATOR moving a
    // band: written to the bound radio's document while its EQ is wanted (a
    // change while keyed or while a request is out is written at unkey or at
    // the reply, and only to the radio it was made for). showEqBands() only
    // remembers them, for switching the radio's EQ on: binding, a reply, a
    // status or a restored EQ state never writes a radio's row.
    // A drag of a band is many ticks, and each write saves the store and
    // redesigns the radio's EQ on hl2-io: the first tick is written at once,
    // later ones at most once per kEqWriteCoalesceMs, the last value winning.
    void setEqBands(const std::array<int, 8>& bandsDb);
    void showEqBands(const std::array<int, 8>& bandsDb);
    static constexpr int kEqWriteCoalesceMs = 200;
    [[nodiscard]] static std::vector<TxProcessingSettings::EqBand>
    radioEqBands(const std::array<int, 8>& bandsDb);

    [[nodiscard]] const TxProcessingSettings& settings() const noexcept { return m_settings; }
    [[nodiscard]] const TxProcessingOwnerView& owners() const noexcept { return m_owners; }
    [[nodiscard]] QString statusText() const;

    // The radio's voice-stage gauges (TX:EQPEAK, TX:LEVELERGAIN, TX:CFCGAIN),
    // in MeterModel::TxStageMeter order, each beside its row. Built hidden;
    // shown only while this radio defines the meter. An index out of range is
    // ignored.
    static constexpr int kTxStageGaugeCount = 3;
    void setHasTxStageMeter(int stage, bool has);
    void updateTxStageMeter(int stage, float value);
    void resetTxStageMeter(int stage);
    void resetTxStageMeters();

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;
    // Several rows are word-wrapped reasons: the height follows the width,
    // or a container sized from minimumSizeHint() clips them.
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override;

protected:
    void resizeEvent(QResizeEvent* event) override;

signals:
    void availabilityChanged(bool available);
    // The owner view moved (settings, the strip's stages, or a rebind).
    void ownersChanged();
    // The EQ row's link: the bands are edited in the EQ applet.
    void openEqAppletRequested();

private:
    struct OwnerChip {
        QLabel* label{nullptr};
        TxVoiceFunction function{};
    };
    void onFields(const QVariantMap& fields);
    void send(const QString& verb, const QVariant& arg = {});
    void write(const TxProcessingSettings& next);
    void unbind();
    void refresh();
    void recomputeOwners();
    void setSettingsExpanded(bool expanded);
    void savePreferences();
    QPushButton* makeToggle(const QString& text, const QString& objectName,
                            const QString& accessibleName, const QString& description);
    QLabel* makeChip(TxVoiceFunction f, const QString& objectName, const QString& stage);
    QSlider* makeSliderRow(QVBoxLayout* into, const QString& label,
                           const QString& objectName, const QString& accessibleName,
                           const QString& description, int min, int max, QLabel** valueOut);
    void showSliderValue(QSlider* slider, QLabel* value, const QString& text);

    QPointer<IRadioBackend> m_backend;
    QVector<QMetaObject::Connection> m_connections;
    QSet<quint64> m_pending;
    QString m_error;
    TxProcessingSettings m_settings;
    QString m_radioId;
    QString m_stored;
    bool m_transmitting{false};
    quint8 m_aetherTxRunning{0};
    TxProcessingOwnerView m_owners;
    std::optional<std::array<int, 8>> m_eqBands;
    bool m_eqBandsPending{false};
    QString m_eqBandsPendingRadio;   // m_radioId when the pending edit was made
    QTimer m_eqWriteTimer;           // single shot: the coalescing window after a band write
    void writePendingEqBands();
    void writeEqBands(const std::array<int, 8>& bandsDb);

    QPushButton* m_rotator{nullptr};
    QSlider* m_rotatorCorner{nullptr};
    QLabel* m_rotatorCornerValue{nullptr};
    QSlider* m_rotatorStages{nullptr};
    QLabel* m_rotatorStagesValue{nullptr};
    QPushButton* m_eq{nullptr};
    QLabel* m_eqNote{nullptr};
    QPushButton* m_eqOpen{nullptr};
    QPushButton* m_leveler{nullptr};
    QSlider* m_levelerMaxGain{nullptr};
    QLabel* m_levelerMaxGainValue{nullptr};
    QSlider* m_levelerDecay{nullptr};
    QLabel* m_levelerDecayValue{nullptr};
    QSlider* m_levelerHang{nullptr};
    QLabel* m_levelerHangReason{nullptr};
    QPushButton* m_cfc{nullptr};
    TxProcCfcCurve* m_cfcCurve{nullptr};
    QLabel* m_cfcCurveText{nullptr};
    QSlider* m_cfcPrecomp{nullptr};
    QLabel* m_cfcPrecompValue{nullptr};
    QLabel* m_cfcDelay{nullptr};
    QPushButton* m_comp{nullptr};
    QSlider* m_compLevel{nullptr};
    QLabel* m_compLevelValue{nullptr};
    QPushButton* m_cessb{nullptr};
    QLabel* m_cessbReason{nullptr};
    QVector<OwnerChip> m_chips;
    HGauge* m_gauges[kTxStageGaugeCount]{};
    bool m_hasGauge[kTxStageGaugeCount]{};
    QLabel* m_state{nullptr};
    QPushButton* m_settingsToggle{nullptr};
    QFrame* m_settingsDrawer{nullptr};
    QLabel* m_radioLabel{nullptr};
    QLabel* m_storedLabel{nullptr};
};

// The owner word a chip shows: "Radio", "AetherTX" or "Off".
QString txFunctionOwnerWord(TxFunctionOwner owner);

} // namespace AetherSDR

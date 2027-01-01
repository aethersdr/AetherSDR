#include "EqualizerModel.h"
#include "core/AppSettings.h"
#include "core/HostVoiceChainPolicy.h"
#include <QDebug>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QtGlobal>
#include <algorithm>
#include <QThread>

namespace AetherSDR {

// Band key strings used in protocol messages (e.g. "63Hz", "1000Hz")
static constexpr const char* kBandKeys[] = {
    "63", "125", "250", "500", "1000", "2000", "4000", "8000"
};

// Short labels for the UI
static constexpr const char* kBandLabels[] = {
    "63", "125", "250", "500", "1k", "2k", "4k", "8k"
};

EqualizerModel::EqualizerModel(QObject* parent)
    : QObject(parent)
{
    m_txBands.fill(0);
    m_rxBands.fill(0);
}

QString EqualizerModel::bandKey(Band b)
{
    return kBandKeys[b];
}

QString EqualizerModel::bandLabel(Band b)
{
    return kBandLabels[b];
}

// ── Status parsing ──────────────────────────────────────────────────────────

void EqualizerModel::applyEqStatus(const GraphicEqStatus& status)
{
    const bool isTx = status.path == GraphicEqRequest::Path::Transmit;
    auto& bands   = isTx ? m_txBands : m_rxBands;
    bool& enabled = isTx ? m_txEnabled : m_rxEnabled;

    if (status.enabled)
        enabled = *status.enabled;

    for (int i = 0; i < BandCount; ++i) {
        if (status.bands[i])
            bands[i] = *status.bands[i];
    }

    if (isTx)
        emit txStateChanged();
    else
        emit rxStateChanged();
}

// ── Commands ────────────────────────────────────────────────────────────────

void EqualizerModel::setTxEnabled(bool on)
{
    if (QThread::currentThread() != thread()) { return; }
    ++m_txEnableIntent;
    m_txEnabled = on;
    emit controlRequested({GraphicEqRequest::Path::Transmit, GraphicEqRequest::Field::Enabled, 0, int(on)});
    emit txStateChanged();
    emit operatorEdited();
}

void EqualizerModel::setRxEnabled(bool on)
{
    if (QThread::currentThread() != thread()) { return; }
    m_rxEnabled = on;
    emit controlRequested({GraphicEqRequest::Path::Receive, GraphicEqRequest::Field::Enabled, 0, int(on)});
    emit rxStateChanged();
    emit operatorEdited();
}

void EqualizerModel::setTxBand(Band b, int dB)
{
    if (QThread::currentThread() != thread() || b < B63 || b >= BandCount || dB < kMinBandDb || dB > kMaxBandDb) { return; }
    m_txBands[b] = dB;
    emit controlRequested({GraphicEqRequest::Path::Transmit, GraphicEqRequest::Field::BandGain, int(b), dB});
    emit txStateChanged();
    emit operatorEdited();
}

void EqualizerModel::setRxBand(Band b, int dB)
{
    if (QThread::currentThread() != thread() || b < B63 || b >= BandCount || dB < kMinBandDb || dB > kMaxBandDb) { return; }
    m_rxBands[b] = dB;
    emit controlRequested({GraphicEqRequest::Path::Receive, GraphicEqRequest::Field::BandGain, int(b), dB});
    emit rxStateChanged();
    emit operatorEdited();
}

// ── Client-side persistence ─────────────────────────────────────────────────

namespace {

const QString kSettingsKey = QStringLiteral("EqApplet");
const QString kStateMember = QStringLiteral("graphicEq");
const QString kTxEnabledMember = QStringLiteral("txEnabled");
const QString kRxEnabledMember = QStringLiteral("rxEnabled");
const QString kTxBandsMember = QStringLiteral("tx");
const QString kRxBandsMember = QStringLiteral("rx");

using Bands = std::array<int, EqualizerModel::BandCount>;

// All eight or none: a short array cannot say which bands it means.
Bands bandsFromJson(const QJsonValue& value)
{
    Bands bands{};
    const QJsonArray array = value.toArray();
    if (array.size() != EqualizerModel::BandCount) {
        return bands;
    }
    for (int i = 0; i < EqualizerModel::BandCount; ++i) {
        bands[i] = qBound(EqualizerModel::kMinBandDb, array.at(i).toInt(0),
                          EqualizerModel::kMaxBandDb);
    }
    return bands;
}

QJsonArray bandsToJson(const Bands& bands)
{
    QJsonArray array;
    for (int dB : bands) {
        array.append(dB);
    }
    return array;
}

QJsonObject readSettingsObject()
{
    return QJsonDocument::fromJson(
        AppSettings::instance().value(kSettingsKey, "{}").toString().toUtf8()).object();
}

}  // namespace

bool EqualizerModel::State::anyBandNonZero() const
{
    const auto nonZero = [](int dB) { return dB != 0; };
    return std::any_of(txBands.begin(), txBands.end(), nonZero)
        || std::any_of(rxBands.begin(), rxBands.end(), nonZero);
}

bool EqualizerModel::State::hasLayout(bool transmit) const
{
    const auto& bands = transmit ? txBands : rxBands;
    const bool nonzero = std::any_of(bands.begin(), bands.end(), [](int gain) { return gain != 0; });
    return restoredGraphicEqHoldsLayout(nonzero, transmit ? txEnabled : rxEnabled);
}

void EqualizerModel::State::copyPath(const State& source, bool transmit)
{
    if (transmit) {
        txEnabled = source.txEnabled;
        txBands = source.txBands;
    } else {
        rxEnabled = source.rxEnabled;
        rxBands = source.rxBands;
    }
}

EqualizerModel::State EqualizerModel::state() const
{
    State s;
    s.txEnabled = m_txEnabled;
    s.rxEnabled = m_rxEnabled;
    s.txBands = m_txBands;
    s.rxBands = m_rxBands;
    return s;
}

void EqualizerModel::restoreState(const State& s)
{
    const bool txChanged = s.txEnabled != m_txEnabled || s.txBands != m_txBands;
    const bool rxChanged = s.rxEnabled != m_rxEnabled || s.rxBands != m_rxBands;
    m_txEnabled = s.txEnabled;
    m_rxEnabled = s.rxEnabled;
    m_txBands = s.txBands;
    m_rxBands = s.rxBands;
    if (txChanged) {
        emit txStateChanged();
    }
    if (rxChanged) {
        emit rxStateChanged();
    }
}

EqualizerModel::State EqualizerModel::stateFromJson(const QJsonObject& eqAppletCfg)
{
    const QJsonObject eq = eqAppletCfg.value(kStateMember).toObject();
    State s;
    s.txEnabled = eq.value(kTxEnabledMember).toBool(false);
    s.rxEnabled = eq.value(kRxEnabledMember).toBool(false);
    s.txBands = bandsFromJson(eq.value(kTxBandsMember));
    s.rxBands = bandsFromJson(eq.value(kRxBandsMember));
    return s;
}

void EqualizerModel::stateToJson(const State& s, QJsonObject& eqAppletCfg)
{
    QJsonObject eq;
    eq.insert(kTxEnabledMember, s.txEnabled);
    eq.insert(kRxEnabledMember, s.rxEnabled);
    eq.insert(kTxBandsMember, bandsToJson(s.txBands));
    eq.insert(kRxBandsMember, bandsToJson(s.rxBands));
    eqAppletCfg.insert(kStateMember, eq);
}

EqualizerModel::State EqualizerModel::loadPersistedState()
{
    return stateFromJson(readSettingsObject());
}

bool EqualizerModel::savePersistedState(const State& s)
{
    QJsonObject cfg = readSettingsObject();
    if (stateFromJson(cfg) == s) {
        return false;
    }
    stateToJson(s, cfg);
    AppSettings& settings = AppSettings::instance();
    settings.setValue(kSettingsKey, QString::fromUtf8(
        QJsonDocument(cfg).toJson(QJsonDocument::Compact)));
    settings.save();
    return true;
}

} // namespace AetherSDR

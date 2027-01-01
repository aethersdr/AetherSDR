#include "core/AetherAgcHandoff.h"

#include "models/SliceModel.h"

namespace AetherSDR {

namespace {
const QString kOff = QStringLiteral("off");
}

QString AetherAgcHandoff::reasonAgainst(const Conditions& c)
{
    if (!c.connected) {
        return tr("Connect to a radio first.");
    }
    if (c.otherReceiver) {
        return tr("This slice plays another receiver.");
    }
    if (!c.radioAgcCanBeOff) {
        return tr("AetherAGC is not available with this radio.");
    }
    if (!c.pcAudio) {
        return tr("Turn on PC Audio first: AetherAGC works on it.");
    }
    if (!c.float32Audio) {
        return tr("Needs uncompressed audio at full bandwidth.");
    }
    if (c.fullDuplex) {
        return tr("Turn off full duplex first.");
    }
    if (!c.sliceIsAudible) {
        return tr("Turn up this slice first.");
    }
    if (c.audibleSlices != 1) {
        return tr("Works with one audible slice. Mute the others.");
    }
    return {};
}

AetherAgcHandoff::AetherAgcHandoff(QObject* parent)
    : QObject(parent)
{
    m_overlap.setSingleShot(true);
    m_overlap.setInterval(kOverlapMs);
    connect(&m_overlap, &QTimer::timeout, this, [this] { emit engineWanted(false); });
}

AetherAgcHandoff::~AetherAgcHandoff() = default;

QString AetherAgcHandoff::speedBefore() const
{
    return m_active && m_slice ? m_slice->agcModeInReserve() : m_before;
}

void AetherAgcHandoff::setConditions(const Conditions& conditions)
{
    m_conditions = conditions;
    if (!m_active) {
        return;
    }
    if (const QString why = reasonAgainst(); !why.isEmpty()) {
        end(why, conditions.connected);
    }
}

bool AetherAgcHandoff::takeOver(SliceModel* slice, const QString& before)
{
    if (!slice || !reasonAgainst().isEmpty()) {
        return false;
    }
    if (m_active) {
        if (m_slice == slice) {
            return true;
        }
        end({}, true);
    }
    m_overlap.stop();
    m_slice = slice;
    m_before = before.isEmpty() ? slice->agcMode() : before;
    m_active = true;
    slice->setAgcModeInReserve(m_before);
    connect(slice, &SliceModel::agcModeChanged, this, &AetherAgcHandoff::radioModeChanged);
    connect(slice, &QObject::destroyed, this, &AetherAgcHandoff::sliceClosed);
    m_switchedOff = slice->agcMode() == kOff;
    emit engineWanted(true);
    if (m_active && m_slice && !m_switchedOff) {
        m_slice->setAgcMode(kOff);
    }
    return m_active;
}

void AetherAgcHandoff::sliceClosed()
{
    if (m_active) {
        emit lostSlice();
        end(tr("The slice was closed."), false);  // there is nothing to restore on
    }
}

void AetherAgcHandoff::giveBack(const QString& why)
{
    if (m_active) {
        end(why, true);
    }
}

void AetherAgcHandoff::giveBackNow()
{
    giveBack();
    if (m_overlap.isActive()) {
        m_overlap.stop();
        emit engineWanted(false);
    }
}

void AetherAgcHandoff::radioModeChanged(const QString& mode)
{
    if (!m_active) {
        return;
    }
    if (mode == kOff) {
        m_switchedOff = true;
        return;
    }
    // Before the radio has confirmed "off", this is another speed picked
    // meanwhile. After it, somebody switched the AGC on again. Either stands.
    emit radioTookOver();
    end(tr("The radio's AGC was switched on."), false);
}

void AetherAgcHandoff::end(const QString& why, bool restore)
{
    m_before = speedBefore();
    m_active = false;
    const QPointer<SliceModel> slice = m_slice;
    m_slice = nullptr;
    if (slice) {
        disconnect(slice, nullptr, this, nullptr);
        slice->setAgcModeInReserve({});
        // Not confirmed yet: "off" is still under way, so it has to be undone too.
        const bool asLeft = !m_switchedOff || slice->agcMode() == kOff;
        // With another receiver in its place the slice's AGC is that one's. The
        // radio's comes back when the receiver goes.
        if (restore && !slice->externalReceiveReplacementActive()) {
            if (asLeft && m_before != kOff) {
                slice->setAgcMode(m_before);
            }
            emit gaveBack();
        }
    }
    m_overlap.start();
    if (!why.isEmpty()) {
        emit letGo(why);
    }
}

}  // namespace AetherSDR

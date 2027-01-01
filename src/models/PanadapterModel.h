#pragma once

#include <QObject>
#include <QMap>
#include <QPointer>
#include <functional>
#include <memory>
#include "core/backends/DisplayObservation.h"
#include <QString>
#include <QStringList>
#include <optional>
#include <array>
#include "core/backends/PanDisplayRequest.h"

namespace AetherSDR {

// Captured with the samples. Mapped streams must stay on this exact
// presentation lifetime through any deferred delivery.
struct PanDelivery {
    std::function<bool()> valid;
    std::optional<quint32> black;
    quint64 ordinal = 0;
    int height = 0;
    // Shared only by presentations for one leased plane on the UI thread.
    std::shared_ptr<quint64> presented;
    bool current() const { return !valid || valid(); }
};

// Per-panadapter state model. Replaces the single-pan fields that were
// previously in RadioModel. Each PanadapterModel represents one FFT/waterfall
// display on the radio, identified by its hex pan ID (e.g. "0x40000000").
class PanadapterModel : public QObject {
    Q_OBJECT

public:
    explicit PanadapterModel(const QString& panId, QObject* parent = nullptr);
    ~PanadapterModel() override { cancelIqBinding(); }
    AudioControlGuard beginIqBinding()
    {
        cancelIqBinding();
        m_iqBindingGuard = AudioControlGuard::create(30000);
        return m_iqBindingGuard;
    }
    void cancelIqBinding() { m_iqBindingGuard.revoke(); }

    // Identity
    QString panId() const { return m_panId; }
    quint32 panStreamId() const;   // numeric form of panId for VITA-49 matching
    quint64 waterfallRevision() const { return m_waterfallRevision; }
    QString waterfallId() const { return m_waterfallId; }
    quint32 wfStreamId() const;    // numeric form of waterfallId
    void setWaterfallId(const QString& id);
    QString clientHandle() const { return m_clientHandle; }
    void setClientHandle(const QString& h);
    quint64 controlRevision() const { return m_controlRevision; }
    quint64 ownershipRevision() const { return m_ownershipRevision; }
    quint64 displayIntentRevision(PanDisplayField field) const
    { return m_displayIntentRevisions.at(static_cast<size_t>(field)); }
    quint64 noteDisplayIntent(PanDisplayField field)
    { return ++m_displayIntentRevisions.at(static_cast<size_t>(field)); }
    // #3977: true when this pan belongs to the given connection handle. The
    // radio reassigns client_handle when another session reclaims the pan;
    // callers gate outbound pan-set commands on this so a superseded session
    // stops adjusting the new owner's display. Explicit zero fails closed;
    // native models without reported ownership retain their local behavior.
    bool ownedByClient(quint32 handle) const;
    // Parsed owner (0 = radio never told us). Fail-CLOSED source for
    // eviction evidence: only pans whose confirmed owner is us may count
    // foreign writes against another client (#3977).
    quint32 ownerHandle() const { return m_ownerHandle; }

    // Display state
    double centerMhz() const { return m_centerMhz; }
    bool centerKnown() const { return m_centerKnown; }
    // Invalidates deferred native frames when geometry changes or a retained
    // pan enters a new session, including an A -> B -> A range transition.
    quint64 geometryRevision() const { return m_geometryRevision; }
    double bandwidthMhz() const { return m_bandwidthMhz; }
    // True when mhz lies within [center - bw/2, center + bw/2]. The single in-span
    // test for CAT/rigctld/TCI tune recentering (RadioModel::tuneSliceForCat,
    // TciServer::tuneSliceAndConfirm): in-span keeps autopan=0, out-of-span
    // recenters. Before the radio reports a center, or with non-positive bandwidth,
    // nothing is in span, so the safe recenter happens. Pinned by
    // tests/cat_tune_policy_test.cpp.
    bool spanContainsMhz(double mhz) const {
        if (!m_centerKnown) {
            return false;
        }
        const double halfBw = m_bandwidthMhz / 2.0;
        return halfBw > 0.0 && qAbs(mhz - m_centerMhz) <= halfBw;
    }
    // Normalized setter driven by the backend (aetherd RFC 2.3). A negative
    // value means "leave unchanged" (the radio may report one without the
    // other). Emits infoChanged when either value changes or when the center
    // is populated for the first time (even if it equals the placeholder).
    // Returns true when a value actually changed (and infoChanged was emitted).
    bool setCenterBandwidth(double centerMhz, double bandwidthMhz);
    // Backend publications only; UI geometry setters do not establish proof.
    void recordGeometryObservation(double centerMhz, double bandwidthMhz);
    std::optional<qint64> reportedCenterHz() const { return m_reportedCenterHz; }
    std::optional<qint64> reportedBandwidthHz() const { return m_reportedBandwidthHz; }
    // The RF gain the backend reports it applied (panRfGainChanged), never the
    // UI slider's own value.
    void recordRfGainObservation(int gainDb);
    std::optional<int> reportedRfGain() const { return m_reportedRfGain; }
    // The RF gain last dispatched or deferred by RadioModel::requestPanDisplay.
    // While it differs from rfGain() a write is still in flight or queued.
    void noteRfGainRequest(int gainDb) { m_requestedRfGain = gainDb; }
    std::optional<int> requestedRfGain() const { return m_requestedRfGain; }
    // Force an infoChanged with the current values — for a backend re-asserting
    // a span it refused to change. See the definition.
    void republishCenterBandwidth();
    // A reclaimed model retains its numeric display state while reconnecting,
    // but that previous-session center is not authoritative until the radio
    // reports the new session's pan state.
    void resetCenterKnownForReconnect();
    // Normalized display-level-range setter driven by the backend (aetherd RFC
    // 2.3, second universal pan field). NaN for either bound means "leave
    // unchanged" (dBm is signed, so no numeric sentinel is safe). Emits
    // levelChanged when either bound actually changes; returns whether anything
    // changed so the caller can gate the panStream setDbmRange side-effect.
    bool setRange(double minDbm, double maxDbm);
    // The span limits this pan can be zoomed between (MHz), as REPORTED by the
    // backend — the X-axis counterpart to setRange's Y-axis bounds. Zero means
    // "the backend never told us", which is distinct from a real limit of zero
    // and is what keeps the Flex path on its existing model-derived clamp.
    double minBandwidthMhz() const { return m_minBandwidthMhz; }
    double maxBandwidthMhz() const { return m_maxBandwidthMhz; }
    bool bandwidthLimitsKnown() const {
        return m_minBandwidthMhz > 0.0 && m_maxBandwidthMhz > 0.0;
    }
    // Returns whether anything changed, so the caller can gate the re-clamp of
    // the widgets already showing this pan.
    bool setBandwidthLimits(double minMhz, double maxMhz);

    // Client-authoritative display rates for a backend whose radio reports no
    // display state (HL2); the engine shapes the stream to these. Emits the same
    // *Reported/*Changed pairs as the radio path so consumers can't tell them
    // apart. `wfRate` is the 1..100 waterfall rate (low slow, high fast), not
    // milliseconds despite Flex's `line_duration` name (core/WaterfallRate.h, #4606).
    void setDisplayRates(int fps, int wfRate);

    // FFT average applied locally and authoritatively, for a backend that shapes
    // its own display. Not setRequestedFftSettings(): that records an intent
    // awaiting a radio echo that will never arrive here. Emits Changed and
    // Reported like setDisplayRates().
    void setLocalAverage(int average);
    // The weighted-average toggle from a backend that shapes its own spectrum
    // -- same authority and same reasoning as setLocalAverage(): no radio echo
    // is coming, so this IS the known value and weightedAverageKnown() flips
    // true. Emits Reported as well as Changed so the widget's existing Flex
    // wiring picks it up unchanged.
    void setLocalWeightedAverage(bool weighted);
    bool applyDisplayValues(const DisplayValues& values, const std::function<bool()>& current);
    void setOwnerHandle(quint32 handle);
    bool lifecyclePublished() const { return m_lifecyclePublished; }
    void setLifecyclePublished(bool published) { m_lifecyclePublished = published; }
    float minDbm() const { return m_minDbm; }
    float maxDbm() const { return m_maxDbm; }
    QString rxAntenna() const { return m_rxAntenna; }
    QStringList antList() const { return m_antList; }
    int rfGain() const { return m_rfGain; }
    int rfGainLow() const { return m_rfGainLow; }
    int rfGainHigh() const { return m_rfGainHigh; }
    int rfGainStep() const { return m_rfGainStep; }
    // True once a range has been published for this pan (setRfGainInfo: a
    // Flex's rfgain_info reply, or a backend's panRfGainInfoChanged). Until
    // then Low/High/Step are this model's defaults, which are Flex-shaped and
    // describe no other radio — a consumer that scales against them must ask.
    bool hasRfGainRange() const { return m_rfGainRangePublished; }
    // What the readout appends to the number. " dB" for a real gain register,
    // "%" for a radio whose RF gain is an opaque scale — see
    // IRadioBackend::panRfGainInfoChanged.
    QString rfGainUnitSuffix() const { return m_rfGainUnitSuffix; }
    void setRfGainInfo(int low, int high, int step,
                       const QString& unitSuffix = QStringLiteral(" dB"));
    // Discrete receive front-end stages. An EMPTY label list means the radio
    // has no such stage and its control does not appear.
    QStringList preampLabels() const { return m_preampLabels; }
    int preampStep() const { return m_preampStep; }
    void setPreampLabels(const QStringList& labels);
    void setPreampStep(int step);
    QStringList attenuatorLabels() const { return m_attenuatorLabels; }
    int attenuatorStep() const { return m_attenuatorStep; }
    void setAttenuatorLabels(const QStringList& labels);
    void setAttenuatorStep(int step);
    // The radio's own scope mode (IRadioBackend::panScopeModesChanged). Empty
    // labels = no choice to offer; index -1 = a mode outside the list.
    QStringList scopeModeLabels() const { return m_scopeModeLabels; }
    int scopeModeIndex() const { return m_scopeModeIndex; }
    void setScopeModeLabels(const QStringList& labels);
    void setScopeModeIndex(int index);
    // IRadioBackend::panZoomPlacementChanged; Unknown until the backend reports.
    PanZoomPlacement zoomPlacement() const { return m_zoomPlacement; }
    void setZoomPlacement(PanZoomPlacement placement);
    // IRadioBackend::panViewHoldChanged. True until a backend says otherwise:
    // Flex, Sim and HL2 never emit it and rely on that; Icom reports each mode.
    bool viewHolds() const { return m_viewHolds; }
    void setViewHolds(bool holds);
    // Normalized setters driven by the backend (aetherd RFC 2.3 — rfgain +
    // antenna promoted to universal typed signals). Each emits its existing
    // change-signal only on an actual change; the wire decode lives in
    // FlexBackend, not here.
    void setRfGain(int gain);
    void setRxAntenna(const QString& ant);
    void setAntList(const QStringList& ants);
    bool wnbActive() const { return m_wnbActive; }
    int wnbLevel() const { return m_wnbLevel; }
    bool wnbUpdating() const { return m_wnbUpdating; }
    bool wideActive() const { return m_wideActive; }
    // Set the WIDE state from a backend that computes it itself rather than
    // parsing it out of a Flex `display pan` status. Change-gated, like the
    // status path — the signal drives a repaint, and a backend that recomputes
    // this on every band decision would otherwise emit it continuously.
    void setWide(bool wide);
    bool loopA() const { return m_loopA; }
    bool loopB() const { return m_loopB; }
    // Dispatch evidence is deliberately distinct from radio status. Flex 4.2.18
    // can ACK a display setter without echoing status to the setting client.
    void setRequestedFftSettings(int average, int fps);
    int radioReportedAverage() const { return m_radioReportedAverage; }
    quint64 fftObservationRevision() const { return m_fftObservationRevision; }
    int radioReportedFps() const { return m_radioReportedFps; }
    bool averageIsRequest() const { return m_averageIsRequest; }
    bool fpsIsRequest() const { return m_fpsIsRequest; }
    int fps() const { return m_fps; }
    int average() const { return m_average; }
    bool weightedAverage() const { return m_weightedAverage; }
    // False until the radio first reports weighted_average. Lets the UI avoid
    // painting a definitive unchecked box before the real value is known, the
    // same way average()/fps() use a -1 unknown sentinel (#4261).
    bool weightedAverageKnown() const { return m_weightedAverageKnown; }
    // The 1..100 waterfall RATE, low slow / high fast. The accessor keeps
    // Flex's `line_duration` wire name because that is the field it decodes,
    // but the VALUE IS NOT MILLISECONDS — convert through core/WaterfallRate.h
    // before pacing anything on it. Reading it literally is what ran the
    // control backwards on the HL2 (#4606).
    int waterfallLineDuration() const { return m_waterfallLineDuration; }
    // Normalized waterfall-rate setter driven by the backend (universal display
    // timing). Feeds PerfTelemetry and always emits
    // waterfallLineDurationReported; the change-gated signal fires only on a real
    // change. (aetherd RFC 2.3.)
    void setWaterfallLineDuration(int rate);
    int fftYPixels() const { return m_fftYPixels; }
    bool setFftYPixels(int yPixels) {
        if (m_fftYPixels == yPixels) {
            return false;
        }
        m_fftYPixels = yPixels;
        return true;
    }
    QString preamp() const { return m_preamp; }
    void setPreamp(const QString& pre) {
        // Preamp is internal state only — no UI listeners. Do not emit
        // rfGainChanged here; doing so caused a ~33ms echo loop because the
        // gain display listener would re-assert the current rfgain back to
        // the radio on every status cycle (#1498).
        if (m_preamp != pre) { m_preamp = pre; }
    }
    int daxiqChannel() const { return m_daxiqChannel; }

    // Band / segment zoom — radio-owned per-pan flags (FlexLib Panadapter.cs
    // IsBandZoomOn/IsSegmentZoomOn). The radio clears them itself on a manual
    // pan/zoom (and clears the sibling when the other engages) and broadcasts
    // both transitions in pan status; this model state is the single truth the
    // zoom toggles read (#4057).
    bool bandZoomOn() const { return m_bandZoomOn; }
    bool segmentZoomOn() const { return m_segmentZoomOn; }
    // Radio-owned noise floor range in dB (FlexLib Panadapter.NoiseFloorRange);
    // empty until the radio reports it.
    std::optional<double> noiseFloorRange() const { return m_noiseFloorRange; }

    // Configuration flags
    bool isResized() const { return m_resized; }
    void setResized(bool r) { m_resized = r; }
    bool isWaterfallConfigured() const { return m_wfConfigured; }
    void setWaterfallConfigured(bool c) { m_wfConfigured = c; }

signals:
    void geometryObservationChanged();
    void rfGainObservationChanged();
    void infoChanged(double centerMhz, double bandwidthMhz);
    void levelChanged(float minDbm, float maxDbm);
    void bandwidthLimitsChanged(double minMhz, double maxMhz);
    void rxAntennaChanged(const QString& ant);
    void antListChanged(const QStringList& ants);
    void rfGainChanged(int gain);
    void rfGainInfoChanged(int low, int high, int step,
                           const QString& unitSuffix = QStringLiteral(" dB"));
    void preampLabelsChanged(const QStringList& labels);
    void preampStepChanged(int step);
    void attenuatorLabelsChanged(const QStringList& labels);
    void attenuatorStepChanged(int step);
    void scopeModeLabelsChanged(const QStringList& labels);
    void scopeModeIndexChanged(int index);
    void zoomPlacementChanged(AetherSDR::PanZoomPlacement placement);
    void viewHoldsChanged(bool holds);
    void wnbChanged(bool active, int level);
    void wnbStateChanged(bool active, int level, bool updating);
    void wideChanged(bool active);
    void loopChanged(bool loopA, bool loopB);
    void fpsChanged(int fps);
    void fftProvenanceChanged();
    void fpsReported(int fps);
    // Averaging is radio-authoritative (firmware runs it, echoes the level in
    // pan status). Reported fires every status cycle; Changed only on an actual
    // change — mirrors the fps pair so the display follows the radio's value
    // after a global-profile / band switch adopts the profile's stored value
    // (#4001; radio-owned per #4261 — no client re-assert / persistence).
    void averageChanged(int average);
    void averageReported(int average);
    void weightedAverageChanged(bool weighted);
    void weightedAverageReported(bool weighted);
    void waterfallLineDurationChanged(int ms);
    void waterfallLineDurationReported(int ms);
    void waterfallIdChanged(const QString& wfId);
    void daxiqChannelChanged(int channel);
    void bandZoomChanged(bool on);
    void segmentZoomChanged(bool on);
    void noiseFloorRangeChanged(double db);

private:
    bool m_ownerObserved{false};
    bool m_lifecyclePublished{false};
    AudioControlGuard m_iqBindingGuard;
    quint64 m_controlRevision{0};
    quint64 m_ownershipRevision{0};
    quint64 m_waterfallRevision{0};
    quint64 m_fftObservationRevision{0};
    std::array<quint64, static_cast<size_t>(PanDisplayField::Count)> m_displayIntentRevisions{};
    QString     m_panId;
    QString     m_waterfallId;
    QString     m_clientHandle;
    quint32     m_ownerHandle{0};   // parsed m_clientHandle; 0 = unknown (#3977)
    double      m_centerMhz{14.1};
    quint64     m_geometryRevision{0};
    bool        m_centerKnown{false}; // true after a normalized center update
    std::optional<qint64> m_reportedCenterHz;
    std::optional<qint64> m_reportedBandwidthHz;
    std::optional<int> m_reportedRfGain;
    std::optional<int> m_requestedRfGain;
    double      m_bandwidthMhz{0.2};
    float       m_minDbm{-130.0f};
    float       m_maxDbm{-40.0f};
    // 0 = the backend has not reported span limits for this pan (see
    // bandwidthLimitsKnown); the GUI then keeps its model-derived clamp.
    double      m_minBandwidthMhz{0.0};
    double      m_maxBandwidthMhz{0.0};
    QString     m_rxAntenna;
    QStringList m_antList;
    int         m_rfGain{0};
    int         m_rfGainLow{-8};
    int         m_rfGainHigh{32};
    int         m_rfGainStep{8};
    bool        m_rfGainRangePublished{false};
    QString     m_rfGainUnitSuffix{QStringLiteral(" dB")};
    QStringList m_preampLabels;
    int         m_preampStep{0};
    QStringList m_attenuatorLabels;
    int         m_attenuatorStep{0};
    QStringList m_scopeModeLabels;
    int         m_scopeModeIndex{-1};
    PanZoomPlacement m_zoomPlacement{PanZoomPlacement::Unknown};
    bool        m_viewHolds{true};
    bool        m_wnbActive{false};
    bool        m_wnbUpdating{false};
    bool        m_wideActive{false};
    bool        m_loopA{false};
    bool        m_loopB{false};
    int         m_wnbLevel{50};
    int         m_radioReportedAverage{-1};
    int         m_radioReportedFps{-1};
    bool        m_averageIsRequest{false};
    bool        m_fpsIsRequest{false};
    int         m_fps{-1};
    int         m_average{-1};        // -1 = unknown; 0 = off, 1-N = level (#4001)
    bool        m_weightedAverage{false};
    bool        m_weightedAverageKnown{false};  // #4261 unknown sentinel
    int         m_waterfallLineDuration{-1};
    int         m_fftYPixels{-1};
    QString     m_preamp;
    int         m_daxiqChannel{0};
    bool        m_bandZoomOn{false};
    bool        m_segmentZoomOn{false};
    std::optional<double> m_noiseFloorRange;
    bool        m_resized{false};
    bool        m_wfConfigured{false};
};

} // namespace AetherSDR

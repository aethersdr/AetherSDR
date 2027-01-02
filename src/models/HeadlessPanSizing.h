#pragma once

#include "core/ReceiveData.h"
#include "models/HeadlessDisplayMetrics.h"
#include "core/backends/RadioControlTypes.h"

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <memory>
#include <optional>

namespace AetherSDR {

class RadioModel;
class PanadapterModel;
struct DisplayValues;

// Model-thread only. Each entry follows an owned pan through publication,
// never through a change of owner or session, even if stream IDs are reused.
class HeadlessPanSizing final : public QObject {
public:
    explicit HeadlessPanSizing(RadioModel& radio);
    ~HeadlessPanSizing() override;
    void registered();
    void reported(PanadapterModel* pan, const DisplayValues& values,
                  const SpectrumDecodeScale& syncedScale = {});
    void spectrum(const ReceiveSpectrumFrame& frame);
    void waterfall(const ReceiveWaterfallRow& row);
    void reset();

    struct Snapshot {
        int x{}, y{}, bins{};
        int requests{}, requestedX{}, requestedY{};
        qint64 eligibleNs{}, dispatchNs{}, decisionNs{}, qualifiedNs{};
        QString decision = QStringLiteral("pending");
        bool timedOut{}, refused{}, calibrated{}, advancing{}, refreshed{};
        int initialX{}, initialY{};
        qint64 firstMatchNs{};
        QString spectrumState, rowState;
        quint32 child{}, timecode{};
        int samples{};
        double lowMhz{}, highMhz{};
        qint64 frameNs{}, rowNs{}, firstRowNs{};
        SpectrumDecodeScale scale;
    };
    std::optional<Snapshot> snapshot(quint32 stream) const;

private:
    friend class HeadlessPanSizingTestAccess;
    struct Entry : QObject {
        RadioControlSession session{};
        QPointer<PanadapterModel> pan;
        quint64 owner{}, geometry{}, intent{};
        qint64 ordinal{};
        qint64 since{}, childSince{};
        Snapshot data;
        SpectrumDecodeScale syncedScale;
        QTimer timer;
        qint64 due{}, searchUntil{}, settleUntil{}, confirmUntil{}, nextAllowed{};
        int smallFrames{}, consecutive{};
        qint64 afterSync{}, intervalStart{};
        HeadlessDisplayMetrics fft, rows;
        bool spent{}, healthy{}, searching{}, sending{}, preserveWidth{}, preserveHeight{};
        ReceiveDataLease spectrumLease, rowLease;
    };
    void summary(Entry& entry, bool final);
    void invalidate(Entry& entry);
    void qualify(Entry& entry);
    void evaluate(Entry& entry);
    void wake(quint32 stream);
    void arm(Entry& entry, qint64 due);
    void suspend(Entry& entry);
    void superseded(Entry& entry);
    bool current(const Entry& entry) const;
    bool eligible(const Entry& entry) const;
    void pair(quint32 stream, Entry& entry);
    void retire(quint32 stream);
    RadioModel& m_radio;
    QTimer m_summary;
    bool m_observeOnly{}, m_diagnostics{};
    qint64 m_started{};
    std::optional<RadioControlSession> m_registered;
    QHash<quint32, std::shared_ptr<Entry>> m_pans;
    QHash<quint32, quint32> m_parents;
    qint64 (*m_now)() = receiveMonotonicNs;
};

} // namespace AetherSDR

#include "LocalDisplayService.h"

#include "ControlResourceStore.h"
#include "DisplayMapping.h"
#include "DisplayValidation.h"
#include "LocalDisplay.h"
#include "core/ReceiveData.h"
#include "core/SpectrumDecodeScale.h"
#include "models/PanadapterModel.h"
#include "models/RadioModel.h"

#include <QDeadlineTimer>
#include <QPointer>
#include <QTimer>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <utility>
#include <vector>

namespace AetherSDR::control {
namespace {
using namespace display;

constexpr int kAttachMs = 5000;
constexpr int kSessionLimit = 8;
constexpr int kDaemonLimit = 32;
constexpr quint64 kMiB = 1024 * 1024;

struct Source {
    QPointer<RadioModel> radio;
    QPointer<ControlResourceStore> store;
    QString endpoint;
    const bool trace = qEnvironmentVariableIntValue("AETHER_DISPLAY_VALIDATE") == 1;
    int count = 0;
    quint64 bytes = 0;
    quint64 bandwidth = 0;
    std::function<QDeadlineTimer()> now = [] { return QDeadlineTimer::current(Qt::PreciseTimer); };
    QDeadlineTimer window;
    int attempts = 0;

    bool reserve(const Limits& limits)
    {
        const QDeadlineTimer start = now();
        if (start >= window) {
            attempts = 0;
            window = start + 1000;
        }
        if (attempts >= 64 || count >= kDaemonLimit
            || bytes + limits.bytes() + 4096 > 64 * kMiB
            || bandwidth + limits.bandwidth() > 128 * kMiB) { return false; }
        ++attempts;
        ++count;
        bytes += limits.bytes() + 4096;
        bandwidth += limits.bandwidth();
        return true;
    }
    void release(const Limits& limits)
    {
        --count;
        bytes -= limits.bytes() + 4096;
        bandwidth -= limits.bandwidth();
    }
};

class Binding final : public QObject {
public:
    // Takes ownership of the reservation even if the mapping fails.
    Binding(Source& source, PanadapterModel* pan, const Limits& limits)
        : m_source(source), m_pan(pan), m_limits(limits), m_owner(pan->ownershipRevision()),
          m_geometry(pan->geometryRevision()), m_waterfall(pan->wfStreamId()),
          m_level(source.radio->backendCapabilities().dbmAxisIsCalibrated() ? Level::Dbm : Level::Relative),
          m_deadline(source.now() + kAttachMs)
    {
        if (!m_writer->create(source.endpoint, limits)) {
            retire();
            return;
        }
        const auto refresh = [this] { refreshSource(); };
        connect(pan, &PanadapterModel::geometryObservationChanged, this, refresh);
        connect(pan, &PanadapterModel::infoChanged, this, refresh);
        connect(pan, &PanadapterModel::waterfallIdChanged, this, refresh);
        connect(pan, &QObject::destroyed, this, &Binding::retire);
        connect(source.radio, &QObject::destroyed, this, &Binding::retire);
        connect(source.radio, &RadioModel::backendRebuilt, this, &Binding::retire);
        connect(source.radio, &RadioModel::connectionStateChanged, this, &Binding::retire);
        connect(source.radio, &RadioModel::panadapterRemoved, this, [this](const QString& id) {
            if (!m_pan || m_pan->panId() == id) { retire(); }
        });
        connect(source.radio, &RadioModel::panadapterReclaimed, this, [this](PanadapterModel* pan) {
            if (pan == m_pan) { retire(); }
        });
        connect(source.store, &ControlResourceStore::resourceRemoved, this, [this](const ResourceAddress& a) {
            if (a.type == "panadapter" && m_pan && a.id == m_pan->panId()) { retire(); }
        });
        m_id = descriptor().value("binding").toString();
        QTimer::singleShot(kAttachMs, Qt::PreciseTimer, this, [this] {
            if (pending()) { retire(); }
        });
    }
    ~Binding() override { retire(); }
    bool retired() const { return !m_writer; }
    bool pending() const { return m_writer && m_writer->state() == State::Pending; }
    QString id() const { return m_id; }
    QJsonObject descriptor() const { return m_writer ? m_writer->descriptor() : QJsonObject{}; }

    bool ready(const QString& nonce)
    {
        if (!pending()) { return false; }
        if (m_source.now() >= m_deadline || !refreshSource() || descriptor().value("nonce") != nonce
            || !m_writer->activate()) {
            retire();
            return false;
        }
        if (m_limits.spectrum.capacity) {
            connect(m_source.radio, &RadioModel::panFeedSpectrumReady, this, &Binding::spectrum);
        }
        if (m_limits.waterfall.capacity) {
            connect(m_source.radio, &RadioModel::panFeedWaterfallAutoBlackLevel, this,
                    [this](quint32 stream, quint32 black) {
                if (refreshSource() && stream && stream == m_waterfall) { m_black = black; }
            });
            connect(m_source.radio, &RadioModel::panFeedWaterfallRowReady, this, &Binding::waterfall);
        }
        return true;
    }

private:
    void retire()
    {
        if (!m_writer) { return; }
        m_writer.reset();
        m_source.release(m_limits);
        if (m_source.radio) { disconnect(m_source.radio, nullptr, this, nullptr); }
        if (m_source.store) { disconnect(m_source.store, nullptr, this, nullptr); }
        if (m_pan) { disconnect(m_pan, nullptr, this, nullptr); }
    }

    bool refreshSource()
    {
        if (!m_writer) { return false; }
        RadioModel* radio = m_source.radio;
        if (!radio || !radio->isConnected() || !m_pan || !m_pan->lifecyclePublished()
            || radio->panadapter(m_pan->panId()) != m_pan || m_pan->ownershipRevision() != m_owner
            || !radio->receiveControlPanId(m_pan->panId())
            || (m_waterfall && m_waterfall != m_pan->wfStreamId())) {
            retire();
            return false;
        }
        if (m_geometry != m_pan->geometryRevision() || m_center != m_pan->reportedCenterHz()
            || m_width != m_pan->reportedBandwidthHz()) {
            m_geometry = m_pan->geometryRevision();
            m_center = m_pan->reportedCenterHz();
            m_width = m_pan->reportedBandwidthHz();
            m_black.reset();
            m_writer->invalidate();
        }
        m_waterfall = m_pan->wfStreamId();
        return true;
    }

    void spectrum(quint32 stream, const QVector<float>& bins, qint64 emitted,
                  const SpectrumDecodeScale& scale)
    {
        if (!refreshSource() || !stream || stream != m_pan->panStreamId()) { return; }
        Frame f;
        f.level = m_level;
        if (scale.valid()) {
            // A range alone cannot calibrate pixel-encoded bins. Headless
            // startup may still be using the decoder's fallback height.
            if (m_pan->fftYPixels() <= 0) { f.level = Level::Unspecified; }
            f.scaleGeneration = scale.generation;
            f.minDbm = scale.minDbm;
            f.maxDbm = scale.maxDbm;
        }
        if (m_center && m_width && *m_width > 0) {
            f.boundsKnown = true;
            f.lowMhz = (*m_center - *m_width * 0.5) / 1e6;
            f.highMhz = (*m_center + *m_width * 0.5) / 1e6;
        }
        offer(Plane::Spectrum, f, bins, emitted);
    }

    void waterfall(quint32 stream, const QVector<float>& row, double low, double high,
                   quint32 timecode, qint64 emitted, bool coherent)
    {
        if (!refreshSource() || !stream || stream != m_waterfall) { return; }
        Frame f;
        f.lowMhz = low;
        f.highMhz = high;
        f.boundsKnown = high > low;
        f.coherent = coherent;
        f.black = std::exchange(m_black, std::nullopt);
        f.level = f.black ? Level::Intensity : m_level;
        f.timecode = timecode;
        offer(Plane::Waterfall, f, row, emitted);
    }

    void offer(Plane plane, Frame f, const QVector<float>& samples, qint64 emitted)
    {
        f.geometry = m_geometry;
        f.emittedNs = emitted;
        f.samples = {samples.constData(), size_t(samples.size())};
        const qint64 now = receiveMonotonicNs();
        const unsigned index = unsigned(plane);
        QByteArray digest;
        if (m_source.trace && m_published[index] % 10 == 0) {
            digest = validationDigest(m_id, plane, f);
        }
        const bool sent = m_writer->publish(plane, f, now);
        if (m_source.trace) {
            m_published[index] += sent;
            std::fprintf(stderr, "DISPLAY %u %lld %llu %d %s\n", index, static_cast<long long>(now),
                         static_cast<unsigned long long>(m_published[index]), int(sent), digest.constData());
        }
        if (m_writer->state() != State::Live) { retire(); }
    }

    Source& m_source;
    QPointer<PanadapterModel> m_pan;
    Limits m_limits;
    quint64 m_owner;
    quint64 m_geometry;
    quint32 m_waterfall;
    Level m_level;
    std::optional<quint32> m_black;
    std::optional<qint64> m_center;
    std::optional<qint64> m_width;
    const QDeadlineTimer m_deadline;
    std::unique_ptr<Writer> m_writer = std::make_unique<Writer>();
    QString m_id;
    quint64 m_published[2]{};
};

class Client final : public LocalDisplayClient {
public:
    explicit Client(std::shared_ptr<Source> source) : m_source(std::move(source)) {}
    std::optional<ProtocolError> handle(const ProtocolRequest& request, QJsonObject& result) override
    {
        std::erase_if(m_bindings, [](const auto& binding) { return binding->retired(); });
        const auto& p = request.params;
        if (request.method == "display.local.open") { return open(p, result); }
        const bool close = request.method == "display.local.close";
        const QString id = p.value("binding").toString();
        if (id.size() != 32 || p.size() != (close ? 1 : 2) || (!close && !p.contains("nonce"))) {
            return ProtocolError{"request.invalid_params", "expected a display binding", {}, false};
        }
        const auto it = std::find_if(m_bindings.begin(), m_bindings.end(),
                                     [&](const auto& b) { return b->id() == id; });
        if (it == m_bindings.end()) {
            return ProtocolError{"resource.not_found", "unknown display binding", {}, false};
        }
        if (close) {
            m_bindings.erase(it);
        } else if (!(*it)->ready(p.value("nonce").toString())) {
            return ProtocolError{"request.conflict", "display attachment refused", {}, false};
        }
        result = {{"accepted", true}};
        return {};
    }

private:
    std::optional<ProtocolError> open(const QJsonObject& p, QJsonObject& result)
    {
        const QString id = p.value("panadapter").toString();
        const qint64 revision = p.value("revision").toInteger(-1);
        const Limits limits{{p.value("spectrumBins").toInt(-1), p.value("spectrumHz").toInt(-1)},
                            {p.value("waterfallBins").toInt(-1), p.value("waterfallHz").toInt(-1)}};
        if (p.size() != 8 || p.value("version").toInt() != 1 || p.value("radioSession") != "radio-1"
            || id.isEmpty() || revision < 1 || revision > 9007199254740991LL || !limits.valid()) {
            return ProtocolError{"request.invalid_params", "invalid display request", {}, false};
        }
        if (!m_source->radio || !m_source->store || !m_source->radio->isConnected()) {
            return ProtocolError{"capability.unavailable", "radio unavailable", {}, false};
        }
        const auto snapshot = m_source->store->get({"panadapter", "radio-1", id});
        PanadapterModel* pan = m_source->radio->panadapter(id);
        if (!snapshot || !snapshot->value.value("owned").toBool() || !pan || !pan->lifecyclePublished()
            || !m_source->radio->receiveControlPanId(id)) {
            return ProtocolError{"resource.not_found", "no owned panadapter", {}, false};
        }
        if (snapshot->revision != quint64(revision)) {
            return ProtocolError{"request.conflict", "refresh the panadapter snapshot", {}, true};
        }
        for (const auto& binding : m_bindings) {
            if (binding->pending()) {
                return ProtocolError{"request.conflict", "attachment already pending", {}, false};
            }
        }
        if (m_bindings.size() >= kSessionLimit || !m_source->reserve(limits)) {
            return ProtocolError{"transport.limit_exceeded", "display capacity exhausted", {}, true};
        }
        auto binding = std::make_unique<Binding>(*m_source, pan, limits);
        if (binding->retired()) {
            return ProtocolError{"capability.unavailable", "cannot allocate display memory", {}, true};
        }
        result = binding->descriptor();
        m_bindings.push_back(std::move(binding));
        return {};
    }

    std::shared_ptr<Source> m_source;
    std::vector<std::unique_ptr<Binding>> m_bindings;
};
} // namespace

LocalDisplayFactory makeLocalDisplays(RadioModel& radio, ControlResourceStore& store,
                                      const QString& endpoint, std::function<QDeadlineTimer()> now)
{
    if (!Mapping::supported() || endpoint.isEmpty()) { return {}; }
    Mapping::recover(endpoint);
    auto source = std::make_shared<Source>();
    source->radio = &radio;
    source->store = &store;
    source->endpoint = endpoint;
    if (now) { source->now = std::move(now); }
    return [source](ControlSession&) { return std::make_unique<Client>(source); };
}
} // namespace AetherSDR::control

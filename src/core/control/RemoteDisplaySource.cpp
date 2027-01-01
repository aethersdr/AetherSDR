#include "RemoteDisplaySession.h"

#include "models/PanadapterModel.h"
#include "models/RadioModel.h"
#include <QPointer>
#include <algorithm>
#include <cmath>

namespace AetherSDR::control {

void DisplayFeed::Slot::offer(RemoteDisplayFrame next, std::function<bool()> valid)
{
    next.source = frame.source + 1;
    projections.clear();
    error.clear();
    const auto& samples = next.data.binsDbm;
    if (samples.isEmpty() || samples.size() > 65535) {
        error = QStringLiteral("oversize");
    } else if (!std::ranges::all_of(samples, [](float x) { return std::isfinite(x); })) {
        error = QStringLiteral("invalid");
    }
    if (!error.isEmpty()) {
        next.data.binsDbm = {};
    }
    next.original = quint32(next.data.binsDbm.size());
    frame = std::move(next);
    current = std::move(valid);
}

namespace {
using Frame = RemoteDisplayFrame;
Frame observation(PanadapterModel* pan, const QVector<float>& bins, qint64 stamp)
{
    Frame f;
    f.epoch = pan->geometryRevision() + 1;
    if (pan->centerKnown() && pan->bandwidthMhz() > 0) {
        f.flags = Frame::Geometry;
        f.center = qRound64(pan->centerMhz() * 1e6);
        f.span = qRound64(pan->bandwidthMhz() * 1e6);
    }
    f.height = std::max(0, pan->fftYPixels());
    f.data.binsDbm = bins;
    f.data.emittedNs = stamp;
    return f;
}

std::shared_ptr<DisplayFeed> attach(QPointer<RadioModel> model, const QString& id)
{
    QPointer<PanadapterModel> pan = model ? model->panadapter(id) : nullptr;
    if (!pan || !model->receiveControlPanId(id)) {
        return {};
    }
    auto feed = std::make_shared<DisplayFeed>();
    feed->current = [model, pan, id, session = model->controlSession(),
                     owner = pan->ownershipRevision()] {
        return model && pan && model->controlSessionCurrent(session)
            && model->panadapter(id) == pan && pan->ownershipRevision() == owner
            && model->receiveControlPanId(id).has_value();
    };
    feed->geometry = [pan] { return pan ? pan->geometryRevision() + 1 : 0; };
    QObject::connect(model, &RadioModel::panFeedSpectrumReady, feed.get(),
        [model, pan, target = feed.get()](quint32 stream, const QVector<float>& bins,
            qint64 stamp, const SpectrumDecodeScale& scale, const PanDelivery& delivery) {
            if (!target->current() || pan->panStreamId() != stream || !delivery.current()) {
                return;
            }
            Frame f = observation(pan, bins, stamp);
            f.data.decodeScale = scale;
            if (scale.generation) {
                f.flags |= Frame::Pixels;
            }
            const auto caps = model->backend()->capabilities();
            if (caps.panAmplitude && (!scale.generation || f.height)) {
                f.flags |= caps.dbmAxisIsCalibrated() ? Frame::Calibrated : Frame::Relative;
            }
            target->planes[0].offer(std::move(f), [delivery] { return delivery.current(); });
        });
    auto child = std::make_shared<quint64>(0);
    QObject::connect(pan, &PanadapterModel::waterfallIdChanged, feed.get(),
                     [child] { ++*child; });
    QObject::connect(model, &RadioModel::panFeedWaterfallRowReady, feed.get(),
        [pan, child, target = feed.get()](quint32 stream, const QVector<float>& bins,
            double low, double high, quint32 tc, qint64 stamp, bool coherent,
            const PanDelivery& delivery) {
            if (!target->current() || !stream || pan->wfStreamId() != stream || !delivery.current()) {
                return;
            }
            Frame f = observation(pan, bins, stamp);
            f.waterfall = true;
            f.low = low;
            f.high = high;
            f.timecode = tc;
            if (coherent) {
                f.flags |= Frame::Coherent;
            } else if (delivery.black) {
                f.flags |= Frame::Black;
                f.black = *delivery.black;
            }
            target->planes[1].offer(std::move(f), [child, version = *child, delivery] {
                return version == *child && delivery.current();
            });
        });
    return feed;
}
} // namespace

DisplayProvider modelDisplayProvider(RadioModel* model)
{
    using Registry = QHash<QString, std::weak_ptr<DisplayFeed>>;
    return [model = QPointer<RadioModel>(model), feeds = std::make_shared<Registry>()](const QString& id) {
        auto feed = feeds->value(id).lock();
        if (!feed || !feed->current()) {
            feeds->removeIf([](auto it) { return it.value().expired(); });
            feed = attach(model, id);
            if (feed) {
                feeds->insert(id, feed);
            }
        }
        return feed;
    };
}

} // namespace AetherSDR::control

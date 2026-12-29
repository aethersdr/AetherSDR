#include "RttyRxModel.h"
#include "FldigiRttyRxBackend.h"
#ifdef HAVE_ONNX
#include "DeepRttyRxBackend.h"
#endif
#include "core/RttyDecoder.h"
namespace AetherSDR {
namespace {
// The in-tree mark/space filter decoder.
class AetherSdrRttyRxBackend final : public RttyRxBackend {
public:
    AetherSdrRttyRxBackend() {
        connect(&m_decoder, &RttyDecoder::textDecoded, this, &RttyRxBackend::textDecoded);
        connect(&m_decoder, &RttyDecoder::statsUpdated, this, &RttyRxBackend::statsUpdated);
        connect(&m_decoder, &RttyDecoder::statsReset, this, &RttyRxBackend::statsReset);
    }
    void start() override { m_decoder.start(); }
    void stop() override { m_decoder.stop(); }
    bool isRunning() const override { return m_decoder.isRunning(); }
    void feedPcmBlock(const DecoderPcmBlock& block) override { m_decoder.feedPcmBlock(block); }
    void resetInput() override { m_decoder.resetInput(); }
    void setMarkFreqHz(int hz) override { m_decoder.setMarkFreqHz(hz); }
    void setShiftHz(int hz) override { m_decoder.setShiftHz(hz); }
    void setBaudRate(float baud) override { m_decoder.setBaudRate(baud); }
    void setReversePolarity(bool reverse) override { m_decoder.setReversePolarity(reverse); }
private:
    RttyDecoder m_decoder;
};
std::unique_ptr<RttyRxBackend> makeBackend(const QString& key)
{
    if (key == QLatin1String("aethersdr")) { return std::make_unique<AetherSdrRttyRxBackend>(); }
    if (key == QLatin1String("fldigi")) { return std::make_unique<FldigiRttyRxBackend>(); }
#ifdef HAVE_ONNX
    if (key == QLatin1String("deeprtty")) { return std::make_unique<DeepRttyRxBackend>(); }
#endif
    return {};
}
}
RttyRxModel::RttyRxModel(QObject* parent)
    : QObject(parent), m_backend(makeBackend(QStringLiteral("aethersdr")))
{
    bind();
}
RttyRxModel::~RttyRxModel()
{
    m_backend->disconnect(this);
}
QStringList RttyRxModel::availableBackends()
{
    QStringList keys{QStringLiteral("aethersdr"), QStringLiteral("fldigi")};
#ifdef HAVE_ONNX
    keys.append(QStringLiteral("deeprtty"));
#endif
    return keys;
}
bool RttyRxModel::hasSnr(const QString& key)
{
    return key != QLatin1String("deeprtty");
}
QVariantMap RttyRxModel::defaultOptions(const QString& key)
{
    if (key == QLatin1String("deeprtty")) {
        // Seconds between decodes (1, 2 or 4) of the last 6 s.
        return {{QStringLiteral("interval"), 1}, {QStringLiteral("unshiftOnSpace"), true}};
    }
    if (key != QLatin1String("fldigi")) { return {}; }
    const FldigiRttyDemod::Settings d;
    return {{QStringLiteral("afc"), d.afc},
            {QStringLiteral("afcSpeed"), d.afcSpeed},
            {QStringLiteral("squelch"), d.squelch},
            {QStringLiteral("squelchLevel"), d.squelchLevel},
            {QStringLiteral("selective"), d.selective},
            {QStringLiteral("unshiftOnSpace"), d.unshiftOnSpace},
            {QStringLiteral("ita2Figures"), d.ita2Figures},
            {QStringLiteral("lowercase"), d.lowercase}};
}
bool RttyRxModel::selectBackend(const QString& key)
{
    if (key == m_key) { return true; }
    std::unique_ptr<RttyRxBackend> next = makeBackend(key);
    if (!next) { return false; }
    m_backend->disconnect(this);
    m_backend->stop();
    m_backend = std::move(next);
    m_key = key;
    m_backend->setMarkFreqHz(m_markHz);
    m_backend->setShiftHz(m_shiftHz);
    m_backend->setBaudRate(m_baud);
    m_backend->setReversePolarity(m_reverse);
    m_backend->setOptions(m_options.value(key));
    bind();
    emit statusChanged();
    return true;
}
void RttyRxModel::setBackendOptions(const QString& key, const QVariantMap& options)
{
    m_options.insert(key, options);
    if (key == m_key) { m_backend->setOptions(options); }
}
void RttyRxModel::bind()
{
    connect(m_backend.get(), &RttyRxBackend::textDecoded, this, &RttyRxModel::textDecoded);
    connect(m_backend.get(), &RttyRxBackend::statsUpdated, this, &RttyRxModel::statsUpdated);
    connect(m_backend.get(), &RttyRxBackend::statsReset, this, &RttyRxModel::statsReset);
    connect(m_backend.get(), &RttyRxBackend::offsetChanged, this, &RttyRxModel::offsetChanged);
    connect(m_backend.get(), &RttyRxBackend::statusChanged, this, &RttyRxModel::statusChanged);
}
}

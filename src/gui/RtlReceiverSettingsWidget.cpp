#include "RtlReceiverSettingsWidget.h"
#include "ControlAvailabilityRegistry.h"
#include "models/RadioModel.h"

#include <QCheckBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHideEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

namespace AetherSDR {
namespace {
class RtlPpmSpinBox final : public QSpinBox {
public:
    using QSpinBox::QSpinBox;
protected:
    void keyPressEvent(QKeyEvent* event) override
    {
        QSpinBox::keyPressEvent(event);
        // Commit through the native editor, but do not let Return activate the
        // settings dialog's default Close button before the debounce can fire.
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) { event->accept(); }
    }
};

quint64 nextRequest()
{
    // All calls run on the GUI thread. Keep IDs distinct across page lifetimes
    // and from the small counters used by other extension clients.
    static quint64 sequence = 0x52544c0000000000ULL;
    return ++sequence;
}
bool supportsSettings(const RadioCapabilities& caps)
{
    return caps.extensionNamespaces.contains(QStringLiteral("rtl"))
        && caps.extensions.value(QStringLiteral("rtl")).toMap()
            .value(QStringLiteral("settingsVersion")).toInt() == 1;
}
}

RtlReceiverSettingsWidget::RtlReceiverSettingsWidget(RadioModel& model, QWidget* parent)
    : QWidget(parent), m_model(model),
      m_availability(new ControlAvailabilityRegistry(model, this)),
      m_controls(new QGroupBox(tr("Receiver settings"), this)),
      m_ppm(new RtlPpmSpinBox(m_controls)), m_ppmTimer(new QTimer(this)), m_dc(new QCheckBox(tr("Suppress IQ DC"), m_controls)),
      m_meters(new QCheckBox(tr("Enable receive meters"), m_controls)),
      m_applied(new QLabel(this)), m_status(new QLabel(this)), m_identity(new QLabel(this))
{
    setObjectName(QStringLiteral("rtlReceiverSettings"));
    auto* layout = new QVBoxLayout(this);
    layout->addWidget(m_identity);
    auto* form = new QFormLayout(m_controls);
    m_ppm->setObjectName(QStringLiteral("rtlPpmRequest"));
    m_ppm->setAccessibleName(tr("Requested frequency correction in parts per million"));
    m_ppm->setRange(-1000, 1000);
    m_ppm->setSuffix(tr(" ppm"));
    m_ppm->setKeyboardTracking(false);
    m_ppmTimer->setSingleShot(true);
    m_ppmTimer->setInterval(200);
    auto* apply = new QPushButton(tr("Apply frequency correction"), m_controls);
    apply->setObjectName(QStringLiteral("rtlPpmApply"));
    apply->setAutoDefault(false);
    form->addRow(tr("Frequency correction:"), m_ppm);
    form->addRow(apply);
    m_dc->setObjectName(QStringLiteral("rtlDcSuppression"));
    form->addRow(m_dc);
    m_meters->setObjectName(QStringLiteral("rtlReceiveMeters"));
    m_meters->setAccessibleDescription(tr("Turn off to reduce display CPU use. Reception, squelch and audio continue."));
    form->addRow(m_meters);
    layout->addWidget(m_controls);
    m_applied->setObjectName(QStringLiteral("rtlCorrectionsApplied"));
    m_status->setObjectName(QStringLiteral("rtlCorrectionsStatus"));
    for (QLabel* label : {m_identity, m_applied, m_status}) {
        label->setWordWrap(true);
        label->setTextFormat(Qt::PlainText);
    }
    layout->addWidget(m_applied);
    layout->addWidget(m_status);
    auto* explanation = new QLabel(tr(
        "Frequency correction applies automatically after an arrow adjustment or a completed entry (Enter or focus change). "
        "Rapid adjustments are combined; reception briefly reacquires after a correction. "
        "Closing, hiding, minimizing, or switching away from this page discards an edit that has not been sent yet. "
        "Already submitted corrections may complete and remain applied.\n\n"
        "PPM uses whole numbers. A positive value corrects a fast device clock. "
        "If a known reference appears too low, increase the correction; if it appears too high, decrease it. "
        "Allow the receiver to warm up and use a known stable reference.\n\n"
        "IQ DC suppression is off by default. It removes constant offsets from the received samples "
        "with a 5 Hz high-pass response. Signals at capture center are also affected, especially an AM or CW carrier. "
        "Keep wanted signals away from capture center. After a capture change or enable, allow about 0.3 seconds to settle. "
        "The squelch measurement stays unchanged.\n\n"
        "Receive meters can be disabled to reduce CPU use; RF levels then show unavailable. Reception, squelch and audio continue.\n\n"
        "Accepted settings are saved per reported device serial. Dongles reporting the same serial share settings; "
        "devices without a serial, and dongles on an rtl_tcp server, use settings for this session only."), this);
    explanation->setWordWrap(true);
    layout->addWidget(explanation);
    layout->addStretch();
    const auto available = [](bool connected, const RadioCapabilities& caps) {
        return connected && supportsSettings(caps);
    };
    for (QWidget* control : {static_cast<QWidget*>(m_ppm), static_cast<QWidget*>(apply)}) {
        m_availability->registerWidget(control,
            tr("The connected radio does not provide RTL receiver corrections."), available);
    }
    m_availability->registerWidget(m_dc,
        tr("The connected radio does not provide RTL receiver corrections."), available,
        [this] { return m_haveState && m_confirmed.value(QStringLiteral("dcSuppression")).toBool(); });
    m_availability->registerWidget(m_meters,
        tr("The connected radio does not provide a receive-meter switch."),
        [available](bool connected, const RadioCapabilities& caps) {
            return available(connected, caps) && caps.extensions.value(QStringLiteral("rtl")).toMap()
                .value(QStringLiteral("receiveMetersControl")).toBool();
        }, [this] { return m_haveState && m_confirmed.value(QStringLiteral("receiveMetersEnabled"), true).toBool(); });
    connect(m_meters, &QCheckBox::clicked, this, [this](bool requested) {
        const QSignalBlocker block(m_meters);
        m_meters->setChecked(m_confirmed.value(QStringLiteral("receiveMetersEnabled"), true).toBool());
        submit(QStringLiteral("receive_meters.set"), requested, m_metersRequest);
    });
    connect(m_ppm, &QSpinBox::valueChanged, this, [this] {
        if (!isVisible() || !m_haveState) { return; }
        m_ppmEdited = true;
        m_ppmTimer->start();
        renderStatus();
    });
    connect(m_ppmTimer, &QTimer::timeout, this, &RtlReceiverSettingsWidget::submitPpm);
    connect(apply, &QPushButton::clicked, this, &RtlReceiverSettingsWidget::submitPpm);
    connect(m_dc, &QCheckBox::clicked, this, [this](bool requested) {
        const QSignalBlocker block(m_dc);
        m_dc->setChecked(m_confirmed.value(QStringLiteral("dcSuppression")).toBool());
        submit(QStringLiteral("dc_suppression.set"), requested, m_dcRequest);
    });
    connect(&model, &RadioModel::connectionStateChanged, this, [this] { bindBackend(); });
    connect(&model, &RadioModel::capabilitiesChanged, this, [this] {
        if (m_backend != m_model.backend() || !m_haveState
            || !supportsSettings(m_model.backendCapabilities())) { bindBackend(); }
    });
    bindBackend();
}

void RtlReceiverSettingsWidget::bindBackend()
{
    m_ppmTimer->stop();
    disconnect(m_statusConnection); disconnect(m_resultConnection); disconnect(m_errorConnection);
    m_backend = m_model.backend();
    const quint64 generation = ++m_bindingGeneration;
    m_queryRequest = m_ppmRequest = m_dcRequest = m_metersRequest = 0;
    m_haveState = false; m_ppmEdited = false;
    m_confirmed.clear(); m_error.clear();
    {
        const QSignalBlocker ppmBlock(m_ppm), dcBlock(m_dc), metersBlock(m_meters);
        m_ppm->setValue(0); m_dc->setChecked(false); m_meters->setChecked(true);
    }
    renderStatus();
    if (!m_model.isConnected() || !m_backend || !supportsSettings(m_model.backendCapabilities())) { return; }
    const QPointer<IRadioBackend> source = m_backend;
    m_statusConnection = connect(source, &IRadioBackend::extensionStatus, this,
        [this, source, generation](const QString& ns, const QString& kind, const QVariantMap& status) {
            if (generation == m_bindingGeneration && source && source == m_model.backend() && ns == QLatin1String("rtl") && kind == QLatin1String("settings")) {
                acceptStatus(status);
            }
        });
    m_resultConnection = connect(source, &IRadioBackend::extensionResult, this,
        [this, source, generation](quint64 id, const QVariant& value) {
            if (generation != m_bindingGeneration || !source || source != m_model.backend()) { return; }
            if (id == m_queryRequest && id) {
                m_queryRequest = 0; acceptStatus(value.toMap());
            } else if (id && (id == m_ppmRequest || id == m_dcRequest || id == m_metersRequest)) {
                if (id == m_ppmRequest) {
                    m_ppmRequest = 0;
                    // Preserve a newer edit that the operator has not submitted.
                    m_ppmEdited = m_ppm->value() != value.toInt();
                }
                if (id == m_dcRequest) { m_dcRequest = 0; }
                if (id == m_metersRequest) { m_metersRequest = 0; }
                queryStatus();
            }
        });
    m_errorConnection = connect(source, &IRadioBackend::extensionError, this,
        [this, source, generation](quint64 id, const QString& reason) {
            if (generation != m_bindingGeneration || !source || source != m_model.backend() || !id
                || (id != m_queryRequest && id != m_ppmRequest && id != m_dcRequest && id != m_metersRequest)) { return; }
            const bool queryFailed = id == m_queryRequest;
            if (queryFailed) { m_queryRequest = 0; }
            if (id == m_ppmRequest) {
                m_ppmRequest = 0;
                // Never retry the refused intent. A newer operator edit is a
                // separate request and keeps its debounce deadline.
                if (m_ppm->value() == m_submittedPpm) { m_ppmTimer->stop(); }
            }
            if (id == m_dcRequest) { m_dcRequest = 0; }
            if (id == m_metersRequest) { m_metersRequest = 0; }
            m_error = tr("Request refused: %1").arg(reason);
            if (!queryFailed) { queryStatus(); }
            renderStatus();
        });
    queryStatus();
}

void RtlReceiverSettingsWidget::queryStatus()
{
    if (!m_model.isConnected() || m_backend != m_model.backend()
        || !supportsSettings(m_model.backendCapabilities())) { return; }
    m_queryRequest = nextRequest();
    m_model.invokeBackendExtension(QStringLiteral("rtl"), QStringLiteral("settings.get"), m_queryRequest);
}

void RtlReceiverSettingsWidget::acceptStatus(const QVariantMap& status)
{
    if (!status.value(QStringLiteral("applied")).toBool()) { return; }
    m_haveState = true;
    m_confirmed = status;
    const QSignalBlocker ppmBlock(m_ppm), dcBlock(m_dc), metersBlock(m_meters);
    if (!m_ppmEdited) { m_ppm->setValue(status.value(QStringLiteral("ppm")).toInt()); }
    m_dc->setChecked(status.value(QStringLiteral("dcSuppression")).toBool());
    m_meters->setChecked(status.value(QStringLiteral("receiveMetersEnabled"), true).toBool());
    m_availability->refreshEngaged();
    renderStatus();
}

void RtlReceiverSettingsWidget::hideEvent(QHideEvent* event)
{
    m_ppmTimer->stop();
    // Discard only unsent input. An accepted in-flight correction is not a
    // preview and is still allowed to complete and persist after the page closes.
    const QSignalBlocker block(m_ppm);
    m_ppm->setValue(m_ppmRequest ? m_submittedPpm : m_confirmed.value(QStringLiteral("ppm")).toInt());
    m_ppmEdited = m_ppmRequest != 0;
    renderStatus();
    QWidget::hideEvent(event);
}

void RtlReceiverSettingsWidget::submitPpm()
{
    m_ppmTimer->stop();
    if (!isVisible() || !m_haveState || !m_model.isConnected() || m_backend != m_model.backend()
        || !supportsSettings(m_model.backendCapabilities())) { return; }
    const int requested = m_ppm->value();
    // Returning to the applied value must supersede a different pending value.
    // Only the backend owns the active/latest-pending hardware transaction.
    if (m_ppmRequest && requested == m_submittedPpm) { renderStatus(); return; }
    if (!m_ppmRequest && !m_confirmed.value(QStringLiteral("pending")).toBool()
        && requested == m_confirmed.value(QStringLiteral("ppm")).toInt()) {
        m_ppmEdited = false;
        renderStatus();
        return;
    }
    m_submittedPpm = requested;
    submit(QStringLiteral("ppm.set"), requested, m_ppmRequest);
}

void RtlReceiverSettingsWidget::submit(const QString& verb, const QVariant& value, quint64& pending)
{
    if (!m_haveState || !m_model.isConnected() || m_backend != m_model.backend()
        || !supportsSettings(m_model.backendCapabilities())) { return; }
    pending = nextRequest(); m_error.clear();
    renderStatus();
    m_model.invokeBackendExtension(QStringLiteral("rtl"), verb, pending, value);
}

void RtlReceiverSettingsWidget::renderStatus()
{
    const bool usable = m_haveState && m_model.isConnected();
    m_controls->setEnabled(usable);
    m_controls->setAccessibleDescription(usable ? QString() : tr("Connect a supported RTL receiver and wait for confirmed settings."));
    m_identity->setText(tr("Device serial: %1").arg(m_confirmed.value(QStringLiteral("serial"), tr("unavailable")).toString()));
    // An rtl_tcp server never answers, so "applied" would claim too much.
    const bool confirmed = m_confirmed.value(QStringLiteral("confirmedByDevice"), true).toBool();
    m_applied->setText(usable ? (confirmed ? tr("Applied: %1 ppm; IQ DC suppression %2")
                                           : tr("Sent: %1 ppm; IQ DC suppression %2"))
        .arg(m_confirmed.value(QStringLiteral("ppm")).toInt())
        .arg(m_confirmed.value(QStringLiteral("dcSuppression")).toBool() ? tr("on") : tr("off"))
        : tr("Applied corrections unavailable."));
    QStringList lines;
    if (!usable) { lines << tr("Waiting for a connected receiver's confirmed settings."); }
    else {
        const QString rateWarning = m_confirmed.value(QStringLiteral("sampleRateWarning")).toString();
        if (!rateWarning.isEmpty()) { lines << rateWarning; }
        if (!confirmed) {
            lines << tr("Settings sent, not confirmed: this RTL-SDR server does not report what the dongle applied.");
        }
        if (m_ppmTimer->isActive()) { lines << tr("Frequency correction will apply after this adjustment."); }
        if (m_ppmRequest || m_dcRequest || m_metersRequest || m_confirmed.value(QStringLiteral("pending")).toBool()) {
            lines << (confirmed ? tr("Applying request; the applied values above remain in use until confirmation.")
                                : tr("Sending request to the RTL-SDR server."));
        }
        lines << (m_confirmed.value(QStringLiteral("saved")).toBool()
            ? tr("Applied settings saved for this device.")
            : m_confirmed.value(QStringLiteral("saveReason"), tr("Applied for this session; not saved.")).toString());
    }
    if (!m_error.isEmpty()) { lines << m_error; }
    m_status->setText(lines.join(QLatin1Char('\n')));
    m_status->setAccessibleDescription(m_status->text());
}
} // namespace AetherSDR

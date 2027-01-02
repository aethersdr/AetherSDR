#include "MeterApplet.h"
#include "HGauge.h"
#include "core/AppSettings.h"
#include "core/ThemeManager.h"
#include "models/MeterModel.h"

#include <QAccessible>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

namespace AetherSDR {

namespace {

static const char* kSectionStyle =
    "QLabel { color: {{color.tile.muted|#8090a0}}; font-size: 10px; font-weight: bold; "
    "padding-top: 2px; }";

constexpr const char* kMtrAppletSettingsKey = "MtrApplet";
constexpr const char* kTempFahrenheitField  = "tempFahrenheit";

QJsonObject readMtrAppletSettings()
{
    const QString json = AppSettings::instance()
        .value(kMtrAppletSettingsKey, QString{}).toString();
    if (json.isEmpty())
        return {};
    const QJsonDocument doc = QJsonDocument::fromJson(json.toUtf8());
    return doc.isObject() ? doc.object() : QJsonObject{};
}

void writeMtrAppletSettings(const QJsonObject& obj)
{
    auto& s = AppSettings::instance();
    s.setValue(kMtrAppletSettingsKey,
        QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact)));
    s.save();
}

bool readMtrTempFahrenheit()
{
    return readMtrAppletSettings()
        .value(kTempFahrenheitField)
        .toString(QStringLiteral("False")) == QStringLiteral("True");
}

void writeMtrTempFahrenheit(bool enabled)
{
    QJsonObject obj = readMtrAppletSettings();
    obj[kTempFahrenheitField] =
        enabled ? QStringLiteral("True") : QStringLiteral("False");
    writeMtrAppletSettings(obj);
}

float toFahrenheit(float degC)
{
    return degC * 9.0f / 5.0f + 32.0f;
}

QString formatTemp(float degC, bool fahrenheit)
{
    const float disp = fahrenheit ? toFahrenheit(degC) : degC;
    return QStringLiteral("%1°%2")
        .arg(disp, 0, 'f', 1)
        .arg(fahrenheit ? "F" : "C");
}

void setAccessibleNameAndNotify(QWidget* widget, const QString& name)
{
    if (widget->accessibleName() == name) {
        return;
    }
    widget->setAccessibleName(name);
    if (QAccessible::isActive()) {
        QAccessibleEvent event(widget, QAccessible::NameChanged);
        QAccessible::updateAccessibility(&event);
    }
}

// °C scale ticks and the corresponding °F values (toFahrenheit of each)
static const QVector<HGauge::Tick> kCelsiusTicks = {
    {0.0f,   "0"},   {30.0f, "30"},   {55.0f,  "55"},
    {70.0f, "70"},   {90.0f, "90"},  {120.0f, "120"}
};

static const QVector<HGauge::Tick> kFahrenheitTicks = {
    {32.0f,  "32"},  {86.0f, "86"},  {131.0f, "131"},
    {158.0f, "158"}, {194.0f, "194"}, {248.0f, "248"}
};

static const QVector<HGauge::Tick> kPaCurrentTicks = {
    {0.0f, "0"}, {5.0f, "5"}, {10.0f, "10"}, {15.0f, "15"}, {20.0f, "20"}
};

// The official IC-9700 Basic Manual specifies 18 A maximum current draw
// (Specifications, p. 11-1). The calibrated CI-V face extends to 20 A, so the
// evidenced 18 A hardware limit starts the warning region rather than treating
// 18-20 A as normal operation.
// https://www.icomamerica.com/api/download.php?post_id=2156&fl=JTJGdXBsb2FkcyUyRnN1cHBvcnQlMkZtYW51YWwlMkZJQy05NzAwX0VOR19CYXNpY18zLnBkZg==
constexpr float kPaCurrentWarningAmps = 18.0f;
constexpr float kPaCurrentRedlineAmps = 20.0f; // wfview IC-9700 table marks full scale red

} // namespace

MeterApplet::MeterApplet(QWidget* parent)
    : QWidget(parent)
{
    theme::setContainer(this, QStringLiteral("applet/meter"));
    auto* vbox = new QVBoxLayout(this);
    vbox->setContentsMargins(4, 2, 4, 2);
    vbox->setSpacing(2);

    // ── Header row: section label + °C/°F toggle ─────────────────────────────
    m_tempFahrenheit = readMtrTempFahrenheit();

    auto* header = new QLabel("Radio Hardware");
    ThemeManager::instance().applyStyleSheet(header, kSectionStyle);

    m_tempUnitBtn = new QPushButton(m_tempFahrenheit ? "°F" : "°C", this);
    m_tempUnitBtn->setObjectName(QStringLiteral("mtrTempUnitButton"));
    m_tempUnitBtn->setFlat(true);
    m_tempUnitBtn->setFocusPolicy(Qt::TabFocus);
    m_tempUnitBtn->setCursor(Qt::PointingHandCursor);
    m_tempUnitBtn->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    m_tempUnitBtn->setAccessibleDescription(
        "Toggles PA temperature display between Celsius and Fahrenheit");
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_tempUnitBtn,
        "QPushButton { background: transparent; border: 1px solid transparent; "
        "color: {{color.tile.muted|#8090a0}}; font-size: 10px; text-align: right; padding: 0 2px; }"
        "QPushButton:hover { border-color: {{color.tile.keyEdge|#203040}}; color: {{color.tile.keyInk|#ffffff}}; }"
        "QPushButton:focus { border-color: {{color.tile.accent|#00b4d8}}; }");
    connect(m_tempUnitBtn, &QPushButton::clicked, this, [this]() {
        m_tempFahrenheit = !m_tempFahrenheit;
        writeMtrTempFahrenheit(m_tempFahrenheit);
        updatePaTempDisplay();
    });

    auto* headerRow = new QHBoxLayout;
    headerRow->setSpacing(4);
    headerRow->setContentsMargins(0, 0, 0, 0);
    headerRow->addWidget(header);
    headerRow->addStretch();
    headerRow->addWidget(m_tempUnitBtn);
    vbox->addLayout(headerRow);

    // ── PA Temp gauge ─────────────────────────────────────────────────────────
    m_paTempGauge = new HGauge(0.0f, 120.0f, 70.0f, "PA Temp", "",
        kCelsiusTicks, this, 55.0f);
    m_paTempGauge->setObjectName(QStringLiteral("mtrPaTempGauge"));
    m_paTempGauge->setAccessibleName(tr("PA temperature"));
    vbox->addWidget(m_paTempGauge);

    // ── Supply voltage gauge ───────────────────────────────────────────────────
    m_supplyGauge = new HGauge(10.0f, 16.0f, 15.0f, "Supply Voltage", tr("volts"),
        {{10.5f, "10.5"}, {12, "12"}, {13.8f, "13.8"}, {15, "15"}},
        this, 14.1f);
    m_supplyGauge->setObjectName(QStringLiteral("mtrSupplyVoltageGauge"));
    m_supplyGauge->setAccessibleName(tr("Supply voltage"));
    vbox->addWidget(m_supplyGauge);

    // ── Main Fan gauge ─────────────────────────────────────────────────────────
    m_fanGauge = new HGauge(0.0f, 3000.0f, 2500.0f, "Main Fan", tr("revolutions per minute"),
        {{0, "0"}, {500, "500"}, {1000, "1k"}, {1500, "1.5k"}, {2000, "2k"}, {3000, "3k"}},
        this, 2000.0f);
    m_fanGauge->setAccessibleName(tr("Main fan speed"));
    vbox->addWidget(m_fanGauge);

    vbox->addStretch();

    updatePaTempDisplay();
}

void MeterApplet::setMeterModel(MeterModel* model)
{
    m_model = model;

    const auto updateSupplyScale = [this](int index) {
        const MeterDef* def = m_model->meterDef(index);
        if (def && def->source == QStringLiteral("RAD") && def->name == QStringLiteral("+13.8A")) {
            setHighVoltageScale(def->high == 52.0);
        }
    };
    connect(model, &MeterModel::meterDefinitionChanged, this, updateSupplyScale);
    updateSupplyScale(model->findMeter(QStringLiteral("RAD"), QStringLiteral("+13.8A")));

    const auto clearWithdrawn = [this] {
        if (!m_model->hasSupplyVoltage()) { resetSupplyVoltageDisplay(); }
        if (m_hasPaTemp && !m_model->hasPaTemp()) { updatePaInstrumentState(); }
    };
    connect(model, &MeterModel::meterRemoved, this, clearWithdrawn);
    connect(model, &MeterModel::metersCleared, this, clearWithdrawn);
    connect(model, &MeterModel::hwTelemetryChanged,
            this, [this](float paTemp, float supplyV) {
        if (m_paTemperatureAvailable && m_model->hasPaTemp()) {
            m_paTemp    = paTemp;
            m_hasPaTemp = true;
            const float dispTemp = m_tempFahrenheit ? toFahrenheit(paTemp) : paTemp;
            m_paTempGauge->setValue(dispTemp);
            m_paTempGauge->setLabel(formatTemp(paTemp, m_tempFahrenheit));
        }

        // hwTelemetryChanged carries PA temperature and supply voltage
        // together. A temperature-only update must not format MeterModel's
        // 0.0 V initialiser as though the radio reported it.
        if (m_model->hasSupplyVoltage()) {
            m_supplyGauge->setValue(supplyV);
            m_supplyGauge->setLabel(QStringLiteral("+%1V").arg(supplyV, 0, 'f', 2));
        }
    });

    connect(model, &MeterModel::meterUpdated,
            this, &MeterApplet::onMeterUpdated);
    connect(model, &MeterModel::paCurrentChanged,
            this, [this](float amps) {
        if (!m_paCurrentAvailable || m_paTemperatureAvailable
            || !m_transmitting) {
            return;
        }
        m_paTempGauge->setValue(amps);
        m_paTempGauge->setLabel(QStringLiteral("%1 A").arg(amps, 0, 'f', 1));
    });

    resolveIndices();
}

void MeterApplet::setPaInstrumentTelemetryState(bool connected,
                                                 bool temperatureAvailable,
                                                 bool currentAvailable)
{
    // A reading belongs to one radio session. Do not let a capable radio's
    // final PA instrument survive a disconnect or reappear after an
    // intervening radio that does not expose the same telemetry.
    if (m_paInstrumentConnected == connected
        && m_paTemperatureAvailable == temperatureAvailable
        && m_paCurrentAvailable == currentAvailable) {
        return;
    }
    m_paInstrumentConnected = connected;
    m_paTemperatureAvailable = temperatureAvailable;
    m_paCurrentAvailable = currentAvailable;
    if (!connected) {
        m_transmitting = false;
    }
    updatePaInstrumentState();
}

void MeterApplet::updatePaInstrumentState()
{
    m_paTemp = 0.0f;
    m_hasPaTemp = false;

    if (m_paInstrumentConnected && m_paTemperatureAvailable) {
        updatePaTempDisplay();
        m_paTempGauge->setValueImmediate(m_tempFahrenheit ? 32.0f : 0.0f);
        m_paTempGauge->setLabel(QStringLiteral("PA Temp"));
        setAccessibleNameAndNotify(m_paTempGauge, tr("PA temperature"));
        m_paTempGauge->setVisible(true);
        m_tempUnitBtn->setVisible(true);
        return;
    }

    if (m_paInstrumentConnected && m_paCurrentAvailable) {
        m_paTempGauge->setUnit(tr("amperes"));
        m_paTempGauge->setRange(0.0f, 20.0f, kPaCurrentRedlineAmps,
                                kPaCurrentTicks, kPaCurrentWarningAmps);
        m_paTempGauge->setValueImmediate(0.0f);
        m_paTempGauge->setLabel(QStringLiteral("PA Current"));
        setAccessibleNameAndNotify(m_paTempGauge, tr("PA drain current"));
        m_paTempGauge->setVisible(true);
        m_tempUnitBtn->setVisible(false);
        return;
    }

    updatePaTempDisplay();
    m_paTempGauge->setValueImmediate(m_tempFahrenheit ? 32.0f : 0.0f);
    m_paTempGauge->setLabel(QStringLiteral("PA Temp"));
    setAccessibleNameAndNotify(m_paTempGauge, tr("PA temperature"));
    m_paTempGauge->setVisible(!m_paInstrumentConnected);
    m_tempUnitBtn->setVisible(!m_paInstrumentConnected);
}

void MeterApplet::setTransmitting(bool transmitting)
{
    if (m_transmitting == transmitting) {
        return;
    }
    m_transmitting = transmitting;
    if (!transmitting && m_paInstrumentConnected && m_paCurrentAvailable
        && !m_paTemperatureAvailable) {
        m_paTempGauge->setValueImmediate(0.0f);
        m_paTempGauge->setLabel(QStringLiteral("PA Current"));
    }
}

void MeterApplet::setSupplyVoltageTelemetryState(bool connected, bool available)
{
    // A reading belongs to one extant meter in one radio session.
    // MeterModel::clear() and removeMeter() drop the sample-validity sentinel
    // without a telemetry update, so restore the neutral label when the shared
    // capability lifecycle reports either transition.
    const MeterDef* def = connected && available && m_model
        ? m_model->meterDef(m_model->findMeter(QStringLiteral("RAD"), QStringLiteral("+13.8A")))
        : nullptr;
    setHighVoltageScale(def && def->high == 52.0);
    if (!connected || !available || !m_model || !m_model->hasSupplyVoltage()) {
        resetSupplyVoltageDisplay();
    }
}

void MeterApplet::setHighVoltageScale(bool highVoltage)
{
    if (m_highVoltageScale == highVoltage) {
        return;
    }
    m_highVoltageScale = highVoltage;
    // The low-voltage warning thresholds do not apply to the 48 V rail.
    if (highVoltage) {
        m_supplyGauge->setRange(40.0f, 52.0f, 52.0f, {{44, "44"}, {48, "48"}, {52, "52"}});
    } else {
        m_supplyGauge->setRange(10.0f, 16.0f, 15.0f,
                                {{10.5f, "10.5"}, {12, "12"}, {13.8f, "13.8"}, {15, "15"}}, 14.1f);
    }
}

void MeterApplet::resetSupplyVoltageDisplay()
{
    m_supplyGauge->setValueImmediate(0.0f);
    m_supplyGauge->setLabel(QStringLiteral("Supply Voltage"));
}

void MeterApplet::setMainFanTelemetryState(bool connected, bool available)
{
    // applyCapabilitiesToUi() also runs for mid-session oscillator and GPS
    // updates. Those are not radio/capability edges and must not discard the
    // live meter identity on every refresh.
    if (m_hasMainFanTelemetryState
        && m_mainFanConnected == connected
        && m_mainFanAvailable == available) {
        return;
    }
    m_hasMainFanTelemetryState = true;
    m_mainFanConnected = connected;
    m_mainFanAvailable = available;

    // A reading and its meter index belong to one radio session. Do not let a
    // capable radio's last fan speed survive a disconnect or get interpreted
    // as another radio's unrelated meter at the same index.
    m_fanIdx = -1;
    m_resolved = false;
    if (!connected || !available) {
        m_fanGauge->setValueImmediate(0.0f);
        m_fanGauge->setLabel(QStringLiteral("Main Fan"));
    }

    m_fanGauge->setVisible(!connected || available);
}

void MeterApplet::resolveIndices()
{
    if (!m_model || m_resolved) return;

    m_fanIdx = m_model->findMeter("RAD", "MAINFAN");
    m_resolved = (m_fanIdx >= 0);
}

void MeterApplet::onMeterUpdated(int index, float value)
{
    if (!m_resolved)
        resolveIndices();

    if (index == m_fanIdx && m_fanIdx >= 0) {
        m_fanGauge->setValue(value);
        m_fanGauge->setLabel(QStringLiteral("%1 rpm").arg(static_cast<int>(value)));
    }
}

void MeterApplet::updatePaTempDisplay()
{
    if (m_paInstrumentConnected && m_paCurrentAvailable
        && !m_paTemperatureAvailable) {
        return;
    }
    // Apply the correct scale — snapping avoids animating the fill bar
    // across the °C→°F unit jump when the user toggles.
    m_paTempGauge->setUnit(m_tempFahrenheit ? tr("degrees Fahrenheit") : tr("degrees Celsius"));
    if (m_tempFahrenheit) {
        m_paTempGauge->setRange(32.0f, 248.0f, 158.0f, kFahrenheitTicks, 131.0f);
        if (m_hasPaTemp)
            m_paTempGauge->setValueImmediate(toFahrenheit(m_paTemp));
    } else {
        m_paTempGauge->setRange(0.0f, 120.0f, 70.0f, kCelsiusTicks, 55.0f);
        if (m_hasPaTemp)
            m_paTempGauge->setValueImmediate(m_paTemp);
    }

    if (m_hasPaTemp)
        m_paTempGauge->setLabel(formatTemp(m_paTemp, m_tempFahrenheit));

    if (!m_tempUnitBtn)
        return;

    m_tempUnitBtn->setText(m_tempFahrenheit ? "°F" : "°C");
    const QString nextUnit = m_tempFahrenheit ? tr("Celsius") : tr("Fahrenheit");
    m_tempUnitBtn->setToolTip(
        tr("PA temperature unit\nClick to show in %1").arg(nextUnit));
    m_tempUnitBtn->setAccessibleName(
        tr("PA temperature: %1 — click to switch to %2")
            .arg(m_tempFahrenheit ? tr("Fahrenheit") : tr("Celsius"), nextUnit));

    if (QAccessible::isActive()) {
        QAccessibleEvent event(m_tempUnitBtn, QAccessible::NameChanged);
        QAccessible::updateAccessibility(&event);
    }
}

} // namespace AetherSDR

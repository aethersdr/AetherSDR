#include "AetherPDDialog.h"
#include "AetherPDMeasurementDialog.h"

#include "CanonIndicators.h"
#include "CanonPrompt.h"
#include "CanonScrollBarStyle.h"
#include "models/AetherPDInstallationModel.h"
#include "models/AetherPDOwnerKeyModel.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"

#include <QAccessible>
#include <QComboBox>
#include <QSignalBlocker>
#include <QScrollArea>
#include <QScreen>
#include <QStringList>
#include <QList>
#include <QVariant>
#include <algorithm>
#include <QGridLayout>
#include <QLabel>
#include <QPushButton>
#include <QPlainTextEdit>
#include <QHBoxLayout>
#include <QTimer>
#include <QVBoxLayout>
#include <optional>
#include <utility>

namespace AetherSDR {
namespace {
QString stateText(aetherpd::State state)
{
    using aetherpd::State;
    switch (state) {
    case State::Unavailable: return QObject::tr("Unavailable");
    case State::Stopped: return QObject::tr("Stopped — session cleanup confirmed");
    case State::CleanupUnconfirmed: return QObject::tr("Session ended — cleanup unconfirmed");
    case State::StoppedReceiveUnconfirmed: return QObject::tr("Stopped — receive recovery unconfirmed");
    case State::Starting: return QObject::tr("Starting");
    case State::FeedbackBindingPending: return QObject::tr("Waiting for DAX IQ binding");
    case State::FeedbackBindingFailed: return QObject::tr("DAX IQ binding failed — stop and start AetherPD again");
    case State::Disabled: return QObject::tr("Correction disabled");
    case State::BlockedByRadioApd: return QObject::tr("Blocked by radio APD");
    case State::MeasurementArmed: return QObject::tr("Measurement tones armed — waiting for your transmission");
    case State::CalibrationArmed: return QObject::tr("Calibration armed — waiting for your transmission");
    case State::RecalibrationRequired: return QObject::tr("Calibration required");
    case State::Idle: return QObject::tr("Idle");
    case State::Correcting: return QObject::tr("Correcting");
    case State::Calibrating: return QObject::tr("Calibrating");
    }
    return QObject::tr("Unknown");
}
void setText(QLabel* label, const QString& text)
{
    const QPointer<QLabel> alive(label);
    if (label->text() != text) {
        label->setText(text);
        if (!alive) { return; }
        label->setAccessibleName(text);
        if (!alive) { return; }
        QAccessibleEvent event(label, QAccessible::NameChanged);
        QAccessible::updateAccessibility(&event);
    }
}
void enable(QWidget* button, bool allowed, const QString& reason)
{
    const QPointer<QWidget> alive(button);
    button->setEnabled(allowed);
    if (!alive) { return; }
    button->setToolTip(allowed ? QString{} : reason);
    if (!alive) { return; }
    button->setAccessibleDescription(allowed ? QString{} : reason);
}
} // namespace

AetherPDDialog::AetherPDDialog(RadioModel* radio, QWidget* parent, Mode mode)
    : AetherPDDialog(radio, [guarded = QPointer<RadioModel>(radio),
                             session = radio ? radio->controlSession() : RadioControlSession{}]
                            (const QString&, QObject* context, std::function<void(const QString&)> done) {
        if (!guarded) { done({}); return; }
        guarded->loadAetherPDControlKey(session, context, std::move(done));
    }, parent, mode)
{
}

AetherPDDialog::AetherPDDialog(RadioModel* radio, TokenLoader loadToken, QWidget* parent, Mode mode)
    : CanonWindow(mode == Mode::Installation ? tr("Install AetherPD") : tr("AetherPD"), parent)
    , m_mode(mode)
    , m_radio(radio)
    , m_session(radio ? radio->controlSession() : RadioControlSession{})
    , m_serial(radio ? radio->serial() : QString{})
    , m_loadToken(std::move(loadToken))
{
    setObjectName(QStringLiteral("AetherPDDialog"));
    setReturnClicksDefault(false);
    setMinimumWidth(520);
    const int minimumHeight = mode == Mode::Installation ? 360 : 400;
    const int launchHeight = mode == Mode::Installation ? 440 : 760;
    setMinimumHeight(minimumHeight);
    const int availableHeight = screen() ? screen()->availableGeometry().height() - 48 : launchHeight;
    setLaunchSize(QSize(560, std::clamp(availableHeight, minimumHeight, launchHeight)));
    auto* frame = new QVBoxLayout(bodyWidget());
    frame->setContentsMargins(0, 0, 0, 0);
    auto* scroll = new QScrollArea(bodyWidget());
    scroll->setObjectName(QStringLiteral("pdScroll"));
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* content = new QWidget(scroll);
    content->setObjectName(QStringLiteral("pdContent"));
    scroll->setWidget(content);
    applyCanonSheet(scroll, [] {
        return QStringLiteral("QScrollArea#pdScroll, QWidget#pdContent, QWidget#qt_scrollarea_viewport "
                              "{ background: transparent; border: none; }") + canonScrollBarRules();
    });
    frame->addWidget(scroll);
    auto* layout = new QVBoxLayout(content);
    const int contentMargin = mode == Mode::Installation ? 16 : 24;
    layout->setContentsMargins(contentMargin, contentMargin, contentMargin, contentMargin);
    layout->setSpacing(mode == Mode::Installation ? 8 : 14);
    if (mode == Mode::Installation) {
        layout->setAlignment(Qt::AlignTop);
    }
    layout->addWidget(makeCanonHeader(mode == Mode::Installation ? tr("Install AetherPD") : tr("AetherPD")));
    auto* hint = new QLabel(mode == Mode::Installation
        ? tr("Install AetherPD on the connected radio. Review the changes below before approving. "
             "After installation, use Configure on its Installed Waveforms row to set up feedback and calibration.")
        : tr("Experimental on-radio predistortion using DAX IQ feedback. "
        "Requires an installed AetherPD service and a calibrated feedback path."), bodyWidget());
    hint->setWordWrap(true);
    layout->addWidget(hint);
    QVBoxLayout* pageLayout = layout;
    if (mode == Mode::Installation) {
        auto* operating = new QWidget(content);
        operating->setObjectName(QStringLiteral("pdOperatingControls"));
        pageLayout->addWidget(operating);
        layout = new QVBoxLayout(operating);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(14);
        operating->hide();
    }
    const auto label = [this, &layout](const char* name) {
        auto* value = new QLabel(bodyWidget());
        value->setObjectName(QString::fromLatin1(name));
        value->setTextFormat(Qt::PlainText);
        value->setWordWrap(true);
        layout->addWidget(value);
        return value;
    };
    m_state = label("pdState");
    m_detail = label("pdDetail");
    m_receipt = label("pdReceipt");
    m_message = label("pdMessage");
    auto* iqTitle = new QLabel(tr("Feedback DAX IQ"), bodyWidget());
    m_iqChoice = new QComboBox(bodyWidget());
    m_iqChoice->setObjectName(QStringLiteral("pdIqSelection"));
    m_iqChoice->setAccessibleName(tr("Feedback DAX IQ pan and channel"));
    m_iqChoice->setMinimumContentsLength(28);
    m_iqChoice->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    iqTitle->setBuddy(m_iqChoice);
    layout->addWidget(iqTitle); layout->addWidget(m_iqChoice);
    m_iqObserved = label("pdIqObserved");
    connect(m_iqChoice, &QComboBox::currentIndexChanged, this, &AetherPDDialog::render);

    auto* controls = new QWidget(bodyWidget());
    auto* buttons = new QGridLayout(controls);
    buttons->setContentsMargins(0, 0, 0, 0);
    const auto button = [this, buttons](const QString& text, const char* name, int row, int col) {
        auto* control = new QPushButton(text, bodyWidget());
        control->setObjectName(QString::fromLatin1(name));
        control->setAccessibleName(text);
        control->setAutoDefault(false);
        buttons->addWidget(control, row, col);
        return control;
    };
    m_start = button(tr("Start AetherPD"), "pdStart", 0, 0);
    m_stop = button(tr("Stop AetherPD"), "pdStop", 0, 1);
    m_arm = button(tr("Arm calibration"), "pdArm", 1, 0);
    m_cancel = button(tr("Cancel calibration"), "pdCancel", 1, 1);
    m_restore = button(tr("Restore receive"), "pdRestore", 2, 0);
    m_refresh = button(tr("Refresh"), "pdRefresh", 2, 1);
    m_measurementOpen = button(tr("Measure linearity…"), "pdMeasurement", 3, 0);
    m_enableCorrection = button(tr("Enable correction"), "pdEnableCorrection", 4, 0);
    m_bypassCorrection = button(tr("Bypass correction"), "pdBypassCorrection", 4, 1);
    connect(m_measurementOpen, &QPushButton::clicked, this, [this] {
        if (!current()) { return; }
        if (!m_measurement) {
            m_measurement = new AetherPDMeasurementDialog(m_radio, this);
            m_measurement->setAttribute(Qt::WA_DeleteOnClose);
        }
        m_measurement->showAndActivate();
    });
    QPushButton* done = nullptr;
    if (mode == Mode::Controls) {
        done = new QPushButton(tr("Done"), bodyWidget());
        done->setObjectName(QStringLiteral("pdDone"));
        done->setAccessibleName(tr("Done"));
        done->setAutoDefault(false);
    }
    layout->addWidget(controls);
    auto* explanation = new QLabel(tr("Arm calibration prepares a bounded calibration signal for your next "
        "deliberate transmission. Use your normal PTT control to transmit. Closing this window "
        "does not stop AetherPD. Restore receive requests the saved receive state after a failed cleanup."), bodyWidget());
    explanation->setWordWrap(true);
    layout->addWidget(explanation);
    auto* ownerTitle = new QLabel(tr("Local control key"), bodyWidget());
    layout->addWidget(ownerTitle);
    m_ownerState = label("pdOwnerKeyState");
    m_ownerReceipt = label("pdOwnerKeyReceipt");
    auto* ownerButtons = new QHBoxLayout;
    m_ownerReplace = new QPushButton(tr("Replace control key…"), bodyWidget());
    m_ownerResume = new QPushButton(tr("Resume saved key change…"), bodyWidget());
    m_ownerReplace->setObjectName(QStringLiteral("pdOwnerKeyReplace"));
    m_ownerResume->setObjectName(QStringLiteral("pdOwnerKeyResume"));
    m_ownerReplace->setAccessibleName(tr("Replace local control key"));
    m_ownerResume->setAccessibleName(tr("Resume saved local control-key change"));
    m_ownerReplace->setAutoDefault(false); m_ownerResume->setAutoDefault(false);
    ownerButtons->addWidget(m_ownerReplace); ownerButtons->addWidget(m_ownerResume);
    layout->addLayout(ownerButtons);
    connect(m_ownerReplace, &QPushButton::clicked, this, [this] { changeOwnerKey(false); });
    connect(m_ownerResume, &QPushButton::clicked, this, [this] { changeOwnerKey(true); });
    layout = pageLayout;
    auto* installationTitle = new QLabel(tr("AetherPD service installation"), bodyWidget());
    layout->addWidget(installationTitle);
    m_installState = label("pdInstallState");
    m_installPlan = new QPlainTextEdit(bodyWidget());
    m_installPlan->setObjectName(QStringLiteral("pdInstallPlan"));
    m_installPlan->setAccessibleName(tr("AetherPD installation plan"));
    m_installPlan->setAccessibleDescription(tr("Read-only target, changes and authenticated package identifiers to review before approving."));
    m_installPlan->setReadOnly(true);
    m_installPlan->setMinimumHeight(140);
    if (mode != Mode::Installation) {
        m_installPlan->setMaximumHeight(150);
    }
    layout->addWidget(m_installPlan, mode == Mode::Installation ? 1 : 0);
    auto* installControls = new QWidget(bodyWidget());
    auto* installButtons = new QHBoxLayout(installControls);
    installButtons->setContentsMargins(0, 0, 0, 0);
    m_installPrepare = new QPushButton(tr("Prepare update"), bodyWidget());
    m_installPrepare->setObjectName(QStringLiteral("pdInstallPrepare"));
    m_installPrepare->setAccessibleName(tr("Prepare AetherPD update"));
    m_installPrepare->setAutoDefault(false);
    layout->addWidget(m_installPrepare);
    auto* firstControls = new QHBoxLayout;
    m_installFirst = new QPushButton(tr("Prepare first installation"), bodyWidget());
    m_installFirst->setObjectName(QStringLiteral("pdInstallFirst"));
    m_installFirst->setAccessibleName(tr("Prepare AetherPD first installation"));
    m_installFirst->setAutoDefault(false);
    m_installCheck = new QPushButton(tr("Check saved installation"), bodyWidget());
    m_installCheck->setObjectName(QStringLiteral("pdInstallCheck"));
    m_installCheck->setAccessibleName(tr("Check saved AetherPD installation"));
    m_installCheck->setAutoDefault(false);
    firstControls->addWidget(m_installFirst);
    firstControls->addWidget(m_installCheck);
    layout->addLayout(firstControls);
    m_installSaved = new QPushButton(tr("Prepare saved attempt"), bodyWidget());
    m_installSaved->setObjectName(QStringLiteral("pdInstallSaved"));
    m_installSaved->setAccessibleName(tr("Prepare saved AetherPD installation attempt"));
    m_installSaved->setAutoDefault(false);
    layout->addWidget(m_installSaved);
    m_installCleanup = new QPushButton(tr("Remove temporary installer packages"), bodyWidget());
    m_installCleanup->setObjectName(QStringLiteral("pdInstallCleanup"));
    m_installCleanup->setAccessibleName(tr("Remove temporary AetherPD installer packages"));
    m_installCleanup->setAutoDefault(false);
    layout->addWidget(m_installCleanup);
    m_installApprove = new QPushButton(mode == Mode::Installation ? tr("Approve") : tr("Approve update"), bodyWidget());
    m_installApprove->setObjectName(QStringLiteral("pdInstallApprove"));
    m_installApprove->setAccessibleName(tr("Approve AetherPD update"));
    m_installApprove->setAutoDefault(false);
    m_installCancel = new QPushButton(mode == Mode::Installation ? tr("Cancel") : tr("Cancel update"), bodyWidget());
    m_installCancel->setObjectName(QStringLiteral("pdInstallCancel"));
    m_installCancel->setAccessibleName(mode == Mode::Installation ? tr("Cancel AetherPD installation") : tr("Cancel AetherPD update"));
    m_installCancel->setAutoDefault(false);
    if (mode == Mode::Installation) {
        installButtons->addStretch();
        installButtons->addWidget(m_installCancel);
        installButtons->addWidget(m_installApprove);
    } else {
        installButtons->addWidget(m_installCancel);
        installButtons->addWidget(m_installApprove);
        installButtons->addStretch();
        installButtons->addWidget(done);
    }
    layout->addWidget(installControls);
    connect(m_installPrepare, &QPushButton::clicked, this, &AetherPDDialog::prepareInstallation);
    connect(m_installFirst, &QPushButton::clicked, this, &AetherPDDialog::prepareFirstInstallation);
    connect(m_installCheck, &QPushButton::clicked, this, &AetherPDDialog::checkInstallation);
    connect(m_installSaved, &QPushButton::clicked, this, &AetherPDDialog::prepareSavedInstallation);
    connect(m_installCleanup, &QPushButton::clicked, this, &AetherPDDialog::cleanupInstallation);
    connect(m_installApprove, &QPushButton::clicked, this, &AetherPDDialog::approveInstallation);
    connect(m_installCancel, &QPushButton::clicked, this, &AetherPDDialog::cancelInstallation);
    m_installRefresh = new QTimer(this);
    m_installRefresh->setSingleShot(true);
    m_installRefresh->setInterval(200);
    connect(m_installRefresh, &QTimer::timeout, this, &AetherPDDialog::renderInstallation);
    if (radio) {
        connect(&radio->aetherPDInstallationModel(), &AetherPDInstallationModel::changed, this, [this] {
            if (!m_radio) { return; }
            if (m_radio->aetherPDInstallationModel().state() == AetherPDInstallationModel::State::Downloading) {
                if (!m_installRefresh->isActive()) {
                    const QPointer<AetherPDDialog> alive(this);
                    render();
                    if (alive) { m_installRefresh->start(); }
                }
            } else { m_installRefresh->stop(); render(); }
        });
        connect(radio, &RadioModel::radioTransmittingChanged, this, &AetherPDDialog::renderInstallation);
        connect(radio, &RadioModel::connectionStateChanged, this, &AetherPDDialog::render);
        connect(radio, &RadioModel::infoChanged, this, &AetherPDDialog::renderInstallation);
        connect(radio, &RadioModel::capabilitiesChanged, this, &AetherPDDialog::renderInstallation);
        connect(radio, &QObject::destroyed, this, &AetherPDDialog::render);
    }
    applyCanonSheet(bodyWidget(), [] {
        return QStringLiteral(
            "QLabel { color: {{color.canon.inkSoft}}; background: transparent; }"
            "QLabel#pdState { color: {{color.canon.ink}}; font-weight: bold; font-size: 16px; }"
            "QLabel#pdMessage { color: {{color.accent.warning}}; }"
            "QPlainTextEdit,QComboBox { color: {{color.canon.inkSoft}}; background: {{color.canon.nested}}; border: 1px solid {{color.canon.line}}; }"
            "QPushButton { background: {{color.canon.control}}; color: {{color.canon.cyan}};"
            " border: 1px solid {{color.canon.lineHi}}; border-radius: 4px; padding: 6px 12px; }"
            "QPushButton:hover { background: {{color.canon.nested}}; color: {{color.canon.aqua}}; }"
            "QPushButton:focus { border-color: {{color.canon.aqua}}; }"
            "QPushButton:disabled { color: {{color.canon.muted}}; border-color: {{color.canon.line}}; }");
    });
    // Keep the nested grid from compressing styled buttons below their text.
    for (QPushButton* control : bodyWidget()->findChildren<QPushButton*>()) {
        control->ensurePolished();
        control->setMinimumHeight(control->minimumSizeHint().height());
    }
    buttons->invalidate();
    layout->invalidate();
    if (done) { connect(done, &QPushButton::clicked, this, &QDialog::close); }
    connect(m_refresh, &QPushButton::clicked, this, &AetherPDDialog::refresh);
    connect(m_enableCorrection, &QPushButton::clicked, this, [this] { request(aetherpd::Operation::EnableCorrection); });
    connect(m_bypassCorrection, &QPushButton::clicked, this, [this] { request(aetherpd::Operation::BypassCorrection); });
    connect(m_start, &QPushButton::clicked, this, [this] { request(aetherpd::Operation::Start); });
    connect(m_arm, &QPushButton::clicked, this, [this] { request(aetherpd::Operation::ArmCalibration); });
    connect(m_cancel, &QPushButton::clicked, this, [this] { request(aetherpd::Operation::CancelCalibration); });
    connect(m_stop, &QPushButton::clicked, this, [this] { request(aetherpd::Operation::Stop); });
    connect(m_restore, &QPushButton::clicked, this, [this] { request(aetherpd::Operation::RestoreReceive); });
    if (radio && mode == Mode::Controls) {
        for (PanadapterModel* pan : radio->panadapters()) { watchPan(pan); }
        for (SliceModel* slice : radio->slices()) { watchSlice(slice); }
        connect(radio, &RadioModel::sliceAdded, this, &AetherPDDialog::watchSlice);
        connect(radio, &RadioModel::sliceRemoved, this, &AetherPDDialog::render);
        connect(radio, &RadioModel::panadapterAdded, this, &AetherPDDialog::watchPan);
        connect(radio, &RadioModel::panadapterRemoved, this, &AetherPDDialog::render);
        connect(&radio->aetherPDModel(), &AetherPDModel::changed, this, &AetherPDDialog::render);
        connect(&radio->aetherPDOwnerKeyModel(), &AetherPDOwnerKeyModel::credentialMayHaveChanged, this, [this] {
            ++m_loadGeneration;
            m_loading = false;
            if (current()) { refresh(); }
        });
        connect(&radio->transmitModel(), &TransmitModel::transmittingChanged, this, &AetherPDDialog::render);

    }
    render();
    QTimer::singleShot(0, this, [this] {
        if (m_mode == Mode::Installation && current()) {
            const AetherPDInstallationModel& installation = m_radio->aetherPDInstallationModel();
            if (installation.firstInstallationAvailable()) { prepareFirstInstallation(); }
            else { renderInstallation(); }
        } else { refresh(); }
    });
}

bool AetherPDDialog::current() const
{
    return !m_closed && m_radio && !m_serial.isEmpty()
        && m_radio->controlSessionCurrent(m_session) && m_radio->serial() == m_serial;
}

void AetherPDDialog::watchPan(PanadapterModel* pan)
{
    if (!pan) { return; }
    connect(pan, &PanadapterModel::daxiqChannelChanged, this, &AetherPDDialog::render, Qt::UniqueConnection);
    connect(pan, &PanadapterModel::geometryObservationChanged, this, &AetherPDDialog::render, Qt::UniqueConnection);
    connect(pan, &PanadapterModel::infoChanged, this, &AetherPDDialog::render, Qt::UniqueConnection);
    render();
}

void AetherPDDialog::watchSlice(SliceModel* slice)
{
    if (!slice) { return; }
    connect(slice, &SliceModel::modeChanged, this, &AetherPDDialog::render, Qt::UniqueConnection);
    connect(slice, &SliceModel::receiveObservationChanged, this, &AetherPDDialog::render, Qt::UniqueConnection);
    connect(slice, &SliceModel::activeChanged, this, &AetherPDDialog::render, Qt::UniqueConnection);
}

std::optional<aetherpd::IQSelection> AetherPDDialog::iqSelection() const
{
    const quint64 value = m_iqChoice->currentData().toULongLong();
    const aetherpd::IQSelection selection{quint32(value >> 32), quint32(value)};
    return selection.valid() ? std::optional<aetherpd::IQSelection>(selection) : std::nullopt;
}

void AetherPDDialog::renderIqChoices()
{
    const quint64 previous = m_iqChoice->currentData().toULongLong();
    QList<quint64> keys{0};
    QStringList labels{tr("Select a feedback pan with IQ assigned…")};
    QList<PanadapterModel*> pans = current() ? m_radio->panadapters() : QList<PanadapterModel*>{};
    std::sort(pans.begin(), pans.end(), [](const PanadapterModel* left, const PanadapterModel* right) {
        return left->panStreamId() < right->panStreamId();
    });
    for (const PanadapterModel* pan : pans) {
        if (!pan->centerKnown() || !pan->ownerHandle() || pan->ownerHandle() != m_radio->ourClientHandle()
            || pan->daxiqChannel() < 1 || pan->daxiqChannel() > 4 || !pan->panStreamId()) { continue; }
        keys.append((quint64(pan->daxiqChannel()) << 32) | pan->panStreamId());
        labels.append(tr("IQ Ch %1 — %2 MHz — pan %3").arg(pan->daxiqChannel())
            .arg(pan->centerMhz(), 0, 'f', 6).arg(pan->panId()));
    }
    bool unchanged = m_iqChoice->count() == keys.size();
    for (int i = 0; unchanged && i < keys.size(); ++i) {
        unchanged = m_iqChoice->itemData(i).toULongLong() == keys[i];
    }
    const QSignalBlocker blocker(m_iqChoice);
    if (unchanged) {
        for (int i = 0; i < labels.size(); ++i) {
            if (m_iqChoice->itemText(i) != labels[i]) { m_iqChoice->setItemText(i, labels[i]); }
        }
        return;
    }
    m_iqChoice->clear();
    for (int i = 0; i < keys.size(); ++i) {
        m_iqChoice->addItem(labels[i], QVariant::fromValue(keys[i]));
    }
    const int index = m_iqChoice->findData(QVariant::fromValue(previous));
    m_iqChoice->setCurrentIndex(index < 0 ? 0 : index);
}

void AetherPDDialog::refresh()
{
    if (m_mode == Mode::Installation) { renderInstallation(); return; }
    if (!current()) {
        render();
        return;
    }
    m_notice.clear();
    m_radio->refreshAetherPDOwnerKey(m_session);
    if (m_radio->aetherPDModel().ownerKeyBusy()) { render(); return; }
    if (m_radio->aetherPDModel().active()) {
        request(aetherpd::Operation::Status);
        return;
    }
    if (m_loading || !m_loadToken) {
        return;
    }
    m_loading = true;
    const quint64 generation = ++m_loadGeneration;
    const QPointer<AetherPDDialog> self(this);
    const TokenLoader loadToken = m_loadToken;
    const QString serial = m_serial;
    render();
    if (!self || !current()) {
        return;
    }
    loadToken(serial, this, [self, generation](const QString& token) {
        if (!self || generation != self->m_loadGeneration || !self->current()) {
            return;
        }
        ++self->m_loadGeneration;
        self->m_loading = false;
        if (token.isEmpty()) {
            self->m_notice = self->m_radio->aetherPDOwnerKeyModel().canResume()
                ? tr("No active control key is stored. Use Resume saved key change to recover the saved replacement.")
                : tr("No credential is stored for this radio. Install AetherPD or recover its local control key on this computer.");
        } else {
            const bool attached = self->m_radio->attachAetherPD(self->m_session, token);
            if (!self) {
                return;
            }
            if (!attached) {
                self->m_notice = tr("AetherPD could not attach to this radio session. Reopen this window after the connection is ready.");
            }
        }
        if (self) {
            self->render();
        }
    });
}

void AetherPDDialog::request(aetherpd::Operation operation)
{
    if (!current()) {
        render();
        return;
    }
    m_notice.clear();
    const QPointer<AetherPDDialog> self(this);
    const std::optional<aetherpd::IQSelection> selection = operation == aetherpd::Operation::Start ? iqSelection() : std::nullopt;
    const bool admitted = (operation != aetherpd::Operation::Start || selection)
        && m_radio->requestAetherPD(m_session, operation, std::nullopt, selection);
    if (!self) {
        return;
    }
    if (!admitted) {
        const QString reason = operation == aetherpd::Operation::Start && m_radio
            ? m_radio->aetherPDStartUnavailableReason(m_session) : QString{};
        m_notice = reason.isEmpty() ? tr("Request not admitted. Wait for current status and check the connection.") : reason;
    }
    render();
}

void AetherPDDialog::render()
{
    if (m_mode == Mode::Installation) { renderInstallation(); return; }
    const QPointer<AetherPDDialog> ownerAlive(this);
    renderOwnerKey();
    if (!ownerAlive) { return; }
    renderIqChoices();
    const bool valid = current();
    const AetherPDModel* model = valid ? &m_radio->aetherPDModel() : nullptr;
    const bool active = model && model->active();
    const bool changingKey = valid && model->ownerKeyBusy();
    const bool installing = valid && (m_radio->aetherPDInstallationModel().active() || changingKey);
    if (changingKey && m_loading) { ++m_loadGeneration; m_loading = false; }
    const std::optional<aetherpd::Status> status = active ? model->status() : std::nullopt;
    const std::optional<aetherpd::Operation> pending = active ? model->pendingOperation() : std::nullopt;
    using aetherpd::Operation;
    const QString unavailable = tr("A current authenticated radio session is required.");
    QString receipt;
    if (model && model->lastAcknowledgment()) {
        using aetherpd::Acknowledgment;
        switch (*model->lastAcknowledgment()) {
        case Acknowledgment::CorrectionEnabled: receipt = tr("Correction enable accepted; waiting for observed status."); break;
        case Acknowledgment::CorrectionBypassed: receipt = tr("Correction bypass accepted; waiting for observed status."); break;
        case Acknowledgment::StartRequested: receipt = tr("Start requested; waiting for observed status."); break;
        case Acknowledgment::MeasurementArmAccepted: receipt = tr("Measurement arm accepted; waiting for observed status."); break;
        case Acknowledgment::ArmAccepted: receipt = tr("Arm request accepted; waiting for observed status."); break;
        case Acknowledgment::CancelAccepted: receipt = tr("Cancel request accepted; waiting for observed status."); break;
        case Acknowledgment::StopRequested:
            if (status && status->state == aetherpd::State::StoppedReceiveUnconfirmed) {
                receipt = tr("Stop requested; the supervisor confirms DSP and worker retirement. Receive recovery remains unconfirmed.");
            } else {
                receipt = status && status->state == aetherpd::State::Stopped
                    ? tr("Stop requested; the session supervisor confirms cleanup completed.")
                    : tr("Stop requested; shutdown and unkey are not yet confirmed here.");
            }
            break;
        case Acknowledgment::ReceiveRestored: receipt = tr("Service reports receive restoration completed."); break;
        }
    }
    QString message = m_notice;
    if (message.isEmpty() && model && model->lastFailure()) {
        message = *model->lastFailure() == AetherPDClient::Failure::Unauthorized
            ? tr("The radio rejected this credential. Refresh after updating its AetherPD control key.")
            : tr("No current status is available. The request may have failed or its reply may have been lost; controls are not retried automatically.");
    }
    const QPointer<AetherPDDialog> alive(this);
    enable(m_measurementOpen, valid && !installing, tr("A current radio session without an active service update is required."));
    if (!alive) { return; }
    enable(m_refresh, valid && !changingKey && !m_loading && !pending, tr("Wait for the pending request or key change, or reopen this window for the current connection."));
    if (!alive) { return; }
    const bool canSelect = active && !installing && (!pending || pending == Operation::Status) && (!status || !status->available);
    enable(m_iqChoice, canSelect, tr("Stop the running session and finish pending work before choosing feedback. Only this GUI's assigned IQ pans are listed."));
    if (!alive) { return; }
    m_iqChoice->setAccessibleDescription(canSelect
        ? tr("Choose an owned feedback pan. Assign its IQ channel in the pan's DAX panel first. This choice sends no radio commands.")
        : m_iqChoice->toolTip());
    if (!alive) { return; }
    QString binding = tr("No confirmed native IQ binding. Choose a pan, then start AetherPD.");
    if (status && status->feedbackBinding) {
        const aetherpd::FeedbackBinding& observed = *status->feedbackBinding;
        binding = tr("Service reports IQ Ch %1, pan 0x%2: %3.").arg(observed.channel)
            .arg(observed.pan, 8, 16, QLatin1Char('0'))
            .arg(observed.failed ? tr("binding failed") : observed.valid ? tr("binding confirmed") : tr("waiting for readback"));
    }
    setText(m_iqObserved, binding);
    if (!alive) { return; }
    const QString startReason = m_radio ? m_radio->aetherPDStartUnavailableReason(m_session)
        : tr("A current radio session is required before starting AetherPD.");
    enable(m_start, startReason.isEmpty() && iqSelection().has_value() && active && !installing && (!pending || pending == Operation::Status) && (!status || !status->available),
        installing ? tr("Wait for service setup to finish before starting AetherPD.")
            : !startReason.isEmpty() && (!status || !status->available) ? startReason
            : tr("Select an owned pan with IQ Ch 1–4 assigned, authenticate this radio session, and stop any running AetherPD session before starting."));
    if (!alive) { return; }
    const bool arm = status && status->available && status->registered && !status->keyed
        && status->correctionEnabled && status->calibrationControl
        && (!status->feedbackBinding || status->feedbackBinding->valid)
        && status->state != aetherpd::State::BlockedByRadioApd
        && status->calibrationState != aetherpd::CalibrationState::Armed
        && status->calibrationState != aetherpd::CalibrationState::Running && (!pending || pending == Operation::Status);
    enable(m_arm, active && !installing && arm, installing ? tr("Wait for service setup to finish before arming calibration.")
        : tr("Fresh, unkeyed status with calibration and DAX IQ binding available is required. Radio APD must be off."));
    if (!alive) { return; }
    const bool correction = active && !installing && (!pending || pending == Operation::Status) && status && status->available
        && status->registered && !status->keyed && status->correctionControl
        && (!status->feedbackBinding || status->feedbackBinding->valid)
        && status->state != aetherpd::State::BlockedByRadioApd
        && status->calibrationState != aetherpd::CalibrationState::Armed
        && status->calibrationState != aetherpd::CalibrationState::Running;
    const QString correctionReason = status && !status->correctionControl
        ? tr("The installed service does not support correction selection.")
        : tr("Fresh idle status with DAX IQ binding and no armed source or pending update is required. The requested state must differ from the current state.");
    enable(m_enableCorrection, correction && !status->correctionEnabled, correctionReason);
    if (!alive) { return; }
    enable(m_bypassCorrection, correction && status->correctionEnabled, correctionReason);
    if (!alive) { return; }
    enable(m_cancel, active && (!pending || pending == Operation::Status || pending == Operation::ArmCalibration || pending == Operation::ArmMeasurement), unavailable);
    if (!alive) { return; }
    enable(m_stop, active && pending != Operation::Stop, unavailable);
    if (!alive) { return; }
    enable(m_restore, active && !installing && !pending, installing ? tr("Wait for service setup to finish before requesting receive restoration.")
        : tr("Wait for the current request. The service verifies that receive restoration is safe."));
    if (!alive) { return; }
    setText(m_state, !valid ? tr("Connection ended — reopen AetherPD for the current radio")
        : m_loading ? tr("Loading radio credential…") : status ? stateText(status->state) : tr("Status unknown"));
    if (!alive) { return; }
    QString detail;
    if (status && status->available) {
        detail = tr("Dispatch faults: %1 · Send errors: %2 · Rejected input: %3 · Stale IQ: %4\nInput-limited samples: %5")
            .arg(status->faults.dispatchDeadlines).arg(status->faults.sendErrors)
            .arg(status->faults.rejectedInput).arg(status->faults.staleIq).arg(status->inputLimitedSamples);
    } else if (status && status->state == aetherpd::State::Stopped) {
        detail = tr("The owned DSP and session cleanup workers exited cleanly. This reports that session's completion, not the radio's current transmit state.");
    } else if (status && status->state == aetherpd::State::CleanupUnconfirmed) {
        detail = tr("The session supervisor reported an error or cleanup deadline. Shutdown and unkey are not confirmed.");
    } else if (status && status->state == aetherpd::State::StoppedReceiveUnconfirmed) {
        detail = tr("The DSP, unkey and setup workers completed, and the receive helper exited with a recovery error. Check receive settings; they were not confirmed restored. Current RF state remains available on the radio's transmit indicator.");
    }
    setText(m_detail, detail);
    if (!alive) { return; }
    setText(m_receipt, receipt);
    if (!alive) { return; }
    setText(m_message, message);
    if (!alive) { return; }
    renderInstallation();
}

void AetherPDDialog::renderOwnerKey()
{
    const QPointer<AetherPDDialog> alive(this);
    const QPointer<AetherPDOwnerKeyModel> model(current() ? &m_radio->aetherPDOwnerKeyModel() : nullptr);
    const QString unavailable = tr("A current radio connection is required.");
    setText(m_ownerState, model ? model->summary() : unavailable);
    if (!alive) { return; }
    setText(m_ownerReceipt, model ? model->receipt() : QString{});
    if (!alive) { return; }
    enable(m_ownerReplace, model && model->canReplace(), model ? model->unavailableReason(false) : unavailable);
    if (!alive) { return; }
    enable(m_ownerResume, model && model->canResume(), model ? model->unavailableReason(true) : unavailable);
    if (!alive || !m_ownerPrompt) { return; }
    if (!model) { m_ownerPrompt->reject(); return; }
    const QString reason = model->installationId() != m_ownerPromptInstallation
        ? tr("The installed service identity changed. Cancel and review the action again.")
        : model->unavailableReason(m_ownerResumePending);
    enable(m_ownerPrompt->confirmButton(), reason.isEmpty(), reason);
}

void AetherPDDialog::changeOwnerKey(bool resume)
{
    if (!current()) { return; }
    if (m_ownerPrompt) { m_ownerPrompt->raise(); m_ownerPrompt->activateWindow(); return; }
    const AetherPDOwnerKeyModel& model = m_radio->aetherPDOwnerKeyModel();
    if (!(resume ? model.canResume() : model.canReplace())) { render(); return; }
    m_ownerResumePending = resume;
    m_ownerPromptInstallation = model.installationId();
    const QString question = resume
        ? tr("Resume the saved control-key change for radio %1?\n\n"
             "AetherSDR checks whether this exact saved key is already selected by the radio. "
             "It can finish the interrupted change using the retained owner key when needed. "
             "It keeps saved keys until the result is verified. Other computers using the old key will lose local shim access.\n\n"
             "Only the local AetherPD control key changes. This action does not start AetherPD or transmit.")
        : tr("Replace the local control key for radio %1?\n\n"
             "AetherSDR saves and verifies the replacement in this computer's system keychain before asking the radio to select it. "
             "Other computers using the old key will lose local shim access. If the result is uncertain, "
             "use Resume saved key change on this computer.\n\n"
             "Only the local AetherPD control key changes. This action does not start AetherPD or transmit.");
    auto* prompt = new CanonPrompt(resume ? tr("Resume saved key change") : tr("Replace control key"),
        question.arg(m_serial), resume ? tr("Resume key change") : tr("Replace control key"), this);
    prompt->setObjectName(QStringLiteral("pdOwnerKeyConfirm"));
    prompt->setAttribute(Qt::WA_DeleteOnClose);
    m_ownerPrompt = prompt;
    const QString installation = m_ownerPromptInstallation;
    connect(prompt, &QDialog::finished, this, [this, prompt, resume, installation](int result) {
        if (m_ownerPrompt != prompt) { return; }
        m_ownerPrompt.clear();
        if (result != QDialog::Accepted || !current()) { return; }
        const AetherPDOwnerKeyModel& owner = m_radio->aetherPDOwnerKeyModel();
        if (owner.installationId() != installation || !(resume ? owner.canResume() : owner.canReplace())) {
            m_notice = tr("The key change is no longer available. Refresh and review it again.");
            render(); return;
        }
        ++m_loadGeneration; m_loading = false;
        const QPointer<AetherPDDialog> alive(this);
        const bool admitted = m_radio->changeAetherPDOwnerKey(m_session, resume);
        if (!alive) { return; }
        if (!admitted) { m_notice = tr("The key change could not start. Refresh and check the current setup state."); }
        render();
    }, Qt::SingleShotConnection);
    prompt->open();
}

void AetherPDDialog::prepareInstallation()
{
    if (current()) { m_radio->aetherPDInstallationModel().prepareSelectedUpdate(m_session); }
}
void AetherPDDialog::prepareFirstInstallation()
{
    if (current()) { m_radio->aetherPDInstallationModel().prepareSelectedFirstInstallation(m_session); }
}
void AetherPDDialog::checkInstallation()
{
    if (current()) { m_radio->aetherPDInstallationModel().recoverSelectedFirstInstallation(m_session); }
}
void AetherPDDialog::prepareSavedInstallation()
{
    if (current()) { m_radio->aetherPDInstallationModel().prepareSelectedSavedFirstInstallation(m_session); }
}
void AetherPDDialog::cleanupInstallation()
{
    if (current()) { m_radio->aetherPDInstallationModel().cleanupRecoveredInstallation(m_displayedPlan); }
}
void AetherPDDialog::approveInstallation()
{
    if (!current()) { return; }
    // A click approves the exact preview, even if another producer replaces it.
    m_radio->aetherPDInstallationModel().approve(m_displayedPlan);
}
void AetherPDDialog::cancelInstallation()
{
    const QPointer<AetherPDDialog> alive(this);
    if (current()) { m_radio->aetherPDInstallationModel().cancel(); }
    if (alive && m_mode == Mode::Installation) { reject(); }
}
void AetherPDDialog::renderInstallation()
{
    using Model = AetherPDInstallationModel;
    using State = Model::State;
    using Outcome = Model::Coordinator::Outcome;
    using Phase = Model::Coordinator::State;
    const Model* model = current() && !m_radio->aetherPDModel().ownerKeyBusy() ? &m_radio->aetherPDInstallationModel() : nullptr;
    const State state = model ? model->state() : State::Unavailable;
    const auto preview = model ? model->preview() : std::nullopt;
    const QString developmentVersion = model && model->selectedUpdateIsDevelopment() ? model->selectedDevelopmentVersion() : QString{};
    const QString firstVersion = model ? model->selectedFirstVersion() : QString{};
    const bool savedFirst = model && model->savedFirstInstallationAvailable();
    const bool previousRecordUnavailable = model && model->firstInstallationRecordUnavailable();
    QString detail;
    QByteArray displayed;
    if (preview) {
        displayed = preview->plan;
        detail = tr("Radio: %1\nFirmware: %2\n\nChanges on approval:\n"
            "• The installer temporarily receives full administrative (root) control of your radio to update the verified AetherPD payload and fixed services.\n"
            "• Verify and replace the AetherPD payload and service.\n"
            "• Install fixed boot and local-session helpers for reboot and IQ setup.\n"
            "• Use a local network entry to deliver IQ feedback to AetherPD. AetherPD removes entries it owns during normal session cleanup.\n"
            "• Clear obsolete failed AetherPD session records only after verifying they are empty.\n"
            "• Restart only the local AetherPD control service.\n"
            "• Retire temporary delivery and upgrade workers. Fixed boot/session helpers remain installed.\n"
            "• A future radio firmware (SmartSDR) update may stop AetherPD from working or require it to be reinstalled.\n"
            "The update does not transmit or arm calibration.\n\n"
            "Temporary executables: pd-accept, pd-carrier, pd-send, pd-deliver, signed upgrade worker, pd-update.\n"
            "Permanent helper: pd-boot.\n"
            "Fixed units: aetherpd-boot.service, aetherpd-start.socket, aetherpd-start@.service, aetherpd-shim.service.\n\n"
            "Previous release (BLAKE2b-256): %3\nNew release (BLAKE2b-256): %4\n"
            "Publisher key (Ed25519): %5\nAttempt (BLAKE2b-256): %6\n"
            "Temporary carrier: %7\nCarrier archive (SHA-256): %8")
            .arg(preview->serial, preview->firmware, preview->previousDigest, preview->candidateDigest,
                 preview->candidateKey, preview->planDigest, preview->carrierName, preview->archiveSha256);
        if (preview->firstInstallation) {
            detail = tr("Radio: %1\nFirmware: %2\n\nFirst installation — changes on approval:\n"
                "• Save a new radio credential in the system keychain before uploading.\n"
                "• The installer temporarily receives full administrative (root) control of your radio to install the verified AetherPD payload and fixed services.\n"
                "• Create a new local identity; no predecessor credential or Tailnet enrollment is used.\n"
                "• Install fixed boot and local-session helpers for reboot, local IQ capture and scheduling.\n"
                "• Use a local network entry to deliver IQ feedback to AetherPD. AetherPD removes entries it owns during normal session cleanup.\n"
                "• Clear obsolete failed AetherPD session records only after verifying they are empty.\n"
                "• Run the shim and AetherPD without host-root authority.\n"
                "• Remove temporary installation components. Fixed boot/session helpers remain installed.\n"
                "• A future radio firmware (SmartSDR) update may stop AetherPD from working or require it to be reinstalled.\n"
                "Installation does not transmit or arm calibration.\n\n"
                "Temporary executables: pd-first-request, pd-accept, pd-carrier, pd-send, pd-deliver, signed installation worker, pd-update.\n"
                "Permanent helper: pd-boot.\n"
                "Fixed units: aetherpd-boot.service, aetherpd-start.socket, aetherpd-start@.service, aetherpd-shim.service.\n\n"
                "New release (BLAKE2b-256): %3\nPublisher key (Ed25519): %4\nAttempt (BLAKE2b-256): %5\n"
                "Temporary native package: %6\nTemporary carrier: %7\nCarrier archive (SHA-256): %8")
                .arg(preview->serial, preview->firmware, preview->candidateDigest, preview->candidateKey,
                     preview->planDigest, preview->nativeName, preview->carrierName, preview->archiveSha256);
            detail += tr("\nNew local identity hostname: %1").arg(preview->hostname);
        }
    } else {
        detail = tr("No verified installation plan is prepared. Use an available preparation action to review its plan. "
            "AetherPD is installed independently of Remote Access.");
    }
    if (m_mode == Mode::Installation && !preview && firstVersion.isEmpty() && state == State::Idle) {
        detail = tr("This build does not contain a verified AetherPD installation package for this radio model and firmware. "
                    "Installation cannot proceed until a matching package is supplied with AetherSDR.");
    }
    if (!developmentVersion.isEmpty()) {
        const QString selection = tr("Development package %1 — not qualified for production.\n").arg(developmentVersion);
        detail = preview ? tr("Development build — not qualified for production.\n") + detail
            : selection + tr("Choose Prepare update to verify the package and review its plan. Preparation does not change the radio.");
    }
    if (model && !model->selectedUpdateIsDevelopment()) {
        if (!model->selectedUpdateVersion().isEmpty()) {
            detail = tr("Update package %1 from this application's release catalogue.\n").arg(model->selectedUpdateVersion()) + detail;
        } else if (!preview && model->updateAvailable()) {
            detail += tr("\nPrepare update reads the installed release with your saved owner credential, then downloads a matching trusted package. No installation starts before plan approval.");
        }
    }
    if (!firstVersion.isEmpty() && (!preview || preview->firstInstallation)) {
        detail = (model->selectedFirstIsDevelopment()
            ? tr("First-install development package %1 — not qualified for production.\n")
            : tr("First-install package %1 from this application's release catalogue.\n")).arg(firstVersion) + detail;
        if (!preview) {
            detail += tr("\nPrepare first installation is for a radio without a managed AetherPD installation. "
                "Review and approve its plan before any upload. Check saved installation only reads the previous attempt's outcome.");
        }
    }
    if (!preview && state == State::Idle && previousRecordUnavailable) {
        detail = tr("This computer has a saved AetherPD installation record that this build cannot verify. "
            "A new installation is blocked to preserve its credentials and recovery information.\n\n"
            "Use the original trusted build to check the previous installation, or have the previous AetherPD "
            "setup archived before starting a new installation. No installation has started.");
    }
    if (model && model->recovering() && preview) {
        detail = (model->cleaningRecoveredInstallation()
            ? tr("Removing this saved attempt's temporary packages after rechecking its exact committed plan. No upload, reinstall or RF.\n\n")
            : tr("Checking a saved first installation. This check only reads the radio's status; it does not upload, install or transmit.\n\n"))
            + tr(
            "Radio: %1\nFirmware: %2\nNew release (BLAKE2b-256): %3\nPublisher key (Ed25519): %4\nAttempt (BLAKE2b-256): %5")
            .arg(preview->serial, preview->firmware, preview->candidateDigest, preview->candidateKey, preview->planDigest);
        detail += tr("\n\nRemove temporary installer packages rechecks this exact commit, then removes only %1 and %2. "
            "It preserves the installed service, identity and fixed helpers.").arg(preview->nativeName, preview->carrierName);
    }
    if (model && model->preparingSavedInstallation() && preview) {
        detail = tr("Saved attempt — review before approving another delivery of this exact plan. "
            "The saved keychain credential, identity and package names are reused. "
            "The previous attempt may already be running; an unconfirmed status is not proof of absence. "
            "An existing carrier prevents delivery. A verified installer with retry support can retry a failed transaction only under this exact plan.\n\n"
            "On approval: re-upload the verified native requester and carrier for this plan. The signed worker temporarily receives full administrative (root) control of your radio. "
            "It completes or reconciles this matching transaction, then retires. Fixed pd-boot and boot/session service units "
            "remain for reboot and IQ setup; the shim and AetherPD run without host-root authority. "
            "No different identity or transmission is requested. A conflicting carrier is not removed to force a retry.\n\n"
            "• Use a local network entry to deliver IQ feedback to AetherPD. AetherPD removes entries it owns during normal session cleanup.\n"
            "• A future radio firmware (SmartSDR) update may stop AetherPD from working or require it to be reinstalled.\n\n")
            + tr("Radio: %1\nFirmware: %2\nLocal hostname: %3\nRelease (BLAKE2b-256): %4\nPublisher key (Ed25519): %5\n"
                 "Attempt (BLAKE2b-256): %6\nTemporary native package: %7\nTemporary carrier: %8\nCarrier archive (SHA-256): %9")
                .arg(preview->serial, preview->firmware, preview->hostname, preview->candidateDigest,
                     preview->candidateKey, preview->planDigest, preview->nativeName, preview->carrierName, preview->archiveSha256);
    }
    if (preview && !model->recovering()) {
        if (preview->controlRecovery == AetherPDControlRecovery::BoundedRestart) {
            detail += tr("\n\nControl service recovery: restart after a failure with a 5-second delay; "
                "at most 3 starts in 60 seconds, including the initial start. Reaching the limit leaves the service stopped; "
                "it does not reboot the radio. To recover after reaching the limit, stop any transmission and power-cycle the radio. "
                "A new correction session still requires Start AetherPD. "
                "Recovery does not transmit or arm calibration.");
        } else if (preview->controlRecovery == AetherPDControlRecovery::ExplicitStart) {
            detail += tr("\n\nControl service recovery: this package does not automatically restart the control service after failure. "
                "A new correction session requires Start AetherPD. Installation does not transmit or arm calibration.");
        }
    }
    QString status;
    switch (state) {
    case State::Idle:
        status = m_mode == Mode::Installation
            ? firstVersion.isEmpty() ? tr("Installation package unavailable")
                : previousRecordUnavailable ? tr("Previous installation needs review")
                : savedFirst ? tr("Check saved installation to continue") : tr("Ready to prepare installation")
            : tr("No update prepared");
        break;
    case State::Downloading:
        status = tr("Downloading verified package: %1 / %2 bytes").arg(model->downloadReceived()).arg(model->downloadTotal()); break;
    case State::Preparing: status = tr("Preparing the installation plan…"); break;
    case State::AwaitingApproval:
        status = m_radio->isRadioTransmitting() ? tr("Review the plan; approval is unavailable while transmitting.")
            : m_mode == Mode::Installation ? tr("Review the plan, then choose Approve. Nothing is installed before approval.")
            : model->preparingSavedInstallation() ? tr("Review the saved plan, then choose Approve saved attempt. No upload starts before approval.")
            : preview && preview->firstInstallation ? tr("Review the plan, then choose Approve. Nothing is installed before approval.")
            : tr("Review the plan, then choose Approve update. Nothing is installed before approval.");
        if (model->failure() == Model::Failure::SetupBusy) {
            status += tr(" Another AetherPD setup operation is busy, or its local lock is unavailable. Let it finish, then retry approval.");
        }
        break;
    case State::LoadingCredential: status = tr("Loading the saved radio credential…"); break;
    case State::LoadingInventoryCredential: status = tr("Loading the saved owner credential for a read-only release check…"); break;
    case State::ReadingInstallation: status = tr("Checking the installed release before continuing…"); break;
    case State::SavingCredential: status = tr("Saving the new credential in the system keychain before installation…"); break;
    case State::PromotingCredential: status = tr("Radio confirmed installation; saving its active credential…"); break;
    case State::LoadingRecoveryCredential: status = tr("Loading the saved installation credential…"); break;
    case State::CheckingInstallation: status = tr("Checking the radio for the saved installation…"); break;
    case State::Running:
        switch (model->phase()) {
        case Phase::Idle: case Phase::Requesting: status = tr("Requesting the temporary installer…"); break;
        case Phase::UploadingNative: status = tr("Uploading the temporary first-install requester…"); break;
        case Phase::WaitingForNative: status = tr("Waiting for the native upload to settle…"); break;
        case Phase::UploadingCarrier: status = tr("Uploading the temporary installer…"); break;
        case Phase::WaitingForCarrier: status = tr("Waiting for the radio to publish the installer…"); break;
        case Phase::UploadingInputs: status = tr("Transferring authenticated package files…"); break;
        case Phase::WaitingForCommit: status = tr("Waiting for the radio to confirm the update…"); break;
        case Phase::Cleaning: status = tr("Removing temporary installer components…"); break;
        case Phase::Finished: status = tr("Finishing update observation…"); break;
        }
        break;
    case State::Canceling: status = tr("Cancellation requested; waiting for installer cleanup. This does not guarantee rollback."); break;
    case State::Finished:
        switch (model->outcome().value_or(Outcome::Unconfirmed)) {
        case Outcome::Committed: status = tr("Radio confirmed the update."); break;
        case Outcome::RolledBack: status = tr("Radio confirmed rollback to the previous payload."); break;
        case Outcome::Canceled: status = model->cleaningRecoveredInstallation() ? tr("Temporary-package cleanup canceled; removal already requested may still finish.") : model->recovering() ? tr("Installation observation canceled. The check requested no radio changes.") : model->phase() == Phase::Idle
            ? tr("Update canceled before installation started. No radio changes were requested.")
            : tr("Update canceled locally; an already-started update may still finish."); break;
        case Outcome::Unconfirmed: status = tr("Update outcome unconfirmed. Do not assume it succeeded or rolled back."); break;
        }
        if (model->phase() != Phase::Idle || model->recovering()) {
            status += model->cleanupConfirmed() ? tr(" Temporary installer cleanup confirmed.") : tr(" Temporary installer cleanup is unconfirmed.");
        }
        if (model->failure() == Model::Failure::CredentialSaveFailed) {
            status += tr(" The active credential could not be saved. The attempt credential remains in the keychain; credential recovery is required.");
        }
        if (model->failure() == Model::Failure::JournalFailed) {
            status += tr(" The local recovery record could not be updated; it remains unresolved.");
        }
        break;
    case State::Unavailable:
        if (!model) { status = tr("Connection ended — reopen AetherPD for the current radio."); break; }
        switch (model->failure()) {
        case Model::Failure::SetupBusy: status = tr("Another AetherPD setup operation is busy, or its local lock is unavailable. Let it finish, then choose Check saved installation again."); break;
        case Model::Failure::SessionChanged: status = tr("Radio connection changed; prepare a new update for the current connection."); break;
        case Model::Failure::NoCredential: status = preview && preview->firstInstallation
            ? tr("The saved first-install credential is unavailable. Recovery cannot continue.")
            : tr("No saved AetherPD control credential for this radio. Update credentials before preparing another attempt."); break;
        case Model::Failure::CredentialTimeout: status = tr("Credential operation timed out; no installation was started."); break;
        case Model::Failure::CredentialSaveFailed: status = tr("The new credential could not be saved persistently; no installation was started. Check the system keychain."); break;
        case Model::Failure::JournalFailed: status = tr("The recovery record could not be saved, or an earlier installation is unresolved. No installation was started."); break;
        case Model::Failure::DownloadFailed: status = tr("Package download or verification failed; no installation was started."); break;
        case Model::Failure::PackageRejected: status = tr("Package preparation failed; no installation was started."); break;
        case Model::Failure::InstallationReadFailed: status = tr("The installed release could not be verified. No installation was started."); break;
        case Model::Failure::NoMatchingRelease: status = tr("No trusted update matches the installed release and publisher. No installation was started."); break;
        default: status = tr("Update could not start. Check the connection, transmit state and upload availability."); break;
        }
        break;
    }
    const bool approve = model && state == State::AwaitingApproval && preview && !m_radio->isRadioTransmitting();
    const bool cancel = model && (state == State::Downloading || state == State::Preparing || state == State::AwaitingApproval
        || state == State::LoadingCredential || state == State::SavingCredential || state == State::Running
        || state == State::LoadingRecoveryCredential || state == State::CheckingInstallation
        || state == State::LoadingInventoryCredential || state == State::ReadingInstallation);
    if (m_mode == Mode::Installation) {
        m_installPrepare->hide();
        m_installFirst->hide();
        m_installCheck->setVisible(savedFirst);
        m_installSaved->setVisible(model && model->savedFirstPreparationAvailable());
        m_installCleanup->setVisible(model && model->recoveredCleanupAvailable());
    }
    const QPointer<AetherPDDialog> alive(this);
    enable(m_installPrepare, model && model->updateAvailable(),
        tr("A trusted update for this radio model and firmware, and no pending installation are required."));
    if (!alive) { return; }
    enable(m_installFirst, model && model->firstInstallationAvailable(),
        previousRecordUnavailable
            ? tr("The previous installation record must be checked or archived before preparing a new installation.")
            : tr("A trusted first-install package for this radio model and firmware, and no unresolved installation record are required. Check a saved installation first."));
    if (!alive) { return; }
    enable(m_installCheck, model && savedFirst && !model->active() && state != State::AwaitingApproval,
        tr("A saved installation for this radio and a matching trusted publisher are required."));
    if (!alive) { return; }
    enable(m_installSaved, model && model->savedFirstPreparationAvailable(),
        tr("A pending saved attempt, its trusted package, and an idle transmitter are required. Check saved installation first."));
    if (!alive) { return; }
    enable(m_installCleanup, model && model->recoveredCleanupAvailable(),
        tr("Check the saved installation first. Exact commitment, unfinished cleanup and an idle transmitter are required."));
    if (!alive) { return; }
    enable(m_installApprove, approve, tr("A verified plan for this connection and an idle transmitter are required."));
    if (!alive) { return; }
    m_installApprove->setText(m_mode == Mode::Installation ? tr("Approve")
        : model && model->preparingSavedInstallation() ? tr("Approve saved attempt")
        : preview && preview->firstInstallation ? tr("Approve") : tr("Approve update"));
    m_installApprove->setAccessibleName(model && model->preparingSavedInstallation() ? tr("Approve saved AetherPD installation attempt") : preview && preview->firstInstallation ? tr("Approve AetherPD installation")
        : m_mode == Mode::Installation ? tr("Approve AetherPD installation") : tr("Approve AetherPD update"));
    enable(m_installCancel, m_mode == Mode::Installation || cancel, tr("No pending update can be canceled in this connection."));
    if (!alive) { return; }
    setText(m_installState, status);
    if (!alive) { return; }
    if (m_installPlan->toPlainText() != detail) { m_installPlan->setPlainText(detail); }
    if (!alive) { return; }
    m_displayedPlan = displayed;
    // QLabel wrapping needs more height than the layout's width-free minimum.
}

void AetherPDDialog::done(int result)
{
    const QPointer<AetherPDDialog> alive(this);
    m_closed = true;
    if (m_ownerPrompt) { m_ownerPrompt->reject(); }
    if (!alive) { return; }
    if (m_measurement) { m_measurement->reject(); }
    if (!alive) { return; }
    ++m_loadGeneration;
    CanonWindow::done(result);
}

} // namespace AetherSDR

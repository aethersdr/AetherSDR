#include "DspAdvancedControls.h"

#include "GlassControls.h"
#include "ControlAvailabilityRegistry.h"
#include "GuardedSlider.h"
#include "core/ThemeManager.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"

#include <QComboBox>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStringList>
#include <QStyle>
#include <QTabBar>
#include <QTimer>
#include <QVariant>
#include <QVBoxLayout>
#include <array>
#include <utility>

namespace AetherSDR {
namespace {
using Algorithm = DspParameterResetTarget;
struct Tab {
    Algorithm target;
    const char* name;
};
constexpr std::array<Tab, 6> kTabs{{
    {Algorithm::Nr, "NR"}, {Algorithm::Nrl, "NRL"}, {Algorithm::Nrf, "NRF"},
    {Algorithm::Anf, "ANF"}, {Algorithm::Anfl, "ANFL"}, {Algorithm::Anft, "ANFT"}
}};

QString displayValue(const DspParameterSpec& spec, int value)
{
    if (spec.choices.isEmpty()) {
        return QString::number(value);
    }
    QString name = spec.choices.at(value);
    name[0] = name.at(0).toUpper();
    return name;
}

void describe(QWidget* widget, const QString& text)
{
    widget->setToolTip(text);
    widget->setAccessibleDescription(text);
}

void markUnsent(QWidget* widget, bool unsent)
{
    if (widget->property("unsent").toBool() == unsent) {
        return;
    }
    widget->setProperty("unsent", unsent);
    widget->setProperty(glasscontrol::kCueInkProperty, unsent ? QStringLiteral("color.canon.aqua") : QString());
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
    widget->update();
}
} // namespace

DspAdvancedControls::DspAdvancedControls(QWidget* parent)
    : CanonWindow(tr("Advanced DSP"), parent)
{
    setObjectName(QStringLiteral("advancedDspControls"));
    setReturnClicksDefault(false);
    auto* layout = new QVBoxLayout(bodyWidget());
    layout->setContentsMargins(14, 12, 14, 14);
    layout->setSpacing(7);
    this->layout()->setSizeConstraint(QLayout::SetFixedSize);
    auto* heading = new QHBoxLayout;
    auto* title = new QLabel(tr("Advanced DSP"));
    title->setObjectName(QStringLiteral("advancedDspTitle"));
    heading->addWidget(title);
    heading->addStretch();
    m_sliceLabel = new QLabel;
    m_sliceLabel->setObjectName(QStringLiteral("advancedDspSlice"));
    m_sliceLabel->setTextFormat(Qt::PlainText);
    heading->addWidget(m_sliceLabel);
    heading->addSpacing(32);
    layout->addLayout(heading);
    auto* rule = new QFrame;
    rule->setObjectName(QStringLiteral("headerRule"));
    rule->setFixedHeight(1);
    layout->addWidget(rule);

    m_tabs = new QTabBar;
    m_tabs->setObjectName(QStringLiteral("advancedDspAlgorithm"));
    m_tabs->setAccessibleName(tr("Advanced DSP algorithm"));
    m_tabs->setAccessibleDescription(tr("Choose a filter to inspect its settings. Switching tabs sends no command."));
    m_tabs->setDrawBase(false);
    m_tabs->setExpanding(true);
    m_tabs->setUsesScrollButtons(false);
    for (const Tab& tab : kTabs) {
        const int index = m_tabs->addTab(QString::fromLatin1(tab.name));
        m_tabs->setTabData(index, static_cast<int>(tab.target));
    }
    layout->addWidget(m_tabs);
    auto* controls = new QFrame;
    controls->setObjectName(QStringLiteral("ControlsFrame"));
    auto* grid = new QGridLayout(controls);
    grid->setContentsMargins(11, 9, 11, 10);
    grid->setVerticalSpacing(5);
    grid->setHorizontalSpacing(9);
    grid->setColumnMinimumWidth(0, 98);
    grid->setColumnMinimumWidth(1, 66);
    grid->setColumnMinimumWidth(2, 94);
    grid->setColumnMinimumWidth(3, 72);
    grid->setColumnStretch(2, 1);
    int column = 0;
    for (const QString& label : {tr("Parameter"), tr("On radio"), tr("Edit")}) {
        auto* header = new QLabel(label.toUpper());
        header->setObjectName(QStringLiteral("columnHeading"));
        grid->addWidget(header, 0, column++);
    }
    m_rows.reserve(dspParameterSpecs().size());
    for (const DspParameterSpec& spec : dspParameterSpecs()) {
        addRow(grid, spec);
    }
    layout->addWidget(controls);

    m_reason = new QLabel;
    m_reason->setObjectName(QStringLiteral("advancedDspReason"));
    m_reason->setWordWrap(true);
    layout->addWidget(m_reason);
    auto* status = new QFrame;
    status->setObjectName(QStringLiteral("StatusFrame"));
    auto* footer = new QHBoxLayout(status);
    footer->setContentsMargins(11, 5, 6, 5);
    m_notice = new QLabel;
    m_notice->setObjectName(QStringLiteral("advancedDspNotice"));
    footer->addWidget(m_notice, 1);
    m_discard = new QPushButton(tr("Discard"));
    m_discard->setObjectName(QStringLiteral("advancedDspDiscard"));
    m_discard->setAccessibleName(tr("Discard unsent edits on this tab"));
    m_discard->setAutoDefault(false);
    footer->addWidget(m_discard);
    m_reset = new QPushButton;
    m_reset->setObjectName(QStringLiteral("advancedDspReset"));
    m_reset->setAutoDefault(false);
    footer->addWidget(m_reset);
    layout->addWidget(status);
    ThemeManager::instance().applyStyleSheet(bodyWidget(), QStringLiteral(
        "QFrame#headerRule { background: {{color.canon.line}}; border: none; }"
        "QTabBar, QFrame#ControlsFrame, QFrame#StatusFrame { background: {{color.canon.raised}};"
        "border: 1px solid {{color.canon.line}}; border-radius: 7px; }"
        "QLabel { color: {{color.canon.inkSoft}}; font: 12px 'Inter'; background: transparent; }"
        "QLabel#advancedDspTitle { color: {{color.canon.ink}}; font: bold 17px 'Inter'; min-height: 22px; }"
        "QLabel#advancedDspSlice { font-size: 11px; }"
        "QLabel#advancedDspNotice { color: {{color.canon.muted}}; font-size: 11px; }"
        "QLabel#advancedDspNotice[unsent=true] { color: {{color.canon.aqua}}; font-weight: bold; }"
        "QLabel#columnHeading { color: {{color.canon.muted}}; font: bold 11px 'Inter'; }"
        "QLabel[confirmed=true] { color: {{color.canon.ink}}; font-weight: bold; }"
        "QLabel[warning=true] { color: {{color.accent.warning}}; font-size: 11px; }"
        "QTabBar::tab { color: {{color.canon.inkSoft}}; background: transparent; border: 1px solid transparent;"
        "border-radius: 5px; margin: 1px 0; min-height: 27px; padding: 0 5px; font: 13px 'Inter'; }"
        "QTabBar::tab:selected:enabled { color: {{color.canon.aqua}}; background: {{color.canon.nested}};"
        "border-color: {{color.canon.cyan}}; font-weight: bold; }"
        "QTabBar::tab:disabled { color: {{color.canon.muted}}; }"
        "QPushButton, QComboBox, QSpinBox { background: {{color.canon.control}};"
        "color: {{color.canon.inkSoft}}; border: 1px solid {{color.canon.lineHi}};"
        "border-radius: 5px; padding: 0 5px; min-height: 22px; font: 12px 'Inter'; }"
        "QPushButton:enabled:hover, QComboBox:enabled:hover, QSpinBox:enabled:hover, QTabBar::tab:enabled:hover {"
        "color: {{color.canon.aqua}}; }"
        "QPushButton:disabled, QComboBox:disabled, QSpinBox:disabled {"
        "color: {{color.canon.muted}}; background: {{color.canon.nested}}; border-color: {{color.canon.line}}; }"
        "QFrame#ControlsFrame QPushButton:enabled { color: {{color.canon.cyan}};"
        "border-color: {{color.canon.cyan}}; font-weight: bold; }"
        "QSpinBox[unsent=true], QComboBox[unsent=true] { color: {{color.canon.aqua}}; font-weight: bold; }"
        "QTabBar:focus, QPushButton:focus, QComboBox:focus, QSpinBox:focus { border-color: {{color.canon.cyan}}; }"
        "QFrame#ControlsFrame QPushButton:focus:enabled {"
        "background: {{color.canon.keyLit|color.canon.cyan}}; color: {{color.canon.onAccent}}; }"));
    connect(m_tabs, &QTabBar::currentChanged, this, [this] {
        m_resetIntent.reset();
        for (Row& row : m_rows) {
            row.pressed.reset();
        }
        refresh();
    });
    connect(m_discard, &QPushButton::clicked, this, [this] {
        m_resetErrors.remove(selectedAlgorithm());
        for (Row& row : m_rows) {
            if (row.spec->algorithm == selectedAlgorithm() && !row.pending) {
                row.clear();
            }
        }
        refresh();
    });
    connect(m_reset, &QPushButton::pressed, this, [this] {
        if (m_radio && m_slice) {
            m_resetIntent = ResetIntent{selectedAlgorithm(), m_radio->receiveControlSession(),
                                        m_slice->receiveSessionGeneration()};
        }
    });
    connect(m_reset, &QPushButton::clicked, this, &DspAdvancedControls::resetSelected);
    setContext(nullptr, nullptr);
}

void DspAdvancedControls::addRow(QGridLayout* grid, const DspParameterSpec& spec)
{
    const std::size_t index = m_rows.size();
    const QString id = QString::fromLatin1(spec.id);
    Row& row = m_rows.emplace_back();
    row.spec = &spec;
    row.name = new QLabel(tr(spec.label));
    row.confirmed = new QLabel;
    row.confirmed->setObjectName(id + QStringLiteral("Confirmed"));
    row.confirmed->setProperty("confirmed", true);

    if (spec.powerOfTwo || !spec.choices.isEmpty()) {
        row.choices = new GuardedComboBox;
        if (spec.powerOfTwo) {
            for (int value = spec.minimum; value <= spec.maximum; value *= 2) {
                row.choices->addItem(QString::number(value), value);
            }
            row.help = tr("Powers of two from %1 to %2.").arg(spec.minimum).arg(spec.maximum);
        } else {
            QStringList choices;
            for (int value = 0; value < spec.choices.size(); ++value) {
                choices.append(displayValue(spec, value));
                row.choices->addItem(choices.last(), value);
            }
            row.help = tr("Choose %1.").arg(choices.join(QStringLiteral(", ")));
        }
        connect(row.choices, &QComboBox::currentIndexChanged, this, [this, index](int choice) {
            Row& selected = m_rows[index];
            const QVariant data = selected.choices->itemData(choice);
            if (data.metaType().id() == QMetaType::Int) {
                edited(index, data.toInt());
            } else if (!selected.pending) {
                selected.clear();
                refresh();
            }
        });
        row.editor = row.choices;
    } else {
        row.spin = new QSpinBox;
        row.spin->setRange(spec.minimum, spec.maximum);
        row.help = tr("Range %1 to %2.").arg(spec.minimum).arg(spec.maximum);
        connect(row.spin, &QSpinBox::valueChanged, this, [this, index](int value) { edited(index, value); });
        // Intermediate text leaves QSpinBox::value() at the last valid number.
        // Retire that draft before clicking Apply can normalize the text on blur.
        auto* input = row.spin->findChild<QLineEdit*>();
        connect(input, &QLineEdit::textEdited, this, [this, index](const QString& text) {
            Row& selected = m_rows[index];
            if (!selected.spin->hasAcceptableInput()) {
                selected.clear();
                selected.incomplete = true;
                refresh();
            } else if (selected.incomplete) {
                // Retyping the same number need not emit valueChanged.
                edited(index, selected.spin->locale().toInt(text));
            }
        });
        connect(row.spin, &QSpinBox::editingFinished, this, [this, index] {
            if (std::exchange(m_rows[index].incomplete, false)) {
                refresh();
            }
        });
        row.editor = row.spin;
    }
    QString algorithm;
    for (const Tab& tab : kTabs) {
        if (tab.target == spec.algorithm) {
            algorithm = QString::fromLatin1(tab.name);
            break;
        }
    }
    const QString field = tr("%1 %2").arg(algorithm, row.name->text());
    row.editor->setObjectName(id + QStringLiteral("Editor"));
    row.editor->setAccessibleName(field);
    row.name->setBuddy(row.editor);
    row.apply = new QPushButton(tr("Apply"));
    row.apply->setAutoDefault(false);
    row.apply->setObjectName(id + QStringLiteral("Apply"));
    row.apply->setAccessibleName(tr("Apply %1").arg(field));
    connect(row.apply, &QPushButton::pressed, this, [this, index] {
        Row& selected = m_rows[index];
        selected.pressed = selected.edit && current(selected, *selected.edit) ? selected.edit : std::nullopt;
    });
    connect(row.apply, &QPushButton::clicked, this, [this, index] { apply(index); });

    row.error = new QLabel;
    row.error->setObjectName(id + QStringLiteral("Error"));
    row.error->setProperty("warning", true);
    row.error->setWordWrap(true);
    row.timeout = new QTimer(this);
    row.timeout->setObjectName(id + QStringLiteral("Timeout"));
    row.timeout->setInterval(30000);
    row.timeout->setSingleShot(true);
    connect(row.timeout, &QTimer::timeout, this, [this, index] {
        Row& selected = m_rows[index];
        if (selected.pending) {
            selected.pending = 0;
            selected.error->setText(tr("Timed out waiting for radio confirmation."));
            refresh();
        }
    });
    const int line = grid->rowCount();
    grid->addWidget(row.name, line, 0);
    grid->addWidget(row.confirmed, line, 1);
    grid->addWidget(row.editor, line, 2);
    grid->addWidget(row.apply, line, 3);
    grid->addWidget(row.error, line + 1, 0, 1, 4);
}

void DspAdvancedControls::Row::clear()
{
    edit.reset();
    pressed.reset();
    timeout->stop();
    pending = 0;
    accepted = false;
    incomplete = false;
    error->clear();
}

void DspAdvancedControls::setContext(RadioModel* radio, SliceModel* slice)
{
    for (const QMetaObject::Connection& connection : m_connections) {
        disconnect(connection);
    }
    m_connections.clear();
    delete std::exchange(m_availability, nullptr);
    m_radio = radio;
    m_slice = slice;
    m_resetIntent.reset();
    m_resets.clear();
    m_resetErrors.clear();
    for (Row& row : m_rows) {
        row.clear();
    }
    const quint64 binding = ++m_binding;
    const auto update = [this, binding] {
        if (binding == m_binding) {
            refresh();
        }
    };
    if (radio) {
        m_connections.push_back(connect(radio, &RadioModel::connectionStateChanged, this, update));
        m_connections.push_back(connect(radio, &RadioModel::capabilitiesChanged, this, update));
        m_connections.push_back(connect(radio, &RadioModel::infoChanged, this, update));
        m_connections.push_back(connect(radio, &RadioModel::licenseFeaturesChanged, this, update));
        m_connections.push_back(connect(radio, &RadioModel::slotOccupancyChanged, this, update));
        m_connections.push_back(connect(radio, &QObject::destroyed, this, [this, binding] {
            if (binding == m_binding) {
                setContext(nullptr, nullptr);
            }
        }));
        m_availability = new ControlAvailabilityRegistry(*radio, this);
        for (Row& row : m_rows) {
            m_availability->registerWidget(row.editor, tr("Advanced DSP editing is unavailable"),
                [this, &row](bool, const RadioCapabilities&) {
                    return row.reason.isEmpty() && !row.pending && !m_resets.contains(row.spec->algorithm);
                },
                [] { return true; }, false);
            m_availability->registerWidget(row.apply, tr("Edit a confirmed parameter before pressing Apply"),
                [this, &row](bool, const RadioCapabilities&) {
                    return row.reason.isEmpty() && row.edit && !row.pending && !m_resets.contains(row.spec->algorithm);
                }, [] { return true; }, false);
        }
    }
    if (slice) {
        m_connections.push_back(connect(slice, &SliceModel::dspParametersChanged, this, update));
        m_connections.push_back(connect(slice, &SliceModel::modeChanged, this, update));
        m_connections.push_back(connect(slice, &SliceModel::receiveObservationChanged, this, update));
        m_connections.push_back(connect(slice, &SliceModel::externalReceiveReplacementChanged, this, update));
        m_connections.push_back(connect(slice, &SliceModel::frequencyChanged, this, &DspAdvancedControls::updateHeading));
        m_connections.push_back(connect(slice, &SliceModel::letterChanged, this, &DspAdvancedControls::updateHeading));
        m_connections.push_back(connect(slice, &QObject::destroyed, this, update));
    }
    refresh();
}

void DspAdvancedControls::updateHeading()
{
    QString context = tr("No slice selected");
    if (m_slice) {
        QString frequency = QString::number(m_slice->frequency(), 'f', 6);
        frequency.insert(frequency.size() - 3, u'.');
        context = tr("Slice %1   ·   %2 MHz   %3").arg(m_slice->letter(), frequency, m_slice->mode());
    }
    m_sliceLabel->setText(context);
    setWindowTitle(tr("Advanced DSP — %1").arg(context));
}

Algorithm DspAdvancedControls::selectedAlgorithm() const
{
    return kTabs.at(static_cast<std::size_t>(qMax(0, m_tabs->currentIndex()))).target;
}

bool DspAdvancedControls::current(const Row& row, const Edit& edit) const
{
    return m_radio && m_slice && edit.session == m_radio->receiveControlSession()
        && edit.sliceGeneration == m_slice->receiveSessionGeneration()
        && edit.observation == m_slice->dspParameterRevision(row.spec->parameter);
}

void DspAdvancedControls::edited(std::size_t index, int value)
{
    Row& row = m_rows[index];
    if (!m_radio || !m_slice || row.pending || m_resets.contains(row.spec->algorithm)) {
        return;
    }
    m_resetErrors.remove(row.spec->algorithm);
    const DspParameter parameter = row.spec->parameter;
    const std::optional<int> observed = m_slice->dspParameter(parameter);
    row.clear();
    if (observed && value != *observed && validDspParameterValue(parameter, value)
        && row.spec->algorithm == selectedAlgorithm() && row.reason.isEmpty()) {
        row.edit = Edit{m_radio->receiveControlSession(), m_slice->receiveSessionGeneration(),
                        m_slice->dspParameterRevision(parameter), *observed, value};
    }
    refresh();
}

void DspAdvancedControls::apply(std::size_t index)
{
    Row& row = m_rows[index];
    const std::optional<Edit> intent = std::exchange(row.pressed, std::nullopt);
    if (!intent || !row.edit || row.pending || !current(row, *intent)
        || m_resets.contains(row.spec->algorithm) || (row.spin && !row.spin->hasAcceptableInput())
        || intent->value != row.edit->value || row.spec->algorithm != selectedAlgorithm()) {
        return;
    }
    const QPointer<DspAdvancedControls> alive(this);
    const quint64 id = ++m_nextRequest;
    m_resetErrors.remove(row.spec->algorithm);
    row.pending = id;
    row.accepted = false;
    row.error->clear();
    const bool sent = m_radio->requestDspParameter(m_slice, intent->session, {row.spec->parameter, intent->value},
        [alive, index, id](const RadioControlReply& result) {
            if (alive) {
                alive->reply(index, id, result);
            }
        });
    if (!alive || row.pending != id) {
        return;
    }
    if (sent) {
        row.timeout->start();
    } else {
        row.pending = 0;
        row.error->setText(tr("Could not send this edit. Check the current radio and slice."));
    }
    refresh();
}

void DspAdvancedControls::reply(std::size_t index, quint64 id, const RadioControlReply& result)
{
    Row& row = m_rows[index];
    if (row.pending != id) {
        return;
    }
    if (result.kind == RadioControlReply::Kind::Accepted) {
        row.accepted = true;
    } else {
        row.pending = 0;
        row.timeout->stop();
        const DspParameter field = row.spec->parameter;
        if (result.kind != RadioControlReply::Kind::Refused) {
            row.error->setText(tr("The radio did not confirm this request. Check the current value."));
        } else if (row.edit && row.edit->value == 512
                   && (field == DspParameter::NrWindow || field == DspParameter::AnfWindow)) {
            row.error->setText(tr("Radio rejected 512 samples. Try 256 or a smaller window."));
        } else {
            row.error->setText(tr("Radio rejected this edit. Check the value and try again."));
        }
    }
    refresh();
}

void DspAdvancedControls::resetSelected()
{
    const std::optional<ResetIntent> intent = std::exchange(m_resetIntent, std::nullopt);
    if (!intent || !m_radio || !m_slice || intent->target != selectedAlgorithm()
        || intent->sliceGeneration != m_slice->receiveSessionGeneration() || !m_reset->isEnabled()) {
        return;
    }
    const QPointer<DspAdvancedControls> alive(this);
    const Algorithm target = intent->target;
    const quint64 id = ++m_nextRequest;
    m_resets.insert(target, id);
    m_resetErrors.remove(target);
    const bool sent = m_radio->requestDspParameterReset(m_slice, intent->session, target,
        [alive, target, id](const RadioControlReply& result) {
            if (alive) {
                alive->resetReply(target, id, result);
            }
        });
    if (!alive || m_resets.value(target) != id) {
        return;
    }
    if (!sent) {
        resetReply(target, id, {RadioControlReply::Kind::Failed, -1, {}});
        return;
    }
    refresh();
}

void DspAdvancedControls::resetReply(Algorithm target, quint64 id, const RadioControlReply& result)
{
    if (m_resets.value(target) != id) {
        return;
    }
    m_resets.remove(target);
    if (result.kind == RadioControlReply::Kind::Accepted) {
        for (Row& row : m_rows) {
            if (row.spec->algorithm == target) {
                row.clear();
            }
        }
    } else {
        m_resetErrors.insert(target, result.kind == RadioControlReply::Kind::Refused
            ? tr("Radio rejected the reset.") : tr("Reset was not confirmed. Check the current radio and slice."));
    }
    refresh();
}

void DspAdvancedControls::syncRow(Row& row, bool selected, const RadioCapabilities& caps)
{
    const DspParameterSpec& spec = *row.spec;
    const std::optional<int> observed = m_slice ? m_slice->dspParameter(spec.parameter) : std::nullopt;
    row.reason = m_radio
        ? m_radio->dspParameterUnavailableReason(m_slice, m_radio->receiveControlSession(), spec.parameter, &caps)
        : tr("Connect to a radio to inspect advanced DSP parameters");
    if (!row.reason.isEmpty() || !observed) {
        row.clear();
    } else if (row.edit && !current(row, *row.edit)) {
        // A full subscription replay repeats the other fields. Preserve their
        // drafts only while the base value and slice session still match. A
        // report during a held Apply cancels that click, not the draft.
        if (row.edit->original != *observed
            || row.edit->session != m_radio->receiveControlSession()
            || row.edit->sliceGeneration != m_slice->receiveSessionGeneration()) {
            row.clear();
        } else {
            row.pressed.reset();
            row.edit->observation = m_slice->dspParameterRevision(spec.parameter);
            if (row.pending && row.accepted) {
                row.pending = 0;
                row.timeout->stop();
                row.error->setText(tr("The radio still reports the original value."));
            }
        }
    }
    row.name->setVisible(selected);
    row.confirmed->setVisible(selected);
    row.editor->setVisible(selected);
    row.apply->setVisible(selected);
    row.error->setVisible(selected && !row.error->text().isEmpty());
    const QString value = observed ? displayValue(spec, *observed) : tr("Unknown");
    row.confirmed->setText(value);
    row.confirmed->setAccessibleName(tr("%1 on radio, %2").arg(row.editor->accessibleName(), value));
    row.apply->setText(row.pending ? tr("Waiting…") : tr("Apply"));
    const std::optional<int> displayed = row.edit ? std::optional(row.edit->value) : observed;
    const QSignalBlocker blocker(row.editor);
    markUnsent(row.editor, row.edit && !row.pending);
    if (row.spin) {
        if (row.spin->specialValueText().isEmpty() != displayed.has_value()) {
            row.spin->setSpecialValueText(displayed ? QString() : tr("Unknown"));
        }
        if (!row.incomplete && row.spin->value() != displayed.value_or(spec.minimum)) {
            row.spin->setValue(displayed.value_or(spec.minimum));
        }
    } else {
        row.choices->setCurrentIndex(displayed ? row.choices->findData(*displayed) : -1);
    }
    if (!m_availability) {
        row.editor->setEnabled(false);
        row.apply->setEnabled(false);
    }
}

void DspAdvancedControls::refresh()
{
    updateHeading();
    const RadioCapabilities caps = m_radio ? m_radio->backendCapabilities() : RadioCapabilities{};
    const QString unavailable = m_radio
        ? m_radio->dspParameterUnavailableReason(m_slice, m_radio->receiveControlSession(), std::nullopt, &caps)
        : tr("Connect to a radio to inspect advanced DSP parameters");
    {
        const QSignalBlocker blocker(m_tabs);
        m_tabs->setEnabled(unavailable.isEmpty());
        for (int i = 0; i < m_tabs->count(); ++i) {
            const Algorithm target = kTabs.at(static_cast<std::size_t>(i)).target;
            const QString reason = unavailable.isEmpty()
                ? m_radio->dspParameterResetUnavailableReason(m_slice, m_radio->receiveControlSession(), target, &caps)
                : unavailable;
            if (!reason.isEmpty()) {
                m_resets.remove(target);
                m_resetErrors.remove(target);
            }
            if (unavailable.isEmpty()) {
                m_tabs->setTabEnabled(i, reason.isEmpty());
            }
            m_tabs->setTabToolTip(i, reason);
            m_tabs->setAccessibleTabName(i, reason.isEmpty() ? m_tabs->tabText(i)
                : tr("%1 unavailable. %2").arg(m_tabs->tabText(i), reason));
        }
    }
    const Algorithm active = selectedAlgorithm();
    int unsent = 0;
    int pending = 0;
    const bool resetting = m_resets.contains(active);
    QStringList reasons;
    if (m_resetErrors.contains(active)) {
        reasons.append(m_resetErrors.value(active));
    }
    for (Row& row : m_rows) {
        const bool selected = row.spec->algorithm == active;
        syncRow(row, selected, caps);
        if (selected) {
            if (!row.reason.isEmpty() && !reasons.contains(row.reason)) {
                reasons.append(row.reason);
            }
            if (row.pending) {
                ++pending;
            } else if (row.edit) {
                ++unsent;
            }
        }
    }
    if (m_availability) {
        m_availability->refreshWithCapabilities(caps);
    }
    for (Row& row : m_rows) {
        const QString reason = row.pending || m_resets.contains(row.spec->algorithm)
            ? tr("Waiting for radio confirmation.") : row.reason;
        const QString help = tr("%1 Edit, then press Apply for this parameter. %2")
            .arg(row.help, row.error->text()).trimmed();
        describe(row.editor, reason.isEmpty() ? help : reason);
        describe(row.apply, !reason.isEmpty() ? reason : row.edit
            ? tr("Send only this parameter to the radio") : tr("Change the value to enable Apply"));
    }
    m_reason->setText(reasons.join(QLatin1Char('\n')));
    m_reason->setVisible(!reasons.isEmpty());
    m_notice->setText(resetting ? tr("Waiting for reset…") : unsent == 1 ? tr("1 unsent edit") : unsent > 1 ? tr("%1 unsent edits").arg(unsent)
        : pending ? tr("Waiting for radio…") : tr("No unsent edits"));
    markUnsent(m_notice, unsent > 0);
    m_discard->setEnabled(unsent > 0 && !resetting);
    describe(m_discard, resetting ? tr("Waiting for reset confirmation.")
        : unsent ? tr("Discard unsent edits on this tab") : tr("No unsent edits on this tab"));
    const QString name = m_tabs->tabText(qMax(0, m_tabs->currentIndex()));
    const QString resetReason = resetting ? tr("Waiting for reset confirmation.") : pending ? tr("Wait for pending edits before resetting this filter")
        : m_tabs->tabToolTip(qMax(0, m_tabs->currentIndex()));
    m_reset->setText(tr("Reset %1").arg(name));
    m_reset->setAccessibleName(tr("Reset %1 parameters").arg(name));
    m_reset->setEnabled(resetReason.isEmpty());
    if (!resetReason.isEmpty()) {
        m_resetIntent.reset();
    }
    describe(m_reset, resetReason.isEmpty()
        ? tr("Restore radio defaults for %1 and discard its unsent edits").arg(name) : resetReason);
    emit contentChanged();
}
} // namespace AetherSDR

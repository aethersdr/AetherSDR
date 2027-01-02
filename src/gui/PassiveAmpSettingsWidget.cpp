#include "PassiveAmpSettingsWidget.h"

#include "core/ThemeManager.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDate>
#include <QDoubleSpinBox>
#include <QFile>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStringList>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>

namespace AetherSDR {

namespace {

QDoubleSpinBox* makeSpin(QWidget* parent, double min, double max, double step, int decimals,
                         const QString& suffix, const QString& objectName,
                         const QString& accessibleName, const QString& description)
{
    auto* spin = new QDoubleSpinBox(parent);
    spin->setObjectName(objectName);
    spin->setRange(min, max);
    spin->setSingleStep(step);
    spin->setDecimals(decimals);
    spin->setSuffix(suffix);
    spin->setAccessibleName(accessibleName);
    spin->setAccessibleDescription(description);
    spin->setToolTip(description);
    spin->setKeyboardTracking(false);
    return spin;
}

void setNote(QLabel* label, const QString& text)
{
    label->setVisible(!text.isEmpty());
    if (label->text() == text) {
        return;
    }
    label->setText(text);
    label->setAccessibleName(text);  // announces NameChanged
}

}  // namespace

QString passiveAmpGainSourceText(const PassiveAmpGain& gain)
{
    const QString date = gain.date.isValid() ? gain.date.toString(Qt::ISODate) : QString();
    switch (gain.source) {
    case PassiveAmpGainSource::NotEntered:
        return PassiveAmpSettingsWidget::tr("not entered");
    case PassiveAmpGainSource::Datasheet:
        return PassiveAmpSettingsWidget::tr("datasheet, not measured");
    case PassiveAmpGainSource::Measured:
        return date.isEmpty() ? PassiveAmpSettingsWidget::tr("measured")
                              : PassiveAmpSettingsWidget::tr("measured %1").arg(date);
    case PassiveAmpGainSource::User:
        break;
    }
    return date.isEmpty() ? PassiveAmpSettingsWidget::tr("entered")
                          : PassiveAmpSettingsWidget::tr("entered %1").arg(date);
}

QString passiveAmpNoGainText()
{
    return PassiveAmpSettingsWidget::tr("No gain entered: choose a preset or enter the gain. "
                                        "Until then there is no estimate.");
}

QVector<PassiveAmpPreset> PassiveAmpSettingsWidget::bundledPresets(QString* error)
{
    QFile file(QStringLiteral(":/passiveamp/presets.json"));
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) {
            *error = QStringLiteral("passive amplifier presets resource is missing");
        }
        return {};
    }
    return parsePassiveAmpPresets(file.readAll(), error);
}

PassiveAmpSettingsWidget::PassiveAmpSettingsWidget(PassiveAmpModel* model,
                                                   QVector<PassiveAmpPreset> presets,
                                                   QWidget* parent)
    : QWidget(parent), m_model(model), m_presets(std::move(presets))
{
    setObjectName(QStringLiteral("passiveAmpSettings"));
    auto* vbox = new QVBoxLayout(this);
    vbox->setContentsMargins(0, 0, 0, 0);
    vbox->setSpacing(8);

    auto* intro = new QLabel(tr(
        "An amplifier with no data link. AetherSDR estimates its output from the radio's "
        "forward power and the gain below, and shows it on the TX meters labeled EST. With "
        "Limit drive ticked and a gain entered, the radio's drive setting is held for the "
        "amplifier's input; the radio's real output can still be above the limit.\n\n"
        "The estimate cannot detect a faulty, bypassed, standby or tripped amplifier, a wrong "
        "band filter or a failed antenna: it keeps showing a normal reading. An inline meter "
        "after the amplifier shows them."), this);
    intro->setObjectName(QStringLiteral("passiveAmpIntro"));
    intro->setWordWrap(true);
    vbox->addWidget(intro);

    auto* form = new QGridLayout;
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(8);
    int row = 0;
    const auto addRow = [this, form, &row](const QString& caption, QWidget* field) {
        auto* label = new QLabel(caption, this);
        label->setBuddy(field);
        form->addWidget(label, row, 0);
        form->addWidget(field, row, 1);
        ++row;
    };

    m_presetCombo = new QComboBox(this);
    m_presetCombo->setObjectName(QStringLiteral("passiveAmpPreset"));
    m_presetCombo->setAccessibleName(tr("Passive amplifier preset"));
    m_presetCombo->setAccessibleDescription(tr(
        "Fills the fields with a known amplifier's figures. Editing any figure afterwards "
        "switches to Manual configuration."));
    m_presetCombo->addItem(tr("Manual configuration"), QString());
    for (const PassiveAmpPreset& preset : m_presets) {
        m_presetCombo->addItem(preset.displayName, preset.id);
    }
    addRow(tr("Preset:"), m_presetCombo);

    m_provenanceLabel = new QLabel(this);
    m_provenanceLabel->setObjectName(QStringLiteral("passiveAmpProvenance"));
    m_provenanceLabel->setWordWrap(true);
    form->addWidget(m_provenanceLabel, row++, 1);

    m_radioLabel = new QLabel(this);
    m_radioLabel->setObjectName(QStringLiteral("passiveAmpRadio"));
    // Shows the radio's own name; never render it as markup.
    m_radioLabel->setTextFormat(Qt::PlainText);
    m_radioLabel->setWordWrap(true);
    m_bindRadioButton = new QPushButton(tr("Use with the connected radio"), this);
    m_bindRadioButton->setObjectName(QStringLiteral("passiveAmpBindRadio"));
    m_bindRadioButton->setAccessibleName(tr("Use the passive amplifier with the connected radio"));
    m_bindRadioButton->setAccessibleDescription(tr(
        "The estimate is made only while the radio it is set up for is connected."));
    m_bindRadioButton->setToolTip(m_bindRadioButton->accessibleDescription());
    auto* radioRow = new QHBoxLayout;
    radioRow->addWidget(m_radioLabel, 1);
    radioRow->addWidget(m_bindRadioButton);
    form->addLayout(radioRow, row++, 1);
    connect(m_bindRadioButton, &QPushButton::clicked, this, [this]() {
        if (m_model) {
            m_model->bindToConnectedRadio();
        }
    });

    m_nameEdit = new QLineEdit(this);
    m_nameEdit->setObjectName(QStringLiteral("passiveAmpNameEdit"));
    m_nameEdit->setAccessibleName(tr("Passive amplifier name"));
    m_nameEdit->setPlaceholderText(tr("Shown in the amplifier applet"));
    addRow(tr("Name:"), m_nameEdit);

    m_nominalSpin = makeSpin(this, 1, 10000, 5, 0, tr(" W"), QStringLiteral("passiveAmpNominal"),
        tr("Nominal output"), tr("The amplifier's rated output. The TX meter scale turns red from here."));
    addRow(tr("Nominal output:"), m_nominalSpin);
    m_maxOutputSpin = makeSpin(this, 1, 10000, 5, 0, tr(" W"), QStringLiteral("passiveAmpMaxOutput"),
        tr("Maximum output"), tr("Where the amplifier saturates. The estimate never exceeds it."));
    addRow(tr("Maximum output:"), m_maxOutputSpin);
    m_maxInputSpin = makeSpin(this, 0.1, 500, 0.5, 1, tr(" W"), QStringLiteral("passiveAmpMaxInput"),
        tr("Maximum input"), tr("The most drive the amplifier accepts. Drive above it is "
                                "flagged in the amplifier applet."));
    addRow(tr("Maximum input:"), m_maxInputSpin);
    m_limitDriveCheck = new QCheckBox(tr("Limit drive to protect the amplifier input"), this);
    m_limitDriveCheck->setObjectName(QStringLiteral("passiveAmpLimitDrive"));
    m_limitDriveCheck->setChecked(false);
    m_limitDriveCheck->setAccessibleName(tr("Limit drive to protect the amplifier input"));
    m_limitDriveCheck->setAccessibleDescription(tr(
        "While the amplifier is in line, the radio's RF and tune power are held to the lower "
        "of the maximum input and the drive that gives the band's nominal output at its "
        "gain. Your power settings are kept and come back when the limit lifts. The limit "
        "is a drive setting, not a measurement: the radio's real output can be above it."));
    m_limitDriveCheck->setToolTip(m_limitDriveCheck->accessibleDescription());
    form->addWidget(m_limitDriveCheck, row++, 1);
    m_gainSpin = makeSpin(this, 0, 40, 0.1, 1, tr(" dB"), QStringLiteral("passiveAmpGainDefault"),
        tr("Gain"), tr("Gain on every covered band without a value of its own. "
                       "Not entered: no estimate until a preset or a gain is chosen."));
    m_gainSpin->setSpecialValueText(tr("Not entered"));
    addRow(tr("Gain:"), m_gainSpin);
    m_gainNote = new QLabel(this);
    m_gainNote->setObjectName(QStringLiteral("passiveAmpGainNote"));
    m_gainNote->setWordWrap(true);
    ThemeManager::instance().applyStyleSheet(m_gainNote,
        "QLabel { color: {{color.accent.warning}}; }");
    form->addWidget(m_gainNote, row++, 1);
    vbox->addLayout(form);

    auto* bands = new QGroupBox(tr("Bands"), this);
    auto* grid = new QGridLayout(bands);
    grid->setHorizontalSpacing(12);
    grid->setVerticalSpacing(4);
    int bandRow = 0;
    const QStringList headers{tr("Band covered"), tr("Gain"), tr("Nominal output")};
    for (int column = 0; column < headers.size(); ++column) {
        auto* header = new QLabel(headers.at(column), bands);
        header->setObjectName(QStringLiteral("passiveAmpBandHeader_%1").arg(column));
        grid->addWidget(header, bandRow, column);
    }
    ++bandRow;
    for (const QString& band : passiveAmpBandKeys()) {
        auto* covered = new QCheckBox(band, bands);
        covered->setObjectName(QStringLiteral("passiveAmpCovered_%1").arg(band));
        covered->setAccessibleName(tr("%1 covered").arg(band));
        covered->setAccessibleDescription(tr("Off: no estimate on %1; the meters show the radio's "
                                             "own power there, and a drive limit still holds "
                                             "the maximum input.").arg(band));
        auto* gain = makeSpin(bands, 0, 40, 0.1, 1, tr(" dB"),
            QStringLiteral("passiveAmpGain_%1").arg(band), tr("%1 gain").arg(band),
            tr("Gain on %1. Default uses the gain above.").arg(band));
        gain->setSpecialValueText(tr("Default"));
        auto* nominal = makeSpin(bands, 0, 5000, 1, 0, tr(" W"),
            QStringLiteral("passiveAmpNominal_%1").arg(band), tr("%1 nominal output").arg(band),
            tr("Nominal output on %1. Default uses the nominal output above.").arg(band));
        nominal->setSpecialValueText(tr("Default"));
        grid->addWidget(covered, bandRow, 0);
        grid->addWidget(gain, bandRow, 1);
        grid->addWidget(nominal, bandRow, 2);
        ++bandRow;
        m_bandCovered.insert(band, covered);
        m_bandGain.insert(band, gain);
        m_bandNominal.insert(band, nominal);
        connect(covered, &QCheckBox::toggled, this, [this, band, gain, nominal](bool on) {
            gain->setEnabled(on);
            nominal->setEnabled(on);
            gain->setAccessibleDescription(on
                ? tr("Gain on %1. Default uses the gain above.").arg(band)
                : tr("%1 is not covered.").arg(band));
            editConfig([band, on](PassiveAmpConfig& c) {
                c.uncoveredBands.removeAll(band);
                if (!on) {
                    c.uncoveredBands.append(band);
                }
            }, true);
        });
        connect(gain, &QDoubleSpinBox::valueChanged, this, [this, band](double v) {
            editConfig([band, v](PassiveAmpConfig& c) {
                if (v <= 0.0) {
                    c.bandGain.remove(band);
                } else {
                    c.bandGain.insert(band, {v, PassiveAmpGainSource::User, QDate::currentDate()});
                }
            }, true);
        });
        connect(nominal, &QDoubleSpinBox::valueChanged, this, [this, band](double v) {
            editConfig([band, v](PassiveAmpConfig& c) {
                if (v <= 0.0) {
                    c.bandNominalWatts.remove(band);
                } else {
                    c.bandNominalWatts.insert(band, v);
                }
            }, true);
        });
    }
    vbox->addWidget(bands);

    auto* measure = new QGroupBox(tr("Measured output"), this);
    auto* measureGrid = new QGridLayout(measure);
    measureGrid->setHorizontalSpacing(12);
    measureGrid->setVerticalSpacing(4);
    m_measureCheck = new QCheckBox(tr("Measure output from the PureSignal feedback"), measure);
    m_measureCheck->setObjectName(QStringLiteral("passiveAmpMeasureFeedback"));
    m_measureCheck->setAccessibleName(tr("Measure output from the PureSignal feedback"));
    measureGrid->addWidget(m_measureCheck, 0, 0, 1, 2);
    m_feedbackAttSpin = new QSpinBox(measure);
    m_feedbackAttSpin->setObjectName(QStringLiteral("passiveAmpFeedbackAtt"));
    m_feedbackAttSpin->setSuffix(tr(" dB"));
    m_feedbackAttSpin->setSpecialValueText(tr("Default"));
    m_feedbackAttSpin->setKeyboardTracking(false);
    m_feedbackAttSpin->setAccessibleName(tr("Feedback attenuation"));
    m_portLossSpin = makeSpin(measure, -0.1, 60, 0.1, 1, tr(" dB"),
        QStringLiteral("passiveAmpFeedbackPortLoss"), tr("Feedback port loss"),
        tr("Loss between the radio's feedback port and its antenna connector reference."));
    m_portLossSpin->setSpecialValueText(tr("Not entered (0 dB)"));
    m_couplingSpin = makeSpin(measure, 0, 80, 0.1, 1, tr(" dB"),
        QStringLiteral("passiveAmpSamplerCoupling"), tr("Sampler coupling"),
        tr("The sampler's coupling factor at the amplifier output."));
    m_couplingSpin->setSpecialValueText(tr("Not entered (%1 dB)")
        .arg(PassiveAmpConfig::kDefaultSamplerCouplingDb, 0, 'f', 0));
    const QList<std::pair<QString, QWidget*>> measureRows = {
        {tr("Feedback attenuation:"), m_feedbackAttSpin},
        {tr("Feedback port loss:"), m_portLossSpin},
        {tr("Sampler coupling:"), m_couplingSpin},
    };
    int measureRow = 1;
    for (const auto& [caption, field] : measureRows) {
        auto* label = new QLabel(caption, measure);
        label->setBuddy(field);
        measureGrid->addWidget(label, measureRow, 0);
        measureGrid->addWidget(field, measureRow, 1);
        ++measureRow;
    }
    m_measureNote = new QLabel(measure);
    m_measureNote->setObjectName(QStringLiteral("passiveAmpMeasureNote"));
    m_measureNote->setWordWrap(true);
    measureGrid->addWidget(m_measureNote, measureRow, 0, 1, 2);
    vbox->addWidget(measure);
    connect(m_measureCheck, &QCheckBox::toggled, this, [this](bool on) {
        editConfig([on](PassiveAmpConfig& c) { c.measureFromFeedback = on; }, false);
    });
    connect(m_feedbackAttSpin, &QSpinBox::valueChanged, this, [this](int v) {
        const bool unset = v == m_feedbackAttSpin->minimum();
        editConfig([unset, v](PassiveAmpConfig& c) {
            c.feedbackAttenuationDb = unset ? std::nullopt : std::optional<int>(v);
        }, false);
    });
    connect(m_portLossSpin, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        const bool unset = v < 0.0;
        editConfig([unset, v](PassiveAmpConfig& c) {
            c.feedbackPortLossDb = unset ? std::nullopt : std::optional<double>(v);
        }, false);
    });
    connect(m_couplingSpin, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        const bool unset = v <= 0.0;
        editConfig([unset, v](PassiveAmpConfig& c) {
            c.samplerCouplingDb = unset ? std::nullopt : std::optional<double>(v);
        }, false);
    });

    m_validityLabel = new QLabel(this);
    m_validityLabel->setObjectName(QStringLiteral("passiveAmpValidity"));
    m_validityLabel->setWordWrap(true);
    ThemeManager::instance().applyStyleSheet(m_validityLabel,
        "QLabel { color: {{color.accent.warning}}; }");
    vbox->addWidget(m_validityLabel);

    connect(m_presetCombo, &QComboBox::currentIndexChanged, this,
            &PassiveAmpSettingsWidget::choosePreset);
    connect(m_nameEdit, &QLineEdit::editingFinished, this, [this]() {
        const QString name = m_nameEdit->text().trimmed();
        editConfig([name](PassiveAmpConfig& c) { c.name = name; }, false);
    });
    connect(m_nominalSpin, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        editConfig([v](PassiveAmpConfig& c) { c.nominalWatts = v; }, true);
    });
    connect(m_maxOutputSpin, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        editConfig([v](PassiveAmpConfig& c) { c.maxOutputWatts = v; }, true);
    });
    connect(m_maxInputSpin, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        editConfig([v](PassiveAmpConfig& c) { c.maxInputWatts = v; }, true);
    });
    connect(m_limitDriveCheck, &QCheckBox::toggled, this, [this](bool on) {
        editConfig([on](PassiveAmpConfig& c) { c.limitDrive = on; }, false);
    });
    connect(m_gainSpin, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        editConfig([v](PassiveAmpConfig& c) {
            c.defaultGain = v <= 0.0
                ? PassiveAmpGain{}
                : PassiveAmpGain{v, PassiveAmpGainSource::User, QDate::currentDate()};
        }, true);
    });
    if (m_model) {
        connect(m_model, &PassiveAmpModel::configChanged, this, &PassiveAmpSettingsWidget::reload);
        connect(m_model, &PassiveAmpModel::stateChanged, this, &PassiveAmpSettingsWidget::updateNotes);
        connect(m_model, &PassiveAmpModel::feedbackMeasureChanged, this,
                &PassiveAmpSettingsWidget::updateMeasure);
        connect(m_model, &PassiveAmpModel::stateChanged, this,
                &PassiveAmpSettingsWidget::updateMeasure);
    }
    reload();
}

const PassiveAmpPreset* PassiveAmpSettingsWidget::presetById(const QString& id) const
{
    for (const PassiveAmpPreset& preset : m_presets) {
        if (preset.id == id) {
            return &preset;
        }
    }
    return nullptr;
}

void PassiveAmpSettingsWidget::reload()
{
    if (!m_model || m_loading) {
        return;
    }
    m_loading = true;
    const PassiveAmpConfig& c = m_model->config();
    const int presetIndex = std::max(0, m_presetCombo->findData(c.presetId));
    m_presetCombo->setCurrentIndex(presetIndex);
    if (m_nameEdit->text() != c.name) {
        m_nameEdit->setText(c.name);
    }
    m_nominalSpin->setValue(c.nominalWatts);
    m_maxOutputSpin->setValue(c.maxOutputWatts);
    m_maxInputSpin->setValue(c.maxInputWatts);
    m_limitDriveCheck->setChecked(c.limitDrive);
    m_gainSpin->setValue(c.defaultGain.entered() ? c.defaultGain.db : 0.0);
    for (const QString& band : passiveAmpBandKeys()) {
        const bool covered = !c.uncoveredBands.contains(band);
        m_bandCovered.value(band)->setChecked(covered);
        QDoubleSpinBox* gain = m_bandGain.value(band);
        gain->setValue(c.bandGain.contains(band) ? c.bandGain.value(band).db : 0.0);
        gain->setEnabled(covered);
        QDoubleSpinBox* nominal = m_bandNominal.value(band);
        nominal->setValue(c.bandNominalWatts.value(band, 0.0));
        nominal->setEnabled(covered);
    }
    m_measureCheck->setChecked(c.measureFromFeedback);
    m_portLossSpin->setValue(c.feedbackPortLossDb.value_or(m_portLossSpin->minimum()));
    m_couplingSpin->setValue(c.samplerCouplingDb.value_or(m_couplingSpin->minimum()));
    m_loading = false;
    updateNotes();
    updateMeasure();
}

void PassiveAmpSettingsWidget::updateMeasure()
{
    if (!m_model) {
        return;
    }
    const PassiveAmpConfig& c = m_model->config();
    const PassiveAmpModel::FeedbackMeasure& fm = m_model->feedbackMeasure();
    {
        // The range is the radio's; until it reports one, only Default is offered.
        const QSignalBlocker block(m_feedbackAttSpin);
        const int lo = fm.attMax > fm.attMin ? fm.attMin : 0;
        const int hi = fm.attMax > fm.attMin ? fm.attMax : 0;
        m_feedbackAttSpin->setRange(lo - 1, hi);
        m_feedbackAttSpin->setValue(c.feedbackAttenuationDb
            ? std::clamp(*c.feedbackAttenuationDb, lo, hi) : lo - 1);
    }
    const QString attHelp = tr("Fixed while measuring: more attenuation keeps a strong "
                               "sampler signal below overload. Default is the most attenuation.");
    const QString unavailable = m_model->connectedRadio().isEmpty()
        ? tr("Connect a radio with a PureSignal feedback input to measure the output.")
        : tr("The connected radio has no PureSignal feedback input to measure from.");
    const QList<QWidget*> fields = {m_measureCheck, m_feedbackAttSpin, m_portLossSpin,
                                    m_couplingSpin};
    for (QWidget* field : fields) {
        field->setEnabled(fm.available);
    }
    m_measureCheck->setAccessibleDescription(fm.available
        ? tr("Off by default. The radio's PureSignal receivers read the amplifier output "
             "through a sampler; nothing is corrected and what is transmitted does not "
             "change. It uses two receivers while on.")
        : unavailable);
    m_measureCheck->setToolTip(m_measureCheck->accessibleDescription());
    m_feedbackAttSpin->setAccessibleDescription(fm.available ? attHelp : unavailable);
    m_feedbackAttSpin->setToolTip(m_feedbackAttSpin->accessibleDescription());

    QString note;
    if (!fm.available) {
        note = unavailable;
    } else if (c.measureFromFeedback && !fm.measuring && !fm.reason.isEmpty()) {
        note = tr("Not measuring: %1").arg(fm.reason);
    } else if (c.measureFromFeedback && !c.feedbackCalibrated()) {
        note = tr("The measured output is uncalibrated until the feedback port loss and the "
                  "sampler coupling are entered.");
    }
    setNote(m_measureNote, note);
}

void PassiveAmpSettingsWidget::choosePreset(int index)
{
    if (m_loading || !m_model) {
        return;
    }
    const QString id = m_presetCombo->itemData(index).toString();
    PassiveAmpConfig c = m_model->config();
    // A name the outgoing preset filled in is not the user's.
    if (const PassiveAmpPreset* outgoing = presetById(c.presetId);
        outgoing && c.name == outgoing->displayName) {
        c.name.clear();
    }
    if (const PassiveAmpPreset* preset = presetById(id)) {
        c = applyPassiveAmpPreset(c, *preset);
    } else {
        c.presetId.clear();
    }
    m_model->setConfig(c);
    reload();
}

void PassiveAmpSettingsWidget::editConfig(const std::function<void(PassiveAmpConfig&)>& edit,
                                          bool presetFigure)
{
    if (m_loading || !m_model) {
        return;
    }
    PassiveAmpConfig c = m_model->config();
    const PassiveAmpConfig before = c;
    edit(c);
    if (c == before) {
        return;
    }
    if (presetFigure) {
        c.presetId.clear();
    }
    m_model->setConfig(c);
    reload();
}

void PassiveAmpSettingsWidget::updateNotes()
{
    if (!m_model) {
        return;
    }
    const PassiveAmpConfig& c = m_model->config();
    const PassiveAmpPreset* preset = presetById(c.presetId);
    if (preset) {
        QString text = tr("From the %1, gain %2: %3")
            .arg(preset->provenanceKind,
                 preset->gainKind == QLatin1String("derived") ? tr("derived") : tr("stated"),
                 preset->provenanceSource);
        if (!preset->notes.isEmpty()) {
            text += QLatin1Char(' ') + preset->notes;
        }
        text += QLatin1Char('\n') + preset->sourceUrl;
        setNote(m_provenanceLabel, text);
    } else if (!c.anyGainEntered()) {
        setNote(m_provenanceLabel, tr("Manual configuration: no gain entered yet, so there is "
                                      "no estimate. Choose a preset or enter the gain."));
    } else {
        setNote(m_provenanceLabel, tr("Manual configuration: every figure is yours."));
    }

    bool anyDatasheet = c.defaultGain.source == PassiveAmpGainSource::Datasheet;
    for (auto it = c.bandGain.cbegin(); it != c.bandGain.cend(); ++it) {
        anyDatasheet |= it.value().source == PassiveAmpGainSource::Datasheet;
    }
    if (!c.anyGainEntered()) {
        setNote(m_gainNote, passiveAmpNoGainText());
    } else {
        setNote(m_gainNote, anyDatasheet
            ? tr("Gain is uncalibrated (%1). Measure it per band with a dummy load and a "
                 "wattmeter, then enter it here.").arg(passiveAmpGainSourceText(c.defaultGain))
            : tr("Gain: %1.").arg(passiveAmpGainSourceText(c.defaultGain)));
    }
    setNote(m_validityLabel, c.invalidReason());

    const PassiveAmpRadio& connected = m_model->connectedRadio();
    const auto radioName = [](const PassiveAmpRadio& r) {
        return r.name.isEmpty() ? r.radioId : r.name;
    };
    QString radioText;
    if (c.radio.isEmpty()) {
        radioText = connected.isEmpty()
            ? tr("Not tied to a radio: no estimate. Connect the radio it is used with, "
                 "then choose Use with the connected radio.")
            : tr("Not tied to a radio: no estimate. Choose Use with the connected radio "
                 "to use it with %1.").arg(radioName(connected));
    } else if (m_model->otherRadioConnected()) {
        radioText = tr("Set up for %1. The connected radio, %2, shows its own power.")
            .arg(radioName(c.radio), radioName(connected));
    } else {
        radioText = tr("Set up for %1.").arg(radioName(c.radio));
    }
    setNote(m_radioLabel, radioText);
    m_bindRadioButton->setEnabled(!connected.isEmpty() && !c.radio.sameRadio(connected));
}

} // namespace AetherSDR

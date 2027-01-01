// AetherDspWidget's layout inside AetherRX: the picture of what the method
// does, and under it the method's own controls, close together. The controls
// are the ones the constructor made; the docked applet keeps its pages.

#include "AetherDspWidget.h"

#include "ModemChrome.h"
#include "NrView.h"
#include "core/AudioEngine.h"
#include "core/ThemeManager.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QEvent>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollArea>
#include <QSlider>
#include <QStackedWidget>
#include <QVBoxLayout>

namespace AetherSDR {

namespace {

// A choice as a chip, no dot beside it: the chosen one is filled, with dark
// text on light or the reverse, so it is told apart without its color.
QString chipStyle()
{
    return QStringLiteral(
        "QRadioButton, QCheckBox { spacing: 0; padding: 3px 7px; font-size: 11px;"
        " border: 1px solid {{color.canon.lineHi}}; border-radius: 6px;"
        " background: {{color.canon.nested}}; color: {{color.canon.inkSoft}}; }"
        "QRadioButton:hover:!checked, QCheckBox:hover:!checked { color: {{color.canon.ink}}; }"
        "QRadioButton:checked, QCheckBox:checked { color: {{color.background.0}};"
        " background: {{color.canon.keyLit|color.canon.cyan}}; border-color: {{color.canon.cyan}};"
        " font-weight: 600; }"
        "QRadioButton:focus, QCheckBox:focus { border: 1px solid {{color.canon.ink}}; }"
        "QRadioButton::indicator, QCheckBox::indicator { width: 0; height: 0; border: none; }");
}

QLabel* caption(const QString& text)
{
    auto* label = new QLabel(text);
    label->setObjectName(QStringLiteral("SectionLabel"));
    return label;
}

QLabel* note(const QString& text)
{
    auto* label = new QLabel(text);
    label->setWordWrap(true);
    ThemeManager::instance().applyStyleSheet(
        label, QStringLiteral("QLabel { color: {{color.text.secondary}}; font-size: 11px; }"));
    return label;
}

struct Row {
    QString title;
    QSlider* slider;
    QLabel* value;
    QLabel* ownTitle{nullptr};  // a title the widget keeps and changes itself
};

// Dims a slider's title and value with it: QSlider has no signal for that.
class DimWithSlider final : public QObject {
public:
    DimWithSlider(QSlider* slider, QLabel* title, QLabel* value)
        : QObject(slider), m_title(title), m_value(value)
    {
        slider->installEventFilter(this);
        apply(slider->isEnabled());
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::EnabledChange) {
            apply(static_cast<QWidget*>(watched)->isEnabled());
        }
        return QObject::eventFilter(watched, event);
    }

private:
    void apply(bool enabled)
    {
        for (QLabel* label : {m_title.data(), m_value.data()}) {
            if (label) {
                label->setEnabled(enabled);
            }
        }
    }

    QPointer<QLabel> m_title;
    QPointer<QLabel> m_value;
};

// The sliders in two columns, the first filled first.
QGridLayout* sliders(const QList<Row>& rows, int first)
{
    auto* grid = new QGridLayout;
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(6);
    grid->setVerticalSpacing(5);
    const bool two = rows.size() > first;
    for (int i = 0; i < rows.size(); ++i) {
        const Row& row = rows[i];
        const int column = i < first ? 0 : 4;
        const int line = i < first ? i : i - first;
        QLabel* title = row.ownTitle ? row.ownTitle : new QLabel(row.title);
        ThemeManager::instance().applyStyleSheet(
            title, QStringLiteral("QLabel { color: {{color.text.secondary}}; font-size: 11px; }"
                                  "QLabel:disabled { color: {{color.text.disabled}}; }"));
        title->setText(row.title);
        title->setToolTip(row.slider->toolTip());
        ThemeManager::instance().applyStyleSheet(
            row.value, QStringLiteral("QLabel { color: {{color.text.primary}}; font-size: 11px; }"
                                      "QLabel:disabled { color: {{color.text.disabled}}; }"));
        row.value->setMinimumWidth(0);
        row.value->setFixedWidth(34);
        row.value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        row.slider->setMinimumWidth(32);
        new DimWithSlider(row.slider, title, row.value);  // the slider owns it
        grid->addWidget(title, line, column);
        grid->addWidget(row.slider, line, column + 1);
        grid->addWidget(row.value, line, column + 2);
    }
    grid->setColumnStretch(1, 1);
    if (two) {
        grid->setColumnMinimumWidth(3, 8);
        grid->setColumnStretch(5, 1);
    }
    return grid;
}

}  // namespace

void AetherDspWidget::layOutLight()
{
    const auto chips = [](QHBoxLayout* row, const QString& title, const QList<QAbstractButton*>& buttons) {
        if (!title.isEmpty()) {
            row->addWidget(caption(title));
        }
        for (QAbstractButton* button : buttons) {
            ThemeManager::instance().applyStyleSheet(button, chipStyle());
            // A radio button does not count its sheet's padding.
            button->ensurePolished();
            QFont chosen = button->font();
            chosen.setWeight(QFont::DemiBold);
            button->setMinimumWidth(QFontMetrics(chosen).horizontalAdvance(button->text()) + 16);
            button->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
            row->addWidget(button);
        }
    };
    // Replaces page `id` with `content`, whose controls came from it.
    const auto replace = [this](int id, QLayout* content, QHBoxLayout* top) {
        QWidget* old = m_dspStack->widget(id);
        if (auto* reset = old->findChild<QPushButton*>(QStringLiteral("IconButton"))) {
            ThemeManager::instance().applyStyleSheet(
                reset, QStringLiteral("QPushButton#IconButton { min-width: 22px; max-width: 22px;"
                                      " min-height: 22px; max-height: 22px; padding: 0; }"));
            top->addWidget(reset);
        }
        auto* page = new QFrame;
        page->setObjectName(QStringLiteral("ControlsFrame"));
        page->setAttribute(Qt::WA_StyledBackground, true);
        auto* box = new QVBoxLayout(page);
        box->setContentsMargins(12, 8, 12, 9);
        box->setSpacing(8);
        box->addLayout(top);
        if (content) {
            box->addLayout(content);
        }
        m_dspStack->removeWidget(old);
        m_dspStack->insertWidget(id, page);
        page->installEventFilter(this);
        delete old;
    };
    const auto topRow = [] {
        auto* row = new QHBoxLayout;
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(5);
        return row;
    };
    const int shown = m_dspStack->currentIndex();

    // So that "DFNR" fits in the smallest window.
    for (QPushButton* button : m_dspBtns) {
        ThemeManager::instance().applyStyleSheet(
            button, QStringLiteral("QPushButton { padding-left: 3px; padding-right: 3px; }"));
    }

    {
        auto* top = topRow();
        chips(top, tr("GAIN"), m_nr2GainGroup->buttons());
        top->addStretch(1);
        auto* content = new QVBoxLayout;
        content->setSpacing(8);
        auto* extras = topRow();
        m_nr2AeCheck->setText(tr("AE filter"));
        m_nr2Post2Check->setText(tr("Noise fill"));
        chips(extras, tr("NOISE"), m_nr2NpeGroup->buttons());
        extras->addStretch(1);
        chips(extras, {}, {m_nr2AeCheck, m_nr2Post2Check});
        content->addLayout(extras);
        content->addLayout(sliders(
            {{tr("Reduction"), m_nr2GainMaxSlider, m_nr2GainMaxLabel},
             {tr("Naturalness"), m_nr2GainFloorSlider, m_nr2GainFloorLabel},
             {tr("Smoothing"), m_nr2SmoothSlider, m_nr2SmoothLabel},
             {tr("Threshold"), m_nr2QsppSlider, m_nr2QsppLabel, m_nr2QsppTitleLabel},
             {tr("Fill level"), m_nr2Post2NlevelSlider, m_nr2Post2NlevelLabel},
             {tr("Fill character"), m_nr2Post2FactorSlider, m_nr2Post2FactorLabel},
             {tr("Fill bandwidth"), m_nr2Post2TaperSlider, m_nr2Post2TaperLabel}}, 4));
        replace(NR2, content, top);
    }
    {
        auto* top = topRow();
        chips(top, tr("NOISE"), m_nr4MethodGroup->buttons());
        top->addSpacing(8);
        m_nr4AdaptiveCheck->setText(tr("Adaptive"));
        chips(top, {}, {m_nr4AdaptiveCheck});
        top->addStretch(1);
        replace(NR4, sliders({{tr("Reduction, dB"), m_nr4ReductionSlider, m_nr4ReductionLabel},
                              {tr("Smoothing, %"), m_nr4SmoothingSlider, m_nr4SmoothingLabel},
                              {tr("Whitening, %"), m_nr4WhiteningSlider, m_nr4WhiteningLabel},
                              {tr("Masking depth"), m_nr4MaskingSlider, m_nr4MaskingLabel},
                              {tr("Suppression"), m_nr4SuppressionSlider, m_nr4SuppressionLabel}}, 3),
                top);
    }
    {
        auto* top = topRow();
        top->addWidget(note(tr("Tracks steady background noise and keeps the stereo balance.")), 1);
        replace(MNR, sliders({{tr("Strength"), m_mnrStrengthSlider, m_mnrStrengthLabel}}, 1), top);
    }
    {
        auto* top = topRow();
        top->addWidget(note(tr("Neural speech enhancement. Runs on the CPU.")), 1);
        replace(DFNR, sliders({{tr("Limit, dB"), m_dfnrAttenSlider, m_dfnrAttenLabel},
                               {tr("Post-filter"), m_dfnrBetaSlider, m_dfnrBetaLabel}}, 1), top);
    }
    {
        auto* top = topRow();
        top->addWidget(note(tr("A small neural voice denoiser. Runs on the CPU.")), 1);
        replace(RN2, sliders({{tr("Noise floor"), m_rn2DryMixSlider, m_rn2DryMixLabel}}, 1), top);
    }
    {
        auto* top = topRow();
        top->addWidget(note(tr("NVIDIA voice denoiser.")), 1);
        top->addWidget(m_bnrAfxStatus);
        top->addWidget(m_bnrAfxDownloadBtn);
        auto* content = new QVBoxLayout;
        content->setSpacing(6);
        content->addLayout(sliders({{tr("Intensity"), m_bnrAfxIntensitySlider, m_bnrAfxIntensityLabel}}, 1));
        auto* list = new QScrollArea;
        list->setObjectName(QStringLiteral("bnrComponents"));
        list->setAccessibleName(tr("BNR components"));
        list->setFrameShape(QFrame::NoFrame);
        list->setWidgetResizable(true);
        list->setMaximumHeight(96);
        list->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
        ThemeManager::instance().applyStyleSheet(
            list, QStringLiteral("QScrollArea, QScrollArea > QWidget > QWidget { background: transparent; }"));
        m_bnrAfxListLayout->setContentsMargins(0, 0, 0, 0);
        list->setWidget(m_bnrAfxList);
        content->addWidget(list);
        replace(BNR, content, top);
        // Not before it has a parent: it would be a window for a moment.
        list->setVisible(m_bnrAfxListLayout->count() > 0);
    }
    {
        auto* top = topRow();
        chips(top, tr("MODEL"), m_nnrModelGroup->buttons());
        top->addSpacing(8);
        auto* advice = note(tr("For voice. Keep the AGC threshold well above the noise."));
        advice->setToolTip(tr("NNR takes a steady carrier for noise. It works after the AGC: when the AGC "
                              "follows the noise, the level moves faster than the model can."));
        top->addWidget(advice, 1);
        QList<Row> rows{{tr("Strength"), m_nnrStrengthSlider, m_nnrStrengthLabel}};
        for (auto& control : m_nnrAdvanced) {
            rows << Row{QString::fromLatin1(control.title).remove(QLatin1Char(':')),
                        control.slider, control.value};
        }
        replace(NNR, sliders(rows, 4), top);
    }
    m_dspStack->setCurrentIndex(shown);

    m_view = new NrView(this);
    if (m_audio) {
        m_view->setTap(&m_audio->nrTap());
    }
    auto* root = static_cast<QVBoxLayout*>(layout());
    root->insertWidget(root->indexOf(m_dspStack), m_view, 1);
    root->setStretchFactor(m_dspStack, 0);
    connect(m_dspStack, &QStackedWidget::currentChanged, this, &AetherDspWidget::fitLightPage);
    fitLightPage();
    // The picture says what the strip said.
    m_statusFrame->hide();
    syncDspSelectorFromEngine();
}

// The page is as tall as its controls need, and the picture has the rest.
void AetherDspWidget::fitLightPage()
{
    if (!m_view || !m_dspStack->currentWidget()) {
        return;
    }
    const QWidget* page = m_dspStack->currentWidget();
    m_dspStack->setFixedHeight(page->hasHeightForWidth() ? page->heightForWidth(m_dspStack->width())
                                                         : page->sizeHint().height());
}

void AetherDspWidget::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    fitLightPage();
}

bool AetherDspWidget::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::LayoutRequest && watched == m_dspStack->currentWidget()) {
        fitLightPage();
    }
    return QWidget::eventFilter(watched, event);
}

void AetherDspWidget::setFilterEdges(int lowHz, int highHz)
{
    if (m_view) {
        m_view->setFilterEdges(lowHz, highHz);
    }
}

}  // namespace AetherSDR

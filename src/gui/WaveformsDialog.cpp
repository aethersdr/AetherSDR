#include "WaveformsDialog.h"
#include "AetherPDDialog.h"
#include "ControlAvailabilityRegistry.h"
#include "AetherGpsTools.h"
#include "CanonIndicators.h"
#include "core/DigitalVoiceWaveformProcess.h"
#include "core/DigitalVoiceWaveformSettings.h"
#include "core/DigitalVoiceFeature.h"
#include "core/ThemeManager.h"
#include "core/WaveformInstaller.h"
#include "core/TailnetShimClient.h"
#include "core/TailnetShimRelease.h"
#include "core/TailnetShimDownloader.h"
#include "core/RadioHealthClient.h"
#include "core/RadioHealthPackage.h"
#include "core/AetherGpsPackage.h"
#include "core/Ft8Agent.h"
#include "core/WsprAgent.h"
#include "TailnetShimDialog.h"
#include "Ft8ConfigureWindow.h"
#include "WsprConfigureWindow.h"
#include "WaveformEnvironmentDialog.h"
#include "FramelessResizer.h"
#include "CanonMessageBox.h"
#include "RoundedMenu.h"
#include "models/FlexWaveformModel.h"
#include "models/RadioModel.h"
#include "models/AetherPDInstallationModel.h"
#include "models/AetherPDRemovalModel.h"
#include "models/AetherPDServiceRestartModel.h"
#include "gui/WaveformInstallGate.h"   // #4210 pure Docker-install gate policy
#include "ScopedChildWidget.h"

#include <QAction>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QProgressBar>
#include <QPointer>
#include <QLocale>
#include <QTimer>
#include <memory>
#include <QPushButton>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QScrollArea>
#include <QSizePolicy>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QToolButton>
#include <QVBoxLayout>

namespace AetherSDR {

namespace {

constexpr int kDStarControlWidth = 92;
constexpr int kDStarStatusHeight = 28;
constexpr int kDStarButtonHeight = 30;
constexpr int kDStarControlSpacing = 6;
constexpr int kDStarServiceCardMinHeight = 210;
constexpr int kWaveformInputMinHeight = 34;
constexpr int kLocalServicesScrollbarGutter = 14;
constexpr int kInstalledWaveformActionButtonMinWidth = 96;
constexpr int kInstalledWaveformActionButtonSpacing = 8;
constexpr int kInstalledWaveformTypeBadgeMinWidth = 72;
constexpr int kInstalledWaveformTypeBadgeHorizontalPadding = 24;
// Local digital-voice services are configured in AetherModem. Keep this false
// while the legacy construction code is retained for a follow-up cleanup.
constexpr bool kShowLocalDigitalVoiceControls = false;

struct WfpSupportUiState {
    QString label;
    QString hint;
    bool supported{false};
};

// isKnownNonWfpPlatform() and the DockerWaveformInstallBlocker gate policy live
// in gui/WaveformInstallGate.h so they're unit-testable (#4210).

WfpSupportUiState wfpSupportUiState(const RadioModel* radioModel)
{
    if (!radioModel || !radioModel->isConnected()) {
        return {
            QObject::tr("No radio"),
            QObject::tr("Connect to a radio to query Waveform Processor support."),
            false
        };
    }

    // Reflect the radio's actual WFP hardware capability, NOT the FlexLib "wfp"
    // license feature (#4210). That feature is a SmartSDR+/EA-style entitlement
    // decoupled from whether the Waveform Processor works — a radio with WFP
    // powered and ready can report it disabled — so it must not drive this pill
    // any more than it gates the install action (the two would otherwise
    // contradict: "Unsupported" next to an enabled Install). Platforms with no
    // WFP hardware (6000-series Microburst/DeepEddy) are genuinely unsupported;
    // every other platform has the Waveform Processor, whose live power/ready
    // state is shown by the separate WFP Power / WFP Ready pills.
    const RadioPlatform platform = radioModel->capabilities().platform;
    if (platform == RadioPlatform::Unknown) {
        return {
            QObject::tr("Checking"),
            QObject::tr("Waiting for the radio to identify its Waveform Processor support."),
            false
        };
    }
    if (isKnownNonWfpPlatform(platform)) {
        return {
            QObject::tr("Not supported"),
            QObject::tr("This 6000-series radio platform does not support on-radio Docker waveform deployment."),
            false
        };
    }

    return {
        QObject::tr("Supported"),
        QObject::tr("This radio has a Waveform Processor for Docker waveform images."),
        true
    };
}

TailnetShimPackage remoteAccessPackageFor(const RadioModel* radioModel)
{
    return remoteAccessUsesNativePackage(radioModel->capabilities().platform)
        ? TailnetShimPackage::Native
        : TailnetShimPackage::Container;
}

QString dockerInstallBlockerText(const RadioModel* radioModel,
                                 const FlexWaveformModel& wfModel)
{
    // Gate on the radio's live WFP runtime state plus the genuine no-WFP-hardware
    // platform check only — not the "wfp" license feature (#4210; the policy and
    // its rationale live in WaveformInstallGate.h). wfpSupportUiState()/the "WFP
    // Support" pill stay informational and do not gate the action. This maps the
    // pure gate result to the user-facing message.
    const bool connected = radioModel && radioModel->isConnected();
    const RadioPlatform platform = radioModel
        ? radioModel->capabilities().platform
        : RadioPlatform::Unknown;
    return dockerInstallBlockerMessage(
        dockerWaveformInstallBlocker(connected, platform, wfModel.wfpStatusSeen(),
                                     wfModel.wfpPowered(), wfModel.wfpReady()),
        wfModel.wfpPowered(), wfModel.wfpReady());
}

QString existingParentDirectoryForPath(const QFileInfo& info)
{
    const QString parentPath = info.absolutePath();
    if (!parentPath.isEmpty() && QDir(parentPath).exists()) {
        return parentPath;
    }
    return {};
}

QString dstarExecutableBrowseStartPath(const QString& configuredPath)
{
    const QString executable =
        DigitalVoiceWaveformProcess::resolveExecutablePath(configuredPath);
    QFileInfo info(executable);

    if (!info.isAbsolute() && info.path() == QLatin1String(".")) {
        const QString fromPath = QStandardPaths::findExecutable(executable);
        if (!fromPath.isEmpty()) {
            info.setFile(fromPath);
        }
    }

    if (info.exists()) {
        return info.absoluteFilePath();
    }

    if (info.isAbsolute() || info.path() != QLatin1String(".")) {
        const QString configuredParent = existingParentDirectoryForPath(info);
        if (!configuredParent.isEmpty()) {
            return configuredParent;
        }
    }

    const QFileInfo defaultInfo(DigitalVoiceWaveformProcess::defaultExecutablePath());
    if (defaultInfo.exists()) {
        return defaultInfo.absoluteFilePath();
    }

    const QString defaultParent = existingParentDirectoryForPath(defaultInfo);
    if (!defaultParent.isEmpty()) {
        return defaultParent;
    }

    return QDir::homePath();
}

QString legacyWaveformDialogInitialPath()
{
    const QDir appDir(QCoreApplication::applicationDirPath());
    const QStringList candidates {
        appDir.filePath(QStringLiteral("waveforms")),
        appDir.filePath(QStringLiteral("../Resources/waveforms")),
        appDir.filePath(QStringLiteral("../share/AetherSDR/waveforms")),
        appDir.filePath(QStringLiteral("../share/aethersdr/waveforms"))
    };
    for (const QString& candidate : candidates) {
        const QDir dir(candidate);
        if (dir.exists()) {
            return dir.absolutePath();
        }
    }
    return QDir::homePath();
}

// AetherSDR style guide (docs/style/aethersdr-style-guide.md, RFC #6226):
// the Waveforms window is a CanonWindow, so the ground is painted for it and
// every colour here is a color.canon.* token. Top-level panels sit on the
// raised surface, cards inside them on the nested surface, with hairlines;
// titles in ink, labels in muted, values in ink-soft; controls on the canon
// secondary recipe with cyan as the single accent. Rules are scoped by object
// name, so a panel rule never reaches the QLabels inside it.
constexpr const char* kWaveformsDialogStyle = R"(
QWidget#waveformsBody {
    color: {{color.canon.inkSoft}};
    background: transparent;
    font-size: 14px;
}
QWidget#StatusColumn,
QWidget#LocalServicesList,
QWidget#LocalServicesScrollContent,
QWidget#LocalServiceBody,
QWidget#DStarSerialRow,
QWidget#DStarAdvancedPanel,
QWidget#DStarExecutableRow {
    background: transparent;
}
QLabel {
    background: transparent;
}
QLabel#WaveformsWindowTitle {
    color: {{color.canon.ink}};
    font-size: 20px;
    font-weight: 700;
}
QFrame#WaveformsHeaderRule {
    background: {{color.canon.line}};
    border: none;
    min-height: 1px;
    max-height: 1px;
}
QFrame#WaveformsStatusFrame,
QFrame#WaveformsHealthFrame,
QFrame#localDigitalVoicePanel,
QFrame#installedWaveformsPanel {
    background: {{color.canon.raised}};
    border: 1px solid {{color.canon.line}};
    border-radius: 12px;
}
QFrame#LocalWaveformServiceCard {
    background: {{color.canon.nested}};
    border: 1px solid {{color.canon.line}};
    border-radius: 12px;
}
QFrame#ActiveServiceStrip {
    background: {{color.canon.muted}};
    border: none;
    border-radius: 2px;
    min-width: 4px;
    max-width: 4px;
}
QFrame#PanelSeparator {
    background: {{color.canon.line}};
    border: none;
    min-height: 1px;
    max-height: 1px;
}
QFrame#StatusSegmentDivider {
    background: {{color.canon.line}};
    border: none;
    min-width: 1px;
    max-width: 1px;
}
QLabel#StatusStripTitle,
QLabel#SectionLabel,
QLabel#StatusColumnTitle {
    color: {{color.canon.muted}};
    font-size: 11px;
    font-weight: 700;
}
QLabel#PanelTitle {
    color: {{color.canon.ink}};
    font-size: 15px;
    font-weight: 700;
}
QLabel#ConnectedRadioName {
    color: {{color.canon.ink}};
    font-size: 15px;
    font-weight: 700;
}
QLabel#ConnectedRadioSerial,
QLabel#ServiceSubtitle,
QLabel#EmptyStateSubtext {
    color: {{color.canon.muted}};
}
QLabel#ServiceSubtitle {
    min-height: 18px;
}
QLabel#digitalVoiceWaveformDetail {
    color: {{color.canon.inkSoft}};
    font-size: 12px;
}
QLabel#ServiceTitle {
    color: {{color.canon.ink}};
    font-size: 15px;
    font-weight: 700;
}
QLabel#StatusPill,
QLabel#digitalVoiceWaveformStatus,
QLabel#ValuePill,
QLabel#CapabilityPill {
    color: {{color.canon.inkSoft}};
    background: {{color.canon.nested}};
    border: 1px solid {{color.canon.lineHi}};
    border-radius: 5px;
    padding: 4px 9px;
    font-weight: 600;
}
QLabel#ValuePill {
    color: {{color.canon.ink}};
    background: {{color.canon.control}};
}
QLabel#MutedLabel,
QLabel#RadioHealthReadout,
QLabel#EmptyStateText {
    color: {{color.canon.muted}};
}
QLabel#EmptyStateText {
    color: {{color.canon.inkSoft}};
    font-size: 14px;
    font-weight: 700;
}
QLabel#EmptyStateIcon {
    background: transparent;
    border: none;
    min-width: 56px;
    max-width: 56px;
    min-height: 56px;
    max-height: 56px;
}
QLabel#ProtocolIcon {
    background: transparent;
    border: none;
    min-width: 56px;
    max-width: 56px;
    min-height: 56px;
    max-height: 56px;
}
QFrame#WaveformListFrame {
    background: transparent;
    border: 1px dashed {{color.canon.lineHi}};
    border-radius: 12px;
}
QFrame#RadioWaveformRow {
    background: {{color.canon.nested}};
    border: 1px solid {{color.canon.line}};
    border-radius: 8px;
}
QFrame#RadioWaveformRow:hover {
    border-color: {{color.canon.lineHi}};
}
QLabel#RowNotice {
    color: {{color.canon.muted}};
    font-size: 12px;
}
QLabel#RowNotice[tone="ok"] {
    color: {{color.accent.success}};
}
QLabel#RowNotice[tone="error"] {
    color: {{color.accent.danger}};
}
QLabel#WaveformTypeBadge {
    color: {{color.canon.cyan}};
    background: {{color.canon.control}};
    border: 1px solid {{color.canon.lineHi}};
    border-radius: 5px;
    padding: 3px 8px;
    font-size: 12px;
    font-weight: 600;
}
QLabel#AetherPDServiceType {
    color: {{color.canon.muted}};
    background: transparent;
    border: none;
    font-size: 12px;
}
QCheckBox {
    background: transparent;
    color: {{color.canon.inkSoft}};
    spacing: 9px;
}
QPushButton,
QToolButton {
    color: {{color.canon.cyan}};
    background: {{color.canon.control}};
    border: 1px solid {{color.canon.lineHi}};
    border-radius: 4px;
    padding: 7px 14px;
    font-weight: 600;
}
QPushButton:hover,
QToolButton:hover {
    background: {{color.canon.nested}};
    color: {{color.canon.aqua}};
}
QPushButton:focus,
QToolButton:focus {
    border-color: {{color.canon.aqua}};
}
QPushButton:disabled,
QToolButton:disabled {
    color: {{color.canon.muted}};
    border-color: {{color.canon.line}};
    background: transparent;
}
QToolButton#DStarAdvancedButton {
    color: {{color.canon.inkSoft}};
    background: transparent;
    border: 1px solid transparent;
    padding: 3px 6px;
    text-align: left;
}
QToolButton#DStarAdvancedButton:hover {
    border-color: {{color.canon.line}};
    background: {{color.canon.nested}};
}
QToolButton#ThumbDvDeviceMenu {
    padding: 0;
}
QComboBox {
    color: {{color.canon.ink}};
    background: {{color.canon.control}};
    border: 1px solid {{color.canon.lineHi}};
    border-radius: 4px;
    padding: 6px 28px 6px 10px;
    selection-background-color: {{color.canon.cyan}};
    selection-color: {{color.canon.onAccent}};
}
QComboBox:focus {
    border-color: {{color.canon.aqua}};
}
QLineEdit {
    color: {{color.canon.ink}};
    background: {{color.canon.control}};
    border: 1px solid {{color.canon.lineHi}};
    border-radius: 4px;
    padding: 6px 10px;
    min-height: 20px;
    selection-background-color: {{color.canon.cyan}};
    selection-color: {{color.canon.onAccent}};
    font-family: "SF Mono", "Menlo", "Consolas", monospace;
    font-size: 13px;
}
QLineEdit:focus {
    border-color: {{color.canon.aqua}};
}
QScrollArea {
    background: transparent;
    border: none;
}
QScrollBar:vertical {
    background: transparent;
    width: 12px;
    margin: 8px 2px 8px 2px;
    border-radius: 6px;
}
QScrollBar::handle:vertical {
    background: {{color.canon.lineHi}};
    border-radius: 5px;
    min-height: 34px;
}
QScrollBar::add-line:vertical,
QScrollBar::sub-line:vertical {
    height: 0px;
}
)";

[[maybe_unused]] void applyComboHeight(QComboBox* combo)
{
    const int minHeight = qMax(combo->sizeHint().height(),
                               combo->fontMetrics().height() + 12);
    combo->setMinimumHeight(minHeight);
}

QFrame* makePanel(const QString& objectName, QWidget* parent = nullptr)
{
    auto* frame = new QFrame(parent);
    frame->setObjectName(objectName);
    frame->setFrameShape(QFrame::StyledPanel);
    frame->setAttribute(Qt::WA_StyledBackground, true);
    return frame;
}

QLabel* makePanelTitle(const QString& text, QWidget* parent = nullptr)
{
    auto* label = new QLabel(text, parent);
    label->setObjectName(QStringLiteral("PanelTitle"));
    return label;
}

[[maybe_unused]] QLabel* makeServiceTitle(const QString& text, QWidget* parent = nullptr)
{
    auto* label = new QLabel(text, parent);
    label->setObjectName(QStringLiteral("ServiceTitle"));
    return label;
}

QLabel* makeMutedLabel(const QString& text, QWidget* parent = nullptr)
{
    auto* label = new QLabel(text, parent);
    label->setObjectName(QStringLiteral("MutedLabel"));
    return label;
}

QFrame* makeSeparator(QWidget* parent = nullptr)
{
    auto* separator = new QFrame(parent);
    separator->setObjectName(QStringLiteral("PanelSeparator"));
    separator->setFrameShape(QFrame::NoFrame);
    separator->setAttribute(Qt::WA_StyledBackground, true);
    return separator;
}

QFrame* makeStatusDivider(QWidget* parent = nullptr)
{
    auto* divider = new QFrame(parent);
    divider->setObjectName(QStringLiteral("StatusSegmentDivider"));
    divider->setFrameShape(QFrame::NoFrame);
    divider->setAttribute(Qt::WA_StyledBackground, true);
    return divider;
}

QLabel* makeStatusPill(const QString& accessibleName, QWidget* parent = nullptr)
{
    auto* pill = new QLabel(parent);
    pill->setObjectName(QStringLiteral("StatusPill"));
    pill->setTextFormat(Qt::RichText);
    pill->setAccessibleName(accessibleName);
    pill->setAlignment(Qt::AlignCenter);
    pill->setMinimumHeight(28);
    pill->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    return pill;
}

QWidget* makeStatusColumn(const QString& title, QLabel* valueLabel, QWidget* parent = nullptr)
{
    auto* column = new QWidget(parent);
    column->setObjectName(QStringLiteral("StatusColumn"));
    auto* layout = new QVBoxLayout(column);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    auto* titleLabel = new QLabel(title, column);
    titleLabel->setObjectName(QStringLiteral("StatusColumnTitle"));
    layout->addWidget(titleLabel);
    layout->addWidget(valueLabel);
    return column;
}

QPixmap makeProtocolIconPixmap(const QString& label, bool enabled)
{
    constexpr int kSize = 56;
    QPixmap pixmap(kSize, kSize);
    pixmap.fill(Qt::transparent);

    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::TextAntialiasing);

    const QRectF bounds(0.5, 0.5, kSize - 1.0, kSize - 1.0);
    QPainterPath clipPath;
    clipPath.addRoundedRect(bounds, 10.0, 10.0);

    painter.fillPath(clipPath, QColor(enabled ? QStringLiteral("#071321")
                                              : QStringLiteral("#262b31")));
    painter.save();
    painter.setClipPath(clipPath);

    const QPixmap logo(QStringLiteral(":/icon.png"));
    if (enabled && !logo.isNull()) {
        const QPixmap scaledLogo = logo.scaled(kSize, kSize,
                                               Qt::KeepAspectRatioByExpanding,
                                               Qt::SmoothTransformation);
        const QRect targetRect(0, 0, kSize, kSize);
        const QRect sourceRect((scaledLogo.width() - kSize) / 2,
                               (scaledLogo.height() - kSize) / 2,
                               kSize,
                               kSize);
        painter.setOpacity(0.34);
        painter.drawPixmap(targetRect, scaledLogo, sourceRect);
        painter.setOpacity(1.0);
    } else {
        QFont fallbackFont = painter.font();
        fallbackFont.setBold(true);
        fallbackFont.setPointSize(28);
        painter.setFont(fallbackFont);
        painter.setOpacity(enabled ? 1.0 : 0.22);
        painter.setPen(QColor(enabled ? QStringLiteral("#6fcde8")
                                      : QStringLiteral("#a5adb5")));
        painter.drawText(bounds, Qt::AlignCenter, QStringLiteral("A"));
        painter.setOpacity(1.0);
    }

    painter.fillRect(pixmap.rect(),
                     QColor(enabled ? 5 : 29,
                            enabled ? 12 : 32,
                            enabled ? 22 : 36,
                            enabled ? 88 : 70));
    painter.restore();

    painter.setPen(QPen(QColor(enabled ? QStringLiteral("#31455c")
                                      : QStringLiteral("#454d55")),
                        1.0));
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(clipPath);

    QFont labelFont = painter.font();
    labelFont.setBold(true);
    labelFont.setPointSize(label.size() <= 3 ? 12 : 9);
    QFontMetrics metrics(labelFont);
    while (metrics.horizontalAdvance(label) > kSize - 8 && labelFont.pointSize() > 7) {
        labelFont.setPointSize(labelFont.pointSize() - 1);
        metrics = QFontMetrics(labelFont);
    }

    painter.setFont(labelFont);
    const QRect textRect = pixmap.rect().adjusted(3, 0, -3, 0);
    painter.setPen(QColor(0, 0, 0, enabled ? 185 : 120));
    painter.drawText(textRect.translated(0, 1), Qt::AlignCenter, label);
    painter.setPen(QColor(enabled ? QStringLiteral("#eef8ff")
                                  : QStringLiteral("#8f989f")));
    painter.drawText(textRect, Qt::AlignCenter, label);

    return pixmap;
}

[[maybe_unused]] QLabel* makeProtocolIconLabel(const QString& protocol, bool enabled, QWidget* parent = nullptr)
{
    auto* label = new QLabel(parent);
    label->setObjectName(QStringLiteral("ProtocolIcon"));
    label->setPixmap(makeProtocolIconPixmap(protocol, enabled));
    label->setAlignment(Qt::AlignCenter);
    label->setEnabled(enabled);
    label->setAccessibleName(QObject::tr("%1 waveform icon").arg(protocol));
    return label;
}

QPixmap makeWaveformDocumentPixmap()
{
    QPixmap pixmap(56, 56);
    pixmap.fill(Qt::transparent);

    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);

    const QColor borderColor(QStringLiteral("#7f90a3"));
    const QColor fillColor(QStringLiteral("#0b1625"));
    const QColor foldColor(QStringLiteral("#142235"));
    const QColor waveColor(QStringLiteral("#9aaec2"));

    QPainterPath pagePath;
    pagePath.moveTo(14.0, 6.0);
    pagePath.lineTo(35.0, 6.0);
    pagePath.lineTo(46.0, 17.0);
    pagePath.lineTo(46.0, 50.0);
    pagePath.lineTo(14.0, 50.0);
    pagePath.closeSubpath();

    painter.setPen(QPen(borderColor, 1.8));
    painter.setBrush(fillColor);
    painter.drawPath(pagePath);

    QPainterPath foldPath;
    foldPath.moveTo(35.0, 6.0);
    foldPath.lineTo(35.0, 17.0);
    foldPath.lineTo(46.0, 17.0);
    foldPath.closeSubpath();

    painter.setBrush(foldColor);
    painter.drawPath(foldPath);

    QPainterPath wavePath;
    wavePath.moveTo(20.0, 33.0);
    wavePath.lineTo(25.0, 33.0);
    wavePath.lineTo(28.0, 25.0);
    wavePath.lineTo(32.0, 41.0);
    wavePath.lineTo(36.0, 29.0);
    wavePath.lineTo(40.0, 33.0);

    painter.setPen(QPen(waveColor, 2.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(wavePath);

    return pixmap;
}

void setPillText(QLabel* pill, const QString& text)
{
    if (!pill) {
        return;
    }
    pill->setText(text.toHtmlEscaped());
}

int installedWaveformActionButtonWidth(const QPushButton* first,
                                       const QPushButton* second)
{
    return std::max({
        kInstalledWaveformActionButtonMinWidth,
        first ? first->sizeHint().width() : 0,
        second ? second->sizeHint().width() : 0
    });
}

// Width a row action button needs once kWaveformsDialogStyle applies (bold
// text, 14 px side padding, 1 px border). Rows are sized while detached, so
// sizeHint() still measures the unstyled button and clips longer labels.
int styledWaveformActionButtonWidth(const QPushButton* button)
{
    if (!button) {
        return 0;
    }
    QFont font = button->font();
    font.setWeight(QFont::DemiBold);
    constexpr int kStylePaddingAndBorder = (14 + 1) * 2;
    constexpr int kSlack = 6;
    return QFontMetrics(font).horizontalAdvance(button->text())
        + kStylePaddingAndBorder + kSlack;
}

int installedWaveformTypeBadgeWidth(const QLabel* label,
                                    const QString& first,
                                    const QString& second)
{
    if (!label) {
        return kInstalledWaveformTypeBadgeMinWidth;
    }

    const QFontMetrics metrics(label->font());
    const int textWidth = std::max(metrics.horizontalAdvance(first),
                                   metrics.horizontalAdvance(second));
    return std::max(kInstalledWaveformTypeBadgeMinWidth,
                    textWidth + kInstalledWaveformTypeBadgeHorizontalPadding);
}

QWidget* makeEmptyWaveformsState(QWidget* parent = nullptr)
{
    auto* state = new QWidget(parent);
    state->setAccessibleName(QObject::tr("No radio waveforms installed"));
    auto* layout = new QVBoxLayout(state);
    layout->setContentsMargins(12, 18, 12, 18);
    layout->setSpacing(6);
    layout->setAlignment(Qt::AlignCenter);

    auto* icon = new QLabel(state);
    icon->setObjectName(QStringLiteral("EmptyStateIcon"));
    icon->setPixmap(makeWaveformDocumentPixmap());
    icon->setAlignment(Qt::AlignCenter);
    icon->setAccessibleName(QObject::tr("Waveform empty state icon"));
    layout->addWidget(icon, 0, Qt::AlignHCenter);
    layout->addSpacing(6);

    auto* text = new QLabel(QObject::tr("No radio waveforms installed"), state);
    text->setObjectName(QStringLiteral("EmptyStateText"));
    text->setAlignment(Qt::AlignCenter);
    text->setAccessibleName(QObject::tr("No radio waveforms installed"));
    layout->addWidget(text, 0, Qt::AlignHCenter);
    layout->addSpacing(4);

    auto* subtext = new QLabel(QObject::tr("Use Install... to add waveforms to your radio."), state);
    subtext->setObjectName(QStringLiteral("EmptyStateSubtext"));
    subtext->setAlignment(Qt::AlignCenter);
    subtext->setWordWrap(true);
    subtext->setAccessibleName(QObject::tr("Install radio waveforms hint"));
    // Keep the wrapping width consistent with the layout's height-for-width calculation.
    layout->addWidget(subtext);

    return state;
}

void showDockerWfpNotReadyDialog(QWidget* parent, const QString& statusText)
{
    ScopedChildWidget<CanonMessageBox> box(
        QObject::tr("Docker Waveform Unavailable"),
        QObject::tr("AetherSDR can upload a Docker waveform image only when the radio "
                    "supports the Waveform Processor and reports WFP ON and READY."),
        parent);
    box.get()->setInformativeText(
        QObject::tr("Current status: %1.\n\n"
                    "Use Install > Legacy Waveform (.ssdr_waveform)... for classic packages.")
            .arg(statusText));
    box.get()->setDefaultButton(box.get()->addButton(QObject::tr("OK"),
                                                     CanonMessageBox::Role::Accept));
    box.get()->exec();
}

bool confirmRadioWaveformRemoval(QWidget* parent, const QString& name, bool isContainer)
{
    const QString title = isContainer
        ? QObject::tr("Remove Docker Container")
        : QObject::tr("Uninstall Radio Waveform");
    const QString question = isContainer
        ? QObject::tr("Remove the Docker container \"%1\" from the radio?").arg(name)
        : QObject::tr("Uninstall the waveform \"%1\" from the radio?").arg(name);
    const QString confirmText = isContainer
        ? QObject::tr("Remove")
        : QObject::tr("Uninstall");

    const QPointer<QWidget> parentGuard(parent);
    ScopedChildWidget<CanonMessageBox> box(title, question, parent);
    if (isTailnetShimWaveform(name, isContainer)) {
        box.get()->setInformativeText(
            QObject::tr("This takes the radio off your tailnet, and any remote session ends.\n\n%1")
                .arg(TailnetShimDialog::offTailnetWarning()));
    }
    // Return keeps the waveform; removing it takes a click.
    box.get()->setDefaultButton(box.get()->addButton(QObject::tr("Cancel"),
                                                     CanonMessageBox::Role::Reject));
    QPushButton* confirm = box.get()->addButton(confirmText, CanonMessageBox::Role::Destructive);
    box.get()->exec();
    return parentGuard && box && box.get()->clickedButton() == confirm;
}

void showWaveformInstallResultDialog(QWidget* parent,
                                     const QString& title,
                                     const QString& messageText)
{
    ScopedChildWidget<CanonMessageBox> box(title, messageText, parent);
    box.get()->setDefaultButton(box.get()->addButton(QObject::tr("OK"),
                                                     CanonMessageBox::Role::Accept));
    box.get()->exec();
}

// The canon look for the download and install progress windows, as the NR2
// wisdom window's: canon ink, and the bar in the brand gradient.
constexpr const char* kProgressStyle = R"(
QWidget { color: {{color.canon.inkSoft}}; background: transparent; }
QLabel#waveformProgressTitle { color: {{color.canon.ink}}; font-size: 16px; font-weight: bold; }
QProgressBar {
    text-align: center; font-size: 12px; font-weight: bold; color: {{color.canon.ink}};
    background: {{color.canon.nested}}; border: 1px solid {{color.canon.line}}; border-radius: 4px;
}
QProgressBar::chunk { background: {{color.brand.gradient}}; border-radius: 3px; }
QPushButton {
    color: {{color.canon.cyan}}; background: {{color.canon.control}};
    border: 1px solid {{color.canon.lineHi}}; border-radius: 4px; padding: 6px 16px; font-weight: bold;
}
QPushButton:hover { background: {{color.canon.nested}}; color: {{color.canon.aqua}}; }
QPushButton:focus { border-color: {{color.canon.aqua}}; }
)";

// A progress window in the canon style: a title, a line of text, a bar and
// Cancel (which, like Escape or the corner button, rejects it).
struct CanonProgress {
    CanonWindow* window{nullptr};
    QLabel* label{nullptr};
    QProgressBar* bar{nullptr};
    QPushButton* cancel{nullptr};
};

CanonProgress makeCanonProgress(const QString& title, const QString& text, QWidget* parent)
{
    CanonProgress p;
    p.window = new CanonWindow(title, parent);
    p.window->setWindowModality(Qt::WindowModal);
    p.window->setMinimumWidth(460);
    applyCanonSheet(p.window->bodyWidget(), [] { return QString::fromLatin1(kProgressStyle); });
    auto* root = new QVBoxLayout(p.window->bodyWidget());
    root->setContentsMargins(28, 26, 28, 22);
    root->setSpacing(12);
    auto* heading = new QLabel(title);
    heading->setObjectName(QStringLiteral("waveformProgressTitle"));
    heading->setTextFormat(Qt::PlainText);
    root->addWidget(heading);
    p.label = new QLabel(text);
    p.label->setTextFormat(Qt::PlainText);
    p.label->setWordWrap(true);
    root->addWidget(p.label);
    p.bar = new QProgressBar;
    p.bar->setRange(0, 100);
    p.bar->setValue(0);
    root->addWidget(p.bar);
    auto* buttons = new QHBoxLayout;
    buttons->addStretch();
    p.cancel = new QPushButton(QObject::tr("Cancel"));
    buttons->addWidget(p.cancel);
    root->addLayout(buttons);
    QObject::connect(p.cancel, &QPushButton::clicked, p.window, &QDialog::reject);
    return p;
}

} // namespace

WaveformsDialog::WaveformsDialog(RadioModel* model, QWidget* parent)
    : CanonWindow(tr("Waveforms"), parent)
    , m_radioModel(model)
{
    theme::setContainer(this, QStringLiteral("dialog/waveforms"));
    setMinimumSize(900, 660);
    resize(980, 720);
    // A tool window that holds lists: keep it resizable from every edge, as
    // the frameless main window is (CanonWindow itself only moves).
    FramelessResizer::install(this);
    bodyWidget()->setObjectName(QStringLiteral("waveformsBody"));
    applyCanonSheet(bodyWidget(), [] {
        return QString::fromLatin1(kWaveformsDialogStyle) + canonIndicatorRules();
    });

    auto* root = new QVBoxLayout(bodyWidget());
    root->setSpacing(12);
    root->setContentsMargins(22, 18, 22, 20);

    // Canon header in place of a title bar: the title in ink over a hairline.
    // The right margin keeps it clear of CanonWindow's corner close button.
    auto* windowTitleLabel = new QLabel(tr("Waveforms"), bodyWidget());
    windowTitleLabel->setObjectName(QStringLiteral("WaveformsWindowTitle"));
    windowTitleLabel->setAccessibleName(tr("Waveforms"));
    windowTitleLabel->setContentsMargins(0, 0, 40, 0);
    root->addWidget(windowTitleLabel);
    auto* headerRule = new QFrame(bodyWidget());
    headerRule->setObjectName(QStringLiteral("WaveformsHeaderRule"));
    root->addWidget(headerRule);

    // Radio and WFP capability/status strip.
    auto* statusFrame = makePanel(QStringLiteral("WaveformsStatusFrame"), bodyWidget());
    auto* statusRow = new QHBoxLayout(statusFrame);
    statusRow->setContentsMargins(18, 12, 18, 12);
    statusRow->setSpacing(22);

    auto* radioColumn = new QWidget(statusFrame);
    radioColumn->setObjectName(QStringLiteral("StatusColumn"));
    auto* radioLayout = new QVBoxLayout(radioColumn);
    radioLayout->setContentsMargins(0, 0, 0, 0);
    radioLayout->setSpacing(4);

    auto* radioTitle = new QLabel(tr("Connected Radio"), radioColumn);
    radioTitle->setObjectName(QStringLiteral("StatusColumnTitle"));
    radioLayout->addWidget(radioTitle);

    m_connectedRadioNameLabel = new QLabel(radioColumn);
    m_connectedRadioNameLabel->setObjectName(QStringLiteral("ConnectedRadioName"));
    m_connectedRadioNameLabel->setAccessibleName(tr("Connected radio model"));
    radioLayout->addWidget(m_connectedRadioNameLabel);

    m_connectedRadioSerialLabel = new QLabel(radioColumn);
    m_connectedRadioSerialLabel->setObjectName(QStringLiteral("ConnectedRadioSerial"));
    m_connectedRadioSerialLabel->setAccessibleName(tr("Connected radio serial number"));
    radioLayout->addWidget(m_connectedRadioSerialLabel);

    statusRow->addWidget(radioColumn, 1);
    statusRow->addWidget(makeStatusDivider(statusFrame));

    m_wfpSupportPill = makeStatusPill(tr("Radio waveform processor support"), statusFrame);
    m_wfpSupportPill->setObjectName(QStringLiteral("CapabilityPill"));
    m_wfpPowerPill = makeStatusPill(tr("Waveform processor power status"), statusFrame);
    m_wfpReadyPill = makeStatusPill(tr("Waveform processor ready status"), statusFrame);
    m_wfpIpPill = makeStatusPill(tr("Waveform processor IP address"), statusFrame);
    statusRow->addWidget(makeStatusColumn(tr("WFP Support"), m_wfpSupportPill, statusFrame), 1);
    statusRow->addWidget(makeStatusDivider(statusFrame));
    statusRow->addWidget(makeStatusColumn(tr("WFP Power"), m_wfpPowerPill, statusFrame), 1);
    statusRow->addWidget(makeStatusDivider(statusFrame));
    statusRow->addWidget(makeStatusColumn(tr("WFP Ready"), m_wfpReadyPill, statusFrame), 1);
    statusRow->addWidget(makeStatusDivider(statusFrame));
    statusRow->addWidget(makeStatusColumn(tr("WFP IP"), m_wfpIpPill, statusFrame), 1);

    root->addWidget(statusFrame);

    auto* contentRow = new QHBoxLayout;
    contentRow->setSpacing(10);
    root->addLayout(contentRow, 1);

    // Local digital-voice services live in AetherModem. The old constructor
    // block remains compile-checked temporarily, but creates no duplicate
    // controls in the Waveforms window.
    if constexpr (kShowLocalDigitalVoiceControls) {
    const DStarConfiguration initialDStarConfiguration =
        m_radioModel->dstarModel().configuration(m_radioModel->callsign());
    auto* dstarFrame = makePanel(QStringLiteral("localDigitalVoicePanel"), bodyWidget());
    dstarFrame->setMinimumWidth(410);
    auto* localRoot = new QVBoxLayout(dstarFrame);
    localRoot->setContentsMargins(18, 18, 18, 18);
    localRoot->setSpacing(14);

    auto* localHeader = new QHBoxLayout;
    localHeader->addWidget(makePanelTitle(tr("Local Digital Voice"), dstarFrame));
    localHeader->addStretch();
    localRoot->addLayout(localHeader);

    auto* localServicesScroll = new QScrollArea(dstarFrame);
    localServicesScroll->setWidgetResizable(true);
    localServicesScroll->setFrameShape(QFrame::NoFrame);
    localServicesScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    localServicesScroll->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

    auto* localServicesScrollContent = new QWidget(localServicesScroll);
    localServicesScrollContent->setObjectName(QStringLiteral("LocalServicesScrollContent"));
    auto* localServicesScrollLayout = new QHBoxLayout(localServicesScrollContent);
    localServicesScrollLayout->setContentsMargins(0, 0, 0, 0);
    localServicesScrollLayout->setSpacing(0);

    auto* localServicesList = new QWidget(localServicesScrollContent);
    localServicesList->setObjectName(QStringLiteral("LocalServicesList"));
    auto* localServicesLayout = new QVBoxLayout(localServicesList);
    localServicesLayout->setContentsMargins(0, 0, 0, 0);
    localServicesLayout->setSpacing(14);
    localServicesScrollLayout->addWidget(localServicesList, 1);
    localServicesScrollLayout->addSpacing(kLocalServicesScrollbarGutter);

    auto* dstarServiceCard = makePanel(
        QStringLiteral("LocalDigitalVoiceServiceCard"), localServicesList);
    dstarServiceCard->setMinimumHeight(kDStarServiceCardMinHeight);
    auto* dstarOuter = new QHBoxLayout(dstarServiceCard);
    dstarOuter->setContentsMargins(0, 0, 0, 0);
    dstarOuter->setSpacing(0);

    auto* activeStrip = makePanel(QStringLiteral("ActiveServiceStrip"), dstarServiceCard);
    dstarOuter->addWidget(activeStrip);

    auto* dstarBody = new QWidget(dstarServiceCard);
    dstarBody->setObjectName(QStringLiteral("LocalServiceBody"));
    auto* dstarRoot = new QVBoxLayout(dstarBody);
    dstarRoot->setContentsMargins(16, 14, 16, 14);
    dstarRoot->setSpacing(10);
    dstarOuter->addWidget(dstarBody, 1);

    auto* dstarHeader = new QHBoxLayout;
    dstarHeader->setSpacing(12);

    dstarHeader->addWidget(makeProtocolIconLabel(tr("D-STAR"), true, dstarBody),
                           0,
                           Qt::AlignTop);

    auto* dstarTitleColumn = new QVBoxLayout;
    dstarTitleColumn->setContentsMargins(0, 0, 0, 0);
    dstarTitleColumn->setSpacing(3);
    auto* dstarTitle = makeServiceTitle(tr("Digital Voice"), dstarBody);
    dstarTitleColumn->addWidget(dstarTitle);

    auto* backendValue = new QLabel(
        tr("D-STAR - %1").arg(DigitalVoiceWaveformSettings::backendLabel(
            DigitalVoiceWaveformSettings::Backend::ThumbDv)),
        dstarBody);
    backendValue->setObjectName(QStringLiteral("ServiceSubtitle"));
    backendValue->setAccessibleName(tr("Digital voice mode and vocoder backend"));
    backendValue->setTextInteractionFlags(Qt::TextSelectableByMouse);
    dstarTitleColumn->addWidget(backendValue);
    dstarHeader->addLayout(dstarTitleColumn, 1);

    m_dstarStatusLabel = new QLabel(dstarBody);
    m_dstarStatusLabel->setObjectName(QStringLiteral("digitalVoiceWaveformStatus"));
    m_dstarStatusLabel->setAccessibleName(tr("Digital voice service status"));
    m_dstarStatusLabel->setTextFormat(Qt::RichText);
    m_dstarStatusLabel->setAlignment(Qt::AlignCenter);
    m_dstarStatusLabel->setFixedHeight(kDStarStatusHeight);
    m_dstarStatusLabel->setFixedWidth(kDStarControlWidth);
    m_dstarStatusLabel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

    m_dstarStartStopBtn = new QPushButton;
    m_dstarStartStopBtn->setObjectName(QStringLiteral("digitalVoiceWaveformStartStop"));
    m_dstarStartStopBtn->setAccessibleName(tr("Start or stop digital voice service"));
    m_dstarStartStopBtn->setFixedWidth(kDStarControlWidth);
    m_dstarStartStopBtn->setFixedHeight(kDStarButtonHeight);
    m_dstarStartStopBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    connect(m_dstarStartStopBtn, &QPushButton::clicked,
            this, &WaveformsDialog::onDStarStartStopClicked);

    auto* dstarControlWidget = new QWidget(dstarBody);
    dstarControlWidget->setObjectName(QStringLiteral("DStarControlColumn"));
    dstarControlWidget->setFixedWidth(kDStarControlWidth);
    dstarControlWidget->setMinimumHeight(kDStarStatusHeight
                                         + kDStarControlSpacing
                                         + kDStarButtonHeight);
    dstarControlWidget->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    auto* dstarControlColumn = new QVBoxLayout(dstarControlWidget);
    dstarControlColumn->setContentsMargins(0, 0, 0, 0);
    dstarControlColumn->setSpacing(kDStarControlSpacing);
    dstarControlColumn->addWidget(m_dstarStatusLabel);
    dstarControlColumn->addWidget(m_dstarStartStopBtn);
    dstarHeader->addWidget(dstarControlWidget, 0, Qt::AlignTop);
    dstarRoot->addLayout(dstarHeader);

    m_dstarDetailLabel = new QLabel(dstarBody);
    m_dstarDetailLabel->setObjectName(QStringLiteral("digitalVoiceWaveformDetail"));
    m_dstarDetailLabel->setAccessibleName(tr("Digital voice service detail"));
    m_dstarDetailLabel->setTextFormat(Qt::PlainText);
    m_dstarDetailLabel->setWordWrap(true);
    m_dstarDetailLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_dstarDetailLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    m_dstarDetailLabel->hide();
    dstarRoot->addWidget(m_dstarDetailLabel);

    m_dstarAutoStartCheck = new QCheckBox(tr("Auto-start"));
    m_dstarAutoStartCheck->setObjectName(QStringLiteral("digitalVoiceWaveformAutoStart"));
    m_dstarAutoStartCheck->setAccessibleName(tr("Auto-start digital voice service"));
    m_dstarAutoStartCheck->setChecked(initialDStarConfiguration.autoStart);
    connect(m_dstarAutoStartCheck, &QCheckBox::toggled,
            this, &WaveformsDialog::saveDStarSettings);
    dstarRoot->addWidget(m_dstarAutoStartCheck);

    dstarRoot->addWidget(makeSeparator(dstarBody));

    m_dstarSerialLabel = new QLabel(tr("ThumbDV device"));
    m_dstarSerialLabel->setObjectName(QStringLiteral("SectionLabel"));
    dstarRoot->addWidget(m_dstarSerialLabel);

    m_dstarSerialRow = new QWidget;
    m_dstarSerialRow->setObjectName(QStringLiteral("DStarSerialRow"));
    auto* serialLayout = new QHBoxLayout(m_dstarSerialRow);
    serialLayout->setContentsMargins(0, 0, 0, 0);
    serialLayout->setSpacing(6);
    m_dstarSerialCombo = new QComboBox;
    m_dstarSerialCombo->setEditable(true);
    m_dstarSerialCombo->setInsertPolicy(QComboBox::NoInsert);
    m_dstarSerialCombo->setObjectName(QStringLiteral("dstarThumbDvSerialPort"));
    m_dstarSerialCombo->setAccessibleName(tr("ThumbDV serial port"));
    m_dstarSerialCombo->setMinimumWidth(0);
    m_dstarSerialCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_dstarSerialCombo->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    applyComboHeight(m_dstarSerialCombo);
    m_dstarSerialLabel->setBuddy(m_dstarSerialCombo);
#if defined(Q_OS_WIN)
    m_dstarSerialCombo->lineEdit()->setPlaceholderText(tr("COM3"));
#elif defined(Q_OS_MACOS)
    m_dstarSerialCombo->lineEdit()->setPlaceholderText(tr("/dev/cu.usbserial-*"));
#else
    m_dstarSerialCombo->lineEdit()->setPlaceholderText(tr("/dev/ttyUSB0"));
#endif
    populateDStarSerialPorts(initialDStarConfiguration.serialPort);
    connect(m_dstarSerialCombo, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &WaveformsDialog::saveDStarSettings);
    connect(m_dstarSerialCombo->lineEdit(), &QLineEdit::editingFinished,
            this, &WaveformsDialog::saveDStarSettings);
    serialLayout->addWidget(m_dstarSerialCombo, 1);
    m_dstarSerialMenuBtn = new QToolButton;
    m_dstarSerialMenuBtn->setObjectName(QStringLiteral("ThumbDvDeviceMenu"));
    m_dstarSerialMenuBtn->setArrowType(Qt::DownArrow);
    m_dstarSerialMenuBtn->setAccessibleName(tr("Open ThumbDV device choices"));
    m_dstarSerialMenuBtn->setToolTip(tr("Open ThumbDV device choices"));
    m_dstarSerialMenuBtn->setMinimumHeight(m_dstarSerialCombo->minimumHeight());
    m_dstarSerialMenuBtn->setFixedWidth(m_dstarSerialCombo->minimumHeight());
    connect(m_dstarSerialMenuBtn, &QToolButton::clicked,
            m_dstarSerialCombo, qOverload<>(&QComboBox::showPopup));
    serialLayout->addWidget(m_dstarSerialMenuBtn);
    m_dstarSerialRefreshBtn = new QPushButton(tr("Refresh"));
    m_dstarSerialRefreshBtn->setAccessibleName(tr("Refresh ThumbDV serial ports"));
    m_dstarSerialRefreshBtn->setMinimumHeight(m_dstarSerialCombo->minimumHeight());
    connect(m_dstarSerialRefreshBtn, &QPushButton::clicked, this, [this] {
        if (m_radioModel) {
            m_radioModel->dstarModel().refreshSerialDevices();
        }
    });
    serialLayout->addWidget(m_dstarSerialRefreshBtn);
    dstarRoot->addWidget(m_dstarSerialRow);

    m_dstarAdvancedBtn = new QToolButton;
    m_dstarAdvancedBtn->setObjectName(QStringLiteral("DStarAdvancedButton"));
    m_dstarAdvancedBtn->setText(tr("Advanced"));
    m_dstarAdvancedBtn->setAccessibleName(tr("Show advanced D-STAR waveform settings"));
    m_dstarAdvancedBtn->setCheckable(true);
    m_dstarAdvancedBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_dstarAdvancedBtn->setChecked(
        !initialDStarConfiguration.executablePath.trimmed().isEmpty());
    m_dstarAdvancedBtn->setArrowType(
        m_dstarAdvancedBtn->isChecked() ? Qt::DownArrow : Qt::RightArrow);
    dstarRoot->addWidget(m_dstarAdvancedBtn);

    m_dstarAdvancedPanel = new QWidget(dstarBody);
    m_dstarAdvancedPanel->setObjectName(QStringLiteral("DStarAdvancedPanel"));
    auto* advancedLayout = new QVBoxLayout(m_dstarAdvancedPanel);
    advancedLayout->setContentsMargins(0, 0, 0, 0);
    advancedLayout->setSpacing(4);

    auto* routingLabel = new QLabel(tr("Station and routing"));
    routingLabel->setObjectName(QStringLiteral("SectionLabel"));
    advancedLayout->addWidget(routingLabel);

    auto* routingGrid = new QGridLayout;
    routingGrid->setContentsMargins(0, 0, 0, 8);
    routingGrid->setHorizontalSpacing(8);
    routingGrid->setVerticalSpacing(6);

    auto makeRoutingEdit = [this](const QString& value,
                                  int maximumLength,
                                  const QString& accessibleName,
                                  bool allowSpaces,
                                  bool allowLeadingSlash = false) {
        auto* edit = new QLineEdit(value);
        edit->setMaxLength(maximumLength);
        edit->setMinimumHeight(kWaveformInputMinHeight);
        edit->setAccessibleName(accessibleName);
        const QString characters = allowSpaces
            ? QStringLiteral("A-Za-z0-9 ")
            : QStringLiteral("A-Za-z0-9");
        const QString pattern = allowLeadingSlash
            ? QStringLiteral("^/?[%1]{0,%2}$").arg(characters).arg(maximumLength)
            : QStringLiteral("^[%1]{0,%2}$").arg(characters).arg(maximumLength);
        edit->setValidator(new QRegularExpressionValidator(
            QRegularExpression(pattern),
            edit));
        connect(edit, &QLineEdit::editingFinished, this, [this, edit, maximumLength] {
            const QString normalized =
                DigitalVoiceWaveformSettings::normalizeCallsign(edit->text(), maximumLength);
            if (edit->text() != normalized) {
                const QSignalBlocker blocker(edit);
                edit->setText(normalized);
            }
            saveDStarSettings();
        });
        return edit;
    };

    const QString initialMyCall = initialDStarConfiguration.myCall;
    m_dstarMyCallEdit = makeRoutingEdit(initialMyCall, 8, tr("D-STAR MYCALL"), false);
    m_dstarMyCallEdit->setObjectName(QStringLiteral("dstarMyCall"));
    m_dstarMyCallSuffixEdit = makeRoutingEdit(
        initialDStarConfiguration.myCallSuffix, 4, tr("D-STAR MYCALL suffix"), false);
    m_dstarMyCallSuffixEdit->setObjectName(QStringLiteral("dstarMyCallSuffix"));
    m_dstarUrCallEdit = makeRoutingEdit(
        initialDStarConfiguration.urCall, 8, tr("D-STAR URCALL"), true, true);
    m_dstarUrCallEdit->setObjectName(QStringLiteral("dstarUrCall"));
    m_dstarRpt1Edit = makeRoutingEdit(
        initialDStarConfiguration.rpt1, 8, tr("D-STAR RPT1"), true);
    m_dstarRpt1Edit->setObjectName(QStringLiteral("dstarRpt1"));
    m_dstarRpt2Edit = makeRoutingEdit(
        initialDStarConfiguration.rpt2, 8, tr("D-STAR RPT2"), true);
    m_dstarRpt2Edit->setObjectName(QStringLiteral("dstarRpt2"));
    m_dstarMessageEdit = new QLineEdit(initialDStarConfiguration.message);
    m_dstarMessageEdit->setObjectName(QStringLiteral("dstarMessage"));
    m_dstarMessageEdit->setMaxLength(20);
    m_dstarMessageEdit->setMinimumHeight(kWaveformInputMinHeight);
    m_dstarMessageEdit->setAccessibleName(tr("D-STAR message"));
    m_dstarMessageEdit->setValidator(new QRegularExpressionValidator(
        QRegularExpression(QStringLiteral("^[\\x20-\\x7B\\x7D-\\x7E]{0,20}$")),
        m_dstarMessageEdit));
    connect(m_dstarMessageEdit, &QLineEdit::editingFinished,
            this, &WaveformsDialog::saveDStarSettings);

    auto addRoutingRow = [routingGrid](int row,
                                      const QString& text,
                                      QLineEdit* edit,
                                      int columnSpan = 3) {
        auto* label = new QLabel(text);
        label->setBuddy(edit);
        routingGrid->addWidget(label, row, 0);
        routingGrid->addWidget(edit, row, 1, 1, columnSpan);
    };
    auto* myCallLabel = new QLabel(tr("MYCALL"));
    myCallLabel->setBuddy(m_dstarMyCallEdit);
    routingGrid->addWidget(myCallLabel, 0, 0);
    routingGrid->addWidget(m_dstarMyCallEdit, 0, 1);
    auto* suffixLabel = new QLabel(tr("Suffix"));
    suffixLabel->setBuddy(m_dstarMyCallSuffixEdit);
    routingGrid->addWidget(suffixLabel, 0, 2);
    routingGrid->addWidget(m_dstarMyCallSuffixEdit, 0, 3);
    addRoutingRow(1, tr("URCALL"), m_dstarUrCallEdit);
    addRoutingRow(2, tr("RPT1"), m_dstarRpt1Edit);
    addRoutingRow(3, tr("RPT2"), m_dstarRpt2Edit);
    addRoutingRow(4, tr("Message"), m_dstarMessageEdit);
    routingGrid->setColumnStretch(1, 1);
    routingGrid->setColumnStretch(3, 1);
    advancedLayout->addLayout(routingGrid);

    auto* exeRow = new QWidget;
    exeRow->setObjectName(QStringLiteral("DStarExecutableRow"));
    auto* exeLayout = new QHBoxLayout(exeRow);
    exeLayout->setContentsMargins(0, 0, 0, 0);
    exeLayout->setSpacing(6);
    m_dstarExecutableEdit = new QLineEdit(initialDStarConfiguration.executablePath);
    m_dstarExecutableEdit->setObjectName(QStringLiteral("digitalVoiceWaveformExecutable"));
    m_dstarExecutableEdit->setAccessibleName(tr("Digital voice service executable"));
    m_dstarExecutableEdit->setMinimumHeight(kWaveformInputMinHeight);
    m_dstarExecutableEdit->setMinimumWidth(0);
    m_dstarExecutableEdit->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    const QString defaultExecutablePath = DigitalVoiceWaveformProcess::defaultExecutablePath();
    const QString defaultExecutableName = QFileInfo(defaultExecutablePath).fileName();
    m_dstarExecutableEdit->setPlaceholderText(
        tr("Default: %1").arg(defaultExecutableName.isEmpty()
            ? defaultExecutablePath
            : defaultExecutableName));
    auto updateExecutableHint = [this, defaultExecutablePath](const QString& path) {
        const QString trimmed = path.trimmed();
        const QString hint = trimmed.isEmpty()
            ? tr("Leave blank to use the default executable: %1").arg(defaultExecutablePath)
            : trimmed;
        m_dstarExecutableEdit->setToolTip(hint);
        m_dstarExecutableEdit->setAccessibleDescription(hint);
    };
    updateExecutableHint(m_dstarExecutableEdit->text());
    m_dstarExecutableEdit->setCursorPosition(m_dstarExecutableEdit->text().size());
    connect(m_dstarExecutableEdit, &QLineEdit::textChanged,
            this, updateExecutableHint);
    connect(m_dstarExecutableEdit, &QLineEdit::editingFinished,
            this, &WaveformsDialog::saveDStarSettings);
    exeLayout->addWidget(m_dstarExecutableEdit, 1);
    m_dstarBrowseBtn = new QPushButton(tr("Browse..."));
    m_dstarBrowseBtn->setAccessibleName(tr("Browse for digital voice service executable"));
    m_dstarBrowseBtn->setMinimumHeight(kWaveformInputMinHeight);
    connect(m_dstarBrowseBtn, &QPushButton::clicked,
            this, &WaveformsDialog::onDStarBrowseClicked);
    exeLayout->addWidget(m_dstarBrowseBtn);
    exeRow->setMinimumHeight(kWaveformInputMinHeight);
    auto* executableLabel = new QLabel(tr("Executable"));
    executableLabel->setBuddy(m_dstarExecutableEdit);
    advancedLayout->addWidget(executableLabel);
    advancedLayout->addWidget(exeRow);
    m_dstarAdvancedPanel->setVisible(m_dstarAdvancedBtn->isChecked());
    auto updateDStarCardMinimumHeight = [dstarServiceCard, dstarBody]() {
        dstarServiceCard->setMinimumHeight(qMax(kDStarServiceCardMinHeight,
                                                dstarBody->sizeHint().height()));
        dstarServiceCard->updateGeometry();
    };
    updateDStarCardMinimumHeight();
    connect(m_dstarAdvancedBtn, &QToolButton::toggled, this, [this](bool checked) {
        m_dstarAdvancedBtn->setArrowType(checked ? Qt::DownArrow : Qt::RightArrow);
        m_dstarAdvancedPanel->setVisible(checked);
        if (checked) {
            m_dstarExecutableEdit->setCursorPosition(m_dstarExecutableEdit->text().size());
        }
    });
    connect(m_dstarAdvancedBtn, &QToolButton::toggled, this, updateDStarCardMinimumHeight);
    dstarRoot->addWidget(m_dstarAdvancedPanel);
    dstarServiceCard->setVisible(kLocalDigitalVoiceWaveformAvailable);
    localServicesLayout->addWidget(dstarServiceCard);
    localServicesLayout->addStretch();
    localServicesScroll->setWidget(localServicesScrollContent);
    localRoot->addWidget(localServicesScroll, 1);

    contentRow->addWidget(dstarFrame, 1);
    }

    // Radio waveform processor / installed radio waveforms.
    auto* installedFrame = makePanel(QStringLiteral("installedWaveformsPanel"), bodyWidget());
    auto* installedRoot = new QVBoxLayout(installedFrame);
    installedRoot->setContentsMargins(18, 18, 18, 18);
    installedRoot->setSpacing(14);

    auto* processorHeader = new QHBoxLayout;
    auto* processorTitle = makePanelTitle(tr("Radio Waveform Processor"), installedFrame);
    processorHeader->addWidget(processorTitle);
    processorHeader->addStretch();
    installedRoot->addLayout(processorHeader);

    auto* processorDescription = makeMutedLabel(
        tr("Legacy waveform packages (.ssdr_waveform) can be installed on compatible radios. "
           "Some newer radios also include a Waveform Processor for Docker waveform images; "
           "Docker installs require WFP support, power, and ready state."),
        installedFrame);
    processorDescription->setWordWrap(true);
    processorDescription->setAccessibleName(tr("Radio waveform processor description"));
    installedRoot->addWidget(processorDescription);

    installedRoot->addWidget(makeSeparator(installedFrame));

    auto* installedHeader = new QHBoxLayout;
    auto* installedTitle = makePanelTitle(tr("Installed Waveforms"), installedFrame);
    installedHeader->addWidget(installedTitle);
    installedHeader->addStretch();

    m_installBtn = new QToolButton;
    m_installBtn->setText(tr("Install..."));
    m_installBtn->setAccessibleName(tr("Install radio waveform"));
    m_installBtn->setPopupMode(QToolButton::InstantPopup);
    m_installBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_installBtn->setFixedWidth(104);
    m_installBtn->setEnabled(false);  // updated after installer state is known
    auto* installMenu = new QMenu(m_installBtn);
    // The title bar's rounded menu, as every menu in the canon; disabled
    // items (a blocked Docker install) take canon.muted.
    ThemeManager::instance().applyStyleSheet(installMenu,
        kRoundedMenuRules + QStringLiteral("QMenu::item:disabled { color: {{color.canon.muted}}; }"));
    roundMenuTree(installMenu);
    // updateInstallButtonState() puts dockerInstallBlockerText()'s per-blocker
    // reason on the Docker entry's tooltip when it greys the entry out, and
    // that string has no other outlet in the UI.  Qt drops per-action tooltips
    // unless the menu opts in (#5546).
    installMenu->setToolTipsVisible(true);
    // RFC #6271 D2: the remote-access container, downloaded from the release
    // this AetherSDR pins and verified by SHA-256 before it is installed.
    m_installRemoteAccessAction = installMenu->addAction(
        tr("Remote Access (Tailscale)"), this, &WaveformsDialog::onInstallRemoteAccessClicked);
    // The WSPR receiver ships inside AetherSDR, pinned like the health tools.
    m_installWsprAction = installMenu->addAction(
        tr("WSPR Receiver"), this, &WaveformsDialog::onInstallWsprClicked);
    m_installAetherPDAction = installMenu->addAction(
        tr("AetherPD"), this, &WaveformsDialog::onInstallAetherPDClicked);
    m_installAetherPDAction->setObjectName(QStringLiteral("installAetherPD"));
    const QString pdTip = tr("Prepare and review an AetherPD installation. Nothing is installed before approval.");
    m_installAetherPDAction->setToolTip(pdTip);
    m_installAetherPDAction->setStatusTip(pdTip);
    auto* pdAvailability = new ControlAvailabilityRegistry(*m_radioModel, this);
    pdAvailability->registerAction(m_installAetherPDAction,
        tr("Connect to a radio that supports on-radio waveforms."),
        [](bool connected, const RadioCapabilities& caps) { return connected && caps.hasWaveforms; });
    // The FT8 receiver ships the same way. Without this entry the only route
    // was "Legacy Waveform..." pointed at a file the operator had to find --
    // and the package is not on their disk, so in practice there was no route
    // at all from the UI.
    m_installFt8Action = installMenu->addAction(
        tr("FT8 Receiver"), this, &WaveformsDialog::onInstallFt8Clicked);
    // AetherGPS ships inside AetherSDR too; the AetherGPS window's checkbox
    // installs the same package.
    m_installAetherGpsAction = installMenu->addAction(
        tr("AetherGPS"), this, &WaveformsDialog::onInstallAetherGpsClicked);
    installMenu->addSeparator();
    installMenu->addAction(tr("Legacy Waveform (.ssdr_waveform)..."),
                           this, &WaveformsDialog::onInstallLegacyClicked);
    m_installDockerAction = installMenu->addAction(tr("Docker Waveform Image..."),
                                                   this, &WaveformsDialog::onInstallDockerClicked);
    m_installBtn->setMenu(installMenu);
    installedHeader->addWidget(m_installBtn);
    installedRoot->addLayout(installedHeader);

    auto* listFrame = makePanel(QStringLiteral("WaveformListFrame"), installedFrame);
    listFrame->setMinimumHeight(170);
    auto* listFrameLayout = new QVBoxLayout(listFrame);
    listFrameLayout->setContentsMargins(0, 0, 0, 0);
    listFrameLayout->setSpacing(0);

    auto* scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);

    m_listContainer = new QWidget;
    m_listLayout = new QVBoxLayout(m_listContainer);
    m_listLayout->setSpacing(4);
    m_listLayout->setContentsMargins(0, 0, 0, 0);
    m_listLayout->addStretch();

    scroll->setWidget(m_listContainer);
    listFrameLayout->addWidget(scroll);
    installedRoot->addWidget(listFrame, 1);
    contentRow->addWidget(installedFrame, 1);

    // ── Radio health bar ──────────────────────────────────────────────────────
    // An opt-in agent on the radio (tools/radio-health) reports its free
    // storage, memory and CPU. It never appears in the installed list: this
    // checkbox installs and removes it, and mirrors whether the radio lists it.
    auto* healthFrame = makePanel(QStringLiteral("WaveformsHealthFrame"), bodyWidget());
    auto* healthLayout = new QHBoxLayout(healthFrame);
    healthLayout->setContentsMargins(18, 10, 18, 10);
    healthLayout->setSpacing(16);
    m_healthCheck = new QCheckBox(tr("Install radio health tools"), healthFrame);
    m_healthCheck->setAccessibleName(tr("Install radio health tools"));
    m_healthLabel = new QLabel(healthFrame);
    m_healthLabel->setObjectName(QStringLiteral("RadioHealthReadout"));
    m_healthLabel->setAccessibleName(tr("Radio health"));
    m_healthLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_healthLabel->setTextFormat(Qt::PlainText);
    m_healthResourceLabel = new QLabel(healthFrame);
    m_healthResourceLabel->setObjectName(QStringLiteral("RadioHealthReadout"));
    m_healthResourceLabel->setAccessibleName(tr("Radio memory and CPU"));
    m_healthResourceLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_healthResourceLabel->setTextFormat(Qt::PlainText);
    // One row: checkbox, storage, then memory and CPU.
    healthLayout->addWidget(m_healthCheck);
    healthLayout->addWidget(m_healthLabel);
    healthLayout->addWidget(m_healthResourceLabel);
    healthLayout->addStretch(1);
    root->addWidget(healthFrame);

    m_healthClient = new RadioHealthClient(this);
    connect(m_healthClient, &RadioHealthClient::received, this, [this](const RadioHealth& h) {
        if (!m_healthTimer->isActive()) {
            return;   // the bar stopped reading (disconnect, uninstall, another radio)
        }
        const QString storage = radiohealth::storageSummary(h);
        const QString resources = radiohealth::resourceSummary(h);
        m_healthLabel->setText(storage.isEmpty() && resources.isEmpty()
                                   ? tr("The radio reported no readings.") : storage);
        m_healthResourceLabel->setText(resources);
        m_healthResourceLabel->setVisible(!resources.isEmpty());
        QStringList detail;
        for (const RadioHealth::Volume& v : h.storage) {
            detail << tr("%1: %2 free of %3").arg(v.path,
                QLocale().formattedDataSize(qint64(v.freeBytes), 1, QLocale::DataSizeSIFormat),
                QLocale().formattedDataSize(qint64(v.totalBytes), 1, QLocale::DataSizeSIFormat));
        }
        if (h.cpuCores > 0) {
            detail << tr("%n CPU core(s)", "", h.cpuCores);
        }
        detail << tr("Radio health tools %1").arg(h.agentVersion);
        // The paths and version come from the radio: escaped, in a tooltip
        // that is always rich text, so they show as text and never as markup.
        for (QString& line : detail) {
            line = line.toHtmlEscaped();
        }
        m_healthLabel->setToolTip(QStringLiteral("<qt>") + detail.join(QStringLiteral("<br>"))
                                  + QStringLiteral("</qt>"));
        m_healthResourceLabel->setToolTip(m_healthLabel->toolTip());
    });
    connect(m_healthClient, &RadioHealthClient::failed, this, [this](const QString&) {
        if (!m_healthTimer->isActive()) {
            return;
        }
        m_healthLabel->setText(tr("Waiting for the radio health tools to answer…"));
        m_healthLabel->setToolTip({});
        m_healthResourceLabel->hide();
    });
    m_healthTimer = new QTimer(this);
    m_healthTimer->setInterval(5000);
    connect(m_healthTimer, &QTimer::timeout, m_healthClient, &RadioHealthClient::fetch);
    connect(m_healthCheck, &QCheckBox::toggled, this, &WaveformsDialog::onHealthToggled);

    // ── Wire model + theme signals ────────────────────────────────────────────
    FlexWaveformModel& wfModel = m_radioModel->flexWaveformModel();
    connect(&wfModel, &FlexWaveformModel::wfpStatusChanged,
            this, &WaveformsDialog::refreshStatus);
    connect(&wfModel, &FlexWaveformModel::wfpStatusChanged,
            this, &WaveformsDialog::updateInstallButtonState);
    connect(&wfModel, &FlexWaveformModel::waveformsChanged,
            this, &WaveformsDialog::refreshWaveformList);
    connect(&wfModel, &FlexWaveformModel::waveformsChanged,
            this, &WaveformsDialog::updateHealthBar);
    // The AetherGPS entry follows the radio's list and the AetherGPS window's
    // installs; the Install button follows every window's uploads.
    m_gpsTools = new AetherGpsTools(m_radioModel, this);
    connect(m_gpsTools, &AetherGpsTools::changed,
            this, &WaveformsDialog::updateInstallButtonState);
    // The AetherGPS row's Remove follows the shared wait.
    connect(m_gpsTools, &AetherGpsTools::changed, this, [this] {
        const bool awaiting = m_gpsTools->awaitingRadio();
        if (awaiting != m_gpsAwaitingShown) {
            m_gpsAwaitingShown = awaiting;
            refreshWaveformList();
        }
    });
    connect(WaveformInstallActivity::instance(), &WaveformInstallActivity::changed,
            this, &WaveformsDialog::updateInstallButtonState);
    connect(&wfModel, &FlexWaveformModel::commandFinished,
            this, &WaveformsDialog::onWaveformCommandFinished);
    connect(&wfModel, &FlexWaveformModel::restarted,
            this, &WaveformsDialog::onWaveformRestarted);
    connect(m_radioModel, &RadioModel::waveformEnvironmentStagingChanged,
            this, &WaveformsDialog::updateInstallButtonState);
    // The Environment… action follows the radio's firmware and platform.
    connect(m_radioModel, &RadioModel::capabilitiesChanged,
            this, &WaveformsDialog::refreshWaveformList);
    connect(m_radioModel, &RadioModel::capabilitiesChanged,
            this, &WaveformsDialog::updateInstallButtonState);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged,
            this, &WaveformsDialog::refreshStatus);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged,
            this, &WaveformsDialog::refreshWaveformList);
    if constexpr (kShowLocalDigitalVoiceControls) {
        connect(&m_radioModel->dstarModel(), &DStarModel::serialDevicesChanged,
                this, [this] {
            const DStarConfiguration config =
                m_radioModel->dstarModel().configuration(m_radioModel->callsign());
            populateDStarSerialPorts(config.serialPort);
        });
        connect(&m_radioModel->dstarModel(), &DStarModel::configurationChanged,
                this, &WaveformsDialog::refreshDStarConfiguration);
        connect(&ThemeManager::instance(), &ThemeManager::themeChanged,
                this, &WaveformsDialog::refreshDStarStatus);
        connect(&DigitalVoiceWaveformProcess::instance(), &DigitalVoiceWaveformProcess::stateChanged,
                this, &WaveformsDialog::refreshDStarStatus);
        connect(&DigitalVoiceWaveformProcess::instance(), &DigitalVoiceWaveformProcess::statusTextChanged,
                this, &WaveformsDialog::refreshDStarStatus);
        connect(&DigitalVoiceWaveformProcess::instance(), &DigitalVoiceWaveformProcess::metricsChanged,
                this, &WaveformsDialog::refreshDStarStatus);
        connect(&DigitalVoiceWaveformProcess::instance(), &DigitalVoiceWaveformProcess::healthChanged,
                this, &WaveformsDialog::refreshDStarStatus);
    }
    connect(m_radioModel, &RadioModel::connectionStateChanged,
            this, &WaveformsDialog::refreshStatus);
    if constexpr (kShowLocalDigitalVoiceControls) {
        connect(m_radioModel, &RadioModel::connectionStateChanged,
                this, &WaveformsDialog::updateDStarControls);
    }
    connect(m_radioModel, &RadioModel::connectionStateChanged,
            this, &WaveformsDialog::updateInstallButtonState);
    connect(m_radioModel, &RadioModel::connectionStateChanged, this, [this](bool connected) {
        // An uninstall the radio never answered (the session ended) must not
        // leave the health checkbox disabled.
        if (!connected) {
            m_healthBusy = false;
        }
        updateHealthBar();
    });
    connect(m_radioModel, &RadioModel::infoChanged,
            this, &WaveformsDialog::refreshStatus);
    connect(m_radioModel, &RadioModel::infoChanged,
            this, &WaveformsDialog::updateInstallButtonState);
    // The WFP support pill and the Docker-install gate no longer read the "wfp"
    // license feature (#4210) — both follow WFP hardware/runtime state — so the
    // former licenseFeaturesChanged refresh connections are no longer needed.

    AetherPDInstallationModel& pdInstallation = m_radioModel->aetherPDInstallationModel();
    AetherPDRemovalModel& pdRemoval = pdInstallation.removal();
    AetherPDServiceRestartModel& pdRestart = pdInstallation.serviceRestart();
    connect(&pdRestart, &AetherPDServiceRestartModel::changed, this, &WaveformsDialog::refreshWaveformList);
    connect(m_radioModel, &RadioModel::radioTransmittingChanged, this, &WaveformsDialog::refreshWaveformList);
    connect(&m_radioModel->aetherPDModel(), &AetherPDModel::changed, this, &WaveformsDialog::refreshWaveformList);
    connect(this, &QDialog::finished, &pdRemoval, &AetherPDRemovalModel::cancelPreparation);
    connect(&pdRemoval, &AetherPDRemovalModel::changed, this, [this] {
        AetherPDInstallationModel& installation = m_radioModel->aetherPDInstallationModel();
        if (installation.removal().state() == AetherPDRemovalModel::State::Idle && !installation.installed()) {
            installation.refreshInstalled(m_radioModel->controlSession());
        }
        refreshWaveformList();
        updateInstallButtonState();
    });
    connect(&pdRemoval, &AetherPDRemovalModel::confirmationReady, this, [this] {
        AetherPDRemovalModel& removal = m_radioModel->aetherPDInstallationModel().removal();
        const QByteArray plan = removal.plan();
        const QPointer<WaveformsDialog> alive(this);
        ScopedChildWidget<CanonMessageBox> box(tr("Remove AetherPD"), tr("Remove AetherPD from this radio?"), this);
        box.get()->setInformativeText(tr("This stops AetherPD and removes its service, saved calibration, control identity and startup files. Remote Access (Tailscale) and other waveforms are kept.\n\nA temporary privileged worker performs only the fixed AetherPD cleanup and is removed afterward. No transmission or reboot is needed."));
        box.get()->setDefaultButton(box.get()->addButton(tr("Cancel"), CanonMessageBox::Role::Reject));
        QPushButton* confirm = box.get()->addButton(tr("Remove"), CanonMessageBox::Role::Destructive);
        confirm->setObjectName(QStringLiteral("confirmRemoveAetherPD"));
        box.get()->exec();
        if (!alive || !box) { return; }
        if (box.get()->clickedButton() == confirm) {
            if (!removal.approve(plan)) { removal.cancelPreparation(); }
        } else { removal.cancelPreparation(); }
    });
    connect(&pdInstallation, &AetherPDInstallationModel::installedChanged, this, [this] {
        AetherPDInstallationModel& installation = m_radioModel->aetherPDInstallationModel();
        if (installation.installed()) { installation.serviceRestart().refresh(); }
        refreshWaveformList();
        updateInstallButtonState();
    });
    connect(&pdInstallation, &AetherPDInstallationModel::changed, this, [this] {
        AetherPDInstallationModel& installation = m_radioModel->aetherPDInstallationModel();
        if (installation.state() == AetherPDInstallationModel::State::Finished
            && installation.outcome() == AetherPDInstallationModel::Coordinator::Outcome::Committed) {
            installation.refreshInstalled(m_radioModel->controlSession());
        }
    });
    connect(m_radioModel, &RadioModel::connectionStateChanged, this, [this](bool connected) {
        if (connected) {
            m_radioModel->aetherPDInstallationModel().refreshInstalled(m_radioModel->controlSession());
        }
        refreshWaveformList();
    });
    refreshStatus();
    updateInstallButtonState();
    refreshWaveformList();
    pdInstallation.refreshInstalled(m_radioModel->controlSession());
    updateHealthBar();
    if constexpr (kShowLocalDigitalVoiceControls) {
        refreshDStarConfiguration();
        refreshDStarStatus();
    }
}

void WaveformsDialog::updateInstallButtonState()
{
    const bool busy  = WaveformInstaller::anyInstalling();
    const bool connected = m_radioModel && m_radioModel->isConnected();
    m_installBtn->setEnabled(!busy && connected);

    if (!m_installDockerAction || !m_radioModel) {
        return;
    }

    if (m_installAetherPDAction) {
        const bool installed = m_radioModel->aetherPDInstallationModel().installed().has_value();
        const bool checking = m_radioModel->aetherPDInstallationModel().checkingInstalled();
        m_installAetherPDAction->setEnabled(!busy && connected
            && m_radioModel->backendCapabilities().hasWaveforms && !installed && !checking);
        const QString reason = installed ? tr("AetherPD is installed. Use Configure on its Installed Waveforms row.")
            : checking ? tr("Checking whether AetherPD is already installed on this radio.")
            : busy ? tr("A waveform install is already in progress.")
            : !connected ? tr("Connect to a radio before installing AetherPD.")
            : !m_radioModel->backendCapabilities().hasWaveforms ? tr("This radio does not support on-radio waveforms.")
            : tr("Prepare and review an AetherPD installation. Nothing is installed before approval.");
        m_installAetherPDAction->setToolTip(reason);
        m_installAetherPDAction->setStatusTip(reason);
    }
    const FlexWaveformModel& wfModel = m_radioModel->flexWaveformModel();
    const QString stagingBlocker = connected ? waveformEnvironmentInstallBlocker(m_radioModel) : QString();
    const QString dockerBlocker = !connected
        ? tr("Connect to a radio before installing Docker waveform images.")
        : stagingBlocker.isEmpty() ? dockerInstallBlockerText(m_radioModel, wfModel) : stagingBlocker;
    const bool dockerReady = connected && dockerBlocker.isEmpty();
    m_installDockerAction->setEnabled(!busy && dockerReady);
    if (m_installRemoteAccessAction) {
        const bool downloading = m_shimDownloader && m_shimDownloader->isRunning();
        // A radio with no Waveform Processor takes the legacy waveform, which
        // the Docker gate doesn't govern.
        const TailnetShimPackage package = remoteAccessPackageFor(m_radioModel);
        const bool native = package == TailnetShimPackage::Native;
        const bool remoteReady = connected && (native || dockerReady);
        m_installRemoteAccessAction->setEnabled(!busy && !downloading && remoteReady);
        // The reason goes on the accessible channel too, not just the tooltip (#4896).
        const QString version = TailnetShimDownloader::pin(package).version;
        const QString remoteTip = busy
            ? tr("A waveform install is already in progress.")
            : !connected ? tr("Connect to a radio before installing Remote Access.")
            : !remoteReady ? dockerBlocker
            : native
            ? tr("Download the remote-access waveform (version %1), verify it, and install it.")
                  .arg(version)
            : tr("Download the remote-access container (version %1), verify it, and install it.")
                  .arg(version);
        m_installRemoteAccessAction->setToolTip(remoteTip);
        m_installRemoteAccessAction->setStatusTip(remoteTip);
    }
    if (m_installWsprAction) {
        // A radio with a Waveform Processor takes the container, whose settings
        // survive a reboot, under the Docker gate; any other, the legacy
        // waveform. Its spots are read over the LAN or through Remote Access.
        const bool reachable = wspr::reachableRadio(m_radioModel->isWan(), m_radioModel->radioAddress());
        const bool hasWaveforms = m_radioModel->backendCapabilities().hasWaveforms;
        const bool native = remoteAccessPackageFor(m_radioModel) == TailnetShimPackage::Native;
        const bool runtimeReady = native || dockerReady;
        m_installWsprAction->setEnabled(!busy && connected && hasWaveforms && reachable && runtimeReady);
        const QString wsprTip = busy ? tr("A waveform install is already in progress.")
            : !connected            ? tr("Connect to a radio before installing the WSPR receiver.")
            : !hasWaveforms         ? tr("This radio doesn't run waveforms.")
            : !reachable            ? tr("Connect over the radio's local network or Remote Access to install "
                                         "the WSPR receiver.")
            : !runtimeReady         ? dockerBlocker
                                    : tr("Install the WSPR receiver (version %1), a receive-only WSPR "
                                         "decoder that runs on the radio.")
                                          .arg(QString::fromLatin1(WsprPackage::kVersion));
        m_installWsprAction->setToolTip(wsprTip);
        m_installWsprAction->setStatusTip(wsprTip);
    }
    if (m_installFt8Action) {
        // The WSPR receiver's gate: the container on a radio with a Waveform
        // Processor, under the Docker gate; any other, the legacy waveform.
        const bool reachable = ft8::reachableRadio(m_radioModel->isWan(), m_radioModel->radioAddress());
        const bool hasWaveforms = m_radioModel->backendCapabilities().hasWaveforms;
        const bool native = remoteAccessPackageFor(m_radioModel) == TailnetShimPackage::Native;
        const bool runtimeReady = native || dockerReady;
        m_installFt8Action->setEnabled(!busy && connected && hasWaveforms && reachable && runtimeReady);
        const QString ft8Tip = busy ? tr("A waveform install is already in progress.")
            : !connected            ? tr("Connect to a radio before installing the FT8 receiver.")
            : !hasWaveforms         ? tr("This radio doesn't run waveforms.")
            : !reachable            ? tr("Connect over the radio's local network or Remote Access to install "
                                         "the FT8 receiver.")
            : !runtimeReady         ? dockerBlocker
                                    : tr("Install the FT8 receiver (version %1), a receive-only FT8 "
                                         "decoder that runs on the radio.")
                                          .arg(QString::fromLatin1(Ft8Package::kVersion));
        m_installFt8Action->setToolTip(ft8Tip);
        m_installFt8Action->setStatusTip(ft8Tip);
    }
    if (m_installAetherGpsAction) {
        // AetherGPS's checkbox's own gate: the container on a radio with a
        // Waveform Processor, under the Docker gate; any other, the legacy
        // waveform. Busy also covers an AetherGPS change from either window
        // that the radio has yet to list.
        const bool gpsBusy = busy || (m_gpsTools && m_gpsTools->busy());
        // m_gpsTools exists whenever there is a model.
        const bool blocked = !m_gpsTools || m_gpsTools->blocker() != AetherGpsBlocker::None;
        const bool installed = m_gpsTools && m_gpsTools->installed();
        m_installAetherGpsAction->setEnabled(!gpsBusy && !blocked && !installed);
        const QString gpsTip = busy ? tr("A waveform install is already in progress.")
            : gpsBusy               ? tr("Waiting for the radio to finish the last AetherGPS change.")
            : blocked               ? m_gpsTools->blockerReason()
            : installed             ? tr("AetherGPS is already installed on this radio.")
                                    : tr("Install AetherGPS (version %1), which shares the radio's GPS "
                                         "on your network.")
                                          .arg(QString::fromLatin1(AetherGpsPackage::kVersion));
        m_installAetherGpsAction->setToolTip(gpsTip);
        m_installAetherGpsAction->setStatusTip(gpsTip);
    }
    if (busy) {
        m_installDockerAction->setToolTip(tr("A waveform install is already in progress."));
    } else if (dockerReady) {
        m_installDockerAction->setToolTip(tr("Install a Docker waveform image on the radio."));
    } else {
        m_installDockerAction->setToolTip(dockerBlocker);
    }
    m_installBtn->setToolTip(connected
        ? tr("Install or manage waveforms for the connected radio")
        : tr("Connect to a radio before installing radio waveforms"));
}

void WaveformsDialog::onInstallLegacyClicked()
{
    installWaveformFile(
        tr("Select Legacy Waveform Package (.ssdr_waveform)"),
        tr("SmartSDR Waveforms (*.ssdr_waveform);;All Files (*)"),
        false,
        legacyWaveformDialogInitialPath());
}

void WaveformsDialog::onInstallDockerClicked()
{
    const FlexWaveformModel& wfModel = m_radioModel->flexWaveformModel();
    const QString blocker = dockerInstallBlockerText(m_radioModel, wfModel);
    if (!blocker.isEmpty()) {
        showDockerWfpNotReadyDialog(this, blocker);
        return;
    }

    installWaveformFile(
        tr("Select Docker Waveform Image"),
        tr("Docker Waveform Images (*.tar *.tar.gz *.tgz);;All Files (*)"),
        true);
}

void WaveformsDialog::onInstallAetherPDClicked()
{
    if (!m_radioModel || !m_radioModel->isConnected()
        || !m_radioModel->backendCapabilities().hasWaveforms
        || WaveformInstaller::anyInstalling()) {
        return;
    }
    if (m_radioModel->aetherPDInstallationModel().installed()
        || m_radioModel->aetherPDInstallationModel().checkingInstalled()) { return; }
    if (!m_aetherPDInstallDialog) {
        m_aetherPDInstallDialog = new AetherPDDialog(m_radioModel, this, AetherPDDialog::Mode::Installation);
        m_aetherPDInstallDialog->setAttribute(Qt::WA_DeleteOnClose);
    }
    m_aetherPDInstallDialog->showAndActivate();
}

void WaveformsDialog::onRemoveAetherPDClicked()
{
    AetherPDRemovalModel& removal = m_radioModel->aetherPDInstallationModel().removal();
    if (!removal.prepare(m_radioModel->controlSession())) {
        showWaveformInstallResultDialog(this, tr("AetherPD Removal"),
            removal.detail().isEmpty() ? tr("AetherPD removal is unavailable while another setup operation or transmission is active.") : removal.detail());
    }
}

void WaveformsDialog::onConfigureAetherPDClicked()
{
    if (!m_radioModel || !m_radioModel->aetherPDInstallationModel().installed()) { return; }
    if (!m_aetherPDDialog) {
        m_aetherPDDialog = new AetherPDDialog(m_radioModel, this);
        m_aetherPDDialog->setAttribute(Qt::WA_DeleteOnClose);
    }
    m_aetherPDDialog->showAndActivate();
}

void WaveformsDialog::onInstallRemoteAccessClicked()
{
    if (!m_radioModel || !m_radioModel->isConnected()) {
        return;
    }
    installRemoteAccess(remoteAccessPackageFor(m_radioModel) == TailnetShimPackage::Container);
}

void WaveformsDialog::onInstallFt8Clicked()
{
    if (!m_radioModel || !m_radioModel->isConnected()) {
        return;
    }
    const bool docker = remoteAccessPackageFor(m_radioModel) == TailnetShimPackage::Container;
    if (docker) {
        const QString blocker = dockerInstallBlockerText(m_radioModel, m_radioModel->flexWaveformModel());
        if (!blocker.isEmpty()) {
            showDockerWfpNotReadyDialog(this, blocker);
            return;
        }
    }
    // The package ships inside AetherSDR; the installer wants a file.
    QString error;
    const QString path = ft8::writeBundledPackage(
        docker ? Ft8Package::kContainer : Ft8Package::kLegacy,
        QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
            + QStringLiteral("/waveforms/aether-ft8-%1").arg(QString::fromLatin1(Ft8Package::kVersion)),
        &error);
    if (path.isEmpty()) {
        ScopedChildWidget<CanonMessageBox> box(tr("FT8 Receiver Not Installed"), error, this);
        box.get()->setDefaultButton(box.get()->addButton(tr("OK"), CanonMessageBox::Role::Accept));
        box.get()->exec();
        return;
    }
    installWaveformPath(docker, path, m_radioModel, m_radioModel->controlSession());
}

void WaveformsDialog::onInstallWsprClicked()
{
    if (!m_radioModel || !m_radioModel->isConnected()) {
        return;
    }
    installWspr(remoteAccessPackageFor(m_radioModel) == TailnetShimPackage::Container);
}

void WaveformsDialog::onInstallAetherGpsClicked()
{
    if (!m_radioModel || !m_radioModel->isConnected()) {
        return;
    }
    installAetherGps(remoteAccessPackageFor(m_radioModel) == TailnetShimPackage::Container);
}

bool WaveformsDialog::installAetherGps(bool docker)
{
    if (docker) {
        const QString blocker = dockerInstallBlockerText(m_radioModel, m_radioModel->flexWaveformModel());
        if (!blocker.isEmpty()) {
            showDockerWfpNotReadyDialog(this, blocker);
            return false;
        }
    }
    QString error;
    const QString path = AetherGpsTools::writePackage(docker, &error);
    if (path.isEmpty()) {
        ScopedChildWidget<CanonMessageBox> box(tr("AetherGPS Not Installed"), error, this);
        box.get()->setDefaultButton(box.get()->addButton(tr("OK"), CanonMessageBox::Role::Accept));
        box.get()->exec();
        return false;
    }
    const QPointer<AetherGpsTools> tools(m_gpsTools);
    installWaveformPath(docker, path, m_radioModel, m_radioModel->controlSession(), false,
                        [tools](bool ok) {
                            if (ok && tools) {
                                tools->awaitListing(true);   // until the radio lists it
                            }
                        });
    return true;
}

bool WaveformsDialog::installWspr(bool docker)
{
    if (docker) {
        const QString blocker = dockerInstallBlockerText(m_radioModel, m_radioModel->flexWaveformModel());
        if (!blocker.isEmpty()) {
            showDockerWfpNotReadyDialog(this, blocker);
            return false;
        }
    }
    // The package ships inside AetherSDR; the installer wants a file.
    QString error;
    const QString path = wspr::writeBundledPackage(
        docker ? WsprPackage::kContainer : WsprPackage::kLegacy,
        QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
            + QStringLiteral("/waveforms/aether-wspr-%1").arg(QString::fromLatin1(WsprPackage::kVersion)),
        &error);
    if (path.isEmpty()) {
        ScopedChildWidget<CanonMessageBox> box(tr("WSPR Receiver Not Installed"), error, this);
        box.get()->setDefaultButton(box.get()->addButton(tr("OK"), CanonMessageBox::Role::Accept));
        box.get()->exec();
        return false;
    }
    installWaveformPath(docker, path, m_radioModel, m_radioModel->controlSession());
    return true;
}

void WaveformsDialog::updateWspr(bool container, const std::function<void(bool)>& done)
{
    if (!m_radioModel || !m_radioModel->isConnected()) {
        if (done) {
            done(false);
        }
        return;
    }
    // The installed row says which package this is.
    const bool docker = container;
    const QString name = QString::fromLatin1(kWsprWaveformName);
    const QString removeAction = docker ? QStringLiteral("remove_container") : QStringLiteral("uninstall");
    FlexWaveformModel& waveforms = m_radioModel->flexWaveformModel();
    setRowNotice(name, tr("Updating…"), QStringLiteral("pending"), true);

    // The radio accepts the removal at once and takes a few seconds to carry
    // it out; install again once it no longer lists the receiver.
    struct Pending {
        bool done{false};
        QMetaObject::Connection listed;
        QMetaObject::Connection replied;
    };
    auto pending = std::make_shared<Pending>();
    auto* bound = new QTimer(this);
    bound->setSingleShot(true);
    const QPointer<RadioModel> modelGuard(m_radioModel);
    const RadioControlSession chosenSession = m_radioModel->controlSession();
    auto finish = [this, pending, bound, docker, done, modelGuard, chosenSession](bool install) {
        if (pending->done) {
            return;
        }
        pending->done = true;
        disconnect(pending->listed);
        disconnect(pending->replied);
        bound->stop();
        bound->deleteLater();
        const bool started = install && radioStillChosen(modelGuard, chosenSession) && installWspr(docker);
        if (done) {
            done(started);
        }
    };
    pending->listed = connect(&waveforms, &FlexWaveformModel::waveformsChanged, this, [&waveforms, finish] {
        for (const FlexWaveformEntry& w : waveforms.waveforms()) {
            if (isWsprWaveform(w.name)) {
                return;
            }
        }
        finish(true);
    });
    pending->replied = connect(&waveforms, &FlexWaveformModel::commandFinished, this,
                               [this, name, removeAction, docker, finish](
                                   const QString& action, const QString& which, bool ok, const QString& message) {
        if (action == removeAction && which == name && !ok) {
            finish(false);
            const QString why = message.isEmpty() ? tr("the radio refused it") : message;
            showWaveformInstallResultDialog(
                this, tr("Update Failed"),
                docker ? tr("The radio didn't remove the WSPR receiver's container: %1").arg(why)
                       : tr("The radio didn't uninstall the WSPR receiver: %1").arg(why));
        }
    });
    // Installing over a receiver the radio still lists would collide with
    // it: if the removal isn't seen in time, say so rather than install.
    connect(bound, &QTimer::timeout, this, [this, name, finish] {
        finish(false);
        setRowNotice(name, tr("Update didn't finish"), QStringLiteral("error"), false);
        showWaveformInstallResultDialog(
            this, tr("Update Failed"),
            tr("The radio still lists the WSPR receiver after 30 seconds. Remove it from the Waveforms "
               "list, then install the WSPR receiver again."));
    });
    bound->start(30'000);
    if (docker) {
        waveforms.requestRemoveContainer(name);
    } else {
        waveforms.requestUninstall(name);
    }
}

void WaveformsDialog::installRemoteAccess(bool container)
{
    if (!m_radioModel || !m_radioModel->isConnected()) {
        return;
    }
    const TailnetShimPackage package =
        container ? TailnetShimPackage::Container : TailnetShimPackage::Native;
    const bool docker = container;
    if (docker) {
        const QString blocker =
            dockerInstallBlockerText(m_radioModel, m_radioModel->flexWaveformModel());
        if (!blocker.isEmpty()) {
            showDockerWfpNotReadyDialog(this, blocker);
            return;
        }
    }
    if (m_shimDownloader && m_shimDownloader->isRunning()) {
        return;
    }
    // The radio may have changed since the last download, and with it the package.
    if (m_shimDownloader && m_shimDownloader->package() != package) {
        m_shimDownloader->deleteLater();
        m_shimDownloader = nullptr;
    }
    if (!m_shimDownloader) {
        m_shimDownloader = new TailnetShimDownloader(package, this);
    }

    const QString version = TailnetShimDownloader::pin(package).version;
    const CanonProgress dl = makeCanonProgress(
        tr("Downloading Remote Access"),
        docker ? tr("Downloading the remote-access container %1 and checking it against the "
                    "release this AetherSDR expects...").arg(version)
               : tr("Downloading the remote-access waveform %1 and checking it against the "
                    "release this AetherSDR expects...").arg(version),
        this);
    CanonWindow* progress = dl.window;
    QProgressBar* bar = dl.bar;
    dl.label->setAccessibleName(tr("Remote access download progress"));
    bar->setAccessibleName(tr("Remote access download progress value"));
    dl.cancel->setAccessibleName(tr("Cancel remote access download"));
    connect(progress, &QDialog::rejected, m_shimDownloader, &TailnetShimDownloader::cancel);
    connect(m_shimDownloader, &TailnetShimDownloader::progress, progress,
            [bar](qint64 got, qint64 total) {
        bar->setValue(total > 0 ? int(got * 100 / total) : 0);
    });

    const QPointer<RadioModel> modelGuard(m_radioModel);
    const RadioControlSession chosenSession = m_radioModel->controlSession();
    // Each signal fires once per attempt; whichever fires first closes the
    // window and disconnects the other.
    auto finish = [progress]() {
        progress->close();
        progress->deleteLater();
    };
    auto readyConn = std::make_shared<QMetaObject::Connection>();
    auto failConn = std::make_shared<QMetaObject::Connection>();
    *readyConn = connect(m_shimDownloader, &TailnetShimDownloader::ready, this,
                         [this, finish, modelGuard, chosenSession, readyConn, failConn,
                          docker](const QString& path) {
        disconnect(*readyConn);
        disconnect(*failConn);
        finish();
        updateInstallButtonState();
        // A reconnect during the download may have brought a different radio.
        if (RadioModel* radio = radioStillChosen(modelGuard, chosenSession)) {
            installWaveformPath(docker, path, radio, chosenSession);
        }
    });
    *failConn = connect(m_shimDownloader, &TailnetShimDownloader::failed, this,
                        [this, finish, readyConn, failConn](const QString& message) {
        disconnect(*readyConn);
        disconnect(*failConn);
        finish();
        updateInstallButtonState();
        showWaveformInstallResultDialog(this, tr("Download Failed"), message);
    });

    progress->show();
    m_shimDownloader->start();
    updateInstallButtonState();
}

void WaveformsDialog::resetRemoteAccess(bool container, bool update)
{
    if (!m_radioModel || !m_radioModel->isConnected()) {
        return;
    }
    // The installed row says which package this is; the platform may not be
    // identified yet.
    const bool docker = container;
    const QString name = QString::fromLatin1(docker ? kTailnetShimContainerName
                                                    : kTailnetShimNativeName);
    const QString removeAction = docker ? QStringLiteral("remove_container")
                                        : QStringLiteral("uninstall");
    FlexWaveformModel& waveforms = m_radioModel->flexWaveformModel();
    setRowNotice(name, update ? tr("Updating…") : tr("Resetting…"), QStringLiteral("pending"), true);

    // The radio accepts the removal at once and takes a few seconds to carry
    // it out; install again once it no longer lists the shim.
    struct Pending {
        bool done{false};
        QMetaObject::Connection listed;
        QMetaObject::Connection replied;
    };
    auto pending = std::make_shared<Pending>();
    auto* bound = new QTimer(this);
    bound->setSingleShot(true);
    auto finish = [this, pending, bound, docker](bool install) {
        if (pending->done) {
            return;
        }
        pending->done = true;
        disconnect(pending->listed);
        disconnect(pending->replied);
        bound->stop();
        bound->deleteLater();
        if (install) {
            installRemoteAccess(docker);
        }
    };
    pending->listed = connect(&waveforms, &FlexWaveformModel::waveformsChanged, this,
                              [&waveforms, finish] {
        for (const FlexWaveformEntry& w : waveforms.waveforms()) {
            if (isTailnetShimWaveform(w.name, w.isContainer)) {
                return;
            }
        }
        finish(true);
    });
    pending->replied = connect(&waveforms, &FlexWaveformModel::commandFinished, this,
                               [this, name, removeAction, docker, update, finish](
                                   const QString& action, const QString& which,
                                   bool ok, const QString& message) {
        // The row notice is onWaveformCommandFinished's; this adds the why.
        if (action == removeAction && which == name && !ok) {
            finish(false);
            const QString why = message.isEmpty() ? tr("the radio refused it") : message;
            showWaveformInstallResultDialog(
                this, update ? tr("Update Failed") : tr("Reset Failed"),
                docker ? tr("The radio didn't remove the remote-access container: %1").arg(why)
                       : tr("The radio didn't uninstall the remote-access waveform: %1").arg(why));
        }
    });
    // Installing over a container the radio still lists would collide with
    // it: if the removal isn't seen in time, say so rather than install.
    connect(bound, &QTimer::timeout, this, [this, name, docker, update, finish] {
        finish(false);
        setRowNotice(name, update ? tr("Update didn't finish") : tr("Reset didn't finish"),
                     QStringLiteral("error"), false);
        showWaveformInstallResultDialog(
            this, update ? tr("Update Failed") : tr("Reset Failed"),
            docker ? tr("The radio still lists the remote-access container after 30 seconds. "
                        "Remove it from the Waveforms list, then install Remote Access again.")
                   : tr("The radio still lists the remote-access waveform after 30 seconds. "
                        "Uninstall it from the Waveforms list, then install Remote Access "
                        "again."));
    });
    bound->start(30'000);
    if (docker) {
        waveforms.requestRemoveContainer(name);
    } else {
        waveforms.requestUninstall(name);
    }
}

void WaveformsDialog::updateHealthBar()
{
    if (!m_healthCheck || !m_radioModel) {
        return;
    }
    bool installed = false;
    for (const FlexWaveformEntry& w : m_radioModel->flexWaveformModel().waveforms()) {
        installed = installed || isRadioHealthWaveform(w.name, w.isContainer);
    }
    // The agent answers only on the radio's local network.
    const QHostAddress address = m_radioModel->radioAddress();
    const RadioHealthBlocker blocker = radioHealthBlocker(
        m_radioModel->isConnected(), m_radioModel->backendCapabilities().hasWaveforms,
        m_radioModel->isWan(), radiohealth::isLanIpv4(address));
    const bool available = blocker == RadioHealthBlocker::None;
    const bool busy = m_healthBusy || WaveformInstaller::anyInstalling();
    {
        const QSignalBlocker block(m_healthCheck);
        m_healthCheck->setChecked(installed);
    }
    m_healthCheck->setEnabled(available && !busy);
    // A changed or cleared address also retires a read in flight.
    m_healthClient->setRadioAddress(available ? address : QHostAddress());

    QString reason;
    switch (blocker) {
    case RadioHealthBlocker::NotConnected:
        reason = tr("Connect to a radio to see its storage, memory and CPU.");
        break;
    case RadioHealthBlocker::NoWaveforms:
        reason = tr("This radio doesn't take waveforms, so it can't run the radio health tools.");
        break;
    case RadioHealthBlocker::Remote:
        reason = tr("Radio health is shown only on the radio's local network, not over "
                    "SmartLink.");
        break;
    case RadioHealthBlocker::NotLan:
        reason = tr("Radio health is shown only on the radio's local network.");
        break;
    case RadioHealthBlocker::None:
        break;
    }
    if (busy) {
        m_healthLabel->setText(installed ? tr("Removing the radio health tools…")
                                         : tr("Installing the radio health tools…"));
    } else if (!reason.isEmpty()) {
        m_healthLabel->setText(reason);
    } else if (!installed) {
        m_healthLabel->setText(tr("Shows the radio's free storage, memory and CPU here."));
    }
    // The reason a disabled checkbox gives, on the accessible channel too (#4896).
    m_healthCheck->setAccessibleDescription(
        busy ? m_healthLabel->text()
             : !reason.isEmpty() ? reason
             : tr("Installs a small tool on the radio (about 110 KB) that reports its free "
                  "storage, memory and CPU here."));
    m_healthCheck->setToolTip(m_healthCheck->accessibleDescription());
    const bool reading = installed && available && !busy;
    if (!reading) {
        m_healthLabel->setToolTip({});
        m_healthResourceLabel->hide();
    }

    if (reading) {
        if (!m_healthTimer->isActive()) {
            m_healthLabel->setText(tr("Waiting for the radio health tools to answer…"));
            m_healthTimer->start();
            m_healthClient->fetch();
        }
    } else {
        m_healthTimer->stop();
        m_healthClient->cancel();
    }
}

void WaveformsDialog::onHealthToggled(bool install)
{
    // The same admission as the checkbox's enabled state: never dispatch to a
    // radio the bar would refuse.
    if (!m_radioModel || m_healthBusy
        || radioHealthBlocker(m_radioModel->isConnected(),
                              m_radioModel->backendCapabilities().hasWaveforms,
                              m_radioModel->isWan(),
                              radiohealth::isLanIpv4(m_radioModel->radioAddress()))
               != RadioHealthBlocker::None) {
        updateHealthBar();
        return;
    }
    const QString name = QString::fromLatin1(kRadioHealthWaveformName);
    if (!install) {
        m_healthBusy = true;
        updateHealthBar();
        FlexWaveformModel& waveforms = m_radioModel->flexWaveformModel();
        auto conn = std::make_shared<QMetaObject::Connection>();
        *conn = connect(&waveforms, &FlexWaveformModel::commandFinished, this,
                        [this, conn, name](const QString& action, const QString& which,
                                           bool ok, const QString& message) {
            if (action != QLatin1String("uninstall") || which != name) {
                return;
            }
            disconnect(*conn);
            m_healthBusy = false;
            updateHealthBar();
            if (!ok) {
                m_healthLabel->setText(tr("The radio didn't remove the health tools: %1")
                    .arg(message.isEmpty() ? tr("it refused") : message));
            }
        });
        waveforms.requestUninstall(name);
        return;
    }

    // The package ships inside AetherSDR; the installer wants a file.
    QString error;
    const QString path = radiohealth::writeBundledPackage(
        QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
            + QStringLiteral("/waveforms/aether-health-%1")
                  .arg(QString::fromLatin1(RadioHealthPackage::kVersion)),
        &error);
    if (path.isEmpty()) {
        updateHealthBar();
        m_healthLabel->setText(error);
        return;
    }
    installWaveformPath(false, path, m_radioModel, m_radioModel->controlSession(), true);
    updateHealthBar();
}

void WaveformsDialog::installWaveformFile(const QString& title,
                                          const QString& filter,
                                          bool docker,
                                          const QString& initialPath)
{
    if (!m_radioModel || !m_radioModel->isConnected()) {
        return;
    }

    const QPointer<WaveformsDialog> self(this);
    const QPointer<RadioModel> modelGuard(m_radioModel);
    const RadioControlSession chosenSession = m_radioModel->controlSession();
    const QString path = QFileDialog::getOpenFileName(
        this,
        title,
        initialPath,
        filter);

    if (!self || !radioStillChosen(modelGuard, chosenSession)
        || self->m_radioModel != modelGuard.data() || path.isEmpty()) {
        return;
    }

    installWaveformPath(docker, path, modelGuard, chosenSession);
}

void WaveformsDialog::installWaveformPath(bool docker, const QString& path, RadioModel* model,
                                          const RadioControlSession& session, bool quiet,
                                          const std::function<void(bool ok)>& finished)
{
    const QPointer<RadioModel> modelGuard(model);
    if (!modelGuard || m_radioModel != modelGuard.data() || !modelGuard->controlSessionCurrent(session)) {
        return;
    }

    if (docker) {
        const FlexWaveformModel& wfModel = modelGuard->flexWaveformModel();
        const QString staging = waveformEnvironmentInstallBlocker(modelGuard);
        const QString blocker = staging.isEmpty()
            ? dockerInstallBlockerText(modelGuard, wfModel) : staging;
        if (!blocker.isEmpty()) {
            showDockerWfpNotReadyDialog(this, blocker);
            return;
        }
    }

    // One upload at a time, including AetherGPS's own installer.
    if (WaveformInstaller::anyInstalling()) {
        return;
    }

    // Rebuild the installer if the radio changed under us — it caches the
    // model it was constructed with, and the picker above is a nested loop
    // during which the model can be swapped (#5568 review).
    if (m_installer && m_installerModel != modelGuard) {
        m_installer->deleteLater();
        m_installer = nullptr;
    }
    if (!m_installer) {
        m_installer = new WaveformInstaller(modelGuard, this);
        m_installerModel = modelGuard;
    }

    m_installBtn->setEnabled(false);

    if (quiet) {
        connect(m_installer, &WaveformInstaller::finished,
                this, [this](bool ok, const QString& msg) {
                    updateInstallButtonState();
                    updateHealthBar();
                    if (!ok) {
                        m_healthLabel->setText(tr("Couldn't install the radio health tools: %1")
                                                   .arg(msg));
                    }
                }, Qt::SingleShotConnection);
        m_installer->installLegacyWaveform(path, session);
        return;
    }

    const CanonProgress inst = makeCanonProgress(
        docker ? tr("Installing Docker Waveform") : tr("Installing Legacy Waveform"),
        docker ? tr("Installing Docker waveform...") : tr("Installing legacy waveform..."),
        this);
    CanonWindow* progress = inst.window;
    QLabel* progressLabel = inst.label;
    QProgressBar* progressBar = inst.bar;
    QPushButton* cancelButton = inst.cancel;
    progressLabel->setAccessibleName(tr("Waveform install progress"));
    progressBar->setTextVisible(true);
    progressBar->setAccessibleName(tr("Waveform install progress value"));
    cancelButton->setAccessibleName(tr("Cancel waveform install"));

    connect(m_installer, &WaveformInstaller::progressChanged,
            progress, [progressBar, progressLabel](int pct, const QString& msg) {
                progressBar->setValue(pct);
                progressLabel->setText(msg);
            });

    connect(progress, &QDialog::rejected, this, [this] {
        if (m_installer && m_installer->isInstalling()) {
            m_installer->cancel();
        }
    });

    connect(m_installer, &WaveformInstaller::finished,
            this, [this, progress, finished](bool ok, const QString& msg) {
                if (finished) {
                    finished(ok);
                }
                progress->close();
                progress->deleteLater();
                updateInstallButtonState();
                updateHealthBar();
                showWaveformInstallResultDialog(
                    this,
                    ok ? tr("Install Complete") : tr("Install Failed"),
                    msg);
            }, Qt::SingleShotConnection);

    progress->show();

    if (docker) {
        m_installer->installDockerWaveform(path, session);
    } else {
        m_installer->installLegacyWaveform(path, session);
    }
}

void WaveformsDialog::onDStarStartStopClicked()
{
    if (!kLocalDigitalVoiceWaveformAvailable) {
        return;
    }

    if (!saveDStarConfiguration()) {
        return;
    }

    DigitalVoiceWaveformProcess& process = DigitalVoiceWaveformProcess::instance();
    if (process.isActive()) {
        process.stop();
    } else {
        if (!process.startForRadio(m_radioModel->radioAddress(), m_radioModel->callsign())
                && process.lastError().contains(QStringLiteral("MYCALL"))) {
            m_dstarAdvancedBtn->setChecked(true);
            m_dstarMyCallEdit->setFocus();
            m_dstarMyCallEdit->selectAll();
        }
    }
    refreshDStarStatus();
}

void WaveformsDialog::onDStarBrowseClicked()
{
    const QPointer<WaveformsDialog> self(this);
    const QPointer<QLineEdit> executableEdit(m_dstarExecutableEdit);
    const QString initialPath =
        dstarExecutableBrowseStartPath(m_dstarExecutableEdit->text().trimmed());
    const QString path = QFileDialog::getOpenFileName(
        this,
        tr("Select Digital Voice Service Executable"),
        initialPath);
    if (!self || !executableEdit || self->m_dstarExecutableEdit != executableEdit.data() || path.isEmpty()) {
        return;
    }
    executableEdit->setText(path);
    executableEdit->setCursorPosition(path.size());
    executableEdit->setFocus();
    self->saveDStarSettings();
}

void WaveformsDialog::refreshStatus()
{
    auto setStatusPills = [this](const QString& support,
                                 const QString& power,
                                 const QString& ready,
                                 const QString& ip) {
        setPillText(m_wfpSupportPill, support);
        setPillText(m_wfpPowerPill, power);
        setPillText(m_wfpReadyPill, ready);
        setPillText(m_wfpIpPill, ip);
    };

    auto setSupportHint = [this](const QString& hint) {
        if (m_wfpSupportPill) {
            m_wfpSupportPill->setToolTip(hint);
            m_wfpSupportPill->setAccessibleDescription(hint);
        }
    };

    if (!m_radioModel || !m_radioModel->isConnected()) {
        if (m_connectedRadioNameLabel) {
            m_connectedRadioNameLabel->setText(tr("No radio"));
        }
        if (m_connectedRadioSerialLabel) {
            m_connectedRadioSerialLabel->setText(tr("SN: none"));
        }
        setStatusPills(tr("No radio"), tr("OFF"), tr("NOT READY"), tr("IP: none"));
        const QString hint = tr("Connect to a radio to query Waveform Processor support.");
        setSupportHint(hint);
        updateInstallButtonState();
        return;
    }

    QString radioName = m_radioModel->model().trimmed();
    if (radioName.isEmpty()) {
        radioName = m_radioModel->name().trimmed();
    }
    if (radioName.isEmpty()) {
        radioName = tr("Connected radio");
    }
    const QString radioNickname = m_radioModel->nickname().trimmed();
    if (!radioNickname.isEmpty() && radioNickname != radioName) {
        radioName = tr("%1  %2").arg(radioName, radioNickname);
    }
    QString serial = m_radioModel->serial().trimmed();
    if (serial.isEmpty()) {
        serial = m_radioModel->chassisSerial().trimmed();
    }
    if (serial.isEmpty()) {
        serial = tr("unavailable");
    }
    if (m_connectedRadioNameLabel) {
        m_connectedRadioNameLabel->setText(radioName);
    }
    if (m_connectedRadioSerialLabel) {
        m_connectedRadioSerialLabel->setText(tr("SN: %1").arg(serial));
    }

    const WfpSupportUiState support = wfpSupportUiState(m_radioModel);
    const FlexWaveformModel& wfModel = m_radioModel->flexWaveformModel();

    const QString powerText  = wfModel.wfpPowered() ? tr("ON")    : tr("OFF");
    const QString readyText  = wfModel.wfpReady()   ? tr("READY") : tr("NOT READY");

    QString ip = wfModel.wfpIpAddress();
    if (ip.isEmpty()) {
        ip = tr("none");
    }

    setStatusPills(support.label, powerText, readyText, tr("IP: %1").arg(ip));
    setSupportHint(support.hint);
    updateInstallButtonState();
}

void WaveformsDialog::refreshDStarStatus()
{
    const DigitalVoiceWaveformProcess& process = DigitalVoiceWaveformProcess::instance();
    const QString stateText = DigitalVoiceWaveformProcess::stateName(process.state());
    const bool degraded = isDegradedDigitalVoiceWaveformHealth(process.health());
    const QString processDetail = process.statusText().trimmed();
    const QString detailText = degraded
        ? process.healthDetail()
        : processDetail;

    setPillText(m_dstarStatusLabel, stateText);
    if (m_dstarStatusLabel) {
        const QString healthText = DigitalVoiceWaveformProcess::healthName(process.health());
        m_dstarStatusLabel->setToolTip(
            detailText.isEmpty()
                ? tr("%1 - %2").arg(stateText, healthText)
                : detailText);
    }
    if (m_dstarDetailLabel) {
        const bool showDetail = !detailText.isEmpty() && detailText != stateText;
        m_dstarDetailLabel->setText(detailText);
        m_dstarDetailLabel->setToolTip(detailText);
        m_dstarDetailLabel->setVisible(showDetail);
        ThemeManager::instance().applyStyleSheet(
            m_dstarDetailLabel,
            degraded
                ? "QLabel { color: {{color.accent.warning}}; }"
                : "QLabel { color: {{color.text.secondary}}; }");
    }

    updateDStarControls();
}

void WaveformsDialog::updateDStarControls()
{
    const DigitalVoiceWaveformProcess& process = DigitalVoiceWaveformProcess::instance();
    const bool active = process.isActive();
    const bool stopping = process.state() == DigitalVoiceWaveformProcess::State::Stopping;
    m_dstarStartStopBtn->setText(active ? tr("Stop") : tr("Start"));
    m_dstarStartStopBtn->setEnabled(kLocalDigitalVoiceWaveformAvailable
                                    && !stopping
                                    && (active || m_radioModel->isConnected()));
    m_dstarExecutableEdit->setEnabled(true);
    m_dstarExecutableEdit->setReadOnly(active || stopping);
    m_dstarBrowseBtn->setEnabled(!active && !stopping);
    const QList<QLineEdit*> routingEdits {
        m_dstarMyCallEdit,
        m_dstarMyCallSuffixEdit,
        m_dstarUrCallEdit,
        m_dstarRpt1Edit,
        m_dstarRpt2Edit,
        m_dstarMessageEdit
    };
    for (QLineEdit* edit : routingEdits) {
        edit->setReadOnly(active || stopping);
    }
    m_dstarSerialLabel->setVisible(true);
    m_dstarSerialRow->setVisible(true);
    m_dstarSerialCombo->setEnabled(!active && !stopping);
    m_dstarSerialMenuBtn->setEnabled(!active && !stopping);
    m_dstarSerialRefreshBtn->setEnabled(!active && !stopping);
}

void WaveformsDialog::saveDStarSettings()
{
    saveDStarConfiguration();
}

bool WaveformsDialog::saveDStarConfiguration()
{
    if (m_updatingDStarConfiguration || !m_radioModel) {
        return false;
    }

    DStarConfiguration config =
        m_radioModel->dstarModel().configuration(m_radioModel->callsign());
    config.autoStart = m_dstarAutoStartCheck->isChecked();
    config.executablePath = m_dstarExecutableEdit->text();
    config.serialPort = selectedDStarSerialPort();
    config.myCall = m_dstarMyCallEdit->text();
    config.myCallSuffix = m_dstarMyCallSuffixEdit->text();
    config.urCall = m_dstarUrCallEdit->text();
    config.rpt1 = m_dstarRpt1Edit->text();
    config.rpt2 = m_dstarRpt2Edit->text();
    config.message = m_dstarMessageEdit->text();

    QString error;
    if (!m_radioModel->dstarModel().setConfiguration(
            config, m_radioModel->callsign(), &error)) {
        refreshDStarConfiguration();
        if (m_dstarDetailLabel) {
            m_dstarDetailLabel->setText(error);
            m_dstarDetailLabel->setToolTip(error);
            m_dstarDetailLabel->setVisible(true);
        }
        return false;
    }
    updateDStarControls();
    return true;
}

void WaveformsDialog::refreshDStarConfiguration()
{
    if (!m_radioModel || !m_dstarAutoStartCheck) {
        return;
    }

    m_updatingDStarConfiguration = true;
    const DStarConfiguration config =
        m_radioModel->dstarModel().configuration(m_radioModel->callsign());
    const QSignalBlocker autoStartBlocker(m_dstarAutoStartCheck);
    const QSignalBlocker executableBlocker(m_dstarExecutableEdit);
    const QSignalBlocker myCallBlocker(m_dstarMyCallEdit);
    const QSignalBlocker suffixBlocker(m_dstarMyCallSuffixEdit);
    const QSignalBlocker urCallBlocker(m_dstarUrCallEdit);
    const QSignalBlocker rpt1Blocker(m_dstarRpt1Edit);
    const QSignalBlocker rpt2Blocker(m_dstarRpt2Edit);
    const QSignalBlocker messageBlocker(m_dstarMessageEdit);
    m_dstarAutoStartCheck->setChecked(config.autoStart);
    m_dstarExecutableEdit->setText(config.executablePath);
    m_dstarMyCallEdit->setText(config.myCall);
    m_dstarMyCallSuffixEdit->setText(config.myCallSuffix);
    m_dstarUrCallEdit->setText(config.urCall);
    m_dstarRpt1Edit->setText(config.rpt1);
    m_dstarRpt2Edit->setText(config.rpt2);
    m_dstarMessageEdit->setText(config.message);
    populateDStarSerialPorts(config.serialPort);
    m_updatingDStarConfiguration = false;
}

void WaveformsDialog::populateDStarSerialPorts(const QString& preferredPort)
{
    const QString preferred = preferredPort.trimmed();
    const QSignalBlocker comboBlocker(m_dstarSerialCombo);
    const QSignalBlocker editBlocker(m_dstarSerialCombo->lineEdit());

    m_dstarSerialCombo->clear();
    const QList<DStarSerialDevice> options = m_radioModel
        ? m_radioModel->dstarModel().serialDevices()
        : QList<DStarSerialDevice>{};

    int selectedIndex = -1;
    if (preferred.isEmpty()) {
        m_dstarSerialCombo->addItem(tr("Select a ThumbDV device"), QString());
        selectedIndex = 0;
    }
    for (const DStarSerialDevice& option : options) {
        QString label = option.label;
        if (option.verification == DStarSerialDevice::Verification::Probing) {
            label += tr(" (checking)");
        } else if (option.verification == DStarSerialDevice::Verification::Unavailable) {
            label += option.present ? tr(" (not verified)") : tr(" (not connected)");
        }
        m_dstarSerialCombo->addItem(label, option.path);
        const int index = m_dstarSerialCombo->count() - 1;
        m_dstarSerialCombo->setItemData(
            index,
            option.detail.isEmpty()
                ? option.path
                : QStringLiteral("%1\n%2").arg(option.path, option.detail),
            Qt::ToolTipRole);
        if (!preferred.isEmpty()
            && DStarModel::serialPathsEquivalent(option.path, preferred)) {
            selectedIndex = index;
        }
    }

    if (!preferred.isEmpty() && selectedIndex < 0) {
        m_dstarSerialCombo->insertItem(0, preferred, preferred);
        selectedIndex = 0;
    }

    if (selectedIndex >= 0) {
        m_dstarSerialCombo->setCurrentIndex(selectedIndex);
    } else {
        m_dstarSerialCombo->lineEdit()->clear();
    }
}

QString WaveformsDialog::selectedDStarSerialPort() const
{
    if (!m_dstarSerialCombo) {
        return {};
    }

    const int index = m_dstarSerialCombo->currentIndex();
    const QString editText = m_dstarSerialCombo->currentText().trimmed();
    if (index >= 0 && editText == m_dstarSerialCombo->itemText(index)) {
        // The placeholder deliberately has an empty path.
        return m_dstarSerialCombo->itemData(index).toString().trimmed();
    }
    return editText;
}

void WaveformsDialog::refreshWaveformList()
{
    // Remove all items except the trailing stretch
    while (m_listLayout->count() > 1) {
        QLayoutItem* item = m_listLayout->takeAt(0);
        if (QWidget* w = item->widget()) {
            w->deleteLater();
        }
        delete item;
    }

    const FlexWaveformModel& wfModel = m_radioModel->flexWaveformModel();
    // The radio health agent is the health bar's, not a row of its own.
    QList<FlexWaveformEntry> waveforms;
    for (const FlexWaveformEntry& entry : wfModel.waveforms()) {
        if (!isRadioHealthWaveform(entry.name, entry.isContainer)) {
            waveforms.append(entry);
        }
    }

    const auto pdInstalled = m_radioModel->aetherPDInstallationModel().installed();
    AetherPDRemovalModel& removal = m_radioModel->aetherPDInstallationModel().removal();
    AetherPDServiceRestartModel& pdRestart = m_radioModel->aetherPDInstallationModel().serviceRestart();
    const bool pdRow = pdInstalled.has_value() || removal.pending() || removal.active();
    if (pdRow) {
        auto* row = new QFrame(m_listContainer);
        row->setObjectName(QStringLiteral("RadioWaveformRow"));
        row->setFrameShape(QFrame::StyledPanel);
        row->setAttribute(Qt::WA_StyledBackground, true);
        row->setAccessibleName(tr("Installed AetherPD service"));
        auto* rowLayout = new QHBoxLayout(row);
        rowLayout->setContentsMargins(10, 7, 10, 7);
        rowLayout->setSpacing(8);
        auto* name = new QLabel(tr("AetherPD"), row);
        name->setObjectName(QStringLiteral("installedAetherPD"));
        name->setAccessibleName(tr("AetherPD installed on this radio"));
        name->setToolTip(pdInstalled ? tr("Radio-confirmed release: %1").arg(pdInstalled->selectedDigest) : tr("A saved AetherPD removal attempt is awaiting confirmation."));
        if (!removal.detail().isEmpty()) {
            name->setText(tr("AetherPD — %1").arg(removal.detail()));
            name->setWordWrap(true);
        }
        rowLayout->addWidget(name, 1);
        auto* badge = new QLabel(tr("Type: Service"), row);
        badge->setObjectName(QStringLiteral("AetherPDServiceType"));
        badge->setAccessibleName(tr("On-radio service"));
        badge->setToolTip(tr("AetherPD runs as an on-radio service, separate from Flex waveforms."));
        badge->setAlignment(Qt::AlignCenter);
        rowLayout->addWidget(badge);
        auto* configure = new QPushButton(tr("Configure…"), row);
        configure->setObjectName(QStringLiteral("configureAetherPD"));
        configure->setAccessibleName(tr("Configure AetherPD"));
        configure->setAutoDefault(false);
        configure->setFixedWidth(styledWaveformActionButtonWidth(configure));
        connect(configure, &QPushButton::clicked, this, &WaveformsDialog::onConfigureAetherPDClicked);
        configure->setEnabled(pdInstalled.has_value() && !removal.active() && !removal.pending() && !pdRestart.busy());
        if (!configure->isEnabled()) { configure->setToolTip(tr("Wait for AetherPD service maintenance to finish.")); }
        configure->setAccessibleDescription(configure->toolTip());
        rowLayout->addWidget(configure);
        auto* restart = new QPushButton(tr("Restart"), row);
        restart->setObjectName(QStringLiteral("restartAetherPD"));
        restart->setAccessibleName(tr("Restart AetherPD service"));
        restart->setAutoDefault(false);
        restart->setFixedWidth(styledWaveformActionButtonWidth(restart));
        restart->setEnabled(pdRestart.canRestart());
        restart->setToolTip(pdRestart.detail());
        restart->setAccessibleDescription(pdRestart.detail());
        connect(restart, &QPushButton::clicked, this, [this] {
            const QPointer<AetherPDServiceRestartModel> model(&m_radioModel->aetherPDInstallationModel().serviceRestart());
            const QString target = model->confirmationTarget();
            const QPointer<WaveformsDialog> alive(this);
            ScopedChildWidget<CanonMessageBox> box(tr("Restart AetherPD"), tr("Restart the AetherPD service on this radio?"), this);
            box.get()->setInformativeText(tr("Correction remains stopped. Restart does not start a correction session, calibration or transmission."));
            box.get()->setDefaultButton(box.get()->addButton(tr("Cancel"), CanonMessageBox::Role::Reject));
            QPushButton* confirm = box.get()->addButton(tr("Restart"), CanonMessageBox::Role::Accept);
            box.get()->exec();
            if (alive && model && box && box.get()->clickedButton() == confirm && !model->restart(target)) {
                showWaveformInstallResultDialog(this, tr("AetherPD Restart"),
                    tr("Restart could not be requested for the confirmed service. Check the AetherPD row before trying again."));
            }
        });
        rowLayout->addWidget(restart);
        if (!pdRestart.notice().isEmpty()) {
            auto* restartDetail = new QLabel(pdRestart.notice(), row);
            restartDetail->setObjectName(QStringLiteral("RowNotice"));
            restartDetail->setWordWrap(true);
            restartDetail->setMaximumWidth(250);
            restartDetail->setAccessibleName(tr("AetherPD service restart status"));
            rowLayout->insertWidget(1, restartDetail);
        }
        auto* remove = new QPushButton(tr("Remove"), row);
        remove->setObjectName(QStringLiteral("removeAetherPD"));
        remove->setAccessibleName(tr("Remove AetherPD"));
        remove->setAutoDefault(false);
        remove->setFixedWidth(styledWaveformActionButtonWidth(remove));
        const bool canRemove = removal.available() && !removal.active() && !m_radioModel->isRadioTransmitting()
            && !m_radioModel->aetherPDInstallationModel().active() && !pdRestart.busy();
        remove->setEnabled(canRemove);
        remove->setToolTip(!removal.available() ? tr("This build has no verified AetherPD removal package for the radio firmware.")
            : !canRemove ? tr("Wait for the current setup operation or transmission to finish.")
            : tr("Review and confirm removal of AetherPD from this radio."));
        remove->setAccessibleDescription(remove->toolTip());
        connect(remove, &QPushButton::clicked, this, &WaveformsDialog::onRemoveAetherPDClicked);
        rowLayout->addWidget(remove);
        m_listLayout->insertWidget(m_listLayout->count() - 1, row);
    }

    if (waveforms.isEmpty() && !pdRow) {
        m_listLayout->insertWidget(0, makeEmptyWaveformsState(m_listContainer));
        return;
    }

    for (const FlexWaveformEntry& entry : waveforms) {
        const QString name        = entry.name;
        const bool    isContainer = entry.isContainer;

        auto* row = new QFrame;
        row->setObjectName(QStringLiteral("RadioWaveformRow"));
        row->setFrameShape(QFrame::StyledPanel);
        row->setAttribute(Qt::WA_StyledBackground, true);
        auto* rowLayout = new QHBoxLayout(row);
        rowLayout->setContentsMargins(10, 7, 10, 7);
        rowLayout->setSpacing(8);

        // Name + version
        auto* nameLabel = new QLabel(
            QStringLiteral("<b>%1</b> %2")
                .arg(name.toHtmlEscaped(), entry.version.toHtmlEscaped()));
        nameLabel->setTextFormat(Qt::RichText);
        nameLabel->setAccessibleName(tr("Radio waveform %1").arg(name));
        nameLabel->setMinimumWidth(0);
        nameLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        nameLabel->setToolTip(QStringLiteral("%1 %2").arg(name, entry.version).trimmed());
        rowLayout->addWidget(nameLabel, 1);

        const auto notice = m_rowNotices.constFind(name);
        const bool rowPending = notice != m_rowNotices.constEnd() && notice->pending;
        if (notice != m_rowNotices.constEnd()) {
            auto* noticeLabel = new QLabel(notice->text, row);
            noticeLabel->setObjectName(QStringLiteral("RowNotice"));
            noticeLabel->setProperty("tone", notice->tone);
            noticeLabel->setTextFormat(Qt::PlainText);
            noticeLabel->setAccessibleName(tr("Waveform %1 status: %2").arg(name, notice->text));
            noticeLabel->setToolTip(notice->text);
            rowLayout->addWidget(noticeLabel, 0, Qt::AlignVCenter);
        }

        // Type badge
        const QString dockerBadgeText = tr("Docker");
        const QString legacyBadgeText = tr("Legacy");
        const QString badgeText = isContainer ? dockerBadgeText : legacyBadgeText;
        auto* typeLabel = new QLabel(badgeText);
        typeLabel->setObjectName(QStringLiteral("WaveformTypeBadge"));
        typeLabel->setAccessibleName(tr("Radio waveform type %1").arg(badgeText));
        typeLabel->setAlignment(Qt::AlignCenter);
        typeLabel->setFixedWidth(installedWaveformTypeBadgeWidth(typeLabel,
                                                                 dockerBadgeText,
                                                                 legacyBadgeText));
        typeLabel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        rowLayout->addWidget(typeLabel);

        auto* actionWidget = new QWidget(row);
        actionWidget->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        auto* actionLayout = new QHBoxLayout(actionWidget);
        actionLayout->setContentsMargins(0, 0, 0, 0);
        actionLayout->setSpacing(kInstalledWaveformActionButtonSpacing);

        // The remote-access shim (container or legacy waveform) gets a
        // Configure… button that opens its Tailscale settings; every other
        // waveform keeps Restart / Remove only.
        QPushButton* configureBtn = nullptr;
        if (isTailnetShimWaveform(name, isContainer)) {
            configureBtn = new QPushButton(tr("Configure…"), actionWidget);
            configureBtn->setAccessibleName(tr("Configure remote access for waveform %1").arg(name));
            connect(configureBtn, &QPushButton::clicked, this, [this, isContainer]() {
                // A CanonWindow: one at a time; a second click raises it.
                static QPointer<TailnetShimDialog> open;
                if (open) {
                    open->raise();
                    open->activateWindow();
                    return;
                }
                auto* dialog = new TailnetShimDialog(m_radioModel, !isContainer, this);
                dialog->setAttribute(Qt::WA_DeleteOnClose);
                connect(dialog, &TailnetShimDialog::resetRequested, this,
                        [this, isContainer](bool update) {
                    resetRemoteAccess(isContainer, update);
                });
                open = dialog;
                dialog->show();
            });
        }

        // The WSPR receiver: Configure… opens its settings.
        if (isWsprWaveform(name)) {
            configureBtn = new QPushButton(tr("Configure…"), actionWidget);
            configureBtn->setAccessibleName(tr("Configure the WSPR receiver"));
            connect(configureBtn, &QPushButton::clicked, this, [this, isContainer]() {
                static QPointer<WsprConfigureWindow> open;
                if (open) {
                    open->raise();
                    open->activateWindow();
                    return;
                }
                auto* window = new WsprConfigureWindow(m_radioModel, this);
                window->setAttribute(Qt::WA_DeleteOnClose);
                connect(window, &WsprConfigureWindow::reinstallRequested, this,
                        [this, isContainer, window = QPointer<WsprConfigureWindow>(window)] {
                    updateWspr(isContainer, [window](bool started) {
                        if (window && !started) {
                            window->reinstallFailed();
                        }
                    });
                });
                open = window;
                window->show();
            });
        }

        // The FT8 receiver: Configure… opens its settings. Narrower than the
        // WSPR window because the agent takes fewer settings; RFC #7114
        // proposes one capability-driven window for every shim instead.
        if (isFt8Waveform(name)) {
            configureBtn = new QPushButton(tr("Configure…"), actionWidget);
            configureBtn->setAccessibleName(tr("Configure the FT8 receiver"));
            connect(configureBtn, &QPushButton::clicked, this, [this]() {
                Ft8ConfigureWindow::showFor(m_radioModel, this);
            });
        }

        // Docker containers carry a radio-held environment (SmartSDR 4.3.16).
        // Dimmed with the reason on a radio that cannot edit it.
        QPushButton* environmentBtn = nullptr;
        if (isContainer) {
            environmentBtn = new QPushButton(tr("Environment…"), actionWidget);
            environmentBtn->setAccessibleName(tr("Edit the environment of waveform %1").arg(name));
            const QString unavailable = waveformEnvironmentUnavailableReason(m_radioModel);
            environmentBtn->setEnabled(unavailable.isEmpty() && !rowPending);
            environmentBtn->setToolTip(unavailable);
            environmentBtn->setAccessibleDescription(unavailable);
            connect(environmentBtn, &QPushButton::clicked, this, [this, name]() {
                openEnvironmentEditor(name);
            });
        }

        // Dimmed with the reason on a radio whose firmware refuses the command
        // (FLEX-6000, #6990). It is presented like Environment… above, but the
        // gate is the radio platform here, not a backend capability.
        auto* restartBtn = new QPushButton(tr("Restart"), actionWidget);
        restartBtn->setAccessibleName(tr("Restart waveform %1").arg(name));
        const QString restartUnavailable = waveformRestartUnavailableReason(
            m_radioModel ? m_radioModel->capabilities().platform : RadioPlatform::Unknown);
        restartBtn->setToolTip(restartUnavailable);
        restartBtn->setAccessibleDescription(restartUnavailable);
        connect(restartBtn, &QPushButton::clicked, this, [this, name]() {
            setRowNotice(name, tr("Restarting…"), QStringLiteral("pending"), true);
            m_radioModel->flexWaveformModel().requestRestart(name);
        });

        // Remove / Uninstall button
        const QString removeLabel = isContainer ? tr("Remove") : tr("Uninstall");
        auto* removeBtn = new QPushButton(removeLabel, actionWidget);
        removeBtn->setAccessibleName(tr("%1 waveform %2").arg(removeLabel, name));
        connect(removeBtn, &QPushButton::clicked, this, [this, name, isContainer]() {
            const QPointer<WaveformsDialog> self(this);
            const QPointer<RadioModel> model(m_radioModel);
            if (!model) { return; }
            const RadioControlSession session = model->controlSession();
            if (!confirmRadioWaveformRemoval(this, name, isContainer) || !self || !model
                || !model->controlSessionCurrent(session)) { return; }
            setRowNotice(name, isContainer ? tr("Removing…") : tr("Uninstalling…"),
                         QStringLiteral("pending"), true);
            if (isAetherGpsWaveform(name) && m_gpsTools) {
                m_gpsTools->awaitListing(false);   // holds the AetherGPS checkbox too
            }
            if (isContainer) {
                m_radioModel->flexWaveformModel().requestRemoveContainer(name);
            } else {
                m_radioModel->flexWaveformModel().requestUninstall(name);
            }
        });

        restartBtn->setEnabled(restartUnavailable.isEmpty() && !rowPending);
        // An AetherGPS change from the AetherGPS window holds its row too.
        const bool gpsChanging = isAetherGpsWaveform(name) && m_gpsTools && m_gpsTools->awaitingRadio();
        removeBtn->setEnabled(!rowPending && !gpsChanging);
        const int actionButtonWidth = std::max({
            installedWaveformActionButtonWidth(restartBtn, removeBtn),
            styledWaveformActionButtonWidth(restartBtn),
            styledWaveformActionButtonWidth(removeBtn),
            styledWaveformActionButtonWidth(configureBtn),
            styledWaveformActionButtonWidth(environmentBtn)});
        const int actionButtonCount = 2 + (configureBtn ? 1 : 0) + (environmentBtn ? 1 : 0);
        for (QPushButton* extra : {configureBtn, environmentBtn}) {
            if (!extra) {
                continue;
            }
            extra->setFixedWidth(actionButtonWidth);
            extra->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
            actionLayout->addWidget(extra);
        }
        restartBtn->setFixedWidth(actionButtonWidth);
        restartBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        removeBtn->setFixedWidth(actionButtonWidth);
        removeBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        actionWidget->setFixedWidth((actionButtonWidth * actionButtonCount)
                                    + (kInstalledWaveformActionButtonSpacing * (actionButtonCount - 1)));
        actionLayout->addWidget(restartBtn);
        actionLayout->addWidget(removeBtn);
        rowLayout->addWidget(actionWidget, 0, Qt::AlignRight | Qt::AlignVCenter);

        m_listLayout->insertWidget(m_listLayout->count() - 1, row);
    }
}

void WaveformsDialog::openEnvironmentEditor(const QString& name)
{
    // One editor per container; a second click raises it.
    if (const QPointer<WaveformEnvironmentDialog> open = m_environmentDialogs.value(name)) {
        open->raise();
        open->activateWindow();
        return;
    }
    auto* dialog = new WaveformEnvironmentDialog(m_radioModel, name, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    // The apply belongs to this window, so its outcome reaches the row even when
    // the editor is closed first.
    dialog->setApplyHandler([this](const QString& container, const WaveformEnvironment& environment) {
        const auto finished = std::make_shared<bool>(false);
        const bool started = m_radioModel->applyWaveformEnvironment(container, environment, this,
            [this, container, finished](const WaveformEnvApplyResult& result) {
                *finished = true;
                m_environmentApplies.remove(container);
                onEnvironmentApplyFinished(container, result);
                updateInstallButtonState();
                if (const QPointer<WaveformEnvironmentDialog> editor = m_environmentDialogs.value(container)) {
                    editor->showApplyResult(result);
                }
            });
        // A step refused on the spot has already reported; otherwise the row
        // waits for the radio.
        if (started && !*finished) {
            m_environmentApplies.insert(container);
            setRowNotice(container, tr("Recreating…"), QStringLiteral("pending"), true);
        }
        updateInstallButtonState();
        return started;
    });
    m_environmentDialogs.insert(name, dialog);
    dialog->show();
}

void WaveformsDialog::onEnvironmentApplyFinished(const QString& name,
                                                 const WaveformEnvApplyResult& result)
{
    using Outcome = WaveformEnvApplyResult::Outcome;
    switch (result.outcome) {
    case Outcome::Recreated:
        if (result.stagingCleared) {
            setRowNotice(name, tr("Recreated"), QStringLiteral("ok"), false);
        } else {
            setRowNotice(name, tr("Recreated, but clearing staged variables failed"),
                         QStringLiteral("error"), false);
        }
        break;
    case Outcome::RecreateFailed:
        setRowNotice(name, tr("Recreate failed: the radio reported an error"),
                     QStringLiteral("error"), false);
        break;
    case Outcome::NoConfirmation:
        setRowNotice(name, tr("Recreate not confirmed by the radio"), QStringLiteral("error"), false);
        break;
    case Outcome::Refused:
    case Outcome::Cancelled:
        setRowNotice(name, tr("Environment not applied"), QStringLiteral("error"), false);
        break;
    }
}

void WaveformsDialog::onWaveformRestarted(const QString& name, bool ok)
{
    // An environment apply reports its own outcome. A plain restart already said
    // "Restarted" on the command reply; a later result=error corrects it.
    if (m_environmentApplies.contains(name) || ok) {
        return;
    }
    setRowNotice(name, tr("Restart failed: the radio reported an error"),
                 QStringLiteral("error"), false);
}

void WaveformsDialog::setRowNotice(const QString& name, const QString& text,
                                   const QString& tone, bool pending)
{
    const quint64 serial = ++m_rowNoticeSerial;
    m_rowNotices.insert(name, RowNotice{text, tone, pending, serial});
    refreshWaveformList();
    if (!pending) {
        // A finished outcome stays long enough to read, then clears.
        QTimer::singleShot(8000, this, [this, name, serial] {
            const auto it = m_rowNotices.constFind(name);
            if (it != m_rowNotices.constEnd() && it->serial == serial) {
                m_rowNotices.remove(name);
                refreshWaveformList();
            }
        });
    }
}

void WaveformsDialog::onWaveformCommandFinished(const QString& action, const QString& name,
                                                bool ok, const QString& message)
{
    const QString why = message.isEmpty() ? tr("the radio refused it") : message;
    if (action == QLatin1String("restart")) {
        setRowNotice(name, ok ? tr("Restarted") : tr("Restart failed: %1").arg(why),
                     ok ? QStringLiteral("ok") : QStringLiteral("error"), false);
    } else if (!ok) {
        // A successful removal takes the row away; only a failure needs words.
        setRowNotice(name, tr("Remove failed: %1").arg(why), QStringLiteral("error"), false);
        if (isAetherGpsWaveform(name) && m_gpsTools) {
            m_gpsTools->stopWaiting();
        }
    } else {
        m_rowNotices.remove(name);
        refreshWaveformList();
        if (isAetherGpsWaveform(name) && m_gpsTools) {
            m_gpsTools->awaitListing(false);   // until the radio drops it
        }
    }
}

} // namespace AetherSDR

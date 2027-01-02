#include "ConnectionPanel.h"
#include "ExperimentalRadioSupport.h"
#include "core/AppSettings.h"
#include "models/ConnectionWorkspace.h"
#include "core/backends/ConnectionSharingPolicy.h"  // in-use share gate (#4448), shared with MainWindow_Session
#include "core/backends/anan/AnanDiscovery.h" // shared nickname + MAC->serial helpers
#include "core/backends/anan/P2Protocol.h"  // buildDiscovery/parseDiscoveryReply, kRadioPort
#include "core/backends/hl2/Hl2Discovery.h"   // shared nickname + MAC->serial helpers
#include "core/backends/icom/IcomCredentials.h"  // password -> OS keychain, never settings
#include "core/backends/icom/IcomSettings.h"     // host/user/ports (Principle V)
#include "core/backends/icom/IcomModels.h"       // knownModels() -> the chooser's items
#include "core/backends/hl2/MetisProtocol.h"  // discoveryRequest/parseDiscoveryReply, kMetisPort
#include "core/backends/sim/SimBackend.h"
#include "core/backends/aetherd/RemoteEngineStore.h"   // paired remote engines (family "aetherd")
#ifdef HAVE_WEBSOCKETS
#include "core/backends/aetherd/RemoteEnginePairing.h"
#endif
#include <QInputDialog>
#include <QSysInfo>
#include <QUrl>
#include "core/NetworkPathResolver.h"
#include "core/RemoteSession.h"
#include "ComboStyle.h"   // shared themed combo look (painted arrow)
#include "FramelessResizer.h"
#include "CanonDestructiveStyle.h"
#include "CanonIndicators.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>

#include <QAbstractItemView>
#include <QKeyEvent>
#include <QAbstractSpinBox>
#include <QInputDevice>
#include <QPointingDevice>
#include <QPixmap>
#include <QPen>
#include <QInputMethod>
#include <QMouseEvent>
#include <QAction>
#include <QProxyStyle>
#include <QIcon>
#include <QAbstractItemModel>
#include <QApplication>
#include <QStyledItemDelegate>
#include <QStyle>
#include <QFont>
#include <QFontMetrics>
#include <QHideEvent>
#include <QPointer>
#include <QShowEvent>
#include <QLineEdit>
#include <QFormLayout>
#include <QGuiApplication>
#include <QDialogButtonBox>
#include <QMenu>
#include <QMap>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QScrollArea>
#include <QScrollBar>
#include <QScreen>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSet>
#include <QSpinBox>
#include <QTcpSocket>
#include <QHostInfo>
#include <QUdpSocket>
#include <QNetworkDatagram>
#include <QDeadlineTimer>
#include <QTimer>
#include <QVBoxLayout>
#include <QWindow>
#include <QMediaDevices>
#include <QAudioDevice>
#include "core/ThemeManager.h"

namespace AetherSDR {

namespace {

// A list popup keeps the operator selector fully visible at native macOS scale.
class ConnectionComboStyle final : public QProxyStyle {
public:
    explicit ConnectionComboStyle(QObject* owner) { setParent(owner); }
    int styleHint(StyleHint hint, const QStyleOption* option, const QWidget* widget,
                  QStyleHintReturn* result) const override
    {
        if (hint == QStyle::SH_ComboBox_Popup) { return 0; }
        return QProxyStyle::styleHint(hint, option, widget, result);
    }
};

class ProfileSubmitFilter final : public QObject {
public:
    explicit ProfileSubmitFilter(QDialog* dialog) : QObject(dialog) {}
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        auto* combo = qobject_cast<QComboBox*>(watched);
        if (combo && event->type() == QEvent::KeyPress && !combo->view()->isVisible()) {
            auto* key = static_cast<QKeyEvent*>(event);
            if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) && !key->isAutoRepeat()
                && !(key->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))) {
                for (QPushButton* button : combo->window()->findChildren<QPushButton*>()) {
                    if (button->isDefault() && button->isEnabled() && button->isVisible()) {
                        button->click();
                        return true;
                    }
                }
            }
        }
        return QObject::eventFilter(watched, event);
    }
};

class TouchTextEntry final : public QObject {
public:
    explicit TouchTextEntry(QLineEdit* field) : QObject(field), m_field(field)
    {
        field->setAttribute(Qt::WA_InputMethodEnabled);
        const QString name = field->objectName().toLower();
        Qt::InputMethodHints hints = field->inputMethodHints();
        if (field->echoMode() == QLineEdit::Password) {
            hints = Qt::ImhHiddenText | Qt::ImhSensitiveData
                | Qt::ImhNoPredictiveText | Qt::ImhNoAutoUppercase;
        } else if (qobject_cast<QAbstractSpinBox*>(field->parentWidget())) {
            hints = Qt::ImhDigitsOnly;
        } else if (name.contains(QLatin1String("email"))) {
            hints = Qt::ImhEmailCharactersOnly | Qt::ImhNoAutoUppercase;
        } else if (name == QLatin1String("connectionmanualip")) {
            hints = Qt::ImhUrlCharactersOnly | Qt::ImhNoPredictiveText | Qt::ImhNoAutoUppercase;
        }
        if (auto* combo = qobject_cast<QComboBox*>(field->parentWidget())) {
            combo->setInputMethodHints(hints);
        }
        field->setInputMethodHints(hints);
        m_action = field->addAction(QIcon(), QLineEdit::TrailingPosition);
        m_action->setObjectName(field->objectName() + QStringLiteral("Keyboard"));
        m_action->setText(tr("Show onscreen keyboard"));
        m_action->setToolTip(m_action->text());
        connect(m_action, &QAction::triggered, this, &TouchTextEntry::showKeyboard);
        connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this] { updateIcon(); });
        field->installEventFilter(this);
        updateIcon();
        updateVisibility();
    }
    bool eventFilter(QObject*, QEvent* event) override
    {
        if (event->type() == QEvent::FocusIn || event->type() == QEvent::Show) { updateVisibility(); }
        if (event->type() == QEvent::MouseButtonRelease) {
            const auto* mouse = static_cast<QMouseEvent*>(event);
            if (mouse->pointingDevice()->type() == QInputDevice::DeviceType::TouchScreen
                || mouse->source() == Qt::MouseEventSynthesizedByQt) { m_action->setVisible(true); showKeyboard(); }
        }
        return false;
    }
private:
    void updateVisibility()
    {
        const auto devices = QInputDevice::devices();
        m_action->setVisible(std::any_of(devices.cbegin(), devices.cend(), [](const QInputDevice* device) {
            return device->type() == QInputDevice::DeviceType::TouchScreen;
        }));
    }
    void updateIcon()
    {
        QPixmap image(36, 36);
        image.setDevicePixelRatio(2);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        painter.setRenderHint(QPainter::Antialiasing);
        const QColor ink = ThemeManager::instance().color(m_field, "color.canon.muted");
        painter.setPen(QPen(ink, 1));
        painter.drawRoundedRect(QRectF(1, 3, 16, 12), 2, 2);
        for (int row = 0; row < 2; ++row) {
            for (int column = 0; column < 5; ++column) { painter.fillRect(QRectF(3 + column * 2.5, 6 + row * 3, 1.2, 1), ink); }
        }
        painter.drawLine(QPointF(5, 12), QPointF(13, 12));
        painter.end();
        m_action->setIcon(QIcon(image));
    }
    void showKeyboard()
    {
        m_field->setFocus(Qt::OtherFocusReason);
        QTimer::singleShot(0, m_field, [] { QGuiApplication::inputMethod()->show(); });
    }
    QLineEdit* m_field;
    QAction* m_action;
};

void prepareTouchTextEntries(QWidget* root)
{
    for (QLineEdit* field : root->findChildren<QLineEdit*>()) {
        if (!field->isReadOnly() && !field->property("connectionTouchEntry").toBool()) {
            field->setProperty("connectionTouchEntry", true);
            new TouchTextEntry(field);
        }
    }
}

void prepareProfileEntry(QDialog* dialog)
{
    prepareTouchTextEntries(dialog);
    auto* filter = new ProfileSubmitFilter(dialog);
    for (QComboBox* combo : dialog->findChildren<QComboBox*>()) { combo->installEventFilter(filter); }
    for (QDialogButtonBox* box : dialog->findChildren<QDialogButtonBox*>()) {
        if (QPushButton* cancel = box->button(QDialogButtonBox::Cancel)) { cancel->setIcon(QIcon()); }
    }
}

class RadioListDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        QStyleOptionViewItem background(option);
        initStyleOption(&background, index);
        background.text.clear();
        const QStyle* style = option.widget ? option.widget->style() : QApplication::style();
        style->drawControl(QStyle::CE_ItemViewItem, &background, painter, option.widget);
        const QStringList lines = index.data().toString().split('\n');
        const QRect rect = option.rect.adjusted(10, 8, -10, -8);
        painter->save();
        QFont titleFont = option.font;
        titleFont.setBold(true);
        painter->setFont(titleFont);
        painter->setPen(ThemeManager::instance().color(option.widget, "color.canon.ink"));
        const QFontMetrics titleMetrics(titleFont);
        painter->drawText(rect, Qt::AlignLeft | Qt::AlignTop, titleMetrics.elidedText(lines.value(0), Qt::ElideRight, rect.width()));
        QFont detailFont = option.font;
        if (detailFont.pointSizeF() > 1) { detailFont.setPointSizeF(detailFont.pointSizeF() - 1); }
        painter->setFont(detailFont);
        painter->setPen(ThemeManager::instance().color(option.widget, "color.canon.muted"));
        painter->drawText(rect.adjusted(0, titleMetrics.height() + 4, 0, 0), Qt::AlignLeft | Qt::AlignTop,
            QFontMetrics(detailFont).elidedText(lines.value(1), Qt::ElideRight, rect.width()));
        painter->restore();
    }
    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex&) const override
    { return {180, QFontMetrics(option.font).height() * 2 + 22}; }
};

constexpr int kSourceModeRole = Qt::UserRole + 10;
constexpr int kSourceInterfaceIdRole = Qt::UserRole + 11;
constexpr int kSourceInterfaceNameRole = Qt::UserRole + 12;
constexpr int kSourceAddressRole = Qt::UserRole + 13;
constexpr int kSourceStaleRole = Qt::UserRole + 14;
constexpr int kMaxRecentManualIps = 3;
constexpr const char* kRecentManualIpsKey = "RecentConnectByIpAddresses";
// Last radio type chosen on the "Connect by IP" page. Defaults to flex so an
// existing install keeps the behaviour it had before the selector existed.
constexpr const char* kManualRadioFamilyKey = "ConnectByIpRadioFamily";

const char* kHintLabelStyle =
    "QLabel { color: {{color.canon.muted}}; font-size: 11px; background: transparent; border: none; }";
const char* kInfoLabelStyle =
    "QLabel { color: {{color.canon.cyan}}; font-size: 11px; background: transparent; border: none; }";
const char* kErrorLabelStyle =
    "QLabel { color: {{color.accent.danger}}; font-size: 11px; background: transparent; border: none; }";

// The style guide's canon vocabulary (RFC #6226), as Network Diagnostics and
// AetherMap use it: transparent over CanonWindow's ground except the surfaces
// that hold content. Groups are raised cards, lists nested, fields on
// control; selection and focus are canon cyan.
constexpr const char* kConnectionStyle = R"(
QWidget {
    color: {{color.canon.inkSoft}};
    background: transparent;
}
QMenu,
QComboBoxPrivateContainer {
    background: {{color.canon.raised}};
}
QMenu::item { color: {{color.canon.ink}}; }
QMenu::item:selected { background: {{color.canon.control}}; color: {{color.canon.ink}}; }
QMenu::item:disabled { color: {{color.canon.muted}}; }
QMenu::item:disabled:selected { background: {{color.canon.control}}; color: {{color.canon.muted}}; }
QGroupBox {
    background: {{color.canon.raised}};
    border: 1px solid {{color.canon.line}};
    border-radius: 7px;
    margin-top: 10px;
    color: {{color.canon.ink}};
    font-weight: bold;
}
QGroupBox::title {
    subcontrol-origin: margin;
    left: 10px;
    padding: 0 4px;
    color: {{color.canon.muted}};
}
QListWidget {
    color: {{color.canon.inkSoft}};
    background: {{color.canon.nested}};
    border: 1px solid {{color.canon.line}};
    border-radius: 4px;
    padding: 2px;
    outline: none;
}
QListWidget::item:selected {
    color: {{color.canon.ink}};
    background: {{color.canon.control}};
}
QScrollBar:vertical {
    background: transparent;
    width: 12px;
    margin: 0;
}
QScrollBar::handle:vertical {
    background: {{color.canon.lineHi}};
    border-radius: 5px;
    min-height: 24px;
}
QScrollBar::add-line:vertical,
QScrollBar::sub-line:vertical {
    height: 0;
}
QPushButton {
    color: {{color.canon.keyInk|color.canon.cyan}};
    background: {{color.canon.key|color.canon.control}};
    border: 1px solid {{color.canon.lineHi}};
    border-radius: {{sizing.key.radius|4}}px;
    padding: 5px 12px;
    font-weight: 600;
}
QPushButton:hover {
    background: {{color.canon.key|color.canon.nested}};
    color: {{color.canon.aqua}};
}
QPushButton:focus {
    border-color: {{color.canon.aqua}};
}
QPushButton:disabled {
    color: {{color.canon.muted}};
    border-color: {{color.canon.line}};
    background: transparent;
}
QCheckBox {
    background: transparent;
    color: {{color.canon.inkSoft}};
}
)";

// Labels and cards here carry {{token}} placeholders, so they go through the
// theme rather than setStyleSheet(), which would resolve nothing.
void applyStyle(QWidget* widget, const QString& style)
{
    AetherSDR::ThemeManager::instance().applyStyleSheet(widget, style);
}

QJsonObject loadRoutedProfiles()
{
    const QByteArray json =
        AppSettings::instance().value("RoutedProfilesJson", "{}").toString().toUtf8();
    const QJsonDocument doc = QJsonDocument::fromJson(json);
    return doc.isObject() ? doc.object() : QJsonObject{};
}

QString normalizeManualIp(const QString& ip)
{
    const QString trimmed = ip.trimmed();
    if (trimmed.isEmpty())
        return QString();

    // A numeric address is canonicalised, so "192.168.001.5" and
    // "192.168.1.5" are one entry rather than two.
    const QHostAddress address(trimmed);
    if (!address.isNull())
        return address.toString();

    // Host names are remembered too (QHostAddress parses numeric only); the
    // IC-705's documented default is ic-705.local. The charset is conservative
    // (alphanumeric ends; letters, digits, . - _) so this widens what is stored,
    // not what reaches a resolver.
    static const QRegularExpression hostName(
        QStringLiteral("^[A-Za-z0-9]([A-Za-z0-9._-]*[A-Za-z0-9])?$"));
    if (trimmed.size() <= 253 && hostName.match(trimmed).hasMatch())
        return trimmed;

    return QString();
}

void setAutomationError(QString* error, const QString& text)
{
    if (error) {
        *error = text;
    }
}

QStringList sanitizeRecentManualIps(const QStringList& ips)
{
    QStringList sanitized;
    for (const auto& ip : ips) {
        const QString normalized = normalizeManualIp(ip);
        if (normalized.isEmpty() || sanitized.contains(normalized))
            continue;

        sanitized.append(normalized);
        if (sanitized.size() >= kMaxRecentManualIps)
            break;
    }
    return sanitized;
}

QStringList loadRecentManualIpSettings()
{
    QStringList ips;
    const QByteArray json =
        AppSettings::instance().value(kRecentManualIpsKey, "[]").toString().toUtf8();
    const QJsonDocument doc = QJsonDocument::fromJson(json);
    if (doc.isArray()) {
        const QJsonArray array = doc.array();
        for (const auto& item : array)
            ips.append(item.toString());
    }

    if (ips.isEmpty()) {
        const QString legacyLastIp =
            AppSettings::instance().value("LastRoutedRadioIp").toString();
        if (!legacyLastIp.isEmpty())
            ips.append(legacyLastIp);
    }

    return sanitizeRecentManualIps(ips);
}

void saveRecentManualIpSettings(const QStringList& ips)
{
    QJsonArray array;
    for (const auto& ip : sanitizeRecentManualIps(ips))
        array.append(ip);

    auto& settings = AppSettings::instance();
    settings.setValue(kRecentManualIpsKey,
                      QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)));
    settings.save();
}

void saveRoutedProfiles(const QJsonObject& profiles)
{
    auto& settings = AppSettings::instance();
    settings.setValue("RoutedProfilesJson",
                      QString::fromUtf8(QJsonDocument(profiles).toJson(QJsonDocument::Compact)));
    settings.save();
}

// Radio family remembered for one manual address. Older profiles predate the
// selector and carry no identity.family — treat those as flex, which is what
// they were when they were written.
QString familyFromProfile(const QJsonObject& profile)
{
    const QString family =
        profile.value("identity").toObject().value("family").toString().trimmed().toLower();
    if (family == QLatin1String(ConnectionPanel::kFamilyHl2))
        return QString::fromLatin1(ConnectionPanel::kFamilyHl2);
    if (family == QLatin1String(ConnectionPanel::kFamilyAnan))
        return QString::fromLatin1(ConnectionPanel::kFamilyAnan);
    if (family == QLatin1String(ConnectionPanel::kFamilyIcom))
        return QString::fromLatin1(ConnectionPanel::kFamilyIcom);
    if (family == QLatin1String(ConnectionPanel::kFamilyRtl))
        return QString::fromLatin1(ConnectionPanel::kFamilyRtl);
    return QString::fromLatin1(ConnectionPanel::kFamilyFlex);
}

RadioBindSettings bindSettingsFromProfile(const QJsonObject& profile)
{
    const QJsonObject bind = profile.value("bind").toObject();
    RadioBindSettings settings;
    settings.mode = bind.value("mode").toString() == "explicit"
        ? RadioBindMode::Explicit
        : RadioBindMode::Auto;
    settings.interfaceId = bind.value("interface_id").toString();
    settings.interfaceName = bind.value("interface_name").toString();
    settings.bindAddress = QHostAddress(bind.value("last_successful_ipv4").toString());
    return settings;
}

bool icomBasePortFromProfile(const QJsonObject& profile, quint16* basePort)
{
    const int stored = profile.value("icom").toObject().value("base_port").toInt(0);
    if (stored <= 0 || stored > IcomSettings::maximumBasePort()) {
        return false;
    }
    if (basePort) {
        *basePort = static_cast<quint16>(stored);
    }
    return true;
}

// A profile saved before the HL2 port row existed has no port: the radio's own.
quint16 hl2PortFromProfile(const QJsonObject& profile)
{
    const int stored = profile.value("hl2").toObject().value("port").toInt(0);
    return stored > 0 && stored <= 65535 ? static_cast<quint16>(stored) : hl2::kMetisPort;
}

// The serial (a resolved address) and the local address learned in Auto mode
// can both change at login. Match the choices the operator saved instead.
bool sameIcomPath(const QJsonObject& saved, const QJsonObject& login)
{
    const QString savedUser = saved.value("username").toString();
    const bool unassignedUser = savedUser.isEmpty() && saved.value("serial").toString().isEmpty()
        && saved.value("credentialId").toString().isEmpty();
    if (saved.value("kind") != login.value("kind") || saved.value("family") != login.value("family")
        || saved.value("host").toString().compare(login.value("host").toString(), Qt::CaseInsensitive) != 0
        || (!unassignedUser && savedUser != login.value("username").toString())
        || saved.value("lowBandwidth").toBool() != login.value("lowBandwidth").toBool()) {
        return false;
    }
    const QString civ = saved.value("civ").toString(QStringLiteral("__auto__"));
    if (civ != login.value("civ").toString(QStringLiteral("__auto__"))
        || (civ == QLatin1String("__custom__") && saved.value("customCiv") != login.value("customCiv"))) {
        return false;
    }
    const QJsonObject savedRoute = saved.value("route").toObject();
    const QJsonObject loginRoute = login.value("route").toObject();
    quint16 savedPort = IcomSettings::defaultBasePort();
    quint16 loginPort = IcomSettings::defaultBasePort();
    icomBasePortFromProfile(savedRoute, &savedPort);
    icomBasePortFromProfile(loginRoute, &loginPort);
    const auto savedBind = bindSettingsFromProfile(savedRoute);
    const auto loginBind = bindSettingsFromProfile(loginRoute);
    return savedPort == loginPort && savedBind.mode == loginBind.mode
        && (savedBind.mode == RadioBindMode::Auto || (savedBind.interfaceId == loginBind.interfaceId
            && savedBind.interfaceName == loginBind.interfaceName && savedBind.bindAddress == loginBind.bindAddress));
}

QString savedPathName(const QJsonObject& path)
{
    const QString name = path.value("name").toString().trimmed();
    return name.compare(path.value("host").toString(), Qt::CaseInsensitive) == 0 ? QString() : name;
}

void redirectWorkspacePath(QJsonObject& workspace, const QString& station, const QString& removed,
                           const QString& kept, const QString& radioGroup)
{
    QJsonObject last = workspace.value("lastConnection").toObject();
    if (last.value("stationId") == station && last.value("pathId") == removed) {
        last["pathId"] = kept;
        workspace["lastConnection"] = last;
    }
    const QString prefix = QStringLiteral("saved:") + station + ':';
    QJsonObject preferred = workspace.value("preferredPaths").toObject();
    for (const auto& key : preferred.keys()) {
        if (key.startsWith(prefix) && preferred.value(key) == removed) { preferred[key] = kept; }
    }
    if (preferred.contains(prefix + removed)) {
        const auto choice = preferred.take(prefix + removed);
        if (!preferred.contains(prefix + kept)) { preferred[prefix + kept] = choice; }
    }
    workspace["preferredPaths"] = preferred;
    QJsonObject browsed = workspace.value("browsedRadios").toObject();
    if (browsed.value(station) == removed) {
        browsed[station] = radioGroup;
        workspace["browsedRadios"] = browsed;
    }
}

// A fresh Connect by IP has a temporary ID. A selected saved connection
// carries its real ID, even if the operator just edited its destination.
void reconcileIcomPath(QJsonObject& connection, QJsonArray& paths, QJsonObject& workspace,
                       const QString& station, bool authenticated)
{
    const QJsonObject selected = ConnectionWorkspace::find(paths, connection.value("id").toString());
    if (!selected.isEmpty() && !sameIcomPath(selected, connection)) { return; }
    const QString selectedName = !authenticated && selected.isEmpty()
        ? savedPathName(connection) : savedPathName(selected);
    QString keptId, keptName;
    for (qsizetype i = 0; i < paths.size(); ++i) {
        const QJsonObject path = paths[i].toObject();
        const QString name = savedPathName(path);
        if ((!authenticated && !selected.isEmpty() && path.value("id") != selected.value("id"))
            || !sameIcomPath(path, connection)
            || (!selectedName.isEmpty() && !name.isEmpty() && name != selectedName)
            || (!keptName.isEmpty() && !name.isEmpty() && name != keptName)) { continue; }
        if (!name.isEmpty()) { keptName = name; }
        const QString id = path.value("id").toString();
        if (keptId.isEmpty()) {
            keptId = id;
            if (!authenticated) {
                // Saving an already authenticated route offline keeps its keychain reference.
                if (connection.value("credentialId").toString().isEmpty() && path.contains("credentialId")) {
                    connection["credentialId"] = path.value("credentialId");
                }
                break;
            }
        } else {
            // Older builds appended an equivalent path after connection. Preserve
            // the original tab ID and redirect saved selections to it.
            redirectWorkspacePath(workspace, station, id, keptId,
                                  connection.value("family").toString() + ':' + connection.value("serial").toString());
            paths.removeAt(i--);
        }
    }
    if (!keptId.isEmpty()) { connection["id"] = keptId; }
    if (!keptName.isEmpty() && savedPathName(connection).isEmpty()) { connection["name"] = keptName; }
}

QString staleSelectionText(const RadioBindSettings& settings)
{
    QString iface = settings.interfaceName.trimmed();
    if (iface.isEmpty())
        iface = settings.interfaceId.trimmed();
    if (iface.isEmpty())
        iface = QStringLiteral("Saved source");
    const QString addr = settings.bindAddress.isNull()
        ? QStringLiteral("unknown address")
        : settings.bindAddress.toString();
    return QStringLiteral("%1 (unavailable, last %2)").arg(iface, addr);
}

QLabel* makeWrappedLabel(const QString& text, const char* style = nullptr)
{
    auto* label = new QLabel(text);
    label->setWordWrap(true);
    if (style)
        applyStyle(label, QString::fromLatin1(style));
    return label;
}

QString smartLinkUserText(const SmartLinkAccountModel* client)
{
    if (!client)
        return QStringLiteral("Sign in to see radios at remote stations.");

    if (!client->firstName().isEmpty()) {
        const QString call = client->callsign().trimmed();
        if (!call.isEmpty()) {
            return QStringLiteral("%1 %2 (%3)")
                .arg(client->firstName().trimmed(),
                     client->lastName().trimmed(),
                     call);
        }
        return QStringLiteral("%1 %2")
            .arg(client->firstName().trimmed(), client->lastName().trimmed());
    }

    if (!client->callsign().trimmed().isEmpty())
        return QStringLiteral("Signed in as %1").arg(client->callsign().trimmed());

    return QStringLiteral("Signed in to SmartLink");
}

QString normalizedStatus(QString status)
{
    status.replace('_', ' ');
    return status.trimmed();
}

}

ConnectionPanel::ConnectionPanel(QWidget* parent, RemoteDiscovery remoteDiscovery)
    : CanonWindow(tr("Connect to a radio"), parent), m_remoteDiscovery(remoteDiscovery)
{
    m_lookupIcomHost = [this](const QString& host, HostReply reply) {
        QHostInfo::lookupHost(host, this, std::move(reply));
    };
    setObjectName(QStringLiteral("connectionPanel"));
    setAccessibleName(tr("Connect to Radio"));
    // MainWindow anchors it above the status bar before showing it, and Return
    // in a field (an IP address, a SmartLink password) must not also press the
    // first button on the page.
    setOwnerPlaced(true);
    setReturnClicksDefault(false);

    theme::setContainer(this, QStringLiteral("canon/connection"));
    applyCanonSheet(bodyWidget(), [] {
        return QString::fromLatin1(kConnectionStyle) + canonIndicatorRules();
    });
    const QString editStyle =
        "QLineEdit { border: 1px solid {{color.canon.lineHi}}; border-radius: 4px; padding: 4px 6px; "
        "background: {{color.canon.control}}; color: {{color.canon.ink}}; }"
        "QLineEdit:focus { border-color: {{color.canon.aqua}}; }";
    // Uses the shared ComboStyle (themed, real painted arrow). The override is
    // for row height: these rows are 30 px vs the 22 px applet combos the
    // template was shaped for, so the text needs a larger inset.
    const QString comboExtraRules =
        "QComboBox { padding: 4px 8px; }"
        // Pin the drop-down to the BORDER box. Without this it inherits the
        // padding above and floats inward, detached from the frame's right edge.
        "QComboBox::drop-down { subcontrol-origin: border;"
        " subcontrol-position: top right; width: 22px; border: none; }";

    // The Icom credential fields are plain QLineEdits and inherit no combo
    // styling. Uses theme tokens through ThemeManager so they follow theme
    // changes. 8 px padding matches the combos so text in this column aligns.
    const QString lineEditStyle =
        "QLineEdit { border: 1px solid {{color.background.2}}; border-radius: 2px; "
        "padding: 4px 8px; background: {{color.background.1}}; "
        "color: {{color.text.primary}}; }"
        "QLineEdit:focus { border-color: {{color.accent.bright}}; }";
    const QString modeCardStyle =
        "QCommandLinkButton { text-align: left; border: 1px solid {{color.canon.line}}; border-radius: 8px; "
        "padding: 10px 12px; background: {{color.canon.raised}}; color: {{color.canon.ink}}; }"
        "QCommandLinkButton:hover { border-color: {{color.canon.lineHi}}; background: {{color.canon.nested}}; }"
        "QCommandLinkButton:checked { border-color: {{color.canon.cyan}}; background: {{color.canon.nested}}; }";
    const QString calloutStyle =
        "QFrame#connectionCallout { border: 1px solid {{color.canon.line}}; border-radius: 8px; "
        "background: {{color.canon.nested}}; }"
        "QFrame#connectionCallout QLabel { background: transparent; border: none; }"
        "QFrame#connectionCallout QCheckBox { background: transparent; border: none; }";
    // The indicator is the canon one, from the body sheet.
    const QString lowBandwidthCheckStyle =
        "QCheckBox { color: {{color.canon.inkSoft}}; spacing: 8px; padding: 2px 0; "
        "background: transparent; border: none; }";

    auto* outer = new QVBoxLayout(bodyWidget());
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    // Canon header in place of a title bar, fixed above the scrolling body.
    auto* header = makeCanonHeader(tr("Connect to a radio"));
    header->setContentsMargins(14, 12, 14, 4);
    outer->addWidget(header);

    auto* content = new QWidget(this);
    content->setObjectName(QStringLiteral("connectionBodyContent"));
    auto* root = new QVBoxLayout(content);
    // No right margin: the 12 px band on that edge belongs to the scroll area
    // (see bodyContainer below), so adding one here would inset the body 24 px
    // from the right against 12 px on the left and 12 px on the footer.
    root->setContentsMargins(12, 6, 0, 10);
    root->setSpacing(10);
    m_rootLayout = root;
    m_bodyContent = content;

    auto* bodyScroll = new QScrollArea(this);
    bodyScroll->setObjectName(QStringLiteral("connectionBodyScrollArea"));
    bodyScroll->setAccessibleName(tr("Connection options"));
    bodyScroll->setWidgetResizable(true);
    bodyScroll->setFrameShape(QFrame::NoFrame);
    bodyScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    bodyScroll->setWidget(content);
    m_bodyScroll = bodyScroll;

    // Keep the scrollbars clear of FramelessResizer's edge-grab zone. The
    // fixed footer already carries its own inset; the scrolling body needs one
    // too because QScrollArea places its vertical bar at its outer edge.
    auto* bodyContainer = new QWidget(this);
    auto* bodyContainerLayout = new QVBoxLayout(bodyContainer);
    bodyContainerLayout->setContentsMargins(0, 0, 12, 0);
    bodyContainerLayout->setSpacing(0);
    bodyContainerLayout->addWidget(bodyScroll);
    outer->addWidget(bodyContainer, 1);

    auto* introLabel = makeWrappedLabel(
        "Pick the simplest path for your station. Most first-time users should start with "
        "\"On This Network\" and only use the IP path for VPN or routed connections.",
        kHintLabelStyle);
    introLabel->hide();

    m_modeButtons = new QButtonGroup(this);
    m_modeButtons->setExclusive(true);

    auto configureModeButton = [&](QCommandLinkButton* button,
                                   const QString& title,
                                   const QString& description,
                                   ConnectionMode mode) {
        button->setText(title);
        button->setDescription(description);
        button->setCheckable(true);
        applyStyle(button, modeCardStyle);
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        button->setMinimumHeight(100);
        m_modeButtons->addButton(button, static_cast<int>(mode));
    };

    auto* modeRow = new QHBoxLayout;
    modeRow->setSpacing(8);

    m_localModeBtn = new QCommandLinkButton(this);
    m_localModeBtn->setObjectName(QStringLiteral("connectionLocalModeButton"));
    configureModeButton(m_localModeBtn,
                        "On This Network",
                        "Recommended for new users when the radio and computer are on the same LAN.",
                        LocalMode);
    modeRow->addWidget(m_localModeBtn);

    m_smartLinkModeBtn = new QCommandLinkButton(this);
    m_smartLinkModeBtn->setObjectName(QStringLiteral("connectionSmartLinkModeButton"));
    configureModeButton(m_smartLinkModeBtn,
                        "Remote with SmartLink",
                        "Use FlexRadio SmartLink when the radio is away from this computer.",
                        SmartLinkMode);
    modeRow->addWidget(m_smartLinkModeBtn);

    m_manualModeBtn = new QCommandLinkButton(this);
    m_manualModeBtn->setObjectName(QStringLiteral("connectionManualModeButton"));
    configureModeButton(m_manualModeBtn,
                        "Connect by IP",
                        "Best for VPN or routed station access when you already know the radio IP.",
                        ManualMode);
    modeRow->addWidget(m_manualModeBtn);

    auto* setupModes = new QWidget(this);
    setupModes->setLayout(modeRow);
    setupModes->hide();

    m_modeStack = new QStackedWidget(this);
    root->addWidget(m_modeStack, 1);

    // ── Local page ────────────────────────────────────────────────────────
    auto* localPage = new QWidget(m_modeStack);
    auto* localLayout = new QVBoxLayout(localPage);
    localLayout->setContentsMargins(0, 0, 0, 0);
    localLayout->setSpacing(8);
    localLayout->addWidget(makeWrappedLabel(
        "Discovery finds radios automatically on your local network. If nothing appears, "
        "guest Wi-Fi isolation, VPN software, or firewall rules may be blocking discovery.",
        kHintLabelStyle));

    m_localStateStack = new QStackedWidget(localPage);
    localLayout->addWidget(m_localStateStack, 1);

    auto* localListPage = new QWidget(m_localStateStack);
    auto* localListLayout = new QVBoxLayout(localListPage);
    localListLayout->setContentsMargins(0, 0, 0, 0);
    localListLayout->setSpacing(8);
    auto* localGroup = new QGroupBox("Available radios", localListPage);
    auto* localGroupLayout = new QVBoxLayout(localGroup);
    m_radioList = new QListWidget(localGroup);
    m_radioList->setObjectName(QStringLiteral("connectionLocalRadioList"));
    m_radioList->setAccessibleName(tr("Available local radios"));
    m_radioList->setAccessibleDescription(
        tr("Discovered FlexRadio radios on the local network"));
    m_radioList->setSelectionMode(QAbstractItemView::SingleSelection);
    m_radioList->setWordWrap(true);
    m_radioList->setSpacing(2);
    // Bound the list height so it scrolls internally when more radios are
    // discovered than fit — otherwise on a small display (e.g. a 1024x600 Pi
    // panel) the list grew past the dialog and the Connect button and lower
    // radios became unreachable. Keep a modest minimum, cap the maximum, and
    // force the vertical scrollbar so overflow is always reachable (some
    // themes render an as-needed bar invisibly). Mirrors the WAN list below.
    m_radioList->setMinimumHeight(120);
    m_radioList->setMaximumHeight(240);
    m_radioList->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_radioList->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    m_radioList->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    localGroupLayout->addWidget(m_radioList);

    // Right-click a discovered radio to set a custom nickname without connecting
    // first. Only radios without an on-radio name store (non-Flex: HL2, sim, …)
    // are stored client-side; Flex's own "radio name" is set from Radio Setup
    // while connected, so we don't offer it here for Flex to avoid two sources of
    // truth. The nickname is persisted keyed by serial and picked up on the next
    // discovery sweep.
    m_radioList->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_radioList, &QListWidget::customContextMenuRequested, this,
            [this](const QPoint& pos) { showRadioContextMenu(pos); });
    localListLayout->addWidget(localGroup, 1);

    auto* localActionRow = new QHBoxLayout;
    localActionRow->addStretch();
    m_localConnectBtn = new QPushButton("Connect Selected Radio", localListPage);
    m_localConnectBtn->setObjectName(QStringLiteral("connectionLocalConnectButton"));
    m_localConnectBtn->setAccessibleName(tr("Connect selected local radio"));
    m_localConnectBtn->setEnabled(false);
    localActionRow->addWidget(m_localConnectBtn);
    localListLayout->addLayout(localActionRow);
    m_localStateStack->addWidget(localListPage);

    m_localEmptyState = new QWidget(m_localStateStack);
    auto* emptyLayout = new QVBoxLayout(m_localEmptyState);
    emptyLayout->setContentsMargins(0, 0, 0, 0);
    emptyLayout->setSpacing(8);
    auto* emptyCallout = new QFrame(m_localEmptyState);
    emptyCallout->setObjectName("connectionCallout");
    applyStyle(emptyCallout, calloutStyle);
    auto* emptyCalloutLayout = new QVBoxLayout(emptyCallout);
    emptyCalloutLayout->setContentsMargins(14, 14, 14, 14);
    emptyCalloutLayout->setSpacing(8);
    auto* emptyTitle = new QLabel("No local radios found yet", emptyCallout);
    AetherSDR::ThemeManager::instance().applyStyleSheet(emptyTitle, "QLabel { color: {{color.text.primary}}; font-size: 15px; font-weight: bold; "
        "background: transparent; border: none; }");
    emptyCalloutLayout->addWidget(emptyTitle);
    emptyCalloutLayout->addWidget(makeWrappedLabel(
        "AetherSDR is still listening for discovery packets. If your station is on a VPN "
        "or another routed network, switch to \"Connect by IP\" instead.",
        kHintLabelStyle));

    auto* retryBtn = new QPushButton("Retry Discovery", emptyCallout);
    auto* useSmartLinkBtn = new QPushButton("Remote with SmartLink", emptyCallout);
    auto* connectByIpBtn = new QPushButton("Connect by IP", emptyCallout);
    auto* diagnosticsBtn = new QPushButton("Open Network Diagnostics", emptyCallout);
    emptyCalloutLayout->addWidget(retryBtn);
    emptyCalloutLayout->addWidget(connectByIpBtn);
    emptyCalloutLayout->addWidget(useSmartLinkBtn);
    emptyCalloutLayout->addWidget(diagnosticsBtn);
    emptyLayout->addWidget(emptyCallout);
    emptyLayout->addStretch();
    m_localStateStack->addWidget(m_localEmptyState);
    buildRemoteEngineSection(localPage, localLayout, editStyle, comboExtraRules);

    m_modeStack->addWidget(localPage);

    // ── SmartLink page ────────────────────────────────────────────────────
    auto* smartLinkPage = new QWidget(m_modeStack);
    auto* smartLinkLayout = new QVBoxLayout(smartLinkPage);
    smartLinkLayout->setContentsMargins(0, 0, 0, 0);
    smartLinkLayout->setSpacing(8);
    smartLinkLayout->addWidget(makeWrappedLabel(
        "Use SmartLink when the radio is at another location. Sign in, choose a remote radio, "
        "then connect over the internet.",
        kHintLabelStyle));

    auto* accountGroup = new QGroupBox("SmartLink account", smartLinkPage);
    auto* accountLayout = new QVBoxLayout(accountGroup);
    accountLayout->setSpacing(6);

    m_loginForm = new QWidget(accountGroup);
    auto* loginLayout = new QFormLayout(m_loginForm);
    loginLayout->setContentsMargins(0, 0, 0, 0);
    loginLayout->setHorizontalSpacing(8);
    loginLayout->setVerticalSpacing(6);
    // Accessibility + password-manager hints.  macOS Passwords, Windows
    // Authenticator, and KDE Wallet read the OS accessibility tree to
    // associate credential fields; the objectName + accessibleName +
    // accessibleDescription tuple is what they look for.  m_loginForm
    // is named so the password manager can scope the credential pair
    // ("SmartLink login form" vs "MQTT login form").
    m_loginForm->setObjectName(QStringLiteral("smartlinkLoginForm"));
    m_loginForm->setAccessibleName(tr("SmartLink account login"));

    m_emailEdit = new QLineEdit(m_loginForm);
    applyStyle(m_emailEdit, editStyle);
    m_emailEdit->setPlaceholderText("flexradio account email");
    m_emailEdit->setObjectName(QStringLiteral("smartlinkEmail"));
    m_emailEdit->setAccessibleName(tr("SmartLink account email"));
    m_emailEdit->setAccessibleDescription(
        tr("FlexRadio account email address used to sign in to SmartLink"));
    QString storedEmail = AppSettings::instance().value("SmartLinkEmail").toString();
    if (!storedEmail.isEmpty())
        m_emailEdit->setText(QString::fromUtf8(QByteArray::fromBase64(storedEmail.toUtf8())));
    m_passwordEdit = new QLineEdit(m_loginForm);
    applyStyle(m_passwordEdit, editStyle);
    m_passwordEdit->setEchoMode(QLineEdit::Password);
    m_passwordEdit->setPlaceholderText("password");
    m_passwordEdit->setObjectName(QStringLiteral("smartlinkPassword"));
    m_passwordEdit->setAccessibleName(tr("SmartLink account password"));
    m_passwordEdit->setAccessibleDescription(
        tr("FlexRadio account password used to sign in to SmartLink"));
    loginLayout->addRow("Email:", m_emailEdit);
    loginLayout->addRow("Password:", m_passwordEdit);
    m_loginBtn = new QPushButton("Sign In", m_loginForm);
    loginLayout->addRow(QString(), m_loginBtn);
    accountLayout->addWidget(m_loginForm);

    auto* accountActionBar = new QWidget(accountGroup);
    auto* accountActionRow = new QHBoxLayout(accountActionBar);
    accountActionRow->setContentsMargins(0, 0, 0, 0);
    accountActionRow->setSpacing(10);

    m_logoutBtn = new QPushButton("Sign Out", accountActionBar);
    m_logoutBtn->setVisible(false);
    accountActionRow->addWidget(m_logoutBtn);
    m_wanDisconnectClientsBtn = new QPushButton("Disconnect Remote Clients", accountActionBar);
    m_wanDisconnectClientsBtn->setVisible(false);
    m_wanDisconnectClientsBtn->setEnabled(false);
    accountActionRow->addWidget(m_wanDisconnectClientsBtn);
    accountActionRow->addStretch();
    accountLayout->addWidget(accountActionBar);

    m_slUserLabel = makeWrappedLabel(QString());
    setAccountLine(QStringLiteral("Sign in to see radios at remote stations."), AccountTone::Hint);
    accountLayout->addWidget(m_slUserLabel);
    smartLinkLayout->addWidget(accountGroup);

    auto* remoteGroup = new QGroupBox("Remote radios", smartLinkPage);
    auto* remoteLayout = new QVBoxLayout(remoteGroup);
    remoteLayout->setSpacing(10);
    m_wanList = new QListWidget(remoteGroup);
    m_wanList->setObjectName(QStringLiteral("connectionSmartLinkRadioList"));
    m_wanList->setAccessibleName(tr("Available SmartLink radios"));
    m_wanList->setAccessibleDescription(
        tr("Remote FlexRadio radios available through SmartLink"));
    m_wanList->setSelectionMode(QAbstractItemView::SingleSelection);
    m_wanList->setWordWrap(true);
    m_wanList->setSpacing(2);
    m_wanList->setMinimumHeight(120);
    m_wanList->setMaximumHeight(160);
    m_wanList->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    remoteLayout->addWidget(m_wanList);
    m_smartLinkEmptyLabel = makeWrappedLabel(
        "Remote radios appear here after SmartLink sign-in.",
        kHintLabelStyle);
    remoteLayout->addWidget(m_smartLinkEmptyLabel);
    smartLinkLayout->addWidget(remoteGroup);

    auto* wanActionBar = new QWidget(smartLinkPage);
    auto* wanActionRow = new QHBoxLayout(wanActionBar);
    wanActionRow->setContentsMargins(0, 0, 0, 0);
    wanActionRow->setSpacing(10);
    wanActionRow->addStretch();
    m_wanConnectBtn = new QPushButton("Connect Remote Radio", wanActionBar);
    m_wanConnectBtn->setObjectName(QStringLiteral("connectionSmartLinkConnectButton"));
    m_wanConnectBtn->setAccessibleName(tr("Connect selected SmartLink radio"));
    m_wanConnectBtn->setEnabled(false);
    m_wanConnectBtn->setMinimumWidth(190);
    wanActionRow->addWidget(m_wanConnectBtn);
    smartLinkLayout->addWidget(wanActionBar);
    smartLinkLayout->addStretch(1);

    m_modeStack->addWidget(smartLinkPage);

    // ── Manual / VPN page ────────────────────────────────────────────────
    auto* manualPage = new QWidget(m_modeStack);
    auto* manualLayout = new QVBoxLayout(manualPage);
    manualLayout->setContentsMargins(0, 0, 0, 0);
    manualLayout->setSpacing(8);
    auto* manualNameRow = new QFormLayout;
    m_manualConnectionName = new QLineEdit(manualPage);
    m_manualConnectionName->setObjectName(QStringLiteral("connectionManualName"));
    m_manualConnectionName->setAccessibleName(tr("Saved connection name"));
    m_manualConnectionName->setMaxLength(128);
    m_manualConnectionName->setPlaceholderText(tr("Optional, for example IC-705 portable"));
    applyStyle(m_manualConnectionName, editStyle);
    manualNameRow->addRow(tr("Connection name:"), m_manualConnectionName);
    manualLayout->addLayout(manualNameRow);
    m_manualHintLabel = makeWrappedLabel(QString(), kHintLabelStyle);
    m_manualHintLabel->setObjectName(QStringLiteral("connectionManualHintLabel"));
    manualLayout->addWidget(m_manualHintLabel);

    auto* manualGroup = new QGroupBox("Radio IP address", manualPage);
    // Baseline floor for the collapsed page. The rows and the result line carry
    // explicit minimums of their own, but a word-wrapped QLabel under-reports
    // its height, so without this the surrounding layout can still hand the
    // group less than it needs and Qt overlaps children. The taller states
    // (Advanced expanded) are covered by the enclosing QScrollArea, which never
    // gives the body less than qSmartMinSize() and scrolls the difference.
    manualGroup->setMinimumHeight(240);
    auto* manualGroupLayout = new QVBoxLayout(manualGroup);
    manualGroupLayout->setContentsMargins(12, 14, 12, 12);
    manualGroupLayout->setSpacing(12);
    // Explicit label+field rows rather than a QFormLayout. A QFormLayout nested
    // inside the group's QVBoxLayout squeezed both rows to a few pixels tall
    // once the wrapped error message appeared below them, so the labels ended up
    // overlapping the fields. Plain rows with a fixed-width label column give
    // the two entries a stable height and keep the labels aligned.
    auto* manualForm = new QVBoxLayout;
    manualForm->setContentsMargins(0, 0, 0, 0);
    manualForm->setSpacing(10);

    constexpr int kManualLabelWidth = 96;
    constexpr int kManualFieldHeight = 30;
    // Every row's label, so the column can be squared up once they all exist.
    //
    // setMinimumWidth() alone did NOT give a column. With a Fixed size policy Qt
    // caps a widget at its own sizeHint, so a label narrower than the minimum
    // sat at 96 while "Icom password:" — which is wider than 96 — sat at its own
    // hint, and the four fields started at three different x positions. The
    // width has to come from the WIDEST label, and that is not known until the
    // last row is added.
    QList<QLabel*> manualRowLabels;
    // Returns the row CONTAINER so a caller can hide the label and the field
    // together. Takes QWidget* rather than QComboBox* because the Icom
    // credential fields are QLineEdits; both calls below it are QWidget methods.
    const auto addManualRow = [&](const QString& labelText, QWidget* field) -> QWidget* {
        auto* rowWidget = new QWidget(manualGroup);
        auto* row = new QHBoxLayout(rowWidget);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(12);
        auto* label = new QLabel(labelText, rowWidget);
        label->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        label->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        label->setMinimumHeight(kManualFieldHeight);
        manualRowLabels.append(label);
        field->setMinimumHeight(kManualFieldHeight);
        field->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        row->addWidget(label);
        row->addWidget(field, 1);
        manualForm->addWidget(rowWidget);
        return rowWidget;
    };

    // Radio type. A FlexRadio answers a TCP/4992 command-plane probe; a
    // Hermes-Lite 2 answers an HPSDR Protocol 1 discovery datagram on UDP/1024
    // and will never answer the Flex probe (and vice versa). Probing both in
    // sequence made every Flex connect pay the HL2 timeout, so the operator
    // tells us which wire protocol to speak.
    m_manualRadioTypeCombo = new QComboBox(manualGroup);
    m_manualRadioTypeCombo->setObjectName(QStringLiteral("connectionManualRadioType"));
    m_manualRadioTypeCombo->setAccessibleName(tr("Radio type"));
    m_manualRadioTypeCombo->setAccessibleDescription(
        tr("Which radio family to look for at the address below"));
    AetherSDR::applyComboStyle(m_manualRadioTypeCombo, comboExtraRules);
    m_manualRadioTypeCombo->addItem(tr("FlexRadio"), QString::fromLatin1(kFamilyFlex));
    m_manualRadioTypeCombo->addItem(tr("Hermes-Lite 2"), QString::fromLatin1(kFamilyHl2));
    m_manualRadioTypeCombo->addItem(tr("ANAN-G2"), QString::fromLatin1(kFamilyAnan));
    m_manualRadioTypeCombo->addItem(tr("Icom (network)"), QString::fromLatin1(kFamilyIcom));
#ifdef AETHER_BACKEND_RTL
    m_manualRadioTypeCombo->addItem(tr("RTL-SDR (network)"), QString::fromLatin1(kFamilyRtl));
#endif
    addManualRow(QStringLiteral("Radio type:"), m_manualRadioTypeCombo);

    m_manualIpCombo = new QComboBox(manualGroup);
    m_manualIpCombo->setObjectName(QStringLiteral("connectionManualIpCombo"));
    m_manualIpCombo->setAccessibleName(tr("Radio IP address"));
    m_manualIpCombo->setAccessibleDescription(
        tr("IP address or host name for a routed or VPN radio connection"));
    m_manualIpCombo->setEditable(true);
    m_manualIpCombo->setInsertPolicy(QComboBox::NoInsert);
    m_manualIpCombo->setMaxVisibleItems(kMaxRecentManualIps);
    AetherSDR::applyComboStyle(m_manualIpCombo, comboExtraRules);
    m_manualIpEdit = m_manualIpCombo->lineEdit();
    m_manualIpEdit->setObjectName(QStringLiteral("connectionManualIp"));
    m_manualIpEdit->setAccessibleName(tr("Radio IP address"));
    m_manualIpEdit->setAccessibleDescription(
        tr("IP address or host name for a routed or VPN radio connection"));
    m_manualIpEdit->setClearButtonEnabled(true);
    m_manualIpEdit->setPlaceholderText("Example: 10.0.0.25");
    // NO HEIGHT ON THE EDITOR. The combo around it is 30 px with 4 px of
    // vertical padding, which leaves a 22 px content box; a 26 px minimum on
    // the editor overflows that box and Qt resolves it downward, so the
    // address sat visibly below the centre of its own field — and below the
    // Radio type text in the row above it. The row's height is the combo's
    // to set (addManualRow does), and the editor fills what it is given.
    addManualRow(QStringLiteral("Radio IP:"), m_manualIpCombo);

    // Icom credentials. Hidden for every other family — see
    // updateManualFamilyHints(). An Icom will not answer the RS-BA1 handshake
    // without them, so unlike the Flex and HL2 paths this is not optional.
    m_manualIcomUserEdit = new QLineEdit(manualGroup);
    m_manualIcomUserEdit->setObjectName(QStringLiteral("connectionManualIcomUser"));
    m_manualIcomUserEdit->setAccessibleName(tr("Icom network username"));
    m_manualIcomUserEdit->setAccessibleDescription(
        tr("The network user name configured on the radio"));
    m_manualIcomUserEdit->setClearButtonEnabled(true);
    m_manualIcomUserEdit->setPlaceholderText(tr("Radio network user name"));
    ThemeManager::instance().applyStyleSheet(m_manualIcomUserEdit, lineEditStyle);
    m_manualIcomUserRow = addManualRow(QStringLiteral("Icom user:"), m_manualIcomUserEdit);

    m_manualIcomPassEdit = new QLineEdit(manualGroup);
    m_manualIcomPassEdit->setObjectName(QStringLiteral("connectionManualIcomPassword"));
    m_manualIcomPassEdit->setAccessibleName(tr("Icom network password"));
    m_manualIcomPassEdit->setAccessibleDescription(
        tr("The network password configured on the radio. Stored in the operating "
           "system keychain, never in the settings file."));
    m_manualIcomPassEdit->setEchoMode(QLineEdit::Password);
    m_manualIcomPassEdit->setPlaceholderText(tr("Radio network password"));
    ThemeManager::instance().applyStyleSheet(m_manualIcomPassEdit, lineEditStyle);
    m_manualIcomPassRow = addManualRow(QStringLiteral("Icom password:"), m_manualIcomPassEdit);

    // The RS-BA1 transport is always three UDP ports: control, CI-V and audio.
    // NAT deployments commonly forward several radios through one public IP,
    // so the operator chooses only the first external port and the next two are
    // derived. The ordinary on-radio triplet remains the zero-effort default.
    m_manualIcomPortCombo = new QComboBox(manualGroup);
    m_manualIcomPortCombo->setObjectName(QStringLiteral("connectionManualIcomPortMode"));
    m_manualIcomPortCombo->setAccessibleName(tr("Icom network ports"));
    m_manualIcomPortCombo->setAccessibleDescription(
        tr("Use the standard Icom UDP ports, or choose a custom first port for NAT. "
           "The CI-V and audio ports are the next two sequential ports."));
    AetherSDR::applyComboStyle(m_manualIcomPortCombo, comboExtraRules);
    m_manualIcomPortCombo->addItem(
        tr("Standard (%1–%2)")
            .arg(IcomSettings::defaultBasePort())
            .arg(IcomSettings::defaultBasePort() + 2),
        QStringLiteral("__standard__"));
    m_manualIcomPortCombo->addItem(tr("Custom NAT ports..."),
                                   QStringLiteral("__custom__"));
    m_manualIcomPortRow =
        addManualRow(QStringLiteral("Icom ports:"), m_manualIcomPortCombo);

    m_manualIcomBasePortSpin = new QSpinBox(manualGroup);
    m_manualIcomBasePortSpin->setObjectName(QStringLiteral("connectionManualIcomBasePort"));
    m_manualIcomBasePortSpin->setAccessibleName(tr("Icom first UDP port"));
    m_manualIcomBasePortSpin->setAccessibleDescription(
        tr("First external UDP port forwarded to the radio. AetherSDR also uses the next "
           "two ports for CI-V and audio."));
    m_manualIcomBasePortSpin->setRange(1, IcomSettings::maximumBasePort());
    m_manualIcomBasePortSpin->setValue(IcomSettings::controlPort());
    m_manualIcomBasePortSpin->setToolTip(
        tr("First of three sequential UDP ports: control, CI-V, audio"));
    m_manualIcomPortCustomRow =
        addManualRow(QStringLiteral("First UDP port:"), m_manualIcomBasePortSpin);

    if (!IcomSettings::usesDefaultPorts()) {
        m_manualIcomPortCombo->setCurrentIndex(1);
    }
    connect(m_manualIcomPortCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { syncIcomPortCustomRow(); });

    m_manualRtlPortSpin = new QSpinBox(manualGroup);
    m_manualRtlPortSpin->setObjectName(QStringLiteral("connectionManualRtlPort"));
    m_manualRtlPortSpin->setAccessibleName(tr("RTL-SDR server port"));
    m_manualRtlPortSpin->setAccessibleDescription(
        tr("TCP port of the rtl_tcp server. The usual port is %1.").arg(RtlTcpEndpoint::kDefaultPort));
    m_manualRtlPortSpin->setRange(1, 65535);
    m_manualRtlPortSpin->setValue(RtlTcpEndpoint::kDefaultPort);
    m_manualRtlPortRow = addManualRow(QStringLiteral("Server port:"), m_manualRtlPortSpin);

    m_manualRtlRateCombo = new QComboBox(manualGroup);
    m_manualRtlRateCombo->setObjectName(QStringLiteral("connectionManualRtlRate"));
    m_manualRtlRateCombo->setAccessibleName(tr("RTL-SDR sample rate"));
    m_manualRtlRateCombo->setAccessibleDescription(
        tr("Width of spectrum to stream. A lower rate needs less network speed."));
    for (const quint32 rateHz : RtlTcpEndpoint::kSampleRatesHz) {
        m_manualRtlRateCombo->addItem(tr("%1 MS/s (%2 Mbit/s)")
            .arg(rateHz / 1e6).arg(qRound(rateHz * 16 / 1e6)), rateHz);
    }
    AetherSDR::applyComboStyle(m_manualRtlRateCombo, comboExtraRules);
    m_manualRtlRateRow = addManualRow(QStringLiteral("Sample rate:"), m_manualRtlRateCombo);

    m_manualHl2PortSpin = new QSpinBox(manualGroup);
    m_manualHl2PortSpin->setObjectName(QStringLiteral("connectionManualHl2Port"));
    m_manualHl2PortSpin->setAccessibleName(tr("Hermes-Lite 2 UDP port"));
    m_manualHl2PortSpin->setAccessibleDescription(
        tr("UDP port the radio answers on. The radio's own port is %1; a relay or a "
           "port forward can use another.").arg(hl2::kMetisPort));
    m_manualHl2PortSpin->setRange(1, 65535);
    m_manualHl2PortSpin->setValue(hl2::kMetisPort);
    m_manualHl2PortRow = addManualRow(QStringLiteral("UDP port:"), m_manualHl2PortSpin);
    selectRtlServerSettings({});
    connect(m_manualRtlPortSpin, &QSpinBox::valueChanged, this, [this] { recallRtlRate(); });
    connect(m_manualRtlRateCombo, &QComboBox::currentIndexChanged, this,
            [this] { m_manualRtlRateChosen = true; });

    // CI-V is addressed: a radio on 0xA2 ignores frames to 0xA4, which looks like
    // "no scope, no TX" rather than "wrong address". Mostly a display: connect
    // asks the radio for its address (broadcast 0x19 0x00), so this names the
    // models and gives an explicit override. Non-editable with a "Custom..."
    // sentinel and hidden hex row, mirroring populateSerialPortCombo()
    // (RadioSetupDialog.cpp), which is serial-only and behind HAVE_SERIALPORT.
    m_manualIcomCivCombo = new QComboBox(manualGroup);
    m_manualIcomCivCombo->setObjectName(QStringLiteral("connectionManualIcomCivCombo"));
    m_manualIcomCivCombo->setAccessibleName(tr("Icom radio model"));
    m_manualIcomCivCombo->setAccessibleDescription(
        tr("Which Icom model to address, or Auto-detect to ask the radio for its own "
           "CI-V address."));
    AetherSDR::applyComboStyle(m_manualIcomCivCombo, comboExtraRules);
    populateIcomCivCombo();
    m_manualIcomCivRow = addManualRow(QStringLiteral("Icom CI-V:"), m_manualIcomCivCombo);

    m_ic7110Market = new QComboBox(manualGroup);
    m_ic7110Market->setObjectName(QStringLiteral("connectionIc7110Market"));
    m_ic7110Market->setAccessibleName(tr("IC-7110 radio region"));
    m_ic7110Market->addItem(tr("Japan / other / unknown"), QString{});
    m_ic7110Market->addItem(tr("United States"), QStringLiteral("US"));
    m_ic7110Market->addItem(tr("Europe"), QStringLiteral("EU"));
    AetherSDR::applyComboStyle(m_ic7110Market, comboExtraRules);
    m_ic7110MarketRow = addManualRow(tr("IC-7110 region:"), m_ic7110Market);
    const auto restoreMarket = [this] {
        const auto saved = IcomSettings::ic7110Market(m_manualIpEdit->text(), selectedIcomBasePort());
        m_ic7110Market->setCurrentIndex(qMax(0, m_ic7110Market->findData(saved)));
    };
    connect(m_manualIpEdit, &QLineEdit::textChanged, this, restoreMarket);
    connect(m_manualIcomBasePortSpin, &QSpinBox::valueChanged, this, restoreMarket);
    connect(m_manualIcomPortCombo, &QComboBox::currentIndexChanged, this, restoreMarket);
    restoreMarket();

    // The hex entry, kept for the radio whose address has been changed to
    // something no model uses, and for a shared CI-V bus where the operator is
    // selecting WHICH DEVICE rather than naming a model.
    //
    // The objectName is UNCHANGED and must stay so: the automation bridge and
    // any UI test address this field by that name, and renaming it would break
    // them silently rather than loudly.
    m_manualIcomCivEdit = new QLineEdit(manualGroup);
    m_manualIcomCivEdit->setObjectName(QStringLiteral("connectionManualIcomCivAddress"));
    m_manualIcomCivEdit->setAccessibleName(tr("Icom CI-V address"));
    m_manualIcomCivEdit->setAccessibleDescription(
        tr("The radio's CI-V address in hex, from MENU > SET > Connectors > CI-V. "
           "Only needed for a radio whose address has been changed, or to pick one "
           "device on a shared CI-V bus."));
    m_manualIcomCivEdit->setClearButtonEnabled(true);
    m_manualIcomCivEdit->setPlaceholderText(tr("e.g. A2"));
    ThemeManager::instance().applyStyleSheet(m_manualIcomCivEdit, lineEditStyle);
    m_manualIcomCivCustomRow =
        addManualRow(QStringLiteral("CI-V address:"), m_manualIcomCivEdit);

    // Automation: the hex field is hidden until "Custom..." is selected, and the
    // bridge refuses hidden widgets. Select it first:
    //     invoke connectionManualIcomCivCombo setCurrentText "Custom..."
    //     invoke connectionManualIcomCivAddress setText A2
    // or pick the model directly ("IC-9700 — A2"). The objectName is kept so
    // the refusal names the field a script already uses.
    connect(m_manualIcomCivCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { syncIcomModelRows(); });

    // ANAN-G2's front-end options (DDC0 rate, ADC select, dither,
    // randomization, the two filter-bank bypasses and the radio-speaker stream)
    // are set on Settings > Radio Setup > "ANAN Front End", which is reachable
    // with no radio connected: they configure the session a connect starts, so
    // they must be settable before the first one. The connect path reads them
    // from AnanSettings (RadioModel's populateFamilyParams()), never from this
    // form; this row only points there.
    //
    // Added straight to manualForm rather than through addManualRow(): that
    // helper gives its field a FIXED row height, which would clip a label that
    // wraps.
    auto* ananHint = makeWrappedLabel(
        QStringLiteral("Sample rate, ADC choice, dither, randomization, filter bypass and the "
                       "radio's own speaker are in Settings > Radio Setup > ANAN Front End. "
                       "They apply to the next connect."),
        kHintLabelStyle);
    ananHint->setObjectName(QStringLiteral("connectionManualAnanSetupHint"));
    ananHint->setParent(manualGroup);
    manualForm->addWidget(ananHint);
    m_manualAnanHintRow = ananHint;

    // One column, set from the widest label. Rows that are hidden for a family
    // still count: the Icom rows appear and disappear as the operator changes
    // radio type, and a column that resized with them would move the Radio type
    // and Radio IP fields sideways every time.
    {
        int labelColumnWidth = kManualLabelWidth;
        for (QLabel* label : manualRowLabels)
            labelColumnWidth = std::max(labelColumnWidth, label->sizeHint().width());
        for (QLabel* label : manualRowLabels)
            label->setFixedWidth(labelColumnWidth);
    }

    manualGroupLayout->addLayout(manualForm);

    auto* manualActionRow = new QHBoxLayout;
    manualActionRow->setSpacing(10);
    auto* manualDiagnosticsBtn = new QPushButton("Network Diagnostics", manualGroup);
    manualActionRow->addWidget(manualDiagnosticsBtn);
    manualActionRow->addStretch();
    m_manualConnectBtn = new QPushButton("Connect by IP", manualGroup);
    m_manualConnectBtn->setObjectName(QStringLiteral("connectionManualConnectButton"));
    m_manualConnectBtn->setAccessibleName(tr("Connect by IP"));
    manualActionRow->addWidget(m_manualConnectBtn);
    auto* saveManual = new QPushButton(tr("Save connection"), manualGroup);
    saveManual->setObjectName(QStringLiteral("connectionSaveManual"));
    manualActionRow->addWidget(saveManual);
    manualGroupLayout->addLayout(manualActionRow);

    m_manualResultLabel = makeWrappedLabel(QString(), kHintLabelStyle);
    // Always laid out, even when empty. A word-wrapped QLabel reports a
    // one-line minimum height, so showing a message that wraps to two or three
    // lines used to grow the page past the dialog height and Qt resolved the
    // overflow by overlapping the rows above it — the "Radio type"/"Radio IP"
    // labels ended up on top of their own entry fields. Reserving the space up
    // front keeps the page height constant whether or not a message is showing.
    m_manualResultLabel->setMinimumHeight(36);
    m_manualResultLabel->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    m_manualResultLabel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::MinimumExpanding);
    manualGroupLayout->addWidget(m_manualResultLabel);

    m_manualAdvancedToggle = new QToolButton(manualGroup);
    m_manualAdvancedToggle->setObjectName(QStringLiteral("connectionManualAdvancedToggle"));
    m_manualAdvancedToggle->setText("Advanced: choose the VPN source path");
    m_manualAdvancedToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_manualAdvancedToggle->setCheckable(true);
    m_manualAdvancedToggle->setArrowType(Qt::RightArrow);
    m_manualAdvancedToggle->setVisible(false);
    manualGroupLayout->addWidget(m_manualAdvancedToggle, 0, Qt::AlignLeft);

    m_manualAdvancedWidget = new QWidget(manualGroup);
    m_manualAdvancedWidget->setObjectName(QStringLiteral("connectionManualAdvancedSection"));
    auto* manualAdvancedLayout = new QVBoxLayout(m_manualAdvancedWidget);
    manualAdvancedLayout->setContentsMargins(8, 4, 8, 4);
    manualAdvancedLayout->setSpacing(6);
    auto* manualAdvancedHint = makeWrappedLabel(
        "Most users can leave this on Auto. Pick a source path only if your VPN creates more "
        "than one active network adapter or a saved path is no longer available.",
        kHintLabelStyle);
    manualAdvancedHint->setObjectName(QStringLiteral("connectionManualAdvancedHint"));
    manualAdvancedLayout->addWidget(manualAdvancedHint);
    auto* sourceRow = new QHBoxLayout;
    sourceRow->setContentsMargins(0, 0, 0, 0);
    sourceRow->addWidget(new QLabel("Source path:", m_manualAdvancedWidget));
    m_manualSourceCombo = new QComboBox(m_manualAdvancedWidget);
    m_manualSourceCombo->setObjectName(QStringLiteral("connectionManualSourcePath"));
    m_manualSourceCombo->setAccessibleName(tr("Manual connection source path"));
    m_manualSourceCombo->setAccessibleDescription(
        tr("Network interface or source address to use for the routed radio connection"));
    sourceRow->addWidget(m_manualSourceCombo, 1);
    manualAdvancedLayout->addLayout(sourceRow);
    m_manualSourceWarningLabel = makeWrappedLabel(QString(), kErrorLabelStyle);
    m_manualSourceWarningLabel->setVisible(false);
    manualAdvancedLayout->addWidget(m_manualSourceWarningLabel);
    m_manualAdvancedWidget->setVisible(false);
    manualGroupLayout->addWidget(m_manualAdvancedWidget);
    manualLayout->addWidget(manualGroup);
    manualLayout->addStretch();

    m_modeStack->addWidget(manualPage);

    // ── Contextual options ────────────────────────────────────────────────
    m_linkOptionsWidget = new QFrame(this);
    m_linkOptionsWidget->setObjectName("connectionCallout");
    applyStyle(m_linkOptionsWidget, calloutStyle);
    auto* optionsLayout = new QVBoxLayout(m_linkOptionsWidget);
    optionsLayout->setContentsMargins(12, 10, 12, 10);
    optionsLayout->setSpacing(6);
    auto* optionsTitle = new QLabel("Connection options for slower links", m_linkOptionsWidget);
    AetherSDR::ThemeManager::instance().applyStyleSheet(optionsTitle, "QLabel { color: {{color.text.primary}}; font-weight: bold; background: transparent; border: none; }");
    optionsLayout->addWidget(optionsTitle);
    m_lowBwHintLabel = makeWrappedLabel(QString(), kHintLabelStyle);
    optionsLayout->addWidget(m_lowBwHintLabel);
    m_lowBwCheck = new QCheckBox("Use low bandwidth mode", m_linkOptionsWidget);
    const auto remoteLowBandwidth = AppSettings::instance()
        .value("LowBandwidthRemotePreferred",
               AppSettings::instance().value("LowBandwidthConnect", "False"))
        .toString();
    m_lowBwCheck->setChecked(remoteLowBandwidth == "True");
    m_lowBwCheck->setToolTip("Reduces FFT and waterfall traffic from the radio.");
    applyStyle(m_lowBwCheck, lowBandwidthCheckStyle);
    optionsLayout->addWidget(m_lowBwCheck);
    root->addWidget(m_linkOptionsWidget);

    m_adaptiveThrottleCheck = new QCheckBox("Enable adaptive frame-rate throttle", this);
    const bool adaptiveEnabled = AppSettings::instance()
        .value("AdaptiveThrottleEnabled", "False").toString() == "True";
    m_adaptiveThrottleCheck->setChecked(adaptiveEnabled);
    m_adaptiveThrottleCheck->setToolTip(
        "Automatically reduces FFT/waterfall frame rate when network quality degrades, "
        "reducing the chance of a disconnect on congested links. "
        "Toggling while connected takes effect at the next quality update; "
        "reconnect to lift an already-applied cap immediately.");
    applyStyle(m_adaptiveThrottleCheck, lowBandwidthCheckStyle);
    connect(m_adaptiveThrottleCheck, &QCheckBox::toggled, this, [this](bool on) {
        auto& s = AppSettings::instance();
        s.setValue("AdaptiveThrottleEnabled", on ? "True" : "False");
        s.save();
        emit adaptiveThrottleEnabledChanged(on);
    });
    auto* preferences = new QWidget(this);
    auto* preferencesLayout = new QVBoxLayout(preferences);
    preferencesLayout->setContentsMargins(0, 0, 0, 0);
    preferencesLayout->addWidget(m_adaptiveThrottleCheck);

    m_autoConnectCheck = new QCheckBox("Connect to last radio on start up", this);
    m_autoConnectCheck->setChecked(
        AppSettings::instance().value("AutoConnectToLastRadio", "True").toString() == "True");
    applyStyle(m_autoConnectCheck, lowBandwidthCheckStyle);
    connect(m_autoConnectCheck, &QCheckBox::toggled, this, [](bool on) {
        auto& s = AppSettings::instance();
        s.setValue("AutoConnectToLastRadio", on ? "True" : "False");
        s.save();
    });
    preferencesLayout->addWidget(m_autoConnectCheck);

    auto* wakeOnConnect = new QCheckBox(tr("Wake Icom on connect"), this);
    wakeOnConnect->setObjectName(QStringLiteral("connectionWakeOnConnect"));
    wakeOnConnect->setAccessibleName(tr("Wake Icom on connect"));
    wakeOnConnect->setAccessibleDescription(tr(
        "If Icom identity does not answer, wake the selected supported model once. "
        "Supports IC-705, IC-7300MK2 and IC-9700, including automatic detection."));
    wakeOnConnect->setToolTip(tr(
        "Wake a supported Icom from standby only if it does not answer identification. "
        "For a custom CI-V address, select the model in Connect by IP. "
        "Does not put the radio to sleep on disconnect."));
    wakeOnConnect->setChecked(IcomSettings::wakeOnConnect());
    AetherSDR::ThemeManager::instance().applyStyleSheet(wakeOnConnect, lowBandwidthCheckStyle);
    connect(wakeOnConnect, &QCheckBox::toggled, this, [](bool on) {
        IcomSettings::setWakeOnConnect(on);
    });
    preferencesLayout->addWidget(wakeOnConnect);

    auto* standbyOnDisconnect = new QCheckBox(tr("Enter standby on Disconnect"), this);
    standbyOnDisconnect->setObjectName(QStringLiteral("connectionStandbyOnDisconnect"));
    standbyOnDisconnect->setAccessibleName(standbyOnDisconnect->text());
    const QString standbyHelp = tr(
        "Requests standby when you disconnect an idle IC-705, IC-7300MK2, or IC-9700 "
        "with its Power OFF Setting (for Remote Control) set to Standby/Shutdown.");
    standbyOnDisconnect->setAccessibleDescription(standbyHelp);
    standbyOnDisconnect->setToolTip(standbyHelp);
    standbyOnDisconnect->setChecked(IcomSettings::standbyOnDisconnect());
    AetherSDR::ThemeManager::instance().applyStyleSheet(standbyOnDisconnect, lowBandwidthCheckStyle);
    connect(standbyOnDisconnect, &QCheckBox::toggled, this, &IcomSettings::setStandbyOnDisconnect);
    preferencesLayout->addWidget(standbyOnDisconnect);

    // Demo mode (RFC #4288): offer the synthetic "AetherSDR Demo — Simulator"
    // entry in the radio list. Default on for discoverability; the choice
    // persists. Toggling just writes the setting and shows/hides the entry — the
    // connection (and backend selection) happens only when the user connects to
    // it, exactly like a real radio.
    m_showDemoCheck = new QCheckBox("Show the AetherSDR demo simulator", this);
    m_showDemoCheck->setChecked(
        AppSettings::instance().value("ShowDemoRadio", "True").toString() == "True");
    applyStyle(m_showDemoCheck, lowBandwidthCheckStyle);
    connect(m_showDemoCheck, &QCheckBox::toggled, this, [this](bool on) {
        auto& s = AppSettings::instance();
        s.setValue("ShowDemoRadio", on ? "True" : "False");
        s.save();
        if (on) addDemoRadio();
        else    removeDemoRadio();
    });
    preferencesLayout->addWidget(m_showDemoCheck);
    auto* preferencesToggle = new QToolButton(this);
    preferencesToggle->setText(tr("Startup and connection preferences"));
    preferencesToggle->setAccessibleName(tr("Startup and connection preferences"));
    preferencesToggle->setObjectName(QStringLiteral("connectionPreferencesToggle"));
    preferences->setObjectName(QStringLiteral("connectionPreferencesBody"));
    preferencesToggle->setCheckable(true);
    preferencesToggle->setArrowType(Qt::RightArrow);
    preferencesToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    root->addWidget(preferencesToggle);
    root->addWidget(preferences);
    preferences->hide();
    connect(preferencesToggle, &QToolButton::toggled, preferences, [this, preferences, preferencesToggle](bool checked) {
        preferences->setVisible(checked);
        preferencesToggle->setArrowType(checked ? Qt::DownArrow : Qt::RightArrow);
        refitToContent();
        if (checked && isVisible()) {
            QTimer::singleShot(0, this, [this, preferences] {
                resize(width(), qMax(height(), preferredClientHeight(width())));
                fitAndClampToScreen();
                m_bodyScroll->ensureWidgetVisible(preferences);
            });
        }
    });

    // ── Footer ────────────────────────────────────────────────────────────
    auto* footerRow = new QHBoxLayout;
    footerRow->setSpacing(8);
    m_statusLabel = makeWrappedLabel("Choose how you want to connect.", kHintLabelStyle);
    footerRow->addWidget(m_statusLabel, 1);
    m_disconnectBtn = new QPushButton("Disconnect", this);
    m_disconnectBtn->setObjectName(QStringLiteral("connectionDisconnectButton"));
    m_disconnectBtn->setAccessibleName(tr("Disconnect from radio"));
    m_disconnectBtn->setVisible(false);
    footerRow->addWidget(m_disconnectBtn, 0, Qt::AlignRight);

    auto* footer = new QWidget(this);
    footer->setObjectName(QStringLiteral("connectionFooter"));
    footer->setLayout(footerRow);
    footerRow->setContentsMargins(12, 0, 12, 12);
    outer->addWidget(footer);

    // Family first: applySavedSourceSelection() may override it with the
    // per-address choice remembered for whichever recent IP we preselect.
    setManualFamily(AppSettings::instance()
                        .value(kManualRadioFamilyKey, QString::fromLatin1(kFamilyFlex))
                        .toString());
    loadRecentManualIps();
    applySavedSourceSelection(m_manualIpEdit->text().trimmed());

    connect(m_modeButtons, QOverload<int>::of(&QButtonGroup::idClicked),
            this, &ConnectionPanel::onConnectionModeClicked);

    connect(retryBtn, &QPushButton::clicked, this, [this] {
        setStatusText("Refreshing local discovery…");
        emit retryDiscoveryRequested();
    });
    connect(connectByIpBtn, &QPushButton::clicked, this, [this] {
        setCurrentMode(ManualMode);
        m_manualIpEdit->setFocus();
        m_manualIpEdit->selectAll();
    });
    connect(useSmartLinkBtn, &QPushButton::clicked, this, [this] {
        setCurrentMode(SmartLinkMode);
        if (m_loginForm->isVisible())
            m_emailEdit->setFocus();
    });
    connect(diagnosticsBtn, &QPushButton::clicked,
            this, &ConnectionPanel::networkDiagnosticsRequested);
    connect(manualDiagnosticsBtn, &QPushButton::clicked,
            this, &ConnectionPanel::networkDiagnosticsRequested);

    connect(m_radioList, &QListWidget::itemSelectionChanged,
            this, &ConnectionPanel::onListSelectionChanged);
    connect(m_wanList, &QListWidget::itemSelectionChanged,
            this, &ConnectionPanel::onWanSelectionChanged);
    connect(m_localConnectBtn, &QPushButton::clicked,
            this, &ConnectionPanel::onLocalConnectClicked);
    connect(m_wanConnectBtn, &QPushButton::clicked,
            this, &ConnectionPanel::onWanConnectClicked);
    connect(m_wanDisconnectClientsBtn, &QPushButton::clicked,
            this, &ConnectionPanel::onWanDisconnectClientsClicked);
    connect(m_disconnectBtn, &QPushButton::clicked,
            this, &ConnectionPanel::disconnectRequested);
    connect(m_radioList, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) {
        if (!m_connected)
            onLocalConnectClicked();
    });
    connect(m_wanList, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) {
        if (!m_connected)
            onWanConnectClicked();
    });

    connect(m_manualConnectBtn, &QPushButton::clicked,
            this, &ConnectionPanel::onManualConnectClicked);
    connect(m_manualIpEdit, &QLineEdit::returnPressed,
            this, &ConnectionPanel::onManualConnectClicked);
    // Enter connects from the credential fields too. Without this the Icom path
    // was the one family where the keyboard could not finish the job: the
    // operator types the address, tabs to user and password — the two fields
    // only an Icom shows — and Enter did nothing, because only the address
    // field was wired. Typing a password and pressing Enter is what everyone
    // does; it should not be the one gesture that requires the mouse.
    connect(m_manualIcomUserEdit, &QLineEdit::returnPressed,
            this, &ConnectionPanel::onManualConnectClicked);
    connect(m_manualIcomPassEdit, &QLineEdit::returnPressed,
            this, &ConnectionPanel::onManualConnectClicked);
    connect(m_manualIpEdit, &QLineEdit::textChanged,
            this, &ConnectionPanel::onManualIpChanged);
    // Editing the route hands control back to the operator, including while
    // the asynchronous startup credential read is still pending.
    connect(m_manualIpEdit, &QLineEdit::textEdited, this, [this] {
        beginExplicitConnection();
    });
    connect(m_manualRadioTypeCombo, &QComboBox::activated, this, [this] {
        beginExplicitConnection();
    });
    // The address was CHOSEN, not typed — restore its remembered radio type.
    // `activated` fires only for a pick out of the popup, which is exactly the
    // gesture the per-address family restore was written for; the keystroke
    // path deliberately does not carry it (see applySavedSourceSelection).
    connect(m_manualIpCombo, &QComboBox::activated, this, [this](int) {
        beginExplicitConnection();
        applySavedSourceSelection(m_manualIpEdit->text().trimmed(),
                                  /*restoreFamily=*/true);
    });
    connect(m_manualRadioTypeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) {
                auto& settings = AppSettings::instance();
                settings.setValue(kManualRadioFamilyKey, currentManualFamily());
                settings.save();
                updateManualFamilyHints();
                setManualMessage(QString());
            });
    connect(m_manualAdvancedToggle, &QToolButton::toggled,
            this, &ConnectionPanel::onManualAdvancedToggled);
    connect(m_manualSourceCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) {
                updateManualAdvancedVisibility();
                setManualMessage(QString());
            });
    connect(m_manualSourceCombo, &QComboBox::activated, this, [this](int) {
        m_manualSourcePick = currentManualBindSettings();
    });

    const auto doLogin = [this] {
        const QString email = m_emailEdit->text().trimmed();
        const QString pass = m_passwordEdit->text();
        if (email.isEmpty() || pass.isEmpty())
            return;
        if (!prepareWorkspaceLogin(email)) { return; }
        m_loginBtn->setEnabled(false);
        m_loginBtn->setText("Signing In...");
        emit smartLinkLoginRequested(email, pass);
    };
    connect(m_loginBtn, &QPushButton::clicked, this, doLogin);
    connect(m_passwordEdit, &QLineEdit::returnPressed, this, doLogin);
    connect(m_logoutBtn, &QPushButton::clicked, this, [this] {
        if (!m_smartLink)
            return;
        if (m_smartLink->accountLocked()) {
            setStatusText(tr("Disconnect the SmartLink radio before signing out.")); return;
        }
        m_smartLink->logout();
        m_pendingSmartLinkConnection = {};
        m_wanRadios.clear();
        m_wanList->clear();
        setAccountLine(QStringLiteral("Signed out of SmartLink."), AccountTone::Hint);
        updateSmartLinkUi();
        emit smartLinkSignedOut();
    });

    // Settle the body layout so preferredClientHeight() has a real answer the
    // first time fitToScreen() asks for one. The height floor this used to set
    // is gone: the manual page is still the tallest of the three, but overflow
    // now belongs to the scroll area rather than to the top-level minimum.
    refitToContent();
    setMinimumSize(kSafeMinimumWidth, kSafeMinimumHeight);
    resize(kPreferredWidth, kPreferredHeight);

    buildWorkspace(root);
    prepareTouchTextEntries(this);
    setConnected(false);
    setCurrentMode(WorkspaceMode);
    updateLocalPageState();
    updateSmartLinkUi();
    updateManualAdvancedVisibility();
    FramelessResizer::install(this);
}

bool ConnectionPanel::event(QEvent* e)
{
    switch (e->type()) {
    // A fit is only valid for the screen, DPI and font metrics it was made
    // under. #4515 asks for it to be redone when any of those change beneath an
    // open window — dragged to a shorter monitor, scaling changed in Display
    // settings, UI font swapped. Deferred by one turn of the event loop because
    // the children have not re-laid-out by the time these arrive, so a fit
    // computed here would use the outgoing metrics.
    case QEvent::ScreenChangeInternal:
    case QEvent::ApplicationFontChange:
    case QEvent::FontChange:
    case QEvent::StyleChange:
        if (isVisible()) {
            QTimer::singleShot(0, this, [this] {
                if (isVisible())
                    fitAndClampToScreen();
            });
        }
        break;
    default:
        break;
    }
    return CanonWindow::event(e);
}

void ConnectionPanel::showEvent(QShowEvent* event)
{
    CanonWindow::showEvent(event);
    if (m_remoteEngineProbeTimer) {
        m_remoteEngineProbeTimer->start();
        QTimer::singleShot(0, this, [this] {
            if (isVisible()) { m_remoteEngineDiscovery->probe(); }
        });
    }
}

void ConnectionPanel::hideEvent(QHideEvent* event)
{
    if (m_remoteEngineProbeTimer) {
        m_remoteEngineProbeTimer->stop();
        m_remoteEngineDiscovery->stop();
    }
    CanonWindow::hideEvent(event);
}

QScreen* ConnectionPanel::screenFitTarget(QScreen* preferredScreen) const
{
    QScreen* targetScreen = preferredScreen;
    if (!targetScreen && windowHandle()) {
        targetScreen = windowHandle()->screen();
    }
    if (!targetScreen && parentWidget()) {
        targetScreen = parentWidget()->screen();
    }
    if (!targetScreen) {
        targetScreen = QGuiApplication::primaryScreen();
    }
    return targetScreen;
}

int ConnectionPanel::preferredClientHeight(int clientWidth) const
{
    if (!m_bodyContent || !m_bodyScroll) {
        return kPreferredHeight;
    }
    // Everything in `outer` except the scroll area — the title bar when it is
    // shown, the fixed footer always. Taking it as a difference rather than
    // summing the two widgets keeps this correct without duplicating which of
    // them is visible in which frameless mode.
    const int chromeHeight = sizeHint().height() - m_bodyScroll->sizeHint().height();
    int bodyHeight = chromeHeight + m_bodyContent->sizeHint().height();

    // A body wider than the viewport shows a horizontal scrollbar, and that bar
    // takes its height out of the viewport. Left out, the fit comes up exactly
    // one bar short and the dialog opens with a vertical scrollbar anyway
    // (#5811). maximumViewportSize() is the viewport with no scrollbars, which
    // is the state this fit is aiming for; the horizontal chrome around it
    // carries over unchanged to the width the caller is about to apply.
    const int viewportWidth = clientWidth
        - (width() - m_bodyScroll->maximumViewportSize().width());
    const int contentMinWidth = m_bodyContent->minimumSizeHint()
                                    .expandedTo(m_bodyContent->minimumSize())
                                    .width();
    if (contentMinWidth > viewportWidth) {
        bodyHeight += m_bodyScroll->horizontalScrollBar()->sizeHint().height();
    }
    return qMax(kPreferredHeight, bodyHeight);
}

void ConnectionPanel::fitToScreen(QScreen* preferredScreen)
{
    QScreen* targetScreen = screenFitTarget(preferredScreen);
    if (!targetScreen) {
        return;
    }

    // Realise the native window before measuring. QWindow::frameMargins() is
    // only populated once the platform window exists, so on the very first open
    // an un-created panel falls back to the style estimate — which on Windows,
    // the platform #4515 was reported on, is roughly a title bar short.
    if (!windowHandle()) {
        (void)winId();
    }

    const QRect available = targetScreen->availableGeometry();
    const QMargins frameMargins = screenFitFrameMargins();

    const int maximumClientWidth =
        qMax(1, available.width() - frameMargins.left() - frameMargins.right());
    const int maximumClientHeight =
        qMax(1, available.height() - frameMargins.top() - frameMargins.bottom());
    setMinimumSize(qMin(kSafeMinimumWidth, maximumClientWidth),
                   qMin(kSafeMinimumHeight, maximumClientHeight));

    // Shrinking is the invariant: the frame must fit the work area whatever the
    // operator wants. Growing is a courtesy, so it only applies to a height
    // this function chose — otherwise a dialog dragged short on a big screen
    // would spring back every time it was reopened.
    const int targetWidth = qMin(width(), maximumClientWidth);
    int targetHeight = qMin(height(), maximumClientHeight);
    if (height() == m_autoFitHeight) {
        targetHeight = qBound(qMin(kSafeMinimumHeight, maximumClientHeight),
                              preferredClientHeight(targetWidth),
                              maximumClientHeight);
    }
    resize(targetWidth, targetHeight);
    m_autoFitHeight = height();
}

void ConnectionPanel::fitAndClampToScreen(QScreen* preferredScreen)
{
    QScreen* targetScreen = screenFitTarget(preferredScreen);
    if (!targetScreen) {
        return;
    }
    fitToScreen(targetScreen);
    // pos() on a window is its frame top-left, the same space
    // constrainedFrameTopLeft() works in, so this is a no-op when the window
    // already fits and a pull-back-inside when it does not.
    move(constrainedFrameTopLeft(pos(), targetScreen->availableGeometry()));
}

// A CanonWindow is always frameless, so this is whatever the platform reports
// once the window exists (nothing before), not a title-bar estimate.
QMargins ConnectionPanel::screenFitFrameMargins() const
{
    return windowHandle() ? windowHandle()->frameMargins() : QMargins();
}

QSize ConnectionPanel::screenFitFrameSize() const
{
    const QMargins frameMargins = screenFitFrameMargins();
    return QSize(width() + frameMargins.left() + frameMargins.right(),
                 height() + frameMargins.top() + frameMargins.bottom());
}

QPoint ConnectionPanel::constrainedFrameTopLeft(
    const QPoint& preferredFrameTopLeft,
    const QRect& availableGeometry) const
{
    const QSize frameSize = screenFitFrameSize();
    const int maxX =
        availableGeometry.left() + availableGeometry.width() - frameSize.width();
    const int maxY =
        availableGeometry.top() + availableGeometry.height() - frameSize.height();
    return QPoint(
        qMax(availableGeometry.left(), qMin(preferredFrameTopLeft.x(), maxX)),
        qMax(availableGeometry.top(), qMin(preferredFrameTopLeft.y(), maxY)));
}

void ConnectionPanel::clearPendingIcomCredentials()
{
    m_pendingIcomPassword.clear();
    m_pendingIcomPasswordFromEnv = false;
    m_pendingIcomUsername.clear();
    m_pendingIcomHost.clear();
    m_pendingIcomStation.clear();
    m_pendingIcomConnection = {};
    m_pendingIcomSerial.clear();
    m_pendingIcomBasePort = 0;
    m_pendingIcomBindSettings = RadioBindSettings{};
    m_pendingIcomSessionBindAddress.clear();
}

ConnectionPanel::~ConnectionPanel()
{
    if (m_browseSaveTimer && m_browseSaveTimer->isActive()) { flushBrowsedRadio(); }
}

void ConnectionPanel::flushBrowsedRadio()
{
    if (m_browseSaveTimer) { m_browseSaveTimer->stop(); }
    QString error;
    if (!ConnectionWorkspace::save(m_workspace, &error)) {
        qWarning() << "ConnectionPanel: saving the browsed radio failed:" << error;
    }
}

QString ConnectionPanel::icomBinding(const QString& host, const QString& username)
{
    const QString normalized = IcomSettings::normalizeHost(host);
    return normalized.isEmpty() ? QString() : normalized + QLatin1Char('|') + username.trimmed();
}

QString ConnectionPanel::currentIcomBinding() const
{
    QString user = m_manualIcomUserEdit ? m_manualIcomUserEdit->text().trimmed() : QString();
    if (user.isEmpty()) { user = IcomSettings::username(); }   // as the connect path does
    return icomBinding(m_manualIpEdit ? m_manualIpEdit->text() : QString(), user);
}

void ConnectionPanel::latchIcomCredential(const QString& id, bool legacy, const QString& host, const QString& username)
{
    m_activeIcomCredentialId = id;
    m_allowLegacyIcomCredential = legacy;
    QString user = username.trimmed();
    if (user.isEmpty()) { user = IcomSettings::username(); }
    m_activeIcomCredentialBinding = icomBinding(host, user);
}

QString ConnectionPanel::boundIcomCredentialId() const
{
    return !m_activeIcomCredentialBinding.isEmpty() && m_activeIcomCredentialBinding == currentIcomBinding()
        ? m_activeIcomCredentialId : QString();
}

bool ConnectionPanel::legacyIcomCredentialUsable() const
{
    if (!m_allowLegacyIcomCredential) { return false; }
    // The pre-workspace password belongs to the one host it was used with.
    if (!m_activeIcomCredentialBinding.isEmpty()) { return m_activeIcomCredentialBinding == currentIcomBinding(); }
    const QString host = m_manualIpEdit ? IcomSettings::normalizeHost(m_manualIpEdit->text()) : QString();
    return !host.isEmpty() && host == IcomSettings::lastHost();
}

QString ConnectionPanel::setConnected(bool connected, const QString& radioSerial)
{
    QString savedPathId;
    // Credentials staged by probeRadio() are persisted only here, so a wrong
    // password never overwrites a working one. Scoped to the staged family: a
    // failed Icom attempt followed by a Flex connect must not write the unproven
    // Icom password.
    if (connected && !m_pendingIcomPassword.isEmpty()
        && !radioSerial.isEmpty() && m_pendingIcomSerial == radioSerial
        && currentManualFamily() == QLatin1String(kFamilyIcom)) {
        QString credentialId;
        if (!m_pendingIcomPasswordFromEnv) {
            credentialId = ConnectionWorkspace::connectionCredentialId(
                m_pendingIcomHost + QLatin1Char(':') + QString::number(m_pendingIcomBasePort), m_pendingIcomUsername);
            IcomCredentials::saveForConnection(credentialId, m_pendingIcomPassword);
            latchIcomCredential(credentialId, false, m_pendingIcomHost, m_pendingIcomUsername);
        } else {
            // An environment-supplied password stays ephemeral so an isolated
            // AETHER_SETTINGS_DIR run never writes into the operator's OS keychain
            // or marks the host as owning a legacy keychain credential.
            latchIcomCredential(QString(), false, m_pendingIcomHost, m_pendingIcomUsername);
        }
        if (!m_pendingIcomHost.isEmpty()) {
            if (!m_pendingIcomPasswordFromEnv) {
                IcomSettings::setLastHost(m_pendingIcomHost);
            }
            // The routed profile restores the family and source path for this
            // address at the next launch. Icom cannot be probed anonymously,
            // so commit it only after the authenticated session proves the
            // host and credentials together.
            const QJsonObject route = saveManualProfile(m_pendingIcomHost, m_pendingIcomBindSettings,
                m_pendingIcomSessionBindAddress, m_pendingIcomBasePort, false);
            if (!m_pendingIcomConnection.isEmpty()) {
                m_pendingIcomConnection["route"] = route;
                if (!credentialId.isEmpty()) {
                    m_pendingIcomConnection["credentialId"] = credentialId;
                } else {
                    m_pendingIcomConnection.remove("credentialId");
                }
                savedPathId = storeWorkspaceConnection(m_pendingIcomConnection, m_pendingIcomStation,
                                                       WorkspaceSave::IcomLogin);
            }
        }
    }
    if (!connected || !m_pendingIcomPassword.isEmpty()) {
        // Cleared on BOTH edges: a failed attempt must not commit on the next
        // unrelated connect, and a committed one must not commit twice.
        clearPendingIcomCredentials();
    }

    if (connected) {
        m_startupProbe = false;
    }

    m_connected = connected;
    m_disconnectBtn->setVisible(connected);
    updateActionState();
    refreshWorkspaceDetails();
    // Showing the Disconnect button is the one moment the fixed footer changes
    // height, so it is the one moment a fit made earlier stops being right —
    // and it is exactly when #4515 was reported. Cheap: fitToScreen() only
    // grows from a height it chose itself, and the clamp is a no-op for a
    // window already inside the work area.
    if (isVisible()) {
        fitAndClampToScreen();
    }
    return savedPathId;
}

void ConnectionPanel::setStatusText(const QString& text)
{
    m_statusLabel->setText(text);
}

QList<RadioInfo> ConnectionPanel::automationLocalRadios() const
{
    return m_radios;
}

bool ConnectionPanel::selectRadio(const QString& serial)
{
    for (int index = 0; index < m_radios.size(); ++index) {
        if (m_radios[index].serial == serial) {
            setCurrentMode(LocalMode);
            m_radioList->setCurrentRow(index);
            return true;
        }
    }
    for (int index = 0; index < m_wanRadios.size(); ++index) {
        if (m_wanRadios[index].serial == serial) {
            setCurrentMode(SmartLinkMode);
            m_wanList->setCurrentRow(index);
            return true;
        }
    }
    return false;
}

void ConnectionPanel::selectManualConnection()
{
    setCurrentMode(ManualMode);
}

bool ConnectionPanel::canRenameRadio(const QString& serial) const
{
    for (const RadioInfo& radio : m_radios) {
        if (radio.serial == serial) {
            return canRenameRadio(radio);
        }
    }
    return false;
}

bool ConnectionPanel::canRenameRadio(const RadioInfo& radio) const
{
    // The demo's name IS its safety label ("not on the air"); it is not the
    // operator's to replace.
    if (radio.family == SimBackend::familyName()) {
        return false;
    }
    return !radio.serial.isEmpty() && !hl2::Hl2Discovery::nicknameLivesOnRadio(radio);
}

QString ConnectionPanel::radioDisplayName(const RadioInfo& radio, const QString& fallback) const
{
    return canRenameRadio(radio)
        ? hl2::Hl2Discovery::effectiveNickname(radio.family, radio.serial, fallback)
        : fallback;
}

void ConnectionPanel::renameRadio(const QString& serial)
{
    for (const RadioInfo& radio : m_radios) {
        if (radio.serial == serial) {
            renameRadio(radio);
            return;
        }
    }
}

void ConnectionPanel::renameRadio(const RadioInfo& radio)
{
    if (!canRenameRadio(radio)) {
        return;
    }
    // The dialog itself is the owner's to build (MainWindow, as a
    // PersistentDialog).  Keeping it out of this class keeps ConnectionPanel
    // free of the frameless-dialog stack, which the startup/auto-connect
    // tests link without.
    emit radioRenameRequested(radio, hl2::Hl2Discovery::effectiveNickname(
                                         radio.family, radio.serial, QString()));
}

void ConnectionPanel::setRadioNickname(const RadioInfo& radio, const QString& nickname)
{
    hl2::Hl2Discovery::setNickname(radio.family, radio.serial, nickname.trimmed());
    for (int current = 0; current < m_radios.size(); ++current) {
        if (m_radios[current].serial == radio.serial) {
            m_radios[current].nickname = hl2::Hl2Discovery::effectiveNickname(
                radio.family, radio.serial, radio.model);
            if (QListWidgetItem* item = m_radioList->item(current)) {
                item->setText(formatLocalRadioLabel(m_radios[current]));
            }
            break;
        }
    }
    emit radioNicknameChanged();
}

bool ConnectionPanel::automationConnectLocalSerial(const QString& serial, QString* error)
{
    const QString wanted = serial.trimmed();
    if (wanted.isEmpty()) {
        setAutomationError(error, QStringLiteral("local serial selector is empty"));
        return false;
    }
    if (m_connected) {
        setAutomationError(error, QStringLiteral("already connected to a radio"));
        return false;
    }

    for (int i = 0; i < m_radios.size(); ++i) {
        if (m_radios[i].serial.compare(wanted, Qt::CaseInsensitive) == 0) {
            setCurrentMode(LocalMode);
            m_radioList->setCurrentRow(i);
            onLocalConnectClicked();
            return true;
        }
    }

    setAutomationError(
        error,
        QStringLiteral("no discovered local radio has serial '%1'").arg(wanted));
    return false;
}

QStringList ConnectionPanel::automationConnectFamilies() const
{
    QStringList families;
    for (int i = 0; i < m_manualRadioTypeCombo->count(); ++i) {
        families << m_manualRadioTypeCombo->itemData(i).toString();
    }
    return families;
}

bool ConnectionPanel::automationConnectByIp(const QString& hostOrIp,
                                            const QString& family,
                                            QString* error)
{
    const QString target = hostOrIp.trimmed();
    if (target.isEmpty()) {
        setAutomationError(error, QStringLiteral("connect ip requires an address"));
        return false;
    }
    if (m_connected) {
        setAutomationError(error, QStringLiteral("already connected to a radio"));
        return false;
    }

    const QString wantedFamily = family.trimmed().toLower();
    const QStringList families = automationConnectFamilies();
    if (!wantedFamily.isEmpty() && !families.contains(wantedFamily)) {
        setAutomationError(
            error,
            QStringLiteral("unknown radio family '%1' (use %2)")
                .arg(family.trimmed(), families.join(QStringLiteral(", "))));
        return false;
    }

    m_pendingWorkspaceConnection.clear();
    m_pendingWorkspaceStation.clear();
    m_manualConnectionName->clear();
    setCurrentMode(ManualMode);
    m_manualIpCombo->setCurrentText(target);
    m_manualIpEdit->setText(target);
    // After the address, so the per-address profile restore inside
    // applySavedSourceSelection() cannot overwrite an explicit request.
    if (!wantedFamily.isEmpty())
        setManualFamily(wantedFamily);
    if (wantedFamily == QLatin1String(kFamilyHl2)) {
        // The port saved with this address, not the one shown for another. The
        // routed profile holds one family per host; fall back to the saved HL2
        // connection when another family was last used there.
        const QString host = normalizeManualIp(target);
        QJsonObject profile = loadRoutedProfiles().value(host).toObject();
        if (!profile.contains("hl2")) {
            profile = savedManualPath(host, QString::fromLatin1(kFamilyHl2)).value("route").toObject();
        }
        m_manualHl2PortSpin->setValue(hl2PortFromProfile(profile));
    }
    if (wantedFamily == QLatin1String(kFamilyRtl)) {
        // Not whatever port the page last showed for another server.
        selectRtlServerSettings(loadRoutedProfiles().value(normalizeManualIp(target).toLower())
            .toObject().value("rtl").toObject());
    }
    if (currentManualFamily() == QLatin1String(kFamilyIcom)) {
        // Use the credential saved for this address, never one latched for another.
        const QJsonObject path = savedManualPath(normalizeManualIp(target), QString::fromLatin1(kFamilyIcom));
        if (!path.isEmpty()) {
            if (m_manualIcomUserEdit->text().trimmed().isEmpty()) {
                m_manualIcomUserEdit->setText(path.value("username").toString());
            }
            latchIcomCredential(path.value("credentialId").toString(), path.value("legacyCredentials").toBool(),
                target, m_manualIcomUserEdit->text());
        }
    }
    onManualConnectClicked();
    return true;
}

bool ConnectionPanel::automationDisconnect(QString* error)
{
    if (!m_connected) {
        setAutomationError(error, QStringLiteral("not connected to a radio"));
        return false;
    }

    emit disconnectRequested();
    return true;
}

void ConnectionPanel::saveLowBandwidthPreference(bool enabled)
{
    auto& settings = AppSettings::instance();
    const QString value = enabled ? QStringLiteral("True") : QStringLiteral("False");
    settings.setValue("LowBandwidthConnect", value);
    settings.setValue("LowBandwidthRemotePreferred", value);
    settings.save();
}

QString ConnectionPanel::formatLocalRadioLabel(const RadioInfo& radio) const
{
    if (m_remoteEngineRows.contains(radio.serial)) {
        // A remote aetherd (docs/aetherd-remote-backend.md §3): never "in use",
        // and the operator is told there is no spectrum or audio yet.
        // Until the engine has advertised, the radio behind it is not known.
        const QString title = radio.model.trimmed().isEmpty()
            ? tr("Remote engine (%1)").arg(radio.nickname.trimmed())
            : tr("%1 — remote engine (%2)").arg(radio.model.trimmed(), radio.nickname.trimmed());
        QString detail = tr("Mirrors the engine at %1 • tuning and receive controls, no spectrum or audio yet")
                             .arg(radio.address.toString());
        if (!aetherd::RemoteEngineStore::persistentStoreAvailable()) {
            detail += tr(" • paired for this session only");
        }
        return title + QLatin1Char('\n') + detail;
    }
    QString title = radio.model.trimmed();
    if (!radio.nickname.trimmed().isEmpty())
        title += QStringLiteral("  %1").arg(radio.nickname.trimmed());
    if (!radio.callsign.trimmed().isEmpty())
        title += QStringLiteral("  %1").arg(radio.callsign.trimmed());
    if (title.trimmed().isEmpty())
        title = QStringLiteral("Radio");
    if (title == radio.model.trimmed() && !radio.address.isNull())
        title += QStringLiteral("  %1").arg(radio.address.toString());

    QString detail;
    if (!radio.guiClientStations.isEmpty()) {
        const QString station = radio.guiClientStations.first().trimmed();
        detail = station.isEmpty()
            ? QStringLiteral("Shared radio on your network via multiFLEX")
            : QStringLiteral("Shared radio on your network via multiFLEX at %1").arg(station);
    } else if (!radio.address.isNull()) {
        detail = QStringLiteral("Ready on your local network • %1").arg(radio.address.toString());
    } else {
        detail = QStringLiteral("Ready on your local network");
    }

    if (!radio.turfRegion.trimmed().isEmpty())
        detail += QStringLiteral(" • %1").arg(radio.turfRegion.trimmed());

    return title + QLatin1Char('\n') + detail;
}

QString ConnectionPanel::formatWanRadioLabel(const WanRadioInfo& radio) const
{
    QString title = radio.model.trimmed();
    if (!radio.nickname.trimmed().isEmpty())
        title += QStringLiteral("  %1").arg(radio.nickname.trimmed());
    if (!radio.callsign.trimmed().isEmpty())
        title += QStringLiteral("  %1").arg(radio.callsign.trimmed());
    if (title.trimmed().isEmpty())
        title = QStringLiteral("SmartLink radio");

    QString detail = QStringLiteral("Remote via SmartLink");
    const QString status = normalizedStatus(radio.status);
    if (!status.isEmpty() && status.compare(QStringLiteral("Available"), Qt::CaseInsensitive) != 0)
        detail += QStringLiteral(" • %1").arg(status);
    else
        detail += QStringLiteral(" • Ready to connect");

    if (!radio.guiClientStations.trimmed().isEmpty())
        detail += QStringLiteral(" • station %1").arg(radio.guiClientStations.trimmed());
    // The SmartLink path stays listed so it can be saved; the label points at
    // the faster LAN path for the same radio.
    if (std::any_of(m_radios.cbegin(), m_radios.cend(),
                    [&radio](const RadioInfo& lan) { return !radio.serial.isEmpty() && lan.serial == radio.serial; }))
        detail += QStringLiteral(" • ") + tr("also on your local network");

    return title + QLatin1Char('\n') + detail;
}

void ConnectionPanel::setManualMessage(const QString& text, bool error)
{
    if (text.trimmed().isEmpty()) {
        // Cleared, not hidden: the label keeps its reserved height so the rows
        // above it do not shift (and overlap) when a message comes and goes.
        m_manualResultLabel->clear();
        return;
    }

    m_manualResultLabel->setText(text);
    applyStyle(m_manualResultLabel, QString::fromLatin1(error ? kErrorLabelStyle : kInfoLabelStyle));
    m_manualResultLabel->setVisible(true);
    // A long message wraps to more lines than the reserved height covers.
    refitToContent();
    if (error && !m_startupProbe && !m_attemptTarget.isEmpty()) { emit connectionNeedsAttention(text); }
}

void ConnectionPanel::updateLocalPageState()
{
    // A LAN sighting changes the "also on your local network" note on the
    // SmartLink rows for the same radio.
    for (int i = 0; i < m_wanRadios.size() && i < m_wanList->count(); ++i) {
        const QString label = formatWanRadioLabel(m_wanRadios[i]);
        if (m_wanList->item(i)->text() != label) { m_wanList->item(i)->setText(label); }
    }
    const bool hasRadios = !m_radios.isEmpty();
    m_localStateStack->setCurrentIndex(hasRadios ? 0 : 1);

    if (hasRadios && !m_radioList->currentItem())
        m_radioList->setCurrentRow(0);

    updateActionState();
    refreshWorkspace();
}

void ConnectionPanel::setAccountLine(const QString& text, AccountTone tone)
{
    m_slUserTone = tone;
    m_slUserLabel->setText(text);
    const char* style = tone == AccountTone::Info  ? kInfoLabelStyle
                      : tone == AccountTone::Error ? kErrorLabelStyle
                                                   : kHintLabelStyle;
    applyStyle(m_slUserLabel, QString::fromLatin1(style));
}

void ConnectionPanel::updateSmartLinkUi()
{
    const bool authed = m_smartLink && m_smartLink->isAuthenticated();
    const bool hasWanRadios = authed && !m_wanRadios.isEmpty();

    m_loginForm->setVisible(!authed);
    m_logoutBtn->setVisible(authed);
    m_wanDisconnectClientsBtn->setVisible(authed);
    m_wanList->setVisible(hasWanRadios);
    m_wanConnectBtn->setVisible(authed);

    if (authed) {
        if (m_slUserLabel->text().trimmed().isEmpty() || m_slUserTone == AccountTone::Hint)
            setAccountLine(smartLinkUserText(m_smartLink), AccountTone::Info);
        if (hasWanRadios) {
            m_smartLinkEmptyLabel->setVisible(false);
        } else {
            m_smartLinkEmptyLabel->setText(
                "No SmartLink radios are available right now. If the station is on your current "
                "LAN, it will appear on the local page instead.");
            m_smartLinkEmptyLabel->setVisible(true);
        }
    } else {
        if (m_slUserLabel->text().trimmed().isEmpty())
            setAccountLine(QStringLiteral("Sign in to see radios at remote stations."), AccountTone::Hint);
        m_smartLinkEmptyLabel->setText("Remote radios appear here after SmartLink sign-in.");
        m_smartLinkEmptyLabel->setVisible(true);
    }

    if (hasWanRadios && !m_wanList->currentItem())
        m_wanList->setCurrentRow(0);

    updateActionState();
    refreshWorkspace();
}

void ConnectionPanel::updateActionState()
{
    m_localConnectBtn->setEnabled(!m_connected && m_radioList->currentItem() != nullptr);

    const bool smartLinkReady = !m_connected
        && m_smartLink
        && m_smartLink->isAuthenticated()
        && m_wanList->currentItem() != nullptr;
    m_wanConnectBtn->setEnabled(smartLinkReady);

    const int wanRow = m_wanList->currentRow();
    const bool remoteClientsAvailable = wanRow >= 0
        && wanRow < m_wanRadios.size()
        && !m_wanRadios[wanRow].guiClientHandles.trimmed().isEmpty();
    const bool smartLinkDisconnectReady = m_smartLink
        && m_smartLink->isAuthenticated()
        && m_smartLink->isConnected()
        && remoteClientsAvailable;
    m_wanDisconnectClientsBtn->setEnabled(smartLinkDisconnectReady);

    const bool manualReady = !m_connected && !m_manualIpEdit->text().trimmed().isEmpty();
    m_manualConnectBtn->setEnabled(manualReady);
}

void ConnectionPanel::updateLowBandwidthVisibility()
{
    const auto mode = static_cast<ConnectionMode>(m_modeStack->currentIndex());
    const bool slowLinksVisible = mode == SmartLinkMode || mode == ManualMode;
    m_linkOptionsWidget->setVisible(slowLinksVisible);

    if (!slowLinksVisible)
        return;

    if (mode == SmartLinkMode) {
        m_lowBwHintLabel->setText(
            "Recommended for SmartLink, hotel Wi-Fi, LTE, or other internet paths where "
            "waterfall and FFT traffic may feel heavy.");
    } else {
        m_lowBwHintLabel->setText(
            "Helpful on VPN or routed links when the radio is reachable by IP but the network "
            "feels slower than a normal local LAN.");
    }
}

void ConnectionPanel::updateManualAdvancedVisibility()
{
    const auto family = NetworkPathResolver::targetFamily(
        m_manualIpEdit ? m_manualIpEdit->text() : QString());
    const auto candidates = NetworkPathResolver::enumerateCandidates(family);
    // One IPv6 adapter normally has a GUA and a ULA; that is not a choice of
    // path, so IPv6 counts adapters. IPv4 keeps counting addresses.
    qsizetype paths = candidates.size();
    if (family == QAbstractSocket::IPv6Protocol) {
        QSet<QString> interfaces;
        for (const auto& candidate : candidates)
            interfaces.insert(candidate.interfaceId);
        paths = interfaces.size();
    }
    const RadioBindSettings settings = currentManualBindSettings();
    const bool hasExplicitSelection = settings.mode == RadioBindMode::Explicit;
    const bool showToggle = paths > 1
        || hasExplicitSelection
        || m_manualSourceWarningLabel->isVisible();

    m_manualAdvancedToggle->setVisible(showToggle);
    if (!showToggle) {
        if (m_manualAdvancedToggle->isChecked()) {
            const QSignalBlocker blocker(m_manualAdvancedToggle);
            m_manualAdvancedToggle->setChecked(false);
        }
        m_manualAdvancedToggle->setArrowType(Qt::RightArrow);
        m_manualAdvancedWidget->setVisible(false);
    } else if (hasExplicitSelection || m_manualSourceWarningLabel->isVisible()) {
        const QSignalBlocker blocker(m_manualAdvancedToggle);
        m_manualAdvancedToggle->setChecked(true);
        m_manualAdvancedToggle->setArrowType(Qt::DownArrow);
        m_manualAdvancedWidget->setVisible(true);
    } else {
        m_manualAdvancedWidget->setVisible(m_manualAdvancedToggle->isChecked());
        m_manualAdvancedToggle->setArrowType(
            m_manualAdvancedToggle->isChecked() ? Qt::DownArrow : Qt::RightArrow);
    }

    // Expanding the Advanced section is the biggest single height change this
    // page has, and it happens on its own whenever a saved source path goes
    // stale — the exact VPN case this feature exists for. The extra height goes
    // into the scroll range now, not into the top-level minimum; this only
    // re-activates the body layout so the new hint is published immediately
    // rather than on the next spontaneous relayout.
    refitToContent();
}

void ConnectionPanel::setCurrentMode(ConnectionMode mode)
{
    if (m_modeButtons->checkedId() != static_cast<int>(mode)) {
        const QSignalBlocker blocker(m_modeButtons);
        if (auto* button = m_modeButtons->button(static_cast<int>(mode)))
            button->setChecked(true);
    }

    m_modeStack->setCurrentIndex(static_cast<int>(mode));
    for (int i = 0; i < m_modeStack->count(); ++i) {
        m_modeStack->widget(i)->setSizePolicy(i == static_cast<int>(mode) ? QSizePolicy::Preferred : QSizePolicy::Ignored,
            i == static_cast<int>(mode) ? QSizePolicy::Expanding : QSizePolicy::Ignored);
    }
    m_modeStack->updateGeometry();
    updateLowBandwidthVisibility();
    updateActionState();
}

void ConnectionPanel::onConnectionModeClicked(int id)
{
    setCurrentMode(static_cast<ConnectionMode>(id));
}

void ConnectionPanel::showRadioContextMenu(const QPoint& pos)
{
    QListWidgetItem* item = m_radioList->itemAt(pos);
    if (!item)
        return;
    const int row = m_radioList->row(item);
    if (row < 0 || row >= m_radios.size())
        return;
    const RadioInfo radio = m_radios[row];

    if (m_remoteEngineRows.contains(radio.serial)) {
        QMenu menu(this);
        QAction* tailnet = menu.addAction(tr("Set Tailnet Address…"));
        QAction* forget = menu.addAction(tr("Forget This Engine"));
        QAction* chosen = menu.exec(m_radioList->mapToGlobal(pos));
        const QString engineId = aetherd::RemoteEngineCredentials::engineIdOf(radio.serial);
        if (chosen == tailnet) { editRemoteEngineTailnet(engineId); }
        else if (chosen == forget) { forgetRemoteEngine(engineId); }
        return;
    }

    // Flex stores its name on the radio itself (set from Radio Setup while
    // connected); offering a client-side override here would create two sources
    // of truth. So the client-side nickname is only for families without an
    // on-radio store (HL2, sim, any future non-Flex backend).
    if (hl2::Hl2Discovery::nicknameLivesOnRadio(radio))
        return;
    // The demo's name is its "not on the air" safety label (canRenameRadio).
    if (radio.family == SimBackend::familyName())
        return;

    QMenu menu(this);
    QAction* setNick = menu.addAction(tr("Set Nickname…"));
    const bool hasCustom =
        hl2::Hl2Discovery::hasCustomNickname(radio.family, radio.serial);
    QAction* clearNick = hasCustom ? menu.addAction(tr("Clear Nickname")) : nullptr;

    QAction* chosen = menu.exec(m_radioList->mapToGlobal(pos));
    if (!chosen)
        return;

    if (chosen == setNick) {
        renameRadio(radio.serial);
        return;
    } else if (clearNick && chosen == clearNick) {
        hl2::Hl2Discovery::setNickname(radio.family, radio.serial, QString());
    }

    // Reflect the change immediately: re-label this row from the saved setting
    // rather than waiting for the next discovery sweep.
    // Discovery may remove or reorder rows while either nested loop runs.
    // Resolve the radio again instead of retaining a QListWidgetItem pointer.
    for (int i = 0; i < m_radios.size(); ++i) {
        RadioInfo& updated = m_radios[i];
        if (updated.family != radio.family || updated.serial != radio.serial) {
            continue;
        }
        updated.nickname = hl2::Hl2Discovery::effectiveNickname(
            updated.family, updated.serial, updated.model);
        if (QListWidgetItem* currentItem = m_radioList->item(i)) {
            currentItem->setText(formatLocalRadioLabel(updated));
        }
        break;
    }
    emit radioNicknameChanged();
}

void ConnectionPanel::onRadioDiscovered(const RadioInfo& radio)
{
    for (int i = 0; i < m_radios.size(); ++i) {
        if (m_radios[i].serial == radio.serial) {
            m_radios[i] = radio;
            if (auto* item = m_radioList->item(i))
                item->setText(formatLocalRadioLabel(radio));
            updateLocalPageState();
            emit radioAvailabilityChanged();
            return;
        }
    }

    m_radios.append(radio);
    m_radioList->addItem(formatLocalRadioLabel(radio));
    if (m_radioList->count() == 1)
        m_radioList->setCurrentRow(0);

    // Demo mode: keep the synthetic entry sorted LAST so a real radio always
    // takes precedence in the list and the demo never gets in the way (RFC
    // #4288). If a real radio was just added while the demo is present, move the
    // demo to the bottom. (No-op when the entry being added IS the demo.)
    if (radio.serial != SimBackend::demoSerial()) {
        moveDemoRadioToBottom();
    }
    updateLocalPageState();
    emit radioAvailabilityChanged();
}

void ConnectionPanel::moveDemoRadioToBottom()
{
    const QString demoSerial = SimBackend::demoSerial();
    for (int i = 0; i < m_radios.size(); ++i) {
        if (m_radios[i].serial != demoSerial) {
            continue;
        }
        if (i == m_radios.size() - 1) {
            return;   // already last
        }
        const bool wasSelected = m_radioList->currentRow() == i;
        const RadioInfo demo = m_radios.takeAt(i);
        delete m_radioList->takeItem(i);
        m_radios.append(demo);
        m_radioList->addItem(formatLocalRadioLabel(demo));
        // A real radio outranks the demo: never leave the demo auto-selected
        // once something real is present.
        if (wasSelected && m_radioList->count() > 1) {
            m_radioList->setCurrentRow(0);
        }
        return;
    }
}

void ConnectionPanel::onRadioUpdated(const RadioInfo& radio)
{
    for (int i = 0; i < m_radios.size(); ++i) {
        if (m_radios[i].serial == radio.serial) {
            m_radios[i] = radio;
            if (auto* item = m_radioList->item(i))
                item->setText(formatLocalRadioLabel(radio));
            refreshWorkspace();
            emit radioAvailabilityChanged();
            return;
        }
    }
}

void ConnectionPanel::onRadioLost(const QString& serial)
{
    for (int i = 0; i < m_radios.size(); ++i) {
        if (m_radios[i].serial == serial) {
            delete m_radioList->takeItem(i);
            m_radios.removeAt(i);
            emit radioAvailabilityChanged();
            break;
        }
    }

    updateLocalPageState();
}

void ConnectionPanel::addDemoRadio()
{
    RadioInfo demo;
    // Impersonate a FLEX so AE's model/band logic treats it like a normal radio;
    // the nickname carries the unmistakable "not on the air" label. The serial is
    // SimBackend::demoSerial() so the backend factory can recognize this target.
    demo.name = QStringLiteral("FLEX-6700");
    demo.model = SimBackend::demoModelName();
    demo.serial = SimBackend::demoSerial();
    // The demo is its own BACKEND FAMILY, even though it impersonates a Flex in
    // the picker. RadioModel::connectToRadio switches backends on this field, so
    // leaving it empty (defaulting to "flex") made the family switch build a
    // FlexBackend for the demo target — and the demo then ran on the wrong
    // backend entirely. One selector, and this is it.
    demo.family = SimBackend::familyName();
    demo.version = QStringLiteral("0.0.0.0");
    demo.nickname = QStringLiteral("Simulator (not on the air)");
    demo.callsign = QStringLiteral("DEMO");
    demo.address = QHostAddress(QHostAddress::LocalHost);   // synthetic; never dialed
    demo.port = 4992;
    demo.status = QStringLiteral("Available");
    demo.isSystemModel = false;
    demo.multiFlexEnabled = false;

    // Reuse the normal discovery ingest path (dedupes by serial), so the demo
    // entry behaves exactly like a discovered radio in the list.
    onRadioDiscovered(demo);
}

void ConnectionPanel::removeDemoRadio()
{
    onRadioLost(SimBackend::demoSerial());
}

void ConnectionPanel::onListSelectionChanged()
{
    updateActionState();
}

void ConnectionPanel::onWanSelectionChanged()
{
    updateActionState();
}

void ConnectionPanel::onLocalConnectClicked()
{
    const int row = m_radioList->currentRow();
    if (m_connected || row < 0 || row >= m_radios.size())
        return;
    beginExplicitConnection();
    if (!m_dispatchingTarget) { m_pendingWorkspaceStation.clear(); m_pendingWorkspaceConnection.clear(); }

    const RadioInfo info = m_radios[row];
    // F5 (#4448): an in-use radio of a single-client family can't be shared,
    // and connecting would wedge both clients. Fail closed. The rule lives in
    // ConnectionSharingPolicy.h — one home, shared with the startup
    // auto-connect gate in MainWindow_Session.
    if (info.inUse && !AetherSDR::familySupportsSharedInUseConnect(info.family)) {
        setStatusText(QStringLiteral(
            "%1 is already in use by another client and can't be shared.")
            .arg(info.model));
        return;
    }

    // Low bandwidth mode is a slow-link concession, and for a Flex on the LAN it
    // is meaningless — so a local Flex connect clears it. Do NOT clear it for
    // other families: on the HL2 the same preference caps the panadapter span
    // (there the span IS the data rate), and unconditionally writing False here
    // meant that ceiling could never engage on the HL2's only discovery path.
    // (#4470)
    // A Flex discovered at a tailnet address is not on the LAN: there the
    // slow-link concession is meaningful, so apply the user's remote preference
    // (the value the Connection options checkbox starts from) instead.
    if (info.family.compare(QLatin1String("flex"), Qt::CaseInsensitive) == 0) {
        auto& settings = AppSettings::instance();
        if (AetherSDR::isRemoteRadioSession(false, info)) {
            settings.setValue("LowBandwidthConnect",
                settings.value("LowBandwidthRemotePreferred",
                               settings.value("LowBandwidthConnect", "False")));
        } else {
            settings.setValue("LowBandwidthConnect", "False");
        }
        settings.save();
    }

    // A staged Icom credential belongs to the attempt it was staged for.
    clearPendingIcomCredentials();
    emit connectRequested(info);
}

void ConnectionPanel::onWanConnectClicked()
{
    const int row = m_wanList->currentRow();
    if (m_connected || row < 0 || row >= m_wanRadios.size())
        return;
    beginExplicitConnection();
    if (!m_dispatchingTarget) { m_pendingWorkspaceStation.clear(); m_pendingWorkspaceConnection.clear(); }
    // A staged Icom credential belongs to the attempt it was staged for.
    clearPendingIcomCredentials();

    saveLowBandwidthPreference(m_lowBwCheck->isChecked());
    emit wanConnectRequested(m_wanRadios[row]);
}

void ConnectionPanel::onWanDisconnectClientsClicked()
{
    const int row = m_wanList->currentRow();
    if (row < 0 || row >= m_wanRadios.size())
        return;

    emit wanDisconnectClientsRequested(m_wanRadios[row]);
}

void ConnectionPanel::setSmartLinkAccountModel(SmartLinkAccountModel* client)
{
    m_smartLink = client;
    if (!client)
        return;

    connect(client, &SmartLinkAccountModel::authenticated, this, [this] {
        if (m_smartLink->accountId() == QLatin1String("legacy")
            && ConnectionWorkspace::find(m_workspace.value("accounts").toArray(), "legacy").isEmpty()) {
            QJsonObject next = m_workspace;
            QJsonArray accounts = next.value("accounts").toArray();
            accounts.append(QJsonObject{{"id", "legacy"}, {"name", tr("SmartLink account")}, {"email", m_emailEdit->text()}});
            next["accounts"] = accounts;
            next["selectedAccount"] = "legacy";
            persistWorkspace(next);
        }
        m_passwordEdit->clear();
        m_loginBtn->setEnabled(true);
        m_loginBtn->setText("Sign In");
        setAccountLine(smartLinkUserText(m_smartLink), AccountTone::Info);
        updateSmartLinkUi();
    });

    connect(client, &SmartLinkAccountModel::serverConnected, this, [this] {
        QTimer::singleShot(500, this, [this] {
            if (m_smartLink && m_smartLink->isAuthenticated()) {
                setAccountLine(smartLinkUserText(m_smartLink), AccountTone::Info);
                updateSmartLinkUi();
            }
        });
    });

    connect(client, &SmartLinkAccountModel::serverDisconnected, this, [this] {
        if (!m_smartLink || !m_smartLink->isAuthenticated()) {
            if (m_slUserLabel->text().trimmed().isEmpty())
                setAccountLine(QStringLiteral("Sign in to see radios at remote stations."), AccountTone::Hint);
        }
        updateSmartLinkUi();
    });

    connect(client, &SmartLinkAccountModel::accountChangeRefused, this, [this](const QString& reason) {
        m_passwordEdit->clear();
        setAccountLine(reason, AccountTone::Error);
        updateSmartLinkUi();
    });
    connect(client, &SmartLinkAccountModel::authFailed, this, [this](const QString& err) {
        m_passwordEdit->clear();
        m_loginBtn->setText("Sign In");
        m_loginBtn->setEnabled(true);
        setAccountLine(QStringLiteral("SmartLink sign-in failed: ") + err, AccountTone::Error);
        updateSmartLinkUi();
        failStartupSmartLink(tr("SmartLink sign-in failed: %1").arg(err));
    });
    connect(client, &SmartLinkAccountModel::savedCredentialUnavailable, this, [this] {
        failStartupSmartLink(tr("Sign in to SmartLink to reach your last radio."));
    });

    connect(client, &SmartLinkAccountModel::radioListReceived, this,
            [this](const QList<WanRadioInfo>& radios) {
        m_wanRadios.clear();
        m_wanList->clear();

        for (const auto& radio : radios) {
            m_wanRadios.append(radio);
            m_wanList->addItem(formatWanRadioLabel(radio));
        }

        if (m_wanList->count() > 0 && !m_wanList->currentItem())
            m_wanList->setCurrentRow(0);

        updateSmartLinkUi();
        resumeWorkspaceSmartLink();
        if (m_smartLink->isAuthenticated()) {
            failStartupSmartLink(tr("Your last radio is offline or unavailable to the selected SmartLink account."));
        }
    });

    const QString selectedAccount = m_workspace.value("selectedAccount").toString();
    const QJsonObject account = ConnectionWorkspace::find(m_workspace.value("accounts").toArray(), selectedAccount);
    const bool hasSavedAccount = !account.isEmpty()
        || (m_workspace.isEmpty() && AppSettings::instance().contains("SmartLinkEmail"));
    if (hasSavedAccount) {
        client->setAccountId(selectedAccount.isEmpty() ? QStringLiteral("legacy") : selectedAccount);
    }
    if (!account.value("email").toString().isEmpty()) {
        m_emailEdit->setText(account.value("email").toString());
    }
    armStartupSmartLink();
    // Only probe SmartLink's OS keychain refresh token when this profile has a
    // configured account (or an already-authenticated client is attached), so a
    // fresh AETHER_SETTINGS_DIR profile never reads the host keychain at startup.
    if (hasSavedAccount || client->isAuthenticated()) {
        client->tryAutoLogin();
    } else {
        failStartupSmartLink(tr("Sign in to SmartLink to reach your last radio."));
    }
    updateSmartLinkUi();
}

void ConnectionPanel::refreshManualSourceOptions(const RadioBindSettings* selected)
{
    const QSignalBlocker blocker(m_manualSourceCombo);
    m_manualSourceCombo->clear();

    m_manualSourceCombo->addItem("Auto");
    m_manualSourceCombo->setItemData(0, static_cast<int>(RadioBindMode::Auto), kSourceModeRole);
    m_manualSourceCombo->setItemData(0, false, kSourceStaleRole);

    int selectedIndex = 0;
    const auto family = NetworkPathResolver::targetFamily(m_manualIpEdit ? m_manualIpEdit->text() : QString());
    const auto candidates = m_manualSourceCandidates ? m_manualSourceCandidates(family)
        : NetworkPathResolver::enumerateCandidates(family);
    for (const auto& candidate : candidates) {
        const int idx = m_manualSourceCombo->count();
        m_manualSourceCombo->addItem(candidate.label());
        m_manualSourceCombo->setItemData(idx, static_cast<int>(RadioBindMode::Explicit), kSourceModeRole);
        m_manualSourceCombo->setItemData(idx, candidate.interfaceId, kSourceInterfaceIdRole);
        m_manualSourceCombo->setItemData(idx, candidate.interfaceName, kSourceInterfaceNameRole);
        m_manualSourceCombo->setItemData(idx, candidate.address.toString(), kSourceAddressRole);
        m_manualSourceCombo->setItemData(idx, false, kSourceStaleRole);
    }
    if (selected && selected->mode == RadioBindMode::Explicit) {
        const qsizetype match = NetworkPathResolver::matchSelection(
            candidates, selected->interfaceId, selected->interfaceName, selected->bindAddress,
            QHostAddress(m_manualIpEdit ? m_manualIpEdit->text().trimmed() : QString()));
        if (match >= 0)
            selectedIndex = 1 + static_cast<int>(match);   // row 0 is Auto
    }

    if (selected
        && selected->mode == RadioBindMode::Explicit
        && selectedIndex == 0) {
        selectedIndex = m_manualSourceCombo->count();
        m_manualSourceCombo->addItem(staleSelectionText(*selected));
        m_manualSourceCombo->setItemData(
            selectedIndex, static_cast<int>(RadioBindMode::Explicit), kSourceModeRole);
        m_manualSourceCombo->setItemData(selectedIndex, selected->interfaceId, kSourceInterfaceIdRole);
        m_manualSourceCombo->setItemData(selectedIndex, selected->interfaceName, kSourceInterfaceNameRole);
        m_manualSourceCombo->setItemData(selectedIndex, selected->bindAddress.toString(), kSourceAddressRole);
        m_manualSourceCombo->setItemData(selectedIndex, true, kSourceStaleRole);
    }

    m_manualSourceCombo->setCurrentIndex(selectedIndex);
    updateManualAdvancedVisibility();
}

void ConnectionPanel::applySavedSourceSelection(const QString& ip, bool restoreFamily)
{
    const QString trimmedIp = ip.trimmed();
    m_manualProfileIp = trimmedIp;
    m_manualSourceWarningLabel->clear();
    m_manualSourceWarningLabel->setVisible(false);

    if (trimmedIp.isEmpty()) {
        refreshManualSourceOptions();
        updateManualAdvancedVisibility();
        return;
    }

    const QJsonObject profiles = loadRoutedProfiles();
    QJsonObject profile = profiles.value(trimmedIp).toObject();
    if (profile.isEmpty()) {
        const QJsonObject candidate = profiles.value(trimmedIp.toLower()).toObject();
        if (candidate.contains("rtl")) { profile = candidate; }
    }
    const QJsonObject selectedPath = m_workspacePath ? m_workspacePath->currentData().toJsonObject() : QJsonObject();
    const QJsonObject station = ConnectionWorkspace::find(m_workspace.value("stations").toArray(), m_workspace.value("selectedStation").toString());
    QJsonArray paths = station.value("connections").toArray();
    paths.prepend(selectedPath);
    for (const QJsonValue& value : paths) {
        const QJsonObject path = value.toObject();
        const QJsonObject route = path.value("route").toObject();
        if (!route.isEmpty() && path.value("host").toString().compare(trimmedIp, Qt::CaseInsensitive) == 0) {
            profile = route;
            break;
        }
    }
    if (profile.isEmpty()) {
        refreshManualSourceOptions();
        updateManualAdvancedVisibility();
        return;
    }

    // Restore the radio type this address was last reached with, so picking a
    // recent HL2 address out of the dropdown does not silently probe it as a
    // Flex (and time out on TCP/4992).
    //
    // ONLY when the address was CHOSEN, never while it is being typed — see the
    // parameter's note in the header. The bind settings below are restored on
    // both paths: they are not a control the operator is looking at, and an
    // address's VPN source path is a property of the address either way.
    if (restoreFamily)
        setManualFamily(familyFromProfile(profile));

    // The external port triplet belongs to the routed endpoint, not to the
    // physical Icom model. Restore it only when the operator chose a saved
    // address (or startup restored one), never while an editable address is
    // being typed character by character.
    if (restoreFamily
        && familyFromProfile(profile) == QLatin1String(kFamilyIcom)
        && m_manualIcomPortCombo && m_manualIcomBasePortSpin) {
        quint16 basePort = IcomSettings::defaultBasePort();
        const bool hasSavedBasePort = icomBasePortFromProfile(profile, &basePort);
        const bool standard = !hasSavedBasePort
            || basePort == IcomSettings::defaultBasePort();
        m_manualIcomPortCombo->setCurrentIndex(standard ? 0 : 1);
        m_manualIcomBasePortSpin->setValue(
            standard ? IcomSettings::defaultBasePort() : basePort);
        syncIcomPortCustomRow();
    }
    if (restoreFamily && familyFromProfile(profile) == QLatin1String(kFamilyHl2)
        && m_manualHl2PortSpin) {
        // The address alone was chosen, so it is the port last used there.
        const QJsonObject last = loadRoutedProfiles().value(normalizeManualIp(trimmedIp)).toObject();
        m_manualHl2PortSpin->setValue(hl2PortFromProfile(last.contains("hl2") ? last : profile));
    }
    if (restoreFamily && familyFromProfile(profile) == QLatin1String(kFamilyRtl)) {
        // The address alone was chosen, so it is the server last used there.
        const QJsonObject last = loadRoutedProfiles().value(normalizeManualIp(trimmedIp).toLower())
            .toObject().value("rtl").toObject();
        selectRtlServerSettings(withLastRtlRate(trimmedIp,
            last.isEmpty() ? profile.value("rtl").toObject() : last));
    }

    RadioBindSettings settings = bindSettingsFromProfile(profile);
    if (settings.mode == RadioBindMode::Explicit) {
        const auto resolved = NetworkPathResolver::resolveExplicitSelection(
            settings.interfaceId, settings.interfaceName, settings.bindAddress,
            NetworkPathResolver::targetFamily(trimmedIp), QHostAddress(trimmedIp));
        if (resolved.isValid()) {
            settings.interfaceId = resolved.interfaceId;
            settings.interfaceName = resolved.interfaceName;
            settings.bindAddress = resolved.address;
        } else {
            m_manualSourceWarningLabel->setText(
                QStringLiteral("Saved VPN source path for %1 is unavailable. Pick a live path "
                               "below before connecting.")
                    .arg(trimmedIp));
            m_manualSourceWarningLabel->setVisible(true);
        }
    }

    refreshManualSourceOptions(&settings);
    updateManualAdvancedVisibility();
    if (restoreFamily)
        m_manualSourcePick = settings;   // a chosen address brings its own path
}

RadioBindSettings ConnectionPanel::currentManualBindSettings(bool* staleSelection) const
{
    RadioBindSettings settings;
    const int index = m_manualSourceCombo->currentIndex();
    settings.mode = static_cast<RadioBindMode>(
        m_manualSourceCombo->itemData(index, kSourceModeRole).toInt());
    settings.interfaceId = m_manualSourceCombo->itemData(index, kSourceInterfaceIdRole).toString();
    settings.interfaceName = m_manualSourceCombo->itemData(index, kSourceInterfaceNameRole).toString();
    settings.bindAddress = QHostAddress(m_manualSourceCombo->itemData(index, kSourceAddressRole).toString());
    if (staleSelection)
        *staleSelection = m_manualSourceCombo->itemData(index, kSourceStaleRole).toBool();
    return settings;
}

QString ConnectionPanel::currentManualFamily() const
{
    const QString family = m_manualRadioTypeCombo
        ? m_manualRadioTypeCombo->currentData().toString()
        : QString();
    return family.isEmpty() ? QString::fromLatin1(kFamilyFlex) : family;
}

void ConnectionPanel::setManualFamily(const QString& family)
{
    if (!m_manualRadioTypeCombo)
        return;

    const QString lowered = family.trimmed().toLower();
    const QString wanted =
        lowered == QLatin1String(kFamilyHl2)  ? QString::fromLatin1(kFamilyHl2)
      : lowered == QLatin1String(kFamilyAnan) ? QString::fromLatin1(kFamilyAnan)
      : lowered == QLatin1String(kFamilyIcom) ? QString::fromLatin1(kFamilyIcom)
      : lowered == QLatin1String(kFamilyRtl)  ? QString::fromLatin1(kFamilyRtl)
                                              : QString::fromLatin1(kFamilyFlex);
    const int index = m_manualRadioTypeCombo->findData(wanted);
    if (index < 0 || index == m_manualRadioTypeCombo->currentIndex()) {
        updateManualFamilyHints();
        return;
    }

    m_manualRadioTypeCombo->setCurrentIndex(index);   // persists via currentIndexChanged
    // Render the hint here too, rather than relying on currentIndexChanged.
    //
    // The constructor calls this BEFORE that signal is connected, so
    // setCurrentIndex() fires into nothing and the hint paragraph — constructed
    // empty — stayed blank with the Flex placeholder still showing. Only `hl2`
    // reached this line at construction time: `flex` is already the current
    // index and returns through the branch above, which is why the default
    // looked correct and a saved HL2 did not. Idempotent, so the signal doing it
    // again once connected is harmless. (PR #4528 review.)
    updateManualFamilyHints();
}

// Build the model list, and select what the settings say.
//
// FROM knownModels(), never hand-typed, so the list cannot drift from the table
// the backend decodes against. A model added there appears here for free —
// which is the point, given the table is where the IC-7760 row is missing.
void ConnectionPanel::populateIcomCivCombo()
{
    if (!m_manualIcomCivCombo)
        return;
    const QSignalBlocker block(m_manualIcomCivCombo);
    m_manualIcomCivCombo->clear();

    // FIRST, and the default. Auto-detect is measured working on both lab
    // radios, needs no table, and is correct when the address was changed on the
    // radio — so it is the right thing for an operator who has never heard of
    // CI-V to land on without touching anything.
    m_manualIcomCivCombo->addItem(tr("Auto-detect (recommended)"),
                                  QStringLiteral("__auto__"));
    for (const auto& model : AetherSDR::icom::knownModels()) {
        // Only radios this page can dial. hasNetwork == false means CI-V only
        // (serial or an RS-BA1 server front end); those stay reachable via
        // `Custom...`, where name auto-detect cannot help because the handshake
        // names the server, not the radio.
        if (!model.hasNetwork)
            continue;
        const QString name = QString::fromUtf8(model.name.data(),
                                               static_cast<int>(model.name.size()));
        const QString hex =
            QStringLiteral("%1").arg(model.civAddress, 2, 16, QLatin1Char('0')).toUpper();
        // "%1 — %2" is populateSerialPortCombo's own label idiom, with the raw
        // value in userData so the read-back never has to re-parse the label.
        const bool experimental = experimentalRadioDescriptor(QStringLiteral("icom"), name).has_value();
        const QString label = experimental
            ? tr("%1 — %2 (experimental)").arg(name, hex)
            : QStringLiteral("%1 — %2").arg(name, hex);
        m_manualIcomCivCombo->addItem(label, hex);
    }
    // TRAILING sentinel, and the read-back below relies on it being last.
    m_manualIcomCivCombo->addItem(tr("Custom..."), QStringLiteral("__custom__"));

    const QSignalBlocker blockEdit(m_manualIcomCivEdit);
    switch (IcomSettings::civSelection()) {
    case IcomSettings::CivSelection::Auto:
        m_manualIcomCivCombo->setCurrentIndex(0);
        break;
    case IcomSettings::CivSelection::Model:
    case IcomSettings::CivSelection::Custom: {
        const QString hex = QStringLiteral("%1")
                                .arg(IcomSettings::civAddress(), 2, 16, QLatin1Char('0'))
                                .toUpper();
        int found = -1;
        for (int i = 1; i < m_manualIcomCivCombo->count() - 1; ++i) {
            if (m_manualIcomCivCombo->itemData(i).toString() == hex) {
                found = i;
                break;
            }
        }
        // A SAVED VALUE THAT MATCHES NO ITEM FALLS BACK TO Custom... WITH THE
        // EDIT PRE-FILLED, rather than being silently dropped — which is exactly
        // the changed-CI-V-address case this field exists for, and the one a
        // naive "select it or give up" would throw away on every restart.
        if (found >= 0 && IcomSettings::civSelection()
                              == IcomSettings::CivSelection::Model) {
            m_manualIcomCivCombo->setCurrentIndex(found);
        } else {
            m_manualIcomCivCombo->setCurrentIndex(m_manualIcomCivCombo->count() - 1);
            if (m_manualIcomCivEdit)
                m_manualIcomCivEdit->setText(hex);
        }
        break;
    }
    }
    syncIcomModelRows();
}

bool ConnectionPanel::ic7110RegionApplies() const
{
    // Auto-detect can land on an IC-7110; an explicit other model or Custom
    // cannot. Model entries carry their factory CI-V address, and Auto and
    // Custom carry sentinels, so a custom bus address is never read as a model.
    if (currentManualFamily() != QLatin1String(kFamilyIcom)) {
        return false;
    }
    const QString civ = m_manualIcomCivCombo->currentData().toString();
    return civ == QLatin1String("__auto__") || civ == QLatin1String("BA");
}

void ConnectionPanel::syncIcomModelRows()
{
    if (!m_manualIcomCivCombo || !m_manualIcomCivCustomRow)
        return;
    const bool icom = currentManualFamily() == QLatin1String(kFamilyIcom);
    const bool custom =
        m_manualIcomCivCombo->currentData().toString() == QLatin1String("__custom__");
    m_manualIcomCivCustomRow->setVisible(icom && custom);
    m_ic7110MarketRow->setVisible(ic7110RegionApplies());
}

void ConnectionPanel::syncIcomPortCustomRow()
{
    if (!m_manualIcomPortCombo || !m_manualIcomPortCustomRow) {
        return;
    }
    const bool icom = currentManualFamily() == QLatin1String(kFamilyIcom);
    const bool custom =
        m_manualIcomPortCombo->currentData().toString() == QLatin1String("__custom__");
    m_manualIcomPortCustomRow->setVisible(icom && custom);
}

quint16 ConnectionPanel::selectedIcomBasePort() const
{
    if (m_manualIcomPortCombo && m_manualIcomBasePortSpin
        && m_manualIcomPortCombo->currentData().toString()
               == QLatin1String("__custom__")) {
        return static_cast<quint16>(m_manualIcomBasePortSpin->value());
    }
    return IcomSettings::defaultBasePort();
}

quint16 ConnectionPanel::selectedHl2Port() const
{
    return m_manualHl2PortSpin ? static_cast<quint16>(m_manualHl2PortSpin->value())
                               : hl2::kMetisPort;
}

void ConnectionPanel::updateManualFamilyHints()
{
    const QString family = currentManualFamily();
    const bool hl2  = family == QLatin1String(kFamilyHl2);
    const bool anan = family == QLatin1String(kFamilyAnan);
    const bool icom = family == QLatin1String(kFamilyIcom);
    const bool rtl  = family == QLatin1String(kFamilyRtl);

    // The credentials and network selectors belong to Icom alone. Hiding the
    // row CONTAINERS rather than the fields keeps their labels from being left
    // behind.
    if (m_manualIcomUserRow)
        m_manualIcomUserRow->setVisible(icom);
    if (m_manualIcomPassRow)
        m_manualIcomPassRow->setVisible(icom);
    if (m_manualIcomPortRow) {
        m_manualIcomPortRow->setVisible(icom);
    }
    if (m_manualIcomCivRow)
        m_manualIcomCivRow->setVisible(icom);
    // The hex row has a second condition — "Custom..." — so it gets the shared
    // helper rather than a copy of the visibility rule.
    syncIcomModelRows();
    syncIcomPortCustomRow();

    if (m_manualAnanHintRow)
        m_manualAnanHintRow->setVisible(anan);
    if (m_manualRtlPortRow) {
        m_manualRtlPortRow->setVisible(rtl);
    }
    if (m_manualRtlRateRow) {
        m_manualRtlRateRow->setVisible(rtl);
    }
    if (m_manualHl2PortRow) {
        m_manualHl2PortRow->setVisible(hl2);
    }

    if (icom) {
        // Fill from settings, and read the password out of the keychain — which
        // is asynchronous, so the field populates a beat later. Guarded by the
        // widget pointer inside the callback because the panel can be closed
        // between the request and the answer.
        if (m_manualIcomUserEdit && m_manualIcomUserEdit->text().isEmpty())
            m_manualIcomUserEdit->setText(IcomSettings::username());
        // Rebuilt from settings so changes made elsewhere show and so the
        // selection decides the hex row's visibility — except while the Custom
        // hex field is open with text in it (reached via setManualFamily() from
        // applySavedSourceSelection()), which would discard the operator's entry.
        // Same rule as the isEmpty() guards on the fields below.
        const bool customEntryInFlight =
            m_manualIcomCivCombo
            && m_manualIcomCivCombo->currentData().toString()
                   == QLatin1String("__custom__")
            && m_manualIcomCivEdit && !m_manualIcomCivEdit->text().isEmpty();
        if (!customEntryInFlight)
            populateIcomCivCombo();
        if (m_manualIpEdit && m_manualIpEdit->text().isEmpty())
            m_manualIpEdit->setText(IcomSettings::lastHost());
        const QString boundId = boundIcomCredentialId();
        const bool legacy = boundId.isEmpty() && legacyIcomCredentialUsable();
        if (m_manualIcomPassEdit && m_manualIcomPassEdit->text().isEmpty()
            && (!boundId.isEmpty() || legacy)) {
            const QString binding = currentIcomBinding();
            IcomCredentials::loadForConnection(boundId, this, [this, boundId, binding, legacy](const QString& password) {
                const bool stillBound = currentIcomBinding() == binding
                    && (legacy ? legacyIcomCredentialUsable() : boundIcomCredentialId() == boundId);
                if (stillBound && m_manualIcomPassEdit->text().isEmpty() && !password.isEmpty()) {
                    m_manualIcomPassEdit->setText(password);
                    m_icomPasswordPrefilled = true;
                }
            });
        }
    }

    if (m_manualHintLabel) {
        const QString passwordStorageHint = IcomCredentials::persistentStoreAvailable()
            ? QStringLiteral(
                  "The password is stored in your operating system keychain, never in the "
                  "settings file.")
            : QStringLiteral(
                  "This build has no QtKeychain support, so the password is kept for this "
                  "session only.");
        m_manualHintLabel->setText(
            icom
                ? QStringLiteral(
                      "Enter the radio address and the network user name and password "
                      "configured for network control. Standard UDP ports are used unless "
                      "you choose a custom three-port NAT range. %1")
                      .arg(passwordStorageHint)
                : hl2
                ? QStringLiteral(
                      "Use this path when discovery broadcasts cannot reach the radio — a VPN, a "
                      "routed subnet, or a switch that drops broadcasts. AetherSDR sends a "
                      "Hermes-Lite 2 discovery request straight to the address and UDP port "
                      "you enter.")
                : anan
                ? QStringLiteral(
                      "Use this path when discovery broadcasts cannot reach the radio — a VPN, a "
                      "routed subnet, or a switch that drops broadcasts. AetherSDR sends an "
                      "openHPSDR Protocol 2 discovery request straight to the address you enter.")
                : rtl
                ? QStringLiteral(
                      "Enter the address of the computer that has the dongle plugged in and is "
                      "running rtl_tcp. rtl_tcp has no password or encryption: use it only on a "
                      "home network or a VPN. A dongle plugged into this computer appears "
                      "under Nearby radios instead.")
                : QStringLiteral(
                      "Use this path for VPN or other routed networks where discovery broadcasts "
                      "cannot reach the radio. Enter the radio IP address and AetherSDR will take "
                      "care of the probe."));
    }
    if (m_manualIpEdit) {
        m_manualIpEdit->setPlaceholderText(
            icom ? QStringLiteral("Example: radio.local or 192.168.1.90")
          : hl2  ? QStringLiteral("Example: 192.168.1.21")
          : anan ? QStringLiteral("Example: 172.16.10.14")
          : rtl  ? QStringLiteral("Example: 192.168.1.40 or raspberrypi.local")
                 : QStringLiteral("Example: 10.0.0.25"));
    }
}

void ConnectionPanel::loadRecentManualIps()
{
    const QStringList ips = loadRecentManualIpSettings();
    const QSignalBlocker comboBlocker(m_manualIpCombo);
    const QSignalBlocker editBlocker(m_manualIpEdit);

    m_manualIpCombo->clear();
    for (const auto& ip : ips)
        m_manualIpCombo->addItem(ip);

    if (!ips.isEmpty())
        m_manualIpCombo->setCurrentText(ips.first());
    else
        m_manualIpEdit->clear();
}

void ConnectionPanel::rememberManualIp(const QString& ip)
{
    const QString normalized = normalizeManualIp(ip);
    if (normalized.isEmpty())
        return;

    QStringList ips = loadRecentManualIpSettings();
    ips.removeIf([&normalized](const QString& recent) {
        return recent.compare(normalized, Qt::CaseInsensitive) == 0;
    });
    ips.prepend(normalized);
    const QStringList sanitized = sanitizeRecentManualIps(ips);
    saveRecentManualIpSettings(sanitized);

    const QSignalBlocker comboBlocker(m_manualIpCombo);
    const QSignalBlocker editBlocker(m_manualIpEdit);
    m_manualIpCombo->clear();
    for (const auto& recentIp : sanitized)
        m_manualIpCombo->addItem(recentIp);
    m_manualIpCombo->setCurrentText(normalized);
}

QJsonObject ConnectionPanel::saveManualProfile(const QString& targetIp,
                                        const RadioBindSettings& settings,
                                        const QHostAddress& lastSuccessfulLocalIp,
                                       quint16 icomBasePort, bool rememberWorkspace)
{
    if (targetIp.trimmed().isEmpty())
        return {};

    QJsonObject profiles = loadRoutedProfiles();
    QJsonObject profile;
    profile["schema_version"] = 1;

    QJsonObject identity;
    identity["target_address"] = targetIp;
    identity["family"] = currentManualFamily();
    profile["identity"] = identity;

    QJsonObject bind;
    bind["mode"] = settings.mode == RadioBindMode::Explicit ? "explicit" : "auto";
    bind["interface_id"] = settings.interfaceId;
    bind["interface_name"] = settings.interfaceName;
    bind["last_successful_ipv4"] = lastSuccessfulLocalIp.toString();
    profile["bind"] = bind;

    if (currentManualFamily() == QLatin1String(kFamilyIcom)) {
        QJsonObject icom;
        const quint16 basePort = icomBasePort != 0
            ? icomBasePort
            : selectedIcomBasePort();
        icom["base_port"] = basePort;
        profile["icom"] = icom;
        profile["schema_version"] = 2;
    }
    if (currentManualFamily() == QLatin1String(kFamilyHl2)) {
        profile["hl2"] = QJsonObject{{"port", selectedHl2Port()}};
    }
    if (currentManualFamily() == QLatin1String(kFamilyRtl)) {
        const int port = m_manualRtlPortSpin->value();
        const int rate = m_manualRtlRateCombo->currentData().toInt();
        // One computer can serve several dongles, each on its own port.
        QJsonObject rates = profiles.value(targetIp.toLower()).toObject().value("rtl").toObject()
            .value("rates").toObject();
        rates[QString::number(port)] = rate;
        profile["rtl"] = QJsonObject{{"port", port}, {"sample_rate", rate}, {"rates", rates}};
    }

    profiles[profile.contains("rtl") ? targetIp.toLower() : targetIp] = profile;
    saveRoutedProfiles(profiles);
    if (rememberWorkspace && !m_workspace.isEmpty()) {
        QJsonObject connection = manualWorkspaceConnection(targetIp);
        if (profile.contains("rtl")) {
            profile["rtl"] = QJsonObject{{"port", profile.value("rtl").toObject().value("port")}};
        }
        connection["route"] = profile;
        const QString stored = storeWorkspaceConnection(connection, m_pendingWorkspaceStation, WorkspaceSave::Edit);
        if (profile.contains("rtl") && !stored.isEmpty()) { m_pendingWorkspaceConnection = stored; }
    }
    return profile;
}

void ConnectionPanel::onManualIpChanged(const QString& ip)
{
    const QString trimmed = ip.trimmed();
    m_manualConnectPending = false;
    if (trimmed != m_manualProfileIp) {
        // Typing an address must not discard a source path the operator has
        // already selected. The saved profile is useful for startup and for
        // choosing a recent address, but it must not silently turn an
        // explicit interface back into Auto during an interactive edit.
        const RadioBindSettings selected = m_manualSourcePick.mode == RadioBindMode::Explicit
            ? m_manualSourcePick : currentManualBindSettings();
        applySavedSourceSelection(trimmed, /*restoreFamily=*/false);
        if (selected.mode == RadioBindMode::Explicit)
            refreshManualSourceOptions(&selected);
        recallRtlRate();
    }
    setManualMessage(QString());
    updateActionState();
}

void ConnectionPanel::onManualConnectClicked()
{
    const QString ip = m_manualIpEdit->text().trimmed();
    if (m_connected || ip.isEmpty())
        return;
    beginExplicitConnection();

    if (!m_dispatchingTarget) { m_pendingWorkspaceStation = m_workspace.value("selectedStation").toString(); }
    m_manualConnectPending = true;
    m_startupProbe = false;
    setManualMessage(QStringLiteral("Checking %1…").arg(ip));
    probeRadio(ip);
}

void ConnectionPanel::onManualAdvancedToggled(bool checked)
{
    m_manualAdvancedToggle->setArrowType(checked ? Qt::DownArrow : Qt::RightArrow);
    m_manualAdvancedWidget->setVisible(checked);
}

void ConnectionPanel::reportStartupProbeFailure(const QString& reason, bool needsInput)
{
    // A startup probe is the one probe with nobody reading the manual page.
    // MainWindow has covered the window with "Looking for your radio…", and it
    // suppressed the no-saved-radio dialog popup precisely BECAUSE a radio is
    // saved — so setManualMessage() alone writes the reason onto a page behind a
    // dialog that will never open. The operator is left with a spinner and no
    // route back to the connection UI. Hand the reason up instead.
    if (!m_startupProbe) {
        if (!needsInput && !m_attemptTarget.isEmpty()) { emit connectionAttemptFailed(reason); }
        return;
    }
    m_startupProbe = false;
    // Land the operator on the page that explains the failure: the full
    // guidance setManualMessage() wrote lives on the Connect by IP page, and
    // the footer line MainWindow sets carries only the short reason.
    bool restored = false;
    for (const QJsonValue& value : connectionTargets()) {
        const QJsonObject target = value.toObject();
        for (const QJsonValue& entry : target.value("paths").toArray()) {
            const QJsonObject path = entry.toObject();
            if (path.value("kind").toString() == QLatin1String("manual")
                && path.value("host").toString() == m_manualIpEdit->text().trimmed()) {
                selectConnectionTarget(path.value("id").toString());
                m_manualConnectionName->setText(target.value("name").toString());
                m_pendingWorkspaceConnection = path.value("id").toString();
                m_pendingWorkspaceStation = target.value("stationId").toString();
                restored = true;
                break;
            }
        }
        if (restored) { break; }
    }
    setCurrentMode(ManualMode);
    emit startupConnectUnavailable(reason);
}

void ConnectionPanel::probeRadio(const QString& ip, bool restoreSavedFamily)
{
    const QString trimmedIp = ip.trimmed();
    if (trimmedIp.isEmpty())
        return;

    // Startup and automation can start a new probe without a button click.
    if (m_resolvingIcomHost) {
        ++m_connectionGeneration;
        m_resolvingIcomHost = false;
        setManualMessage(QString());
    }
    clearPendingIcomCredentials();

    // Latched, not assigned: the Icom keychain read below re-enters probeRadio()
    // without restoreSavedFamily, and that second pass is still the same startup
    // attempt. Cleared on failure, probe dispatch, a proven connection, or
    // an operator route edit/manual connect.
    if (restoreSavedFamily) {
        m_startupProbe = true;
        captureAttemptOperator();
    }

    // Interactive and automation probes keep the family currently selected by
    // the operator. Startup is the exception: it has no current operator
    // choice, so restoreSavedFamily asks the retained route which wire protocol
    // belongs to the saved address.
    if (m_manualIpEdit->text().trimmed() != trimmedIp) {
        m_manualIpEdit->setText(trimmedIp);
        if (restoreSavedFamily)
            applySavedSourceSelection(trimmedIp, /*restoreFamily=*/true);
    } else if (restoreSavedFamily) {
        // Interactive connects keep the currently selected source path. Only
        // startup and an explicit recent-address selection restore profiles.
        applySavedSourceSelection(trimmedIp, /*restoreFamily=*/true);
    }
    if (restoreSavedFamily) {
        // A saved Icom connection carries its own credential key; startup must
        // read that key, not the single pre-workspace password.
        const QJsonObject path = savedManualPath(trimmedIp, QString::fromLatin1(kFamilyIcom));
        if (!path.isEmpty()) {
            if (!path.value("username").toString().isEmpty()) {
                m_manualIcomUserEdit->setText(path.value("username").toString());
            }
            latchIcomCredential(path.value("credentialId").toString(), path.value("legacyCredentials").toBool(),
                trimmedIp, m_manualIcomUserEdit->text());
        }
    }

    bool staleSelection = false;
    const RadioBindSettings bindSettings = currentManualBindSettings(&staleSelection);
    if (bindSettings.mode == RadioBindMode::Explicit && staleSelection) {
        m_manualSourceWarningLabel->setText(
            QStringLiteral("The selected VPN source path is unavailable. Choose a live path "
                           "before connecting."));
        m_manualSourceWarningLabel->setVisible(true);
        updateManualAdvancedVisibility();
        setManualMessage("Choose a live source path before trying again.", true);
        m_manualConnectPending = false;
        reportStartupProbeFailure(
            QStringLiteral("The saved source path for this radio is unavailable."));
        return;
    }

    const QString busyText = m_manualConnectPending
        ? QStringLiteral("Connecting...")
        : QStringLiteral("Checking...");
    m_manualConnectBtn->setEnabled(false);
    m_manualConnectBtn->setText(busyText);
    m_manualSourceWarningLabel->setVisible(false);
    updateManualAdvancedVisibility();

    // Probe exactly the family the operator selected. The two wire protocols
    // are disjoint — a Hermes-Lite 2 speaks HPSDR Protocol 1 on UDP/1024 and
    // never answers the Flex TCP/4992 command plane, and a Flex never answers a
    // Metis discovery datagram — so there is nothing to gain from trying both,
    // and trying HL2 first (as this used to) charged every Flex connect the HL2
    // timeout before it started.
    if (currentManualFamily() == QLatin1String(kFamilyIcom)) {
        // NO ANONYMOUS PROBE. A Flex answers TCP/4992 and an HL2 answers a
        // Metis datagram without credentials, so both can be probed before
        // committing. An Icom will not answer usefully until the RS-BA1 login
        // has succeeded — so the connect IS the probe, and a wrong password
        // surfaces as a session failure rather than as "nothing there".
        QString user = m_manualIcomUserEdit ? m_manualIcomUserEdit->text().trimmed()
                                            : QString();
        // A saved password filled in for one radio never follows the fields to
        // another; only a password the operator typed is sent as-is.
        if (m_icomPasswordPrefilled && boundIcomCredentialId().isEmpty() && !legacyIcomCredentialUsable()) {
            m_manualIcomPassEdit->clear();
            m_icomPasswordPrefilled = false;
        }
        QString pass = m_manualIcomPassEdit ? m_manualIcomPassEdit->text() : QString();
        // Fall back to stored credentials when the fields are empty. This is
        // what makes the bridge's `connect ip <host> icom` work at all: an
        // automation launch has no dialog to type into, so without it the verb
        // could only ever report "needs a user name and password".
        if (user.isEmpty())
            user = IcomSettings::username();
        const QString boundCredentialId = boundIcomCredentialId();
        bool passwordFromEnv = false;
        if (pass.isEmpty() && boundCredentialId.isEmpty() && legacyIcomCredentialUsable()) {
            pass = IcomCredentials::cachedSessionPassword();
        }
        if (pass.isEmpty() && boundCredentialId.isEmpty()) {
            pass = IcomCredentials::environmentPassword();
            passwordFromEnv = !pass.isEmpty();
        }
        if (user.isEmpty()) {
            resetManualConnectButton();
            setManualMessage(
                QStringLiteral("An Icom needs the network user name and password set on the "
                               "radio. Check Network Control is ON in the radio's menu, then "
                               "enter the same credentials here."),
                true);
            reportStartupProbeFailure(
                QStringLiteral("This Icom needs its network user name and password."), true);
            return;
        }
        if (pass.isEmpty()) {
            // An empty bound ID with the legacy credential usable reads the
            // pre-workspace keychain entry, as IcomCredentials defines.
            if (boundCredentialId.isEmpty() && !legacyIcomCredentialUsable()) {
                resetManualConnectButton();
                setManualMessage(tr("Enter this radio's password. It will be saved after a successful connection."), true);
                reportStartupProbeFailure(tr("This Icom needs its own saved password."), true);
                return;
            }
            // Keychain reads are asynchronous. Startup auto-connect reaches
            // this path on a fixed timer, so relying on the dialog's earlier
            // best-effort read races a locked or merely slow macOS Keychain.
            // Finish the read here and resume the same family-selected probe;
            // the synchronous connect path itself remains keychain-free.
            const QString requestedHost = trimmedIp;
            setManualMessage(QStringLiteral("Loading the saved Icom password…"));
            QPointer<ConnectionPanel> panel(this);
            const QString credentialId = boundCredentialId;
            const QString binding = currentIcomBinding();
            const quint64 generation = m_connectionGeneration;
            IcomCredentials::loadForConnection(credentialId, this, [panel, requestedHost, credentialId, binding, generation](const QString& password) {
                if (!panel || panel->m_connectionGeneration != generation) {
                    return;
                }
                const bool stillBound = panel->currentIcomBinding() == binding
                    && (credentialId.isEmpty() ? panel->legacyIcomCredentialUsable()
                                               : panel->boundIcomCredentialId() == credentialId);
                if (!stillBound
                    || panel->currentManualFamily() != QLatin1String(kFamilyIcom)
                    || !panel->m_manualIpEdit
                    || panel->m_manualIpEdit->text().trimmed() != requestedHost) {
                    panel->resetManualConnectButton();
                    panel->m_manualConnectPending = false;
                    // The host or user changed under the read: the password it
                    // returns belongs to the previous radio, so the attempt ends
                    // here and must not leave the overlay with no owner.
                    panel->reportStartupProbeFailure(
                        QStringLiteral("The saved Icom route changed before its password loaded."));
                    return;
                }
                if (password.isEmpty()) {
                    panel->resetManualConnectButton();
                    panel->setManualMessage(
                        QStringLiteral(
                            "No saved Icom password is available. Enter the network password "
                            "set on the radio, then connect once to remember it."),
                        true);
                    panel->m_manualConnectPending = false;
                    panel->reportStartupProbeFailure(
                        QStringLiteral("No saved password for this Icom."), true);
                    return;
                }
                if (panel->m_manualIcomPassEdit
                    && panel->m_manualIcomPassEdit->text().isEmpty()) {
                    panel->m_manualIcomPassEdit->setText(password);
                }
                panel->probeRadio(requestedHost);
            });
            return;
        }

        IcomSettings::setUsername(user);
        // Hex, with or without 0x or a trailing h (the radio menu shows "A2h").
        // Unparseable or out-of-range input is ignored, not clamped: a wrong
        // CI-V address fails silently, so guessing would hide the typo. Branch on
        // currentData(), the raw value each item was built with.
        if (m_manualIcomCivCombo) {
            const QString sel = m_manualIcomCivCombo->currentData().toString();
            if (sel == QLatin1String("__auto__")) {
                // NOTHING IS WRITTEN AS AN ADDRESS. Detected is not chosen: an
                // auto-detected value persisted as though it had been typed
                // would turn this session's radio into next session's pin, and
                // "auto" would survive exactly one connect.
                IcomSettings::setCivAddressAuto();
            } else if (sel != QLatin1String("__custom__")) {
                // A PICKED MODEL is a shortcut for an address, so the radio's
                // own 0x19 0x00 reply may correct it — see IcomSettings.h.
                bool okPick = false;
                const uint picked = sel.toUInt(&okPick, 16);
                if (okPick && picked > 0 && picked <= 0xFF)
                    IcomSettings::setCivAddressFromModel(static_cast<std::uint8_t>(picked));
            } else if (m_manualIcomCivEdit) {
                QString civ = m_manualIcomCivEdit->text().trimmed();
                if (civ.isEmpty()) {
                    // "Custom..." with nothing in it is not a choice. Fall back to
                    // auto rather than to a stale value the operator just cleared.
                    IcomSettings::setCivAddressAuto();
                } else {
                    if (civ.startsWith(QLatin1String("0x"), Qt::CaseInsensitive))
                        civ = civ.mid(2);
                    if (civ.endsWith(QLatin1Char('h'), Qt::CaseInsensitive))
                        civ.chop(1);
                    bool ok = false;
                    const uint addr = civ.toUInt(&ok, 16);
                    if (ok && addr > 0 && addr <= 0xFF) {
                        IcomSettings::setCivAddress(static_cast<std::uint8_t>(addr));
                    } else {
                        // SAY SO rather than connecting with something else. This
                        // field exists because a wrong CI-V address fails SILENTLY
                        // — the radio just never answers — so silently ignoring bad
                        // input reproduces the exact symptom the field is here to
                        // cure, and the operator would be left reading a "no reply"
                        // that their typo caused.
                        const QString civError =
                            QStringLiteral("CI-V address \"%1\" is not a hex byte "
                                           "(try A2, 0xA2 or A2h) — not connecting.")
                                .arg(m_manualIcomCivEdit->text().trimmed());
                        setStatusText(civError);
                        m_manualIcomCivEdit->setFocus();
                        m_manualIcomCivEdit->selectAll();
                        reportStartupProbeFailure(civError, true);
                        return;
                    }
                }
            }
        }

        // One operator value describes the complete RS-BA1 forwarding rule.
        // The radio transport always opens control, CI-V and audio as three
        // independent UDP streams, in that order. Bound the base in the widget
        // and again in IcomSettings so base+2 can never wrap past 65535.
        const quint16 basePort = selectedIcomBasePort();
        IcomSettings::setBasePort(basePort);

        const QString normalizedHost = IcomSettings::normalizeHost(trimmedIp);
        if (normalizedHost.isEmpty()) {
            resetManualConnectButton();
            setManualMessage(
                QStringLiteral("“%1” is not a valid host name or IPv4 address.").arg(trimmedIp),
                true);
            reportStartupProbeFailure(
                QStringLiteral("Invalid host “%1”.").arg(trimmedIp));
            return;
        }
        const QHostAddress literalAddr(normalizedHost);
        if (!literalAddr.isNull() && literalAddr.protocol() != QAbstractSocket::IPv4Protocol) {
            resetManualConnectButton();
            setManualMessage(
                QStringLiteral("“%1” is not an IPv4 address, and an Icom RS-BA1 radio "
                               "is reachable over IPv4 only.").arg(normalizedHost),
                true);
            reportStartupProbeFailure(
                QStringLiteral("“%1” is not an IPv4 address; RS-BA1 requires IPv4.")
                    .arg(normalizedHost));
            return;
        }
        const bool isHostname = literalAddr.isNull();

        // Custom reuses an endpoint's saved region. Auto-detect and an explicit
        // IC-7110 selection show the region row, so they write what it holds.
        const bool editRegion = ic7110RegionApplies();
        const QString market = editRegion ? m_ic7110Market->currentData().toString() : QString();
        const quint64 generation = m_connectionGeneration;
        const QPointer<ConnectionPanel> panel(this);
        const auto completeIcomConnect =
            [panel, generation, normalizedHost, isHostname, basePort, bindSettings,
             editRegion, market, user, pass, passwordFromEnv](const QHostAddress& resolved) {
                if (!panel || panel->m_connectionGeneration != generation
                    || panel->currentManualFamily() != QLatin1String(kFamilyIcom)) {
                    return;
                }
                if (editRegion) {
                    IcomSettings::setIc7110Market(normalizedHost, basePort, market);
                }

                RadioInfo info;
                info.family   = QString::fromLatin1(kFamilyIcom);
                info.address  = resolved;
                info.hostname = isHostname ? normalizedHost : QString();
                info.port     = basePort;
                info.model    = QStringLiteral("Icom");
                info.name     = info.model;
                // Manual Icom routes have no discovery serial. Scope settings to
                // the chosen endpoint so a new DNS answer keeps the same identity.
                info.serial   = basePort == IcomSettings::defaultBasePort()
                    ? QStringLiteral("icom:%1").arg(normalizedHost)
                    : QStringLiteral("icom:%1:%2").arg(normalizedHost).arg(basePort);
                info.nickname = info.model;
                // Retain the named or numeric target for startup auto-connect.
                info.isRouted           = true;
                info.bindSettings       = bindSettings;
                info.sessionBindAddress = bindSettings.mode == RadioBindMode::Explicit
                    ? bindSettings.bindAddress : QHostAddress();

                // Only a dispatched attempt may own pending credentials. Keep
                // environment passwords out of the cache used for saved logins.
                if (passwordFromEnv) {
                    IcomCredentials::clearSession();
                } else {
                    IcomCredentials::setSessionPassword(pass);
                }
                panel->m_pendingIcomHost = normalizedHost;
                panel->m_pendingIcomSerial = info.serial;
                panel->m_pendingIcomUsername = user;
                panel->m_pendingIcomPassword = pass;
                panel->m_pendingIcomPasswordFromEnv = passwordFromEnv;
                panel->m_pendingIcomBasePort = basePort;
                panel->m_pendingIcomBindSettings = bindSettings;
                panel->m_pendingIcomSessionBindAddress = info.sessionBindAddress;
                // Successful-target bookkeeping can clear the chooser selection before
                // authentication commits this route. Keep the path and its location
                // with the credentials for this specific attempt.
                if (!panel->m_workspace.isEmpty()) {
                    panel->m_pendingIcomStation = panel->m_pendingWorkspaceStation.isEmpty()
                        ? panel->m_workspace.value("selectedStation").toString()
                        : panel->m_pendingWorkspaceStation;
                    panel->m_pendingIcomConnection = panel->manualWorkspaceConnection(normalizedHost);
                    panel->m_pendingIcomConnection["username"] = panel->m_pendingIcomUsername;
                    panel->m_pendingIcomConnection["serial"] = info.serial;
                }
                panel->rememberManualIp(normalizedHost);
                panel->resetManualConnectButton();
                panel->finishManualProbe(info, false, generation);
            };

        if (!isHostname) {
            completeIcomConnect(literalAddr);
            return;
        }

        // Resolve asynchronously on the DNS thread pool and select IPv4 first:
        // RS-BA1 UDP sockets bind IPv4, whereas dual-stack/mDNS lookup often
        // orders AAAA ahead of A.
        setManualMessage(QStringLiteral("Resolving “%1”…").arg(normalizedHost));
        m_resolvingIcomHost = true;
        m_lookupIcomHost(
            normalizedHost,
            [panel, generation, normalizedHost, completeIcomConnect](const QHostInfo& hostInfo) {
                if (!panel || panel->m_connectionGeneration != generation || !panel->m_resolvingIcomHost) {
                    return;
                }
                panel->m_resolvingIcomHost = false;
                panel->setManualMessage(QString());
                if (panel->currentManualFamily() != QLatin1String(kFamilyIcom)) {
                    panel->resetManualConnectButton();
                    panel->reportStartupProbeFailure(tr("The saved radio type changed during lookup."));
                    return;
                }
                QHostAddress ipv4;
                for (const QHostAddress& candidate : hostInfo.addresses()) {
                    if (candidate.protocol() == QAbstractSocket::IPv4Protocol) {
                        ipv4 = candidate;
                        break;
                    }
                }
                if (hostInfo.error() != QHostInfo::NoError || ipv4.isNull()) {
                    panel->resetManualConnectButton();
                    panel->clearPendingIcomCredentials();
                    const bool hadAddresses = hostInfo.error() == QHostInfo::NoError && !hostInfo.addresses().isEmpty();
                    panel->setManualMessage(
                        hadAddresses
                            ? QStringLiteral("“%1” has no IPv4 address, and an Icom RS-BA1 "
                                             "radio is reachable over IPv4 only.")
                                  .arg(normalizedHost)
                            : (hostInfo.error() != QHostInfo::NoError
                                   ? QStringLiteral("Could not resolve “%1”: %2")
                                         .arg(normalizedHost, hostInfo.errorString())
                                   : QStringLiteral("Could not resolve “%1”. Check the name, "
                                                    "or enter the radio's IPv4 address instead.")
                                         .arg(normalizedHost)),
                        true);
                    panel->reportStartupProbeFailure(
                        hadAddresses
                            ? QStringLiteral("“%1” has no IPv4 address; RS-BA1 requires IPv4.")
                                  .arg(normalizedHost)
                            : QStringLiteral("Could not resolve “%1”.").arg(normalizedHost));
                    return;
                }
                completeIcomConnect(ipv4);
            });
        return;
    }

    if (currentManualFamily() == QLatin1String(kFamilyHl2)) {
        // Only a genuine timeout earns the "check the radio" message. A bind
        // failure has already reported itself, and pointing the operator at the
        // radio would be actively wrong. (PR #4528 review.)
        const quint16 port = selectedHl2Port();
        const Hl2ProbeResult probe = m_hl2ProbeForTest
            ? m_hl2ProbeForTest(trimmedIp, bindSettings, port)
            : probeHermesLite2(trimmedIp, bindSettings, port);
        handleHl2ProbeResult(probe, trimmedIp, port);
        return;
    }

    if (currentManualFamily() == QLatin1String(kFamilyAnan)) {
        const AnanProbeResult probe = probeAnan(trimmedIp, bindSettings);
        if (probe == AnanProbeResult::NoAnswer) {
            resetManualConnectButton();
            setManualMessage(
                QStringLiteral("No ANAN-G2 answered at %1. Check the address, and that the "
                               "radio is powered, idle, and reachable on UDP port 1024.")
                    .arg(trimmedIp),
                true);
            reportStartupProbeFailure(
                QStringLiteral("No ANAN-G2 answered at %1.").arg(trimmedIp));
        } else if (probe == AnanProbeResult::NotAttempted) {
            resetManualConnectButton();
        }
        return;
    }

    if (currentManualFamily() == QLatin1String(kFamilyRtl)) {
        connectRtlServer(trimmedIp, bindSettings);
        return;
    }

    RadioBindSettings flexBind = bindSettings;
    if (!resolveNamedSourceFamily(trimmedIp, &flexBind))
        return;
    probeFlexRadio(trimmedIp, flexBind);
}

void ConnectionPanel::selectRtlServerSettings(const QJsonObject& rtl)
{
    const QSignalBlocker portBlock(m_manualRtlPortSpin), rateBlock(m_manualRtlRateCombo);
    m_manualRtlRateChosen = false;
    const int port = rtl.value("port").toInt();
    m_manualRtlPortSpin->setValue(port > 0 && port <= 65535 ? port : RtlTcpEndpoint::kDefaultPort);
    const int saved = m_manualRtlRateCombo->findData(
        static_cast<quint32>(std::max(0, rtl.value("sample_rate").toInt())));
    m_manualRtlRateCombo->setCurrentIndex(saved >= 0 ? saved
        : m_manualRtlRateCombo->findData(RtlTcpEndpoint::kDefaultSampleRateHz));
}

void ConnectionPanel::recallRtlRate()
{
    if (m_manualRtlRateChosen) { return; }
    selectRtlServerSettings(withLastRtlRate(m_manualIpEdit->text(), {{"port", m_manualRtlPortSpin->value()}}));
}

QJsonObject ConnectionPanel::withLastRtlRate(const QString& host, QJsonObject saved)
{
    const QJsonValue rate = loadRoutedProfiles().value(normalizeManualIp(host).toLower()).toObject().value("rtl")
        .toObject().value("rates").toObject().value(QString::number(saved.value("port").toInt()));
    if (rate.isDouble()) { saved["sample_rate"] = rate; }
    return saved;
}

void ConnectionPanel::connectRtlServer(const QString& host, const RadioBindSettings& bindSettings)
{
    resetManualConnectButton();
    const QString target = normalizeManualIp(host);
    if (target.isEmpty()) {
        setManualMessage(tr("“%1” is not a valid host name or IP address.").arg(host), true);
        reportStartupProbeFailure(tr("Invalid RTL-SDR server address “%1”.").arg(host));
        return;
    }
    RadioInfo info;
    info.family = QString::fromLatin1(kFamilyRtl);
    info.address = QHostAddress(target);
    info.hostname = info.address.isNull() ? target : QString();
    info.port = static_cast<quint16>(m_manualRtlPortSpin->value());
    info.requestedSampleRateHz = m_manualRtlRateCombo->currentData().toUInt();
    info.model = tr("RTL-SDR (network)");
    info.name = info.model;
    info.nickname = info.model;
    info.serial = RtlTcpEndpoint::identity(target, info.port);
    info.serialIdentity.reportedSerial = info.serial;
    info.serialIdentity.networkEndpoint = true;
    info.isRouted = true;
    info.bindSettings = bindSettings;
    if (bindSettings.mode == RadioBindMode::Explicit) {
        info.sessionBindAddress = bindSettings.bindAddress;
    }
    saveManualProfile(target, bindSettings, info.sessionBindAddress);
    m_manualRtlRateChosen = false;
    rememberManualIp(target);
    setManualMessage(tr("Connecting to the RTL-SDR server at %1…").arg(target));
    clearPendingIcomCredentials();
    finishManualProbe(info);
}

bool ConnectionPanel::resolveNamedSourceFamily(const QString& host, RadioBindSettings* bind)
{
    // The source list follows the typed text, so a host name lists IPv4
    // paths. A name with only IPv6 addresses reaches the radio over IPv6:
    // use the chosen interface's IPv6 address instead of failing on family.
    if (bind->mode != RadioBindMode::Explicit || !QHostAddress(host).isNull())
        return true;
    const QHostInfo info = QHostInfo::fromName(host);
    QHostAddress v6;
    for (const QHostAddress& address : info.addresses()) {
        bool isV4 = false;
        address.toIPv4Address(&isV4);
        if (isV4)
            return true;   // reachable over IPv4: the listed path applies
        if (v6.isNull() && address.protocol() == QAbstractSocket::IPv6Protocol)
            v6 = address;
    }
    if (v6.isNull())
        return true;   // unresolved: the probe reports it
    const NetworkPathCandidate path = NetworkPathResolver::resolveExplicitSelection(
        bind->interfaceId, bind->interfaceName, bind->bindAddress,
        QAbstractSocket::IPv6Protocol, v6);
    if (!path.isValid()) {
        resetManualConnectButton();
        setManualMessage(
            QStringLiteral("“%1” has only IPv6 addresses, and the selected source path has "
                           "no IPv6 address. Choose Auto or another path.").arg(host),
            true);
        reportStartupProbeFailure(
            QStringLiteral("The source path for “%1” has no IPv6 address.").arg(host));
        return false;
    }
    bind->interfaceId = path.interfaceId;
    bind->interfaceName = path.interfaceName;
    bind->bindAddress = path.address;
    return true;
}

void ConnectionPanel::handleHl2ProbeResult(Hl2ProbeResult probe, const QString& trimmedIp,
                                           quint16 port)
{
    if (probe == Hl2ProbeResult::NoAnswer) {
        resetManualConnectButton();
        setManualMessage(
            QStringLiteral("No Hermes-Lite 2 answered at %1. Check the address, and that the "
                           "radio is powered, idle, and reachable on UDP port %2.")
                .arg(trimmedIp).arg(port),
            true);
        reportStartupProbeFailure(
            QStringLiteral("No Hermes-Lite 2 answered at %1.").arg(trimmedIp));
    } else if (probe == Hl2ProbeResult::NotAttempted) {
        // probeHermesLite2() has already reported its own reason, upward
        // included; only the button needs restoring here.
        resetManualConnectButton();
    }
}

void ConnectionPanel::finishManualProbe(const RadioInfo& info, bool routedOnly, std::optional<quint64> generation)
{
    if (generation && *generation != m_connectionGeneration) { return; }
    const QJsonObject station = ConnectionWorkspace::find(m_workspace.value("stations").toArray(),
        m_pendingWorkspaceStation.isEmpty() ? m_workspace.value("selectedStation").toString() : m_pendingWorkspaceStation);
    QJsonObject path = ConnectionWorkspace::find(station.value("connections").toArray(), m_pendingWorkspaceConnection);
    if (!path.isEmpty()) {
        path["serial"] = info.serial;
        path["family"] = info.family;
        path["model"] = info.model;
        storeWorkspaceConnection(path, station.value("id").toString());
    }
    // Discovery has handed off to the session layer. A later session failure
    // or interactive probe must not inherit this startup probe's ownership.
    m_startupProbe = false;
    if (routedOnly) {
        emit routedRadioFound(info);
    } else {
        emit connectRequested(info);
    }
}

void ConnectionPanel::refitToContent()
{
    if (!m_rootLayout)
        return;

    // The body owns overflow now. Refresh its geometry so expanding Advanced or
    // wrapping a result message extends the scroll range instead of increasing
    // the top-level minimum past the screen's available height.
    m_rootLayout->invalidate();
    m_rootLayout->activate();
}

void ConnectionPanel::resetManualConnectButton()
{
    m_manualConnectPending = false;
    m_manualConnectBtn->setText(QStringLiteral("Connect by IP"));
    m_manualConnectBtn->setEnabled(true);
    updateActionState();
}

// Directed Metis discovery: the same EF FE 02 request Hl2Discovery broadcasts,
// sent unicast to one host. This is the whole reason connect-by-IP works for an
// HL2 on a routed/VPN path — the broadcast sweep never leaves the local subnet.
// Bounded (~600 ms) blocking wait on a path that is already a modal
// "Checking..." step, matching the Flex probe's synchronous feel.
ConnectionPanel::Hl2ProbeResult ConnectionPanel::probeHermesLite2(
    const QString& ip, const RadioBindSettings& bindSettings, quint16 port)
{
    // Honour the Advanced source-path choice the same way the Flex probe does.
    // On a VPN that exposes more than one adapter, letting the OS pick can send
    // the request out the wrong interface and the reply never comes back.
    const bool explicitBind = bindSettings.mode == RadioBindMode::Explicit
                           && !bindSettings.bindAddress.isNull();
    std::vector<std::unique_ptr<QUdpSocket>> sockets;
    QString bindError;
    if (explicitBind) {
        auto socket = std::make_unique<QUdpSocket>();
        if (socket->bind(bindSettings.bindAddress, 0)) {
            sockets.push_back(std::move(socket));
        } else {
            bindError = socket->errorString();
        }
    } else {
        // Auto must not ask the route table to choose one adapter on a
        // multi-homed host. Send the directed probe from every active IPv4
        // address and keep the source address of the socket that gets the
        // valid reply. This is the manual-IP equivalent of Hl2Discovery's
        // per-interface sweep.
        for (const auto& candidate : NetworkPathResolver::enumerateIpv4Candidates()) {
            auto socket = std::make_unique<QUdpSocket>();
            if (socket->bind(candidate.address, 0))
                sockets.push_back(std::move(socket));
        }

        // Preserve the old wildcard behaviour on hosts where Qt exposes no
        // usable IPv4 candidate at all.
        if (sockets.empty()) {
            auto socket = std::make_unique<QUdpSocket>();
            if (socket->bind(QHostAddress::AnyIPv4, 0))
                sockets.push_back(std::move(socket));
        }
    }

    if (sockets.empty()) {
        // REPORT THE BIND FAILURE AS ITSELF, not as silence from the radio.
        //
        // Returning a bare false here made this indistinguishable from "nothing
        // answered", and the caller renders that as "check the radio is powered,
        // idle, and reachable" — sending the operator to power-cycle a radio
        // that was never contacted. The Explicit path exists because a VPN can
        // expose several adapters, so the likeliest cause of a bind failure is
        // an Advanced source path naming an adapter that has since gone away:
        // precisely the case where pointing at the radio is wrong.
        //
        // probeFlexRadio() already reports this properly; the two paths had
        // drifted apart. (PR #4528 review.)
        if (explicitBind) {
            const QString address = bindSettings.bindAddress.toString();
            const QString error = QStringLiteral("Failed to bind %1: %2")
                                      .arg(address, bindError);
            m_manualSourceWarningLabel->setText(
                error);
            m_manualSourceWarningLabel->setVisible(true);
            updateManualAdvancedVisibility();
            setManualMessage(
                QStringLiteral("AetherSDR could not use that VPN source path. "
                               "Try Auto or choose another path."),
                true);
            reportStartupProbeFailure(
                QStringLiteral("The saved source path for this radio is unavailable."));
        } else {
            setManualMessage(
                QStringLiteral("Could not open a UDP socket to probe for a "
                               "Hermes-Lite 2."),
                true);
            reportStartupProbeFailure(
                QStringLiteral("Could not open a UDP socket to reach the Hermes-Lite 2."));
        }
        return Hl2ProbeResult::NotAttempted;
    }

    // Resolve a name before probing: QHostAddress(ip) is null for non-literals
    // and writeDatagram() to a null address sends nothing. Names must work as on
    // the Flex path (`connect ip <host-or-ip> [flex|hl2]`, automation-bridge.md).
    // fromName() is synchronous, fine on a path that already blocks ~600 ms.
    // IPv4 only: Metis is IPv4-only, so an AAAA-only name is reported as such.
    QHostAddress dest(ip);
    if (dest.isNull()) {
        const QHostInfo resolved = QHostInfo::fromName(ip);
        for (const QHostAddress& a : resolved.addresses()) {
            if (a.protocol() == QAbstractSocket::IPv4Protocol) {
                dest = a;
                break;
            }
        }
        if (dest.isNull()) {
            setManualMessage(
                resolved.error() != QHostInfo::NoError
                    ? QStringLiteral("Could not resolve “%1”: %2")
                          .arg(ip, resolved.errorString())
                    : QStringLiteral("“%1” has no IPv4 address, and a Hermes-Lite 2 "
                                     "is reachable over IPv4 only.").arg(ip),
                true);
            reportStartupProbeFailure(
                QStringLiteral("Could not resolve “%1” to an IPv4 address.").arg(ip));
            return Hl2ProbeResult::NotAttempted;
        }
    }

    const auto request = hl2::discoveryRequest();
    bool sent = false;
    QString lastSendError;
    for (const auto& socket : sockets) {
        // A send that never left is not a radio that stayed silent. Without
        // this the two are indistinguishable and both surface as "check the
        // radio is powered".
        if (socket->writeDatagram(reinterpret_cast<const char*>(request.data()),
                                  qint64(request.size()),
                                  dest,
                                  port) >= 0) {
            sent = true;
        } else {
            lastSendError = socket->errorString();
        }
    }
    if (!sent) {
        setManualMessage(
            QStringLiteral("Could not send a discovery request to %1: %2")
                .arg(dest.toString(), lastSendError),
            true);
        reportStartupProbeFailure(
            QStringLiteral("Could not send a discovery request to %1.").arg(dest.toString()));
        return Hl2ProbeResult::NotAttempted;
    }

    QDeadlineTimer deadline(600);
    while (!deadline.hasExpired()) {
        for (const auto& socket : sockets) {
            if (!socket->hasPendingDatagrams()) {
                const qint64 remaining = deadline.remainingTime();
                if (remaining <= 0)
                    break;
                socket->waitForReadyRead(static_cast<int>(std::min<qint64>(10, remaining)));
            }
            while (socket->hasPendingDatagrams()) {
                const QByteArray d = socket->receiveDatagram().data();
                const auto reply = hl2::parseDiscoveryReply(
                    std::span<const std::uint8_t>(
                        reinterpret_cast<const std::uint8_t*>(d.constData()), std::size_t(d.size())));
                // A bare 0xEFFE reply is any openHPSDR board (Hermes, Mercury,
                // Red Pitaya, …). Only board id 0x06 is a Hermes-Lite; gate on it
                // so we never drive a foreign board through Hl2Backend. Same
                // predicate Hl2Discovery applies to broadcast replies.
                if (!reply || !reply->isHermesLite2())
                    continue;

                RadioInfo info;
                info.family   = QString::fromLatin1(kFamilyHl2);
                info.address  = dest;
                info.port     = port;            // Metis (1024 unless relayed), not Flex 4992
                info.model    = QStringLiteral("Hermes-Lite 2");
                info.name     = info.model;
                info.serial   = hl2::Hl2Discovery::macToSerial(reply->mac);
                // Same nickname the broadcast sweep shows for this MAC. An HL2 has no
                // on-radio name store, so the operator's custom name lives client-side
                // keyed by serial — and hard-coding the model here meant a radio named
                // in Radio Setup showed that name when found locally and
                // "Hermes-Lite 2" when reached over the VPN. Needs the serial first.
                info.nickname = hl2::Hl2Discovery::effectiveNickname(info.family, info.serial, info.model);
                info.version  = QString::fromStdString(hl2::gatewareVersionText(*reply));
                // Same label Hl2Discovery sets on the broadcast path — this
                // is the SECOND place an HL2 RadioInfo is built, and a field
                // set in only one of them is not set at all.
                info.versionLabel = QString::fromStdString(hl2::gatewareVersionLabel(*reply));
                // Streaming (status byte 0x03) means another client already owns
                // the radio. Reflect it rather than hard-coding Available.
                info.inUse    = reply->streaming;
                info.status   = reply->streaming ? QStringLiteral("In_Use")
                                                 : QStringLiteral("Available");
                // Reached over a routed path, not a discovery broadcast — the same
                // flag the Flex manual probe sets, so MainWindow remembers the
                // address and the UI treats the link as remote.
                info.isRouted           = true;
                info.bindSettings       = bindSettings;
                info.sessionBindAddress = socket->localAddress();

                resetManualConnectButton();

                if (reply->streaming) {
                    // #4448: HPSDR Protocol 1 is single-client. Fail closed rather
                    // than wedging both clients; there is no takeover path.
                    setManualMessage(
                        QStringLiteral("The Hermes-Lite 2 at %1 is already in use by another client "
                                       "and can't be shared.").arg(ip),
                        true);
                    reportStartupProbeFailure(
                        QStringLiteral("The Hermes-Lite 2 at %1 is in use by another client.")
                            .arg(ip));
                    return Hl2ProbeResult::Answered;
                }

                saveManualProfile(ip, bindSettings, info.sessionBindAddress);
                rememberManualIp(ip);
                // #4470: the low-bandwidth checkbox is what caps the HL2 panadapter
                // span, and this page is the one place it is on screen. Save it
                // before we hand off, or ticking it does nothing.
                saveLowBandwidthPreference(m_lowBwCheck->isChecked());
                setManualMessage(
                    QStringLiteral("Found a Hermes-Lite 2 at %1 — connecting.").arg(ip), false);
                // A staged Icom credential belongs to the attempt it was staged for.
                clearPendingIcomCredentials();
                finishManualProbe(info);
                return Hl2ProbeResult::Answered;
            }
        }
    }

    return Hl2ProbeResult::NoAnswer;
}

// Directed (unicast) openHPSDR Protocol 2 discovery against one host. Same
// shape as probeHermesLite2() and for the same reason -- a routed/VPN path
// never sees a broadcast sweep -- with the wire details swapped for
// Protocol 2 (P2Protocol::buildDiscovery/parseDiscoveryReply, kRadioPort,
// isSaturn() instead of isHermesLite2()).
ConnectionPanel::AnanProbeResult ConnectionPanel::probeAnan(
    const QString& ip, const RadioBindSettings& bindSettings)
{
    QUdpSocket hpsdr;
    const bool explicitBind = bindSettings.mode == RadioBindMode::Explicit
                           && !bindSettings.bindAddress.isNull();
    const bool bound = explicitBind
        ? hpsdr.bind(bindSettings.bindAddress, 0)
        : hpsdr.bind(QHostAddress(QHostAddress::AnyIPv4), 0);
    if (!bound) {
        if (explicitBind) {
            m_manualSourceWarningLabel->setText(
                QStringLiteral("Failed to bind %1: %2")
                    .arg(bindSettings.bindAddress.toString(), hpsdr.errorString()));
            m_manualSourceWarningLabel->setVisible(true);
            updateManualAdvancedVisibility();
            setManualMessage(
                QStringLiteral("AetherSDR could not use that VPN source path. "
                               "Try Auto or choose another path."),
                true);
        } else {
            setManualMessage(
                QStringLiteral("Could not open a UDP socket to probe for an "
                               "ANAN-G2: %1").arg(hpsdr.errorString()),
                true);
        }
        reportStartupProbeFailure(explicitBind
            ? QStringLiteral("The saved source path for this radio is unavailable.")
            : QStringLiteral("Could not open a UDP socket to reach the ANAN-G2."));
        return AnanProbeResult::NotAttempted;
    }

    // RESOLVE FIRST -- see probeHermesLite2()'s comment; the same bug shape
    // applies verbatim to a hostname entered for an ANAN-G2.
    QHostAddress dest(ip);
    if (dest.isNull()) {
        const QHostInfo resolved = QHostInfo::fromName(ip);
        for (const QHostAddress& a : resolved.addresses()) {
            if (a.protocol() == QAbstractSocket::IPv4Protocol) {
                dest = a;
                break;
            }
        }
        if (dest.isNull()) {
            setManualMessage(
                resolved.error() != QHostInfo::NoError
                    ? QStringLiteral("Could not resolve “%1”: %2")
                          .arg(ip, resolved.errorString())
                    : QStringLiteral("“%1” has no IPv4 address, and an ANAN-G2 "
                                     "is reachable over IPv4 only.").arg(ip),
                true);
            reportStartupProbeFailure(
                QStringLiteral("Could not resolve an IPv4 address for the ANAN-G2 at %1.").arg(ip));
            return AnanProbeResult::NotAttempted;
        }
    }

    const auto request = anan::buildDiscovery();
    if (hpsdr.writeDatagram(reinterpret_cast<const char*>(request.data()),
                            qint64(request.size()),
                            dest,
                            anan::kRadioPort) < 0) {
        setManualMessage(
            QStringLiteral("Could not send a discovery request to %1: %2")
                .arg(dest.toString(), hpsdr.errorString()),
            true);
        reportStartupProbeFailure(
            QStringLiteral("Could not send a discovery request to %1.").arg(dest.toString()));
        return AnanProbeResult::NotAttempted;
    }

    QDeadlineTimer deadline(600);
    while (!deadline.hasExpired()) {
        if (!hpsdr.waitForReadyRead(static_cast<int>(deadline.remainingTime())))
            break;
        while (hpsdr.hasPendingDatagrams()) {
            const QByteArray d = hpsdr.receiveDatagram().data();
            const auto reply = anan::parseDiscoveryReply(
                std::span<const std::uint8_t>(
                    reinterpret_cast<const std::uint8_t*>(d.constData()), std::size_t(d.size())));
            // Board type 10 (SATURN) only -- this project supports the G2
            // bring-up radio and no other Protocol 2 board (RFC §2.11), same
            // predicate AnanDiscovery applies to broadcast replies.
            if (!reply || !reply->isSaturn())
                continue;

            RadioInfo info;
            info.family   = QString::fromLatin1(kFamilyAnan);
            info.address  = dest;
            info.port     = anan::kRadioPort;
            info.model    = QStringLiteral("ANAN-G2");
            info.name     = info.model;
            info.serial   = anan::AnanDiscovery::macToSerial(reply->mac);
            info.nickname = anan::AnanDiscovery::effectiveNickname(info.family, info.serial,
                                                                    info.model);
            info.version  = QString::number(reply->firmwareVer);
            // A bare integer is a gateware bitstream number, not a software
            // version (discrepancy #1, see P2Protocol.h's DiscoveryReply) --
            // same label the broadcast path sets.
            info.versionLabel = QStringLiteral("Gateware");
            info.inUse    = reply->streaming;
            info.status   = reply->streaming ? QStringLiteral("In_Use")
                                             : QStringLiteral("Available");
            info.isRouted           = true;
            info.bindSettings       = bindSettings;
            info.sessionBindAddress = bindSettings.mode == RadioBindMode::Explicit
                ? bindSettings.bindAddress
                : QHostAddress();

            resetManualConnectButton();

            if (reply->streaming) {
                // openHPSDR Protocol 2 is single-client, same as Protocol 1.
                // Fail closed rather than wedging both clients.
                setManualMessage(
                    QStringLiteral("The ANAN-G2 at %1 is already in use by another client "
                                   "and can't be shared.").arg(ip),
                    true);
                reportStartupProbeFailure(
                    QStringLiteral("The ANAN-G2 at %1 is in use by another client.").arg(ip));
                return AnanProbeResult::Answered;
            }

            saveManualProfile(ip, bindSettings, info.sessionBindAddress);
            rememberManualIp(ip);
            setManualMessage(
                QStringLiteral("Found an ANAN-G2 at %1 — connecting.").arg(ip), false);
            clearPendingIcomCredentials();
            finishManualProbe(info);
            return AnanProbeResult::Answered;
        }
    }

    return AnanProbeResult::NoAnswer;
}

void ConnectionPanel::probeFlexRadio(const QString& trimmedIp, const RadioBindSettings& bindSettings)
{
    const quint64 generation = m_connectionGeneration;
    auto* sock = new QTcpSocket(this);
    m_probeSocket = sock;
    if (bindSettings.mode == RadioBindMode::Explicit
        && !sock->bind(bindSettings.bindAddress, 0)) {
        m_manualSourceWarningLabel->setText(
            QStringLiteral("Failed to bind %1: %2")
                .arg(bindSettings.bindAddress.toString(), sock->errorString()));
        m_manualSourceWarningLabel->setVisible(true);
        updateManualAdvancedVisibility();
        setManualMessage("AetherSDR could not use that VPN source path. Try Auto or choose another path.", true);
        sock->deleteLater();
        m_manualConnectPending = false;
        m_manualConnectBtn->setText("Connect by IP");
        updateActionState();
        reportStartupProbeFailure(
            QStringLiteral("The saved source path for this radio is unavailable."));
        return;
    }

    sock->connectToHost(trimmedIp, 4992);

    QTimer::singleShot(3000, sock, [this, sock, trimmedIp, generation] {
        if (generation != m_connectionGeneration) { return; }
        if (sock->state() != QAbstractSocket::ConnectedState) {
            sock->abort();
            sock->deleteLater();
            m_manualConnectPending = false;
            m_manualConnectBtn->setText("Connect by IP");
            updateActionState();
            setManualMessage(
                QStringLiteral("No radio responded at %1. If this is a VPN path, confirm the IP "
                               "address and try Advanced only if your VPN exposes multiple adapters.")
                    .arg(trimmedIp),
                true);
            reportStartupProbeFailure(
                QStringLiteral("No radio responded at %1.").arg(trimmedIp));
        }
    });

    connect(sock, &QTcpSocket::connected, this, [this, sock, trimmedIp, bindSettings, generation] {
        if (generation != m_connectionGeneration) { return; }
        // Shared state across readyRead calls and the peek timer.
        auto buffer      = std::make_shared<QByteArray>();
        auto version     = std::make_shared<QString>();
        auto statusLines = std::make_shared<QStringList>();
        auto localSrc    = std::make_shared<QHostAddress>();
        auto seenHandle  = std::make_shared<bool>(false);

        // Fired 400 ms after H is received; by then the radio has sent
        // its full radio + client status burst in response to our subs.
        auto* peekTimer = new QTimer(sock);
        peekTimer->setSingleShot(true);
        peekTimer->setInterval(400);

        // Build RadioInfo from collected status and emit the connect signal.
        auto finishProbe = [this, sock, trimmedIp, bindSettings, version, statusLines, localSrc, generation] {
            if (generation != m_connectionGeneration) { return; }
            QHostAddress targetAddress(trimmedIp);
            if (targetAddress.isNull()) {
                targetAddress = sock->peerAddress();
            }

            sock->disconnectFromHost();
            sock->deleteLater();

            RadioInfo info;
            info.address  = targetAddress;
            info.port     = 4992;
            info.version  = *version;
            info.status   = QStringLiteral("Available");
            info.model    = QStringLiteral("FLEX");
            info.name     = QStringLiteral("FLEX");
            info.serial   = trimmedIp;
            info.isRouted = true;
            info.bindSettings       = bindSettings;
            info.sessionBindAddress = *localSrc;

            // Parse S-type status lines collected during the peek window.
            for (const QString& line : *statusLines) {
                // S<handle>|<object> [key=val ...]
                const int pipeIdx = line.indexOf('|');
                if (pipeIdx < 0)
                    continue;
                const QString body = line.mid(pipeIdx + 1);

                if (body.startsWith(QStringLiteral("radio "))) {
                    const QStringList parts = body.mid(6).split(' ', Qt::SkipEmptyParts);
                    for (const QString& part : parts) {
                        const int eq = part.indexOf('=');
                        if (eq < 0)
                            continue;
                        const QString key = part.left(eq);
                        const QString val = part.mid(eq + 1);
                        if (key == QStringLiteral("mf_enable")) {
                            info.multiFlexEnabled = (val != QStringLiteral("0"));
                        } else if (key == QStringLiteral("model") && !val.isEmpty()) {
                            info.model = val;
                            info.name  = val;
                        } else if (key == QStringLiteral("nickname") && !val.isEmpty()) {
                            info.nickname = val;
                        } else if (key == QStringLiteral("callsign") && !val.isEmpty()) {
                            info.callsign = val;
                        }
                    }
                } else if (body.startsWith(QStringLiteral("client 0x"))
                           && body.contains(QStringLiteral("connected"))) {
                    // "client 0x<handle> connected program=... station=..."
                    const QStringList tokens = body.split(' ', Qt::SkipEmptyParts);
                    if (tokens.size() >= 3 && tokens[2] == QStringLiteral("connected")) {
                        bool ok = false;
                        const quint32 handle = tokens[1].toUInt(&ok, 16);
                        if (!ok || handle == 0)
                            continue;
                        QString program;
                        QString station;
                        for (int i = 3; i < tokens.size(); ++i) {
                            const int eq = tokens[i].indexOf('=');
                            if (eq < 0)
                                continue;
                            const QString key = tokens[i].left(eq);
                            const QString val = tokens[i].mid(eq + 1);
                            if (key == QStringLiteral("program"))
                                program = val;
                            else if (key == QStringLiteral("station"))
                                station = val;
                        }
                        info.guiClientHandles.append(QString::number(handle, 16).toUpper());
                        info.guiClientPrograms.append(program);
                        info.guiClientStations.append(station);
                    }
                }
            }

            saveManualProfile(trimmedIp, bindSettings, *localSrc);
            rememberManualIp(trimmedIp);

            m_manualConnectBtn->setText(QStringLiteral("Connect by IP"));
            updateActionState();

            if (m_manualConnectPending) {
                saveLowBandwidthPreference(m_lowBwCheck->isChecked());
                setManualMessage(
                    QStringLiteral("Found a radio at %1. Connecting now…").arg(trimmedIp));
                // A staged Icom credential belongs to the attempt it was staged for.
                clearPendingIcomCredentials();
                m_manualConnectPending = false;
                finishManualProbe(info, false, generation);
            } else {
                setManualMessage(
                    QStringLiteral("Found a radio at %1 and saved the path for later.")
                        .arg(trimmedIp));
                finishManualProbe(info, /*routedOnly=*/true, generation);
            }
        };

        connect(peekTimer, &QTimer::timeout, this, [finishProbe] { finishProbe(); });

        connect(sock, &QTcpSocket::readyRead, this,
                [sock, buffer, version, statusLines, localSrc, seenHandle, peekTimer] {
            buffer->append(sock->readAll());

            while (buffer->contains('\n')) {
                const int idx = buffer->indexOf('\n');
                const QString line = QString::fromUtf8(buffer->left(idx)).trimmed();
                buffer->remove(0, idx + 1);

                if (line.startsWith('V')) {
                    *version = line.mid(1);
                } else if (line.startsWith('H') && !*seenHandle) {
                    *seenHandle = true;
                    *localSrc   = sock->localAddress();
                    // Ask the radio for its current state before we commit
                    // to a real connection. This lets us populate mf_enable
                    // and connected client info even when there's no discovery
                    // broadcast (direct IP / VPN / routed path).
                    sock->write("C1|sub radio all\n");
                    sock->write("C2|sub client all\n");
                    sock->flush();
                    peekTimer->start();
                } else if (line.startsWith('S') && *seenHandle) {
                    statusLines->append(line);
                }
            }
        });
    });

    connect(sock, &QTcpSocket::errorOccurred, this,
            [this, sock, trimmedIp, generation](QAbstractSocket::SocketError) {
        if (generation != m_connectionGeneration) { return; }
        const QString reason =
            QStringLiteral("Could not reach %1: %2").arg(trimmedIp, sock->errorString());
        setManualMessage(reason, true);
        sock->deleteLater();
        m_manualConnectPending = false;
        m_manualConnectBtn->setText("Connect by IP");
        updateActionState();
        reportStartupProbeFailure(reason);
    });
}

QJsonArray ConnectionPanel::connectionTargets() const
{
    QJsonArray targets;
    QSet<QString> savedIdentities;
    const QJsonObject preferred = m_workspace.value("preferredPaths").toObject();
    for (const QJsonValue& value : m_workspace.value("stations").toArray()) {
        const QJsonObject station = value.toObject();
        QMap<QString, QJsonArray> groups;
        QStringList order;
        for (const QJsonValue& entry : station.value("connections").toArray()) {
            const QJsonObject path = entry.toObject();
            const QString serial = path.value("serial").toString();
            const QString identity = path.value("family").toString() + ':' + serial;
            const QString key = serial.isEmpty() ? path.value("id").toString() : identity;
            if (!serial.isEmpty()) { savedIdentities.insert(path.value("family").toString().isEmpty() ? "*:" + serial : identity); }
            if (!groups.contains(key)) { order.append(key); }
            groups[key].append(path);
        }
        for (const QString& key : order) {
            const QJsonArray paths = groups.value(key);
            const QString id = QStringLiteral("saved:") + station.value("id").toString()
                + ':' + paths.first().toObject().value("id").toString();
            QJsonObject path = paths.first().toObject();
            for (const QJsonValue& entry : paths) {
                const QJsonObject candidate = entry.toObject();
                const QString name = candidate.value("name").toString().trimmed();
                if (!name.isEmpty() && name.compare(candidate.value("host").toString(), Qt::CaseInsensitive) != 0
                    && QHostAddress(name).isNull()) { path = candidate; break; }
            }
            const QString displayName = path.value("name").toString();
            for (const QJsonValue& entry : paths) {
                if (entry.toObject().value("id").toString() == preferred.value(id).toString()) {
                    path = entry.toObject();
                }
            }
            targets.append(QJsonObject{{"id", id}, {"stationId", station.value("id")},
                {"location", station.value("name")}, {"name", displayName},
                {"path", path}, {"paths", paths}, {"saved", true}});
        }
    }
    const QString stationId = m_workspace.value("selectedStation").toString();
    for (const RadioInfo& info : m_radios) {
        const QString identity = info.family + ':' + info.serial;
        if (savedIdentities.contains(identity) || savedIdentities.contains("*:" + info.serial)) { continue; }
        QJsonObject path{{"id", "nearby:" + identity}, {"kind", "local"}, {"family", info.family},
            {"serial", info.serial}, {"model", info.model}, {"name", info.nickname.isEmpty() ? info.model : info.nickname}, {"nearby", true}};
        targets.append(QJsonObject{{"id", path.value("id")}, {"stationId", stationId},
            {"name", path.value("name")}, {"path", path}, {"paths", QJsonArray{path}}, {"saved", false}});
    }
    for (const WanRadioInfo& info : m_wanRadios) {
        if (savedIdentities.contains(QStringLiteral("flex:") + info.serial) || savedIdentities.contains("*:" + info.serial)) { continue; }
        QJsonObject path{{"id", "remote:" + info.serial}, {"kind", "smartlink"}, {"family", "flex"},
            {"serial", info.serial}, {"model", info.model}, {"name", info.nickname.isEmpty() ? info.model : info.nickname},
            {"accountId", m_smartLink ? m_smartLink->accountId() : QString()}, {"nearby", true}};
        targets.append(QJsonObject{{"id", path.value("id")}, {"stationId", stationId},
            {"name", path.value("name")}, {"path", path}, {"paths", QJsonArray{path}}, {"saved", false}});
    }
    return targets;
}

QJsonObject ConnectionPanel::connectionTarget(const QString& id) const
{
    QJsonObject fallback;
    for (const QJsonValue& value : connectionTargets()) {
        QJsonObject target = value.toObject();
        if (target.value("id").toString() == id) { return target; }
        for (const QJsonValue& entry : target.value("paths").toArray()) {
            const QJsonObject path = entry.toObject();
            if (path.value("id").toString() == id) { target["path"] = path; return target; }
            if (path.value("serial").toString() == id) {
                if (target.value("stationId") == m_workspace.value("selectedStation")) { return target; }
                fallback = target;
            }
        }
    }
    return fallback;
}

bool ConnectionPanel::selectConnectionTarget(const QString& id, bool edit)
{
    const QJsonObject target = connectionTarget(id);
    if (target.isEmpty()) { return false; }
    const QJsonObject path = target.value("path").toObject();
    if (target.value("saved").toBool()) {
        if (!selectWorkspaceProfile("stations", target.value("stationId").toString())) { return false; }
        for (int row = 0; row < m_workspaceRadioList->count(); ++row) {
            const QJsonArray paths = m_workspaceRadioList->item(row)->data(Qt::UserRole + 1).toJsonArray();
            for (const QJsonValue& entry : paths) {
                if (entry.toObject().value("id") == path.value("id")) {
                    m_workspaceRadioList->setCurrentRow(row);
                    for (int index = 0; index < m_workspacePath->count(); ++index) {
                        if (m_workspacePath->itemData(index).toJsonObject().value("id") == path.value("id")) {
                            m_workspacePath->setCurrentIndex(index);
                            break;
                        }
                    }
                    setCurrentMode(WorkspaceMode);
                    if (edit) { findChild<QPushButton*>("connectionEditSaved")->click(); }
                    return true;
                }
            }
        }
    }
    return selectRadio(path.value("serial").toString());
}

void ConnectionPanel::renameConnectionTarget(const QString& id)
{
    const QJsonObject target = connectionTarget(id);
    if (!target.value("saved").toBool() || target.value("path").toObject().value("serial").toString() == SimBackend::demoSerial()) { return; }
    if (selectConnectionTarget(id)) {
        editWorkspaceProfile("connections", target.value("path").toObject().value("id").toString(), false, true);
    }
}

bool ConnectionPanel::validateConnectionTarget(const QJsonObject& target, QString* reason, bool listed) const
{
    const auto refuse = [reason](const QString& text) {
        if (reason) { *reason = text; }
        return false;
    };
    const QJsonObject path = target.value("path").toObject();
    if (path.isEmpty() || (!listed && connectionTarget(target.value("id").toString()).isEmpty())) {
        return refuse(tr("This saved connection is no longer available."));
    }
    const QString kind = path.value("kind").toString();
    if (kind == QLatin1String("local")) {
        for (const RadioInfo& info : m_radios) {
            if (info.serial == path.value("serial").toString() && (path.value("family").toString().isEmpty() || info.family == path.value("family").toString())) {
                if (info.inUse && !familySupportsSharedInUseConnect(info.family)) {
                    return refuse(tr("This radio is in use by another client and cannot be shared."));
                }
                return true;
            }
        }
        return refuse(tr("This radio is not currently discovered. Power it on or choose another saved path."));
    }
    if (kind == QLatin1String("smartlink")) {
        if (ConnectionWorkspace::find(m_workspace.value("accounts").toArray(), path.value("accountId").toString()).isEmpty()) {
            return refuse(tr("This connection's SmartLink account was removed. Add that account again."));
        }
        return true;
    }
    if (kind == QLatin1String("manual") && m_manualRadioTypeCombo->findData(path.value("family").toString()) >= 0
        && !normalizeManualIp(path.value("host").toString()).isEmpty()) {
        return true;
    }
    return refuse(tr("Edit this connection to choose a supported radio type and address."));
}

void ConnectionPanel::requestConnectionTarget(const QString& id)
{
    QJsonObject target = connectionTarget(id);
    if (target.isEmpty()) { return; }
    beginExplicitConnection();
    target["operator"] = ConnectionWorkspace::find(m_workspace.value("operators").toArray(), m_workspace.value("selectedOperator").toString());
    emit connectionTargetRequested(target);
}

void ConnectionPanel::rememberSuccessfulTarget(const QJsonObject& target)
{
    m_connectedTarget = target;
    m_pendingWorkspaceStation.clear();
    m_pendingWorkspaceConnection.clear();
    refreshWorkspaceDetails();
    if (!target.value("saved").toBool()) { return; }
    QJsonObject next = m_workspace;
    const QString pathId = target.value("path").toObject().value("id").toString();
    next["lastConnection"] = QJsonObject{{"stationId", target.value("stationId")}, {"pathId", pathId}};
    QJsonObject preferred = next.value("preferredPaths").toObject();
    preferred[target.value("id").toString()] = pathId;
    next["preferredPaths"] = preferred;
    persistWorkspace(next);
}

void ConnectionPanel::connectTarget(const QJsonObject& target)
{
    cancelConnectionAttempt();
    m_attemptTarget = target;
    m_attemptOperator = target.value("operator").toObject();
    m_pendingWorkspaceStation = target.value("stationId").toString();
    const QJsonObject path = target.value("path").toObject();
    m_pendingWorkspaceConnection = target.value("saved").toBool() ? path.value("id").toString() : QString();
    const QScopedValueRollback<bool> dispatch(m_dispatchingTarget, true);
    const QString kind = path.value("kind").toString();
    if (kind == QLatin1String("local")) {
        for (int row = 0; row < m_radios.size(); ++row) {
            if (m_radios[row].serial == path.value("serial").toString() && (path.value("family").toString().isEmpty() || m_radios[row].family == path.value("family").toString())) {
                if (target.value("saved").toBool() && path.value("family").toString().isEmpty()) {
                    // Legacy saved paths carry no family; discovery names it.
                    QJsonObject resolved = path;
                    resolved["family"] = m_radios[row].family;
                    storeWorkspaceConnection(resolved, target.value("stationId").toString());
                }
                m_radioList->setCurrentRow(row);
                onLocalConnectClicked();
                return;
            }
        }
    } else if (kind == QLatin1String("smartlink")) {
        m_pendingSmartLinkConnection = path;
        const QString account = path.value("accountId").toString();
        if (!m_smartLink || m_smartLink->accountId() != account || !m_smartLink->isAuthenticated() || !m_smartLink->isConnected()) {
            selectConnectionTarget(target.value("id").toString());
            if (!activateWorkspaceAccount(account)) { emit connectionNeedsAttention(tr("Sign in to this radio's saved SmartLink account.")); return; }
            setCurrentMode(SmartLinkMode);
            emit connectionNeedsAttention(tr("Looking up this radio with its saved account. Sign in if requested; connection will resume."));
            return;
        }
        resumeWorkspaceSmartLink();
        return;
    } else if (kind == QLatin1String("manual")) {
        restoreWorkspaceManual(path);
        m_pendingWorkspaceStation = target.value("stationId").toString();
        onManualConnectClicked();
        return;
    }
    emit connectionNeedsAttention(tr("This radio is unavailable. Choose another saved connection path."));
}

void ConnectionPanel::cancelConnectionAttempt()
{
    ++m_connectionGeneration;
    clearPendingIcomCredentials();
    if (m_resolvingIcomHost) {
        m_resolvingIcomHost = false;
        setManualMessage(QString());
    }
    m_pendingSmartLinkConnection = {};
    m_startupSmartLinkSerial.clear();
    m_pendingWorkspaceStation.clear();
    m_pendingWorkspaceConnection.clear();
    m_attemptTarget = {};
    m_attemptOperator = {};
    m_startupProbe = false;
    m_manualConnectPending = false;
    if (m_probeSocket) {
        m_probeSocket->disconnect(this);
        m_probeSocket->abort();
        m_probeSocket->deleteLater();
        m_probeSocket = nullptr;
    }
    resetManualConnectButton();
}

void ConnectionPanel::captureAttemptOperator()
{
    m_attemptOperator = ConnectionWorkspace::find(m_workspace.value("operators").toArray(), m_workspace.value("selectedOperator").toString());
}

void ConnectionPanel::beginExplicitConnection()
{
    if (m_dispatchingTarget) { return; }
    cancelConnectionAttempt();
    captureAttemptOperator();
    emit explicitConnectionRequested();
}

void ConnectionPanel::showLocations()
{
    setCurrentMode(WorkspaceMode);
    refreshWorkspace();
}

QJsonObject ConnectionPanel::workspaceSnapshot() const
{
    return m_workspace;
}

bool ConnectionPanel::persistWorkspace(const QJsonObject& document)
{
    QString error;
    if (!ConnectionWorkspace::save(document, &error)) {
        setStatusText(error);
        return false;
    }
    m_workspace = document;
    refreshWorkspace();
    emit workspaceChanged();
    return true;
}

void ConnectionPanel::buildWorkspace(QVBoxLayout* root)
{
    m_workspace = ConnectionWorkspace::load();
    auto* page = new QWidget(m_modeStack);
    page->setObjectName(QStringLiteral("connectionWorkspace"));
    auto* columns = new QHBoxLayout(page);
    columns->setContentsMargins(0, 0, 0, 0);
    columns->setSpacing(16);
    m_locationColumn = new QWidget(page);
    m_locationColumn->setObjectName(QStringLiteral("connectionLocationsColumn"));
    auto* stationColumn = new QVBoxLayout(m_locationColumn);
    stationColumn->setContentsMargins(0, 0, 0, 0);
    stationColumn->addWidget(makeWrappedLabel(tr("LOCATIONS"), kHintLabelStyle));
    m_stationList = new QListWidget(page);
    m_stationList->setObjectName(QStringLiteral("connectionStationList"));
    m_stationList->setAccessibleName(tr("Saved locations"));
    m_stationList->setAccessibleDescription(tr("Drag locations up or down to reorder them, or use Location options, Move."));
    m_stationList->setDragDropMode(QAbstractItemView::InternalMove);
    m_stationList->setDefaultDropAction(Qt::MoveAction);
    m_stationList->setDropIndicatorShown(true);
    m_stationList->setMinimumWidth(110);
    m_stationList->setMaximumWidth(160);
    stationColumn->addWidget(m_stationList, 1);
    auto* addStation = new QPushButton(tr("+ Add location"), page);
    addStation->setObjectName(QStringLiteral("connectionAddStation"));
    stationColumn->addWidget(addStation);
    auto* editStation = new QPushButton(tr("Edit location"), page);
    editStation->setObjectName(QStringLiteral("connectionEditStation"));
    editStation->hide();
    auto* removeStation = new QPushButton(tr("Remove location"), page);
    removeStation->setObjectName(QStringLiteral("connectionRemoveStation"));
    removeStation->hide();
    auto* locationOptions = new QPushButton(tr("Location options…"), page);
    locationOptions->setObjectName(QStringLiteral("connectionLocationOptions"));
    stationColumn->addWidget(locationOptions);
    connect(locationOptions, &QPushButton::clicked, this, [this, locationOptions] {
        showWorkspaceMenu(true, locationOptions->mapToGlobal(QPoint(0, locationOptions->height())));
    });
    m_stationList->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_stationList, &QListWidget::customContextMenuRequested, this, [this](const QPoint& position) {
        if (QListWidgetItem* item = m_stationList->itemAt(position)) { m_stationList->setCurrentItem(item); }
        showWorkspaceMenu(true, m_stationList->viewport()->mapToGlobal(position));
    });
    columns->addWidget(m_locationColumn);

    auto* radioColumn = new QVBoxLayout;
    m_locationHeader = new QWidget(page);
    m_locationHeader->setObjectName(QStringLiteral("connectionLocationHeader"));
    auto* locationHeader = new QHBoxLayout(m_locationHeader);
    locationHeader->setContentsMargins(0, 0, 0, 0);
    m_singleLocationName = makeWrappedLabel(QString(), kInfoLabelStyle);
    m_singleLocationName->setObjectName(QStringLiteral("connectionSingleLocation"));
    m_singleLocationName->setTextFormat(Qt::PlainText);
    QFont singleLocationFont = m_singleLocationName->font();
    singleLocationFont.setBold(true);
    m_singleLocationName->setFont(singleLocationFont);
    locationHeader->addWidget(m_singleLocationName, 1);
    radioColumn->addWidget(m_locationHeader);
    m_workspaceTitle = makeWrappedLabel(QString(), kInfoLabelStyle);
    m_workspaceTitle->setTextFormat(Qt::PlainText);
    m_workspaceTitle->setObjectName(QStringLiteral("connectionLocationHeading"));
    QFont locationFont = m_workspaceTitle->font();
    locationFont.setBold(true);
    m_workspaceTitle->setFont(locationFont);
    auto* radioRow = new QHBoxLayout;
    auto* radioListColumn = new QVBoxLayout;
    radioListColumn->addWidget(m_workspaceTitle);
    m_workspaceRadioList = new QListWidget(page);
    m_workspaceRadioList->setObjectName(QStringLiteral("connectionWorkspaceRadios"));
    m_workspaceRadioList->setAccessibleName(tr("Radios at selected location"));
    m_workspaceRadioList->setWordWrap(true);
    m_workspaceRadioList->setMinimumHeight(140);
    m_workspaceRadioList->setItemDelegate(new RadioListDelegate(m_workspaceRadioList));
    m_workspaceRadioList->setSpacing(4);
    m_workspaceRadioList->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_workspaceRadioList, &QListWidget::customContextMenuRequested, this, [this](const QPoint& position) {
        if (QListWidgetItem* item = m_workspaceRadioList->itemAt(position)) { m_workspaceRadioList->setCurrentItem(item); }
        showWorkspaceMenu(false, m_workspaceRadioList->viewport()->mapToGlobal(position));
    });
    radioListColumn->addWidget(m_workspaceRadioList, 1);
    radioRow->addLayout(radioListColumn, 1);
    auto* detailColumn = new QVBoxLayout;
    auto* detailHeading = makeWrappedLabel(tr("Selected radio"), kHintLabelStyle);
    detailHeading->setObjectName(QStringLiteral("connectionSelectedRadioHeading"));
    detailColumn->addWidget(detailHeading);
    auto* detail = new QGroupBox(page);
    detail->setObjectName(QStringLiteral("connectionSelectedRadioGroup"));
    detail->setAccessibleName(tr("Selected radio"));
    applyStyle(detail,
        "QGroupBox#connectionSelectedRadioGroup { background: {{color.canon.nested}};"
        " border: 1px solid {{color.canon.line}}; border-radius: 12px; margin-top: 0; }");
    auto* detailLayout = new QVBoxLayout(detail);
    detailLayout->setContentsMargins(16, 16, 16, 16);
    detailLayout->setSpacing(10);
    auto* identity = new QVBoxLayout;
    identity->setSpacing(4);
    m_workspaceModel = makeWrappedLabel(QString(), kHintLabelStyle);
    m_workspaceModel->setObjectName(QStringLiteral("connectionSelectedRadioModel"));
    m_workspaceModel->setTextFormat(Qt::PlainText);
    QFont modelFont = m_workspaceModel->font();
    modelFont.setLetterSpacing(QFont::AbsoluteSpacing, 1);
    m_workspaceModel->setFont(modelFont);
    identity->addWidget(m_workspaceModel);
    m_workspaceName = makeWrappedLabel(QString(),
        "QLabel { color: {{color.canon.ink}}; font-size: 18px; font-weight: 600;"
        " background: transparent; border: none; }");
    m_workspaceName->setObjectName(QStringLiteral("connectionSelectedRadioName"));
    m_workspaceName->setTextFormat(Qt::PlainText);
    identity->addWidget(m_workspaceName);
    detailLayout->addLayout(identity);
    m_workspaceDetails = new QWidget(detail);
    auto* detailsForm = new QFormLayout(m_workspaceDetails);
    detailsForm->setContentsMargins(0, 0, 0, 0);
    detailsForm->setHorizontalSpacing(12);
    detailsForm->setVerticalSpacing(8);
    detailsForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    detailsForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
    const auto addDetailRow = [detailsForm](const QString& caption, const QString& name) {
        auto* key = makeWrappedLabel(caption, kHintLabelStyle);
        auto* value = makeWrappedLabel(QString(),
            "QLabel { color: {{color.canon.inkSoft}}; font-size: 12px; font-weight: normal;"
            " background: transparent; border: none; }");
        value->setObjectName(name);
        value->setTextFormat(Qt::PlainText);
        value->setAccessibleDescription(caption);
        detailsForm->addRow(key, value);
        return value;
    };
    m_workspaceConnection = addDetailRow(tr("Connection"), QStringLiteral("connectionSelectedRadioConnection"));
    m_workspaceAccount = addDetailRow(tr("SmartLink"), QStringLiteral("connectionSelectedRadioAccount"));
    m_workspaceOperator = addDetailRow(tr("Operator"), QStringLiteral("connectionSelectedRadioOperator"));
    detailLayout->addWidget(m_workspaceDetails);
    m_workspaceNote = makeWrappedLabel(QString(), kHintLabelStyle);
    m_workspaceNote->setObjectName(QStringLiteral("connectionSelectedRadioNote"));
    m_workspaceNote->setTextFormat(Qt::PlainText);
    detailLayout->addWidget(m_workspaceNote);
    m_workspacePath = new QComboBox(detail);
    m_workspacePath->setObjectName(QStringLiteral("connectionWorkspacePath"));
    m_workspacePath->setAccessibleName(tr("Saved connection path"));
    m_workspacePath->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_workspacePath->setMinimumContentsLength(12);
    applyComboStyle(m_workspacePath);
    m_workspaceSave = new QPushButton(tr("Save to location"), detail);
    m_workspaceSave->setObjectName(QStringLiteral("connectionSaveToStation"));
    auto* connectionSettings = new QToolButton(detail);
    connectionSettings->setText(tr("Connection settings"));
    connectionSettings->setObjectName(QStringLiteral("connectionSettingsToggle"));
    connectionSettings->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    connectionSettings->setArrowType(Qt::RightArrow);
    connectionSettings->setCheckable(true);
    applyStyle(connectionSettings,
        "QToolButton { color: {{color.canon.cyan}}; border: none; font-size: 11px;"
        " padding: 4px 0; text-align: left; }"
        "QToolButton:hover { color: {{color.canon.aqua}}; }");
    detailLayout->addWidget(connectionSettings);
    auto* settingsBody = new QWidget(detail);
    auto* settingsLayout = new QVBoxLayout(settingsBody);
    settingsLayout->setContentsMargins(0, 0, 0, 0);
    settingsLayout->setSpacing(6);
    m_workspacePathLabel = makeWrappedLabel(tr("Connect using"), kHintLabelStyle);
    m_workspacePathLabel->setBuddy(m_workspacePath);
    settingsLayout->addWidget(m_workspacePathLabel);
    settingsLayout->addWidget(m_workspacePath);
    settingsLayout->addWidget(m_workspaceSave);
    auto* settingsActions = new QHBoxLayout;
    auto* editConnection = new QPushButton(tr("Edit connection"), detail);
    editConnection->setObjectName(QStringLiteral("connectionEditSaved"));
    settingsActions->addWidget(editConnection);
    auto* removeConnection = new QPushButton(tr("Remove connection"), detail);
    removeConnection->setObjectName(QStringLiteral("connectionRemoveSaved"));
    settingsActions->addWidget(removeConnection);
    settingsLayout->addLayout(settingsActions);
    for (QPushButton* action : {m_workspaceSave, editConnection, removeConnection}) {
        applyStyle(action, "QPushButton { font-size: 12px; font-weight: normal; padding: 5px 6px; }");
    }
    detailLayout->addWidget(settingsBody);
    settingsBody->hide();
    connect(connectionSettings, &QToolButton::toggled, this, [this, connectionSettings, settingsBody](bool open) {
        connectionSettings->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
        settingsBody->setVisible(open);
        refitToContent();
    });
    m_workspaceConnect = new QPushButton(tr("Connect"), detail);
    m_workspaceConnect->setObjectName(QStringLiteral("connectionWorkspaceConnect"));
    m_workspaceConnect->setAccessibleName(tr("Connect to selected radio"));
    applyStyle(m_workspaceConnect,
        "QPushButton { background: {{color.canon.keyLit|color.brand.gradient}}; color: {{color.canon.onAccent}}; font-weight: bold;"
        " border: 1px solid {{color.canon.lineHi}}; border-radius: 6px; padding: 8px 14px; }"
        "QPushButton:disabled { background: {{color.canon.control}}; color: {{color.canon.muted}}; }");
    detailLayout->addWidget(m_workspaceConnect);
    auto* radioOptions = new QPushButton(tr("Radio options…"), detail);
    radioOptions->setObjectName(QStringLiteral("connectionRadioOptions"));
    applyStyle(radioOptions,
        "QPushButton { color: {{color.canon.cyan}}; background: transparent; border: 1px solid transparent;"
        " font-size: 11px; font-weight: normal; padding: 2px 4px; }"
        "QPushButton:hover { color: {{color.canon.aqua}}; }"
        "QPushButton:focus { border-color: {{color.canon.lineHi}}; }");
    detailLayout->addWidget(radioOptions, 0, Qt::AlignRight);
    connect(radioOptions, &QPushButton::clicked, this, [this, radioOptions] {
        showWorkspaceMenu(false, radioOptions->mapToGlobal(QPoint(0, radioOptions->height())));
    });
    detailColumn->addWidget(detail);
    detailColumn->addStretch(1);
    radioRow->addLayout(detailColumn, 1);
    radioColumn->addLayout(radioRow, 1);
    auto* tools = new QHBoxLayout;
    auto* nearby = new QPushButton(tr("Nearby radios"), page);
    nearby->setObjectName(QStringLiteral("connectionNearbyRadios"));
    auto* addManual = new QPushButton(tr("+ Add radio by IP"), page);
    addManual->setObjectName(QStringLiteral("connectionAddRadio"));
    tools->addWidget(nearby);
    tools->addWidget(addManual);
    m_historyImport = new QPushButton(tr("Import address history…"), page);
    m_historyImport->setObjectName(QStringLiteral("connectionImportHistory"));
    tools->addWidget(m_historyImport);
    connect(m_historyImport, &QPushButton::clicked, this, &ConnectionPanel::importAddressHistory);
    radioColumn->addLayout(tools);
    auto* profiles = new QHBoxLayout;
    profiles->addWidget(new QLabel(tr("Operating as"), page));
    m_operatorCombo = new QComboBox(page);
    m_operatorCombo->setObjectName(QStringLiteral("connectionOperatorProfile"));
    m_operatorCombo->setAccessibleName(tr("Operator profile for next connection"));
    m_operatorCombo->setStyle(new ConnectionComboStyle(m_operatorCombo));
    m_operatorCombo->setMaxVisibleItems(8);
    applyComboStyle(m_operatorCombo, "QComboBox QAbstractItemView::item { min-height: 24px; padding: 3px 6px; }");
    profiles->addWidget(m_operatorCombo, 1);
    m_singleOperatorName = makeWrappedLabel(QString());
    m_singleOperatorName->setTextFormat(Qt::PlainText);
    m_singleOperatorName->setObjectName(QStringLiteral("connectionSingleOperator"));
    profiles->addWidget(m_singleOperatorName, 1);
    auto* manageProfiles = new QPushButton(tr("Operators…"), page);
    manageProfiles->setObjectName(QStringLiteral("connectionManageProfiles"));
    profiles->addWidget(manageProfiles);
    auto* accounts = new QPushButton(tr("Accounts…"), page);
    accounts->setObjectName(QStringLiteral("connectionManageAccounts"));
    accounts->setAccessibleName(tr("SmartLink accounts"));
    accounts->setToolTip(tr("SmartLink accounts"));
    profiles->addWidget(accounts);
    radioColumn->addLayout(profiles);
    m_operatorWarning = makeWrappedLabel(QString(),
        "QLabel { color: {{color.accent.warning}}; font-size: 11px; background: transparent; }");
    m_operatorWarning->setTextFormat(Qt::PlainText);
    m_operatorWarning->setObjectName(QStringLiteral("connectionOperatorWarning"));
    m_operatorWarning->hide();
    radioColumn->addWidget(m_operatorWarning);
    // The warning describes a temporary fallback; it ends when the device returns.
    auto* mediaDevices = new QMediaDevices(this);
    const auto refreshWarning = [this] { if (!m_operatorWarning->isHidden()) { updateOperatorWarning(); } };
    connect(mediaDevices, &QMediaDevices::audioInputsChanged, this, refreshWarning);
    connect(mediaDevices, &QMediaDevices::audioOutputsChanged, this, refreshWarning);
    columns->addLayout(radioColumn, 1);
    m_modeStack->addWidget(page);

    auto* back = new QPushButton(tr("‹ Back to Locations"), this);
    back->setObjectName(QStringLiteral("connectionBackToStation"));
    root->insertWidget(0, back, 0, Qt::AlignLeft);
    connect(back, &QPushButton::clicked, this, [this] {
        cancelConnectionAttempt();
        emit explicitConnectionRequested();
        showLocations();
    });
    connect(m_modeStack, &QStackedWidget::currentChanged, back,
        [back](int index) { back->setVisible(index != WorkspaceMode); });
    back->hide();
    connect(addStation, &QPushButton::clicked, this, [this] { editWorkspaceProfile("stations"); });
    connect(editStation, &QPushButton::clicked, this, [this] {
        editWorkspaceProfile("stations", m_workspace.value("selectedStation").toString());
    });
    connect(removeStation, &QPushButton::clicked, this, [this] {
        removeWorkspaceProfile("stations", m_workspace.value("selectedStation").toString());
    });
    connect(manageProfiles, &QPushButton::clicked, this, &ConnectionPanel::manageOperatorProfiles);
    connect(nearby, &QPushButton::clicked, this, [this] { setCurrentMode(LocalMode); });
    connect(addManual, &QPushButton::clicked, this, [this] {
        m_pendingWorkspaceConnection.clear();
        m_pendingWorkspaceStation.clear();
        m_activeIcomCredentialId.clear();
        m_activeIcomCredentialBinding.clear();
        m_allowLegacyIcomCredential = false;
        m_manualIcomPassEdit->clear();
        m_icomPasswordPrefilled = false;
        m_manualConnectionName->clear();
        setCurrentMode(ManualMode);
    });
    // The credential latch checks its host|user binding at use, so editing
    // these fields needs no reset here. A saved password we filled in goes as
    // soon as the fields name another radio; one the operator typed stays.
    const auto dropPrefilledPassword = [this] {
        if (m_icomPasswordPrefilled && m_activeIcomCredentialBinding != currentIcomBinding()) {
            m_manualIcomPassEdit->clear();
            m_icomPasswordPrefilled = false;
        }
    };
    connect(m_manualIpEdit, &QLineEdit::textChanged, this, dropPrefilledPassword);
    connect(m_manualIcomUserEdit, &QLineEdit::textChanged, this, dropPrefilledPassword);
    connect(m_manualIcomPassEdit, &QLineEdit::textEdited, this, [this] { m_icomPasswordPrefilled = false; });
    connect(accounts, &QPushButton::clicked, this, [this] { setCurrentMode(SmartLinkMode); });
    connect(m_workspaceRadioList, &QListWidget::currentRowChanged, this, [this](int) {
        if (m_workspaceRadioList->currentItem()) {
            // Browsing changes nothing visible, so it updates the in-memory
            // document now and writes it once the operator settles on a row.
            QJsonObject browsed = m_workspace.value("browsedRadios").toObject();
            const QString station = m_workspace.value("selectedStation").toString();
            const QString radio = m_workspaceRadioList->currentItem()->data(Qt::UserRole).toString();
            if (browsed.value(station).toString() != radio) {
                browsed[station] = radio;
                m_workspace["browsedRadios"] = browsed;
                if (!m_browseSaveTimer) {
                    m_browseSaveTimer = new QTimer(this);
                    m_browseSaveTimer->setSingleShot(true);
                    m_browseSaveTimer->setInterval(1000);
                    connect(m_browseSaveTimer, &QTimer::timeout, this, &ConnectionPanel::flushBrowsedRadio);
                }
                m_browseSaveTimer->start();
            }
        }
        refreshWorkspaceDetails();
    });
    connect(m_workspacePath, &QComboBox::currentIndexChanged, this, [this] {
        refreshWorkspaceDetails();
    });
    connect(m_workspacePath, &QComboBox::activated, this, [this](int) {
        const QString pathId = m_workspacePath->currentData().toJsonObject().value("id").toString();
        const QJsonObject target = connectionTarget(pathId);
        if (target.value("saved").toBool()) {
            QJsonObject next = m_workspace;
            QJsonObject preferred = next.value("preferredPaths").toObject();
            preferred[target.value("id").toString()] = pathId;
            next["preferredPaths"] = preferred;
            persistWorkspace(next);
        }
    });
    connect(m_workspaceConnect, &QPushButton::clicked, this, &ConnectionPanel::connectWorkspaceSelection);
    connect(m_workspaceSave, &QPushButton::clicked, this, &ConnectionPanel::saveWorkspaceSelection);
    connect(m_stationList, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row < 0) { return; }
        const QString id = m_stationList->item(row)->data(Qt::UserRole).toString();
        if (id != m_workspace.value("selectedStation").toString()) { selectWorkspaceProfile("stations", id); }
    });
    connect(m_stationList->model(), &QAbstractItemModel::rowsMoved, this, [this] {
        QJsonArray ordered;
        const QJsonArray stations = m_workspace.value("stations").toArray();
        for (int row = 0; row < m_stationList->count(); ++row) {
            const QJsonObject station = ConnectionWorkspace::find(stations,
                m_stationList->item(row)->data(Qt::UserRole).toString());
            if (station.isEmpty()) { refreshWorkspace(); return; }
            ordered.append(station);
        }
        if (ordered == stations) { return; }
        QJsonObject next = m_workspace;
        next["stations"] = ordered;
        if (!persistWorkspace(next)) { refreshWorkspace(); }
    }, Qt::QueuedConnection);
    connect(m_operatorCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        selectWorkspaceProfile("operators", m_operatorCombo->currentData().toString());
    });
    connect(editConnection, &QPushButton::clicked, this, [this] {
        const QJsonObject connection = m_workspacePath->currentData().toJsonObject();
        if (connection.value("kind").toString() == QLatin1String("manual")) {
            restoreWorkspaceManual(connection);
            setCurrentMode(ManualMode);
        } else {
            editWorkspaceProfile("connections", connection.value("id").toString());
        }
    });
    connect(removeConnection, &QPushButton::clicked, this, [this] {
        removeWorkspaceProfile("connections", m_workspacePath->currentData().toJsonObject().value("id").toString());
    });

    // The existing pages are the setup tools; saving never requires a live
    // radio. Discovery and their established protocol paths remain intact.
    for (int index : {LocalMode, SmartLinkMode}) {
        auto* save = new QPushButton(tr("Save selected radio to location"), this);
        save->setObjectName(index == LocalMode ? QStringLiteral("connectionSaveLocal") : QStringLiteral("connectionSaveRemote"));
        qobject_cast<QVBoxLayout*>(m_modeStack->widget(index)->layout())->addWidget(save);
        connect(save, &QPushButton::clicked, this, [this, index] {
            if (index == LocalMode && m_radioList->currentRow() >= 0) {
                rememberWorkspaceRadio(m_radios.at(m_radioList->currentRow()), "local");
            } else if (index == SmartLinkMode && m_wanList->currentRow() >= 0) {
                rememberWorkspaceWan(m_wanRadios.at(m_wanList->currentRow()));
            }
            setCurrentMode(WorkspaceMode);
        });
    }
    auto* saveManual = findChild<QPushButton*>(QStringLiteral("connectionSaveManual"));
    connect(saveManual, &QPushButton::clicked, this, [this] {
        const QString host = normalizeManualIp(m_manualIpEdit->text());
        if (host.isEmpty()) { setStatusText(tr("Enter a valid radio host name or IP address.")); return; }
        bool stale = false;
        const RadioBindSettings bind = currentManualBindSettings(&stale);
        if (stale) { setStatusText(tr("Choose an available source interface before saving.")); return; }
        if (ic7110RegionApplies()) {
            IcomSettings::setIc7110Market(host, selectedIcomBasePort(), m_ic7110Market->currentData().toString());
        }
        saveManualProfile(host, bind, bind.bindAddress);
        setCurrentMode(WorkspaceMode);
    });

    auto* accountRow = new QHBoxLayout;
    m_accountCombo = new QComboBox(this);
    m_accountCombo->setObjectName(QStringLiteral("connectionSmartLinkAccount"));
    m_accountCombo->setAccessibleName(tr("Saved SmartLink account"));
    applyComboStyle(m_accountCombo);
    accountRow->addWidget(m_accountCombo, 1);
    for (const QString& action : {QStringLiteral("Add"), QStringLiteral("Rename"), QStringLiteral("Remove")}) {
        auto* button = new QPushButton(action, this);
        button->setObjectName(QStringLiteral("connectionAccount") + action);
        accountRow->addWidget(button);
        connect(button, &QPushButton::clicked, this, [this, action] {
            const QString id = m_accountCombo->currentData().toString();
            if (action == QLatin1String("Remove")) { removeWorkspaceProfile("accounts", id); }
            else { editWorkspaceProfile("accounts", action == QLatin1String("Rename") ? id : QString()); }
        });
    }
    qobject_cast<QVBoxLayout*>(m_modeStack->widget(SmartLinkMode)->layout())->insertLayout(0, accountRow);
    if (!SmartLinkAccountModel::persistentStoreAvailable()) {
        qobject_cast<QVBoxLayout*>(m_modeStack->widget(SmartLinkMode)->layout())->insertWidget(1,
            makeWrappedLabel(tr("This build keeps SmartLink credentials for this session only. Account names remain saved."), kHintLabelStyle));
    }
    connect(m_accountCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        m_pendingSmartLinkConnection = {};
        activateWorkspaceAccount(m_accountCombo->currentData().toString());
    });
    refreshWorkspace();
}

void ConnectionPanel::refreshWorkspace()
{
    if (!m_stationList) { return; }
    const QSignalBlocker stationsBlock(m_stationList);
    const QSignalBlocker operatorsBlock(m_operatorCombo);
    const QSignalBlocker radiosBlock(m_workspaceRadioList);
    const QString previous = m_workspace.value("browsedRadios").toObject().value(m_workspace.value("selectedStation").toString()).toString();
    m_stationList->clear();
    const QString stationId = m_workspace.value("selectedStation").toString();
    const bool singleLocation = m_workspace.value("stations").toArray().size() == 1;
    auto* addLocation = findChild<QPushButton*>(QStringLiteral("connectionAddStation"));
    auto* locationOptions = findChild<QPushButton*>(QStringLiteral("connectionLocationOptions"));
    if (singleLocation) {
        auto* header = static_cast<QHBoxLayout*>(m_locationHeader->layout());
        header->addWidget(addLocation);
        header->addWidget(locationOptions);
    } else {
        auto* column = static_cast<QVBoxLayout*>(m_locationColumn->layout());
        column->addWidget(addLocation);
        column->addWidget(locationOptions);
    }
    addLocation->show();
    locationOptions->show();
    m_locationColumn->setVisible(!singleLocation);
    m_locationHeader->setVisible(singleLocation);
    m_singleLocationName->setText(ConnectionWorkspace::find(m_workspace.value("stations").toArray(), stationId).value("name").toString());
    m_historyImport->setVisible(!m_workspace.value("addressHistory").toArray().isEmpty());
    for (const QJsonValue& value : m_workspace.value("stations").toArray()) {
        const QJsonObject station = value.toObject();
        auto* item = new QListWidgetItem(station.value("name").toString(), m_stationList);
        item->setData(Qt::UserRole, station.value("id"));
        item->setFlags(item->flags() & ~Qt::ItemIsDropEnabled);
        if (station.value("id").toString() == stationId) {
            QFont font = m_stationList->font();
            font.setBold(true);
            item->setFont(font);
            m_stationList->setCurrentItem(item);
        }
    }
    m_operatorCombo->clear();
    for (const QJsonValue& value : m_workspace.value("operators").toArray()) {
        const QJsonObject profile = value.toObject();
        m_operatorCombo->addItem(profile.value("name").toString(), profile.value("id").toString());
    }
    m_operatorCombo->setCurrentIndex(m_operatorCombo->findData(m_workspace.value("selectedOperator").toString()));
    m_singleOperatorName->setText(m_operatorCombo->currentText());
    m_singleOperatorName->setVisible(m_operatorCombo->count() == 1);
    m_operatorCombo->setVisible(m_operatorCombo->count() > 1);
    const QJsonObject station = ConnectionWorkspace::find(m_workspace.value("stations").toArray(), stationId);
    const QString radioHeading = station.isEmpty() ? tr("Connection profiles unavailable")
        : tr("Radios at %1").arg(station.value("name").toString());
    m_workspaceTitle->setText(singleLocation ? tr("Radios") : radioHeading);
    m_workspaceRadioList->setAccessibleName(radioHeading);
    m_workspaceRadioList->clear();
    QJsonArray connections = station.value("connections").toArray();
    // The imported station also offers nearby radios until saved groups have
    // been populated. These sightings are not silently persisted or moved.
    if (connections.isEmpty()) {
        for (const RadioInfo& info : m_radios) {
            connections.append(QJsonObject{{"id", "nearby:" + info.family + ":" + info.serial},
                {"kind", "local"}, {"family", info.family}, {"serial", info.serial},
                {"model", info.model}, {"name", info.nickname.isEmpty() ? info.model : info.nickname}, {"nearby", true}});
        }
    }
    QMap<QString, QJsonArray> groups;
    QStringList order;
    for (const QJsonValue& value : connections) {
        const QJsonObject connection = value.toObject();
        const QString serial = connection.value("serial").toString();
        const QString key = serial.isEmpty() ? connection.value("id").toString()
            : connection.value("family").toString() + ":" + serial;
        if (!groups.contains(key)) { order.append(key); }
        groups[key].append(connection);
    }
    const auto hasSavedName = [](const QJsonObject& connection) {
        const QString name = connection.value("name").toString().trimmed();
        return !name.isEmpty() && name.compare(connection.value("host").toString(), Qt::CaseInsensitive) != 0
            && QHostAddress(name).isNull();
    };
    for (auto it = groups.begin(); it != groups.end(); ++it) {
        QJsonArray sorted;
        for (bool named : {true, false}) {
            for (const QJsonValue& path : it.value()) {
                if (hasSavedName(path.toObject()) == named) { sorted.append(path); }
            }
        }
        it.value() = sorted;
    }
    std::stable_sort(order.begin(), order.end(), [&groups, &hasSavedName](const QString& left, const QString& right) {
        const QJsonObject a = groups.value(left).first().toObject();
        const QJsonObject b = groups.value(right).first().toObject();
        if (hasSavedName(a) != hasSavedName(b)) { return hasSavedName(a); }
        return QString::compare(a.value("name").toString(), b.value("name").toString(), Qt::CaseInsensitive) < 0;
    });
    for (const QString& key : order) {
        const QJsonArray paths = groups.value(key);
        const QJsonObject connection = paths.first().toObject();
        QString status = tr("Saved connection");
        for (const RadioInfo& info : m_radios) {
            if (info.serial == connection.value("serial").toString()
                && (info.family == connection.value("family").toString() || connection.value("family").toString().isEmpty())) {
                status = info.inUse ? tr("In use") : tr("Discovered nearby");
                break;
            }
        }
        const QString title = hasSavedName(connection) ? connection.value("name").toString()
            : connection.value("model").toString(tr("Unnamed radio"));
        const QString secondary = hasSavedName(connection) ? connection.value("model").toString()
            : connection.value("host").toString();
        const QString description = secondary.isEmpty() ? status : secondary + QStringLiteral(" · ") + status;
        auto* item = new QListWidgetItem(title + QLatin1Char('\n') + description, m_workspaceRadioList);
        item->setData(Qt::AccessibleTextRole, title + QStringLiteral(", ") + description);
        item->setToolTip(description);
        item->setData(Qt::UserRole, key);
        item->setData(Qt::UserRole + 1, paths);
        if (key == previous) { m_workspaceRadioList->setCurrentItem(item); }
    }
    if (!m_workspaceRadioList->currentItem() && m_workspaceRadioList->count()) { m_workspaceRadioList->setCurrentRow(0); }
    refreshWorkspaceAccounts();
    refreshWorkspaceDetails();
}

void ConnectionPanel::refreshWorkspaceDetails()
{
    if (!m_workspaceRadioList) { return; }
    const QListWidgetItem* item = m_workspaceRadioList->currentItem();
    QString previousPath = m_workspacePath->currentData().toJsonObject().value("id").toString();
    if (item && item->data(Qt::UserRole).toString() != m_workspaceSelection) {
        m_workspaceSelection = item->data(Qt::UserRole).toString();
        const QJsonArray paths = item->data(Qt::UserRole + 1).toJsonArray();
        if (!paths.isEmpty()) {
            const QJsonObject target = connectionTarget(paths.first().toObject().value("id").toString());
            previousPath = target.value("path").toObject().value("id").toString();
        }
        const QSignalBlocker blocker(m_workspacePath);
        m_workspacePath->clear();
    }
    if (item) {
        const QSignalBlocker blocker(m_workspacePath);
        const QJsonArray paths = item->data(Qt::UserRole + 1).toJsonArray();
        m_workspacePath->clear();
        for (const QJsonValue& value : paths) {
            const QJsonObject path = value.toObject();
            const QString kind = path.value("kind").toString();
            const QString account = ConnectionWorkspace::find(m_workspace.value("accounts").toArray(), path.value("accountId").toString()).value("name").toString();
            const QString label = kind == QLatin1String("local") ? tr("Discovery / USB")
                : kind == QLatin1String("smartlink") ? tr("SmartLink · %1").arg(account)
                : tr("Saved address · %1").arg(path.value("host").toString());
            m_workspacePath->addItem(label, path);
            if (path.value("id").toString() == previousPath) { m_workspacePath->setCurrentIndex(m_workspacePath->count() - 1); }
        }
    } else {
        const QSignalBlocker blocker(m_workspacePath);
        m_workspacePath->clear();
    }
    const QJsonObject path = m_workspacePath->currentData().toJsonObject();
    m_workspacePath->setVisible(m_workspacePath->count() > 1);
    m_workspacePathLabel->setVisible(m_workspacePath->count() > 1);
    const QJsonObject profile = ConnectionWorkspace::find(m_workspace.value("operators").toArray(), m_workspace.value("selectedOperator").toString());
    const QString model = path.value("model").toString();
    m_workspaceModel->setText(model.toUpper());
    m_workspaceModel->setVisible(!model.isEmpty());
    m_workspaceName->setText(item ? item->text().section(QLatin1Char('\n'), 0, 0) : tr("Choose a radio"));
    const QString kind = path.value("kind").toString();
    m_workspaceConnection->setText(kind == QLatin1String("local") ? tr("Local discovery")
        : kind == QLatin1String("smartlink") ? tr("SmartLink") : path.value("host").toString());
    const QString account = ConnectionWorkspace::find(m_workspace.value("accounts").toArray(),
        path.value("accountId").toString()).value("name").toString();
    m_workspaceAccount->setText(account);
    auto* detailsForm = static_cast<QFormLayout*>(m_workspaceDetails->layout());
    detailsForm->setRowVisible(m_workspaceAccount, kind == QLatin1String("smartlink"));
    m_workspaceOperator->setText(profile.value("name").toString());
    m_workspaceDetails->setVisible(!path.isEmpty());
    const QString location = ConnectionWorkspace::find(m_workspace.value("stations").toArray(),
        m_workspace.value("selectedStation").toString()).value("name").toString();
    m_workspaceNote->setText(path.isEmpty() ? tr("Choose a saved radio or add one from Nearby radios.")
        : path.value("nearby").toBool() ? tr("Nearby radio. Save it to this location for next time.")
        : tr("Saved connection at %1.").arg(location));
    m_workspaceNote->setVisible(path.isEmpty());
    const bool sameConnection = m_connected && !path.isEmpty() && path.value("id") == m_connectedTarget.value("path").toObject().value("id");
    const bool allowed = !sameConnection && !path.isEmpty() && !m_workspace.isEmpty();
    m_workspaceConnect->setEnabled(allowed);
    m_workspaceConnect->setText(sameConnection ? tr("Connected") : m_connected ? tr("Switch to this radio…") : tr("Connect"));
    m_workspaceConnect->setAccessibleDescription(sameConnection ? tr("This saved connection is already active.") : m_connected ? tr("Confirm switching from the current connection to this radio.")
        : path.isEmpty() ? tr("Choose a radio first.") : tr("Uses the selected saved connection and operator preferences."));
    m_workspaceSave->setEnabled(!path.isEmpty());
    m_workspaceSave->setText(path.value("nearby").toBool() ? tr("Save to location") : tr("Copy to another location…"));
}

bool ConnectionPanel::selectWorkspaceProfile(const QString& collection, const QString& id, QString* error)
{
    if (collection != QLatin1String("stations") && collection != QLatin1String("operators")) {
        setAutomationError(error, tr("Unknown profile collection.")); return false;
    }
    if (ConnectionWorkspace::find(m_workspace.value(collection).toArray(), id).isEmpty()) {
        setAutomationError(error, tr("Profile not found.")); return false;
    }
    QJsonObject next = m_workspace;
    next[collection == QLatin1String("stations") ? "selectedStation" : "selectedOperator"] = id;
    const bool changedOperator = collection == QLatin1String("operators") && id != m_workspace.value("selectedOperator").toString();
    if (changedOperator) {
        if (const QString blocked = operatorSwitchBlocked(); !blocked.isEmpty()) {
            setStatusText(blocked);
            setAutomationError(error, blocked);
            refreshWorkspace();
            return false;
        }
    }
    if (!persistWorkspace(next)) { return false; }
    if (changedOperator) { applyWorkspaceOperator(); }
    return true;
}

QString ConnectionPanel::storeWorkspaceConnection(QJsonObject connection, const QString& stationId, WorkspaceSave save)
{
    QString pathId;
    QJsonObject next = m_workspace;
    QJsonArray stations = next.value("stations").toArray();
    for (qsizetype i = 0; i < stations.size(); ++i) {
        QJsonObject station = stations[i].toObject();
        if (station.value("id").toString() != (stationId.isEmpty() ? next.value("selectedStation").toString() : stationId)) { continue; }
        QJsonArray connections = station.value("connections").toArray();
        const bool login = save == WorkspaceSave::IcomLogin;
        const bool manualIcomSave = save == WorkspaceSave::Edit && connection.value("route").toObject().contains("icom");
        if (login || manualIcomSave) {
            reconcileIcomPath(connection, connections, next, station.value("id").toString(), login);
        }
        // An rtl_tcp server is its host and port, whatever else has changed.
        const auto rtlPort = [](const QJsonObject& entry) {
            return entry.value("route").toObject().value("rtl").toObject().value("port").toInt();
        };
        bool replaced = false;
        for (qsizetype j = 0; j < connections.size(); ++j) {
            const QJsonObject old = connections[j].toObject();
            const bool sameRtlServer = rtlPort(connection) > 0 && rtlPort(old) == rtlPort(connection)
                && old.value("host").toString().compare(connection.value("host").toString(), Qt::CaseInsensitive) == 0;
            if (sameRtlServer && connection.value("name") == connection.value("host") && old.contains("name")) {
                connection["name"] = old.value("name");     // no new name was entered
            }
            if (sameRtlServer || (!connection.value("id").toString().isEmpty() && old.value("id") == connection.value("id"))
                || (!login && !manualIcomSave && old.value("kind") == connection.value("kind") && old.value("family") == connection.value("family")
                    && old.value("serial") == connection.value("serial") && old.value("host") == connection.value("host")
                    && old.value("accountId") == connection.value("accountId")
                    && old.value("route") == connection.value("route")
                    && old.value("username") == connection.value("username"))) {
                QJsonObject replacement = old;
                for (auto it = connection.begin(); it != connection.end(); ++it) { replacement[it.key()] = it.value(); }
                replacement["id"] = old.value("id");
                if (save == WorkspaceSave::PreserveName && old.contains("name")) { replacement["name"] = old.value("name"); }
                pathId = replacement.value("id").toString();
                connections[j] = replacement;
                replaced = true;
                break;
            }
        }
        if (!replaced) { connections.append(connection); pathId = connection.value("id").toString(); }
        station["connections"] = connections;
        stations[i] = station;
    }
    next["stations"] = stations;
    if (!connection.value("host").toString().isEmpty()) {
        QJsonArray history;
        for (const QJsonValue& host : next.value("addressHistory").toArray()) {
            if (host.toString() != connection.value("host").toString()) { history.append(host); }
        }
        next["addressHistory"] = history;
    }
    return persistWorkspace(next) ? pathId : QString();
}

QString ConnectionPanel::operatorSwitchBlocked() const
{
    return m_transmitting && m_transmitting() ? tr("Stop transmitting before switching operators.") : QString();
}

QJsonObject ConnectionPanel::savedManualPath(const QString& host, const QString& family) const
{
    // The selected Location wins when several Locations save the same host.
    const QJsonArray all = m_workspace.value("stations").toArray();
    const QString selected = m_workspace.value("selectedStation").toString();
    QList<QJsonObject> stations;
    for (const QJsonValue& station : all) {
        if (station.toObject().value("id").toString() == selected) { stations.prepend(station.toObject()); }
        else { stations.append(station.toObject()); }
    }
    for (const QJsonObject& station : stations) {
        for (const QJsonValue& value : station.value("connections").toArray()) {
            const QJsonObject path = value.toObject();
            if (path.value("kind").toString() == QLatin1String("manual")
                && path.value("family").toString() == family
                && path.value("host").toString().compare(host, Qt::CaseInsensitive) == 0) {
                return path;
            }
        }
    }
    return {};
}

void ConnectionPanel::rememberWorkspaceRadio(const RadioInfo& info, const QString& kind)
{
    if (m_workspace.isEmpty()) { return; }
    // Saving is an explicit action on the Location being viewed.
    storeWorkspaceConnection({{"id", ConnectionWorkspace::newId()}, {"name", info.nickname.isEmpty() ? info.model : info.nickname},
        {"model", info.model}, {"serial", info.serial}, {"family", info.family}, {"kind", kind}},
        m_workspace.value("selectedStation").toString());
}

void ConnectionPanel::rememberWorkspaceWan(const WanRadioInfo& info)
{
    if (!m_smartLink) { return; }
    storeWorkspaceConnection({{"id", ConnectionWorkspace::newId()}, {"name", info.nickname.isEmpty() ? info.model : info.nickname},
        {"model", info.model}, {"serial", info.serial}, {"family", "flex"}, {"kind", "smartlink"},
        {"accountId", m_smartLink->accountId()}, {"lowBandwidth", m_lowBwCheck->isChecked()}},
        m_workspace.value("selectedStation").toString());
}

QJsonObject ConnectionPanel::manualWorkspaceConnection(const QString& host)
{
    if (m_pendingWorkspaceConnection.isEmpty()) { m_pendingWorkspaceConnection = ConnectionWorkspace::newId(); }
    return {{"id", m_pendingWorkspaceConnection},
        {"name", m_manualConnectionName->text().trimmed().isEmpty() ? host : m_manualConnectionName->text().trimmed()},
        {"model", m_manualRadioTypeCombo->currentText()},
        {"kind", "manual"}, {"family", currentManualFamily()}, {"host", host},
        {"username", m_manualIcomUserEdit->text().trimmed()}, {"civ", m_manualIcomCivCombo->currentData().toString()},
        {"credentialId", boundIcomCredentialId()},
        {"customCiv", m_manualIcomCivEdit->text()}, {"lowBandwidth", m_lowBwCheck->isChecked()}};
}

void ConnectionPanel::saveWorkspaceSelection()
{
    const QJsonObject path = m_workspacePath->currentData().toJsonObject();
    if (path.isEmpty()) { return; }
    if (path.value("nearby").toBool()) {
        for (const RadioInfo& info : m_radios) {
            if (info.serial == path.value("serial").toString() && info.family == path.value("family").toString()) {
                rememberWorkspaceRadio(info, "local"); return;
            }
        }
        return;
    }
    auto* dialog = new CanonWindow(tr("Copy connection to location"), this);
    dialog->setObjectName(QStringLiteral("connectionCopyRadio"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    auto* layout = new QVBoxLayout(dialog->bodyWidget());
    layout->addWidget(makeCanonHeader(tr("Copy connection to location")));
    auto* stations = new QComboBox(dialog);
    stations->setObjectName(QStringLiteral("connectionCopyDestination"));
    stations->setAccessibleName(tr("Destination location"));
    for (const QJsonValue& value : m_workspace.value("stations").toArray()) {
        const QJsonObject station = value.toObject();
        stations->addItem(station.value("name").toString(), station.value("id").toString());
    }
    layout->addWidget(stations);
    auto* save = new QPushButton(tr("Copy connection"), dialog);
    save->setObjectName(QStringLiteral("connectionConfirmCopy"));
    save->setDefault(true);
    layout->addWidget(save);
    connect(save, &QPushButton::clicked, dialog, [this, dialog, stations, path] {
        QJsonObject next = m_workspace;
        QJsonArray records = next.value("stations").toArray();
        for (qsizetype i = 0; i < records.size(); ++i) {
            QJsonObject record = records[i].toObject();
            if (record.value("id").toString() != stations->currentData().toString()) { continue; }
            QJsonArray connections = record.value("connections").toArray();
            QJsonObject copy = path;
            copy["id"] = ConnectionWorkspace::newId();
            connections.append(copy);
            record["connections"] = connections;
            records[i] = record;
        }
        next["stations"] = records;
        if (persistWorkspace(next)) { dialog->accept(); }
    });
    prepareProfileEntry(dialog);
    dialog->resize(420, 200);
    dialog->show();
}

void ConnectionPanel::updateOperatorWarning()
{
    const QJsonObject profile = ConnectionWorkspace::find(m_workspace.value("operators").toArray(), m_workspace.value("selectedOperator").toString());
    const QJsonObject preferences = profile.value("preferences").toObject();
    QStringList missing;
    for (const QString& key : {QStringLiteral("inputDeviceId"), QStringLiteral("outputDeviceId")}) {
        const QByteArray id = QByteArray::fromBase64(preferences.value(key).toString().toLatin1());
        const QList<QAudioDevice> devices = key == QLatin1String("inputDeviceId") ? QMediaDevices::audioInputs() : QMediaDevices::audioOutputs();
        if (!id.isEmpty() && std::none_of(devices.cbegin(), devices.cend(), [&id](const QAudioDevice& device) { return device.id() == id; })) {
            missing.append(key == QLatin1String("inputDeviceId") ? tr("microphone") : tr("audio output"));
        }
    }
    m_operatorWarning->setText(missing.isEmpty() ? QString()
        : tr("Saved %1 unavailable. Using the system default temporarily; the saved preference is kept.").arg(missing.join(tr(" and "))));
    m_operatorWarning->setVisible(!missing.isEmpty());
}

bool ConnectionPanel::applyWorkspaceOperator()
{
    if (m_workspace.isEmpty()) { return true; }
    const QJsonObject profile = ConnectionWorkspace::find(m_workspace.value("operators").toArray(), m_workspace.value("selectedOperator").toString());
    const QJsonObject preferences = profile.value("preferences").toObject();
    updateOperatorWarning();
    emit operatorPreferencesRequested(preferences);
    return true;
}

void ConnectionPanel::connectWorkspaceSelection()
{
    QJsonObject path = m_workspacePath->currentData().toJsonObject();
    QJsonObject target = connectionTarget(path.value("id").toString());
    if (target.isEmpty() && path.value("nearby").toBool() && !path.value("serial").toString().isEmpty()) {
        // An empty Location lists every discovered radio, including ones
        // saved at another Location; connect those through their saved entry.
        target = connectionTarget(path.value("serial").toString());
        path = target.value("path").toObject();
    }
    if (target.isEmpty()) {
        setStatusText(tr("This radio is not currently available. Power it on, retry discovery or add a saved IP path."));
        return;
    }
    beginExplicitConnection();
    target["path"] = path;
    target["operator"] = m_attemptOperator;
    emit connectionTargetRequested(target);
}

void ConnectionPanel::restoreWorkspaceManual(const QJsonObject& path)
{
    m_manualConnectionName->setText(path.value("name").toString());
    m_pendingWorkspaceConnection = path.value("id").toString();
    m_pendingWorkspaceStation = m_attemptTarget.isEmpty() ? m_workspace.value("selectedStation").toString()
        : m_attemptTarget.value("stationId").toString();
    latchIcomCredential(path.value("credentialId").toString(), path.value("legacyCredentials").toBool(),
        path.value("host").toString(), path.value("username").toString());
    m_manualIcomPassEdit->clear();
    m_icomPasswordPrefilled = false;
    IcomCredentials::clearSession();
    m_manualIcomUserEdit->setText(path.value("username").toString());
    setManualFamily(path.value("family").toString());
    m_manualIpEdit->setText(path.value("host").toString());
    applySavedSourceSelection(path.value("host").toString(), true);
    setManualFamily(path.value("family").toString());
    // One computer can serve several dongles, so these come from this
    // connection rather than from whichever saved one shares its host.
    const QJsonObject rtl = path.value("route").toObject().value("rtl").toObject();
    if (!rtl.isEmpty()) { selectRtlServerSettings(withLastRtlRate(path.value("host").toString(), rtl)); }
    // Likewise one host can relay several HL2s, each on its own port.
    if (path.value("family").toString() == QLatin1String(kFamilyHl2)) {
        m_manualHl2PortSpin->setValue(hl2PortFromProfile(path.value("route").toObject()));
    }
    updateManualFamilyHints();
    const int civIndex = m_manualIcomCivCombo->findData(path.value("civ").toString());
    if (civIndex >= 0) { m_manualIcomCivCombo->setCurrentIndex(civIndex); }
    m_manualIcomCivEdit->setText(path.value("customCiv").toString());
    m_lowBwCheck->setChecked(path.value("lowBandwidth").toBool());
}

void ConnectionPanel::resumeWorkspaceSmartLink()
{
    if (m_pendingSmartLinkConnection.isEmpty() || m_connected || !m_smartLink
        || !m_smartLink->isAuthenticated()
        || m_smartLink->accountId() != m_pendingSmartLinkConnection.value("accountId").toString()) { return; }
    for (int i = 0; i < m_wanRadios.size(); ++i) {
        if (m_wanRadios[i].serial == m_pendingSmartLinkConnection.value("serial").toString()) {
            m_lowBwCheck->setChecked(m_pendingSmartLinkConnection.value("lowBandwidth").toBool());
            m_pendingSmartLinkConnection = {};
            m_wanList->setCurrentRow(i);
            const QScopedValueRollback<bool> dispatch(m_dispatchingTarget, true);
            onWanConnectClicked();
            return;
        }
    }
    setStatusText(tr("This radio is offline or unavailable to the selected SmartLink account. Waiting for an updated list."));
}

void ConnectionPanel::armStartupSmartLink()
{
    const auto& settings = AppSettings::instance();
    const QString serial = settings.value("LastConnectedRadioSerial").toString();
    const QJsonObject switcher = QJsonDocument::fromJson(settings.value("RadioSwitcher", "{}").toString().toUtf8()).object();
    if (serial.isEmpty() || switcher.value("lastSmartLinkSerial").toString() != serial
        || settings.value("AutoConnectToLastRadio", "True").toString() != QLatin1String("True")) { return; }
    constexpr int kLanDiscoveryWindowMs = 3000;
    constexpr int kSmartLinkDeadlineMs = 20000;
    m_startupSmartLinkSerial = serial;
    m_startupLanWindow = new QTimer(this);
    m_startupLanWindow->setObjectName(QStringLiteral("startupLanWindow"));
    m_startupLanWindow->setSingleShot(true);
    connect(m_startupLanWindow, &QTimer::timeout, this, &ConnectionPanel::resolveStartupSmartLink);
    m_startupLanWindow->start(kLanDiscoveryWindowMs);
    auto* deadline = new QTimer(this);
    deadline->setObjectName(QStringLiteral("startupSmartLinkDeadline"));
    deadline->setSingleShot(true);
    connect(deadline, &QTimer::timeout, this, [this] {
        failStartupSmartLink(tr("SmartLink did not return your radio list in time."));
    });
    deadline->start(kSmartLinkDeadlineMs);
}

void ConnectionPanel::failStartupSmartLink(const QString& reason)
{
    m_startupSmartLinkFailure = reason;
    resolveStartupSmartLink();
}

void ConnectionPanel::resolveStartupSmartLink()
{
    if (!m_smartLink || m_startupSmartLinkSerial.isEmpty() || m_startupLanWindow->isActive()) { return; }
    const auto matches = [serial = m_startupSmartLinkSerial](const auto& radio) { return radio.serial == serial; };
    if (std::any_of(m_radios.cbegin(), m_radios.cend(), matches)) {
        m_startupSmartLinkSerial.clear();
        return;
    }
    const auto found = std::find_if(m_wanRadios.cbegin(), m_wanRadios.cend(), matches);
    if (m_smartLink->isAuthenticated() && found != m_wanRadios.cend()) {
        const WanRadioInfo radio = *found;
        m_startupSmartLinkSerial.clear();
        emit startupSmartLinkRadioFound(radio);
        return;
    }
    if (m_startupSmartLinkFailure.isEmpty()) { return; }
    m_startupSmartLinkSerial.clear();
    setCurrentMode(SmartLinkMode);
    emit startupConnectUnavailable(m_startupSmartLinkFailure);
}

void ConnectionPanel::refreshWorkspaceAccounts()
{
    if (!m_accountCombo) { return; }
    const QSignalBlocker blocker(m_accountCombo);
    m_accountCombo->clear();
    for (const QJsonValue& value : m_workspace.value("accounts").toArray()) {
        const QJsonObject account = value.toObject();
        m_accountCombo->addItem(account.value("name").toString(), account.value("id").toString());
    }
    m_accountCombo->setCurrentIndex(m_accountCombo->findData(m_workspace.value("selectedAccount").toString()));
}

bool ConnectionPanel::activateWorkspaceAccount(const QString& id)
{
    const QJsonObject account = ConnectionWorkspace::find(m_workspace.value("accounts").toArray(), id);
    if (!m_smartLink || account.isEmpty()) { return false; }
    if (m_smartLink->accountLocked()) {
        setStatusText(tr("Disconnect the current SmartLink radio before changing accounts."));
        refreshWorkspaceAccounts();
        return false;
    }
    QJsonObject next = m_workspace;
    next["selectedAccount"] = id;
    if (!persistWorkspace(next)) { return false; }
    if (m_smartLink->accountId() == id && m_smartLink->isAuthenticated()) {
        m_smartLink->reconnect();
        return true;
    }
    m_smartLink->setAccountId(id);
    m_wanRadios.clear();
    m_wanList->clear();
    m_emailEdit->setText(account.value("email").toString());
    m_passwordEdit->clear();
    setAccountLine(tr("Loading the selected account. Sign in if its saved credential is unavailable."), AccountTone::Hint);
    emit smartLinkSignedOut();
    m_smartLink->tryAutoLogin();
    updateSmartLinkUi();
    return true;
}

bool ConnectionPanel::prepareWorkspaceLogin(const QString& email)
{
    if (!m_smartLink || m_smartLink->accountLocked()) {
        setStatusText(tr("Disconnect the current SmartLink radio before signing in.")); return false;
    }
    QJsonObject next = m_workspace;
    QJsonArray accounts = next.value("accounts").toArray();
    QString id;
    for (const QJsonValue& value : accounts) {
        const QJsonObject account = value.toObject();
        if (account.value("email").toString().compare(email, Qt::CaseInsensitive) == 0) { id = account.value("id").toString(); break; }
    }
    if (id.isEmpty()) {
        id = ConnectionWorkspace::accountId(email);
        accounts.append(QJsonObject{{"id", id}, {"name", email.left(128)}, {"email", email}});
    }
    next["accounts"] = accounts;
    next["selectedAccount"] = id;
    // Signing in does not depend on profiles: an unavailable or unsaved
    // workspace (reported by persistWorkspace) still lets the account sign in.
    if (!m_workspace.isEmpty()) { persistWorkspace(next); }
    m_smartLink->setAccountId(id);
    return true;
}

void ConnectionPanel::editWorkspaceProfile(const QString& collection, const QString& id, bool duplicate, bool renameOnly)
{
    if (collection == QLatin1String("accounts") && id.isEmpty() && m_smartLink && m_smartLink->accountLocked()) {
        setStatusText(tr("Disconnect the SmartLink radio before adding another account."));
        return;
    }
    QJsonArray records = m_workspace.value(collection).toArray();
    if (collection == QLatin1String("connections")) {
        records = ConnectionWorkspace::find(m_workspace.value("stations").toArray(),
            m_workspace.value("selectedStation").toString()).value("connections").toArray();
    }
    const QJsonObject original = ConnectionWorkspace::find(records, id);
    if (!id.isEmpty() && original.isEmpty()) { setStatusText(tr("Save this connection to the location first.")); return; }
    const bool newRecord = id.isEmpty() || duplicate;
    const QString title = collection == QLatin1String("stations") ? tr("Location profile")
        : collection == QLatin1String("operators") ? tr("Operator profile")
        : collection == QLatin1String("accounts") ? tr("SmartLink account") : tr("Saved connection");
    auto* dialog = new CanonWindow((renameOnly ? tr("Rename %1") : newRecord ? tr("Create %1") : tr("Edit %1")).arg(title), this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName(QStringLiteral("connectionProfileEditor"));
    dialog->setAccessibleName(dialog->windowTitle());
    dialog->setReturnClicksDefault(true);
    theme::setContainer(dialog, QStringLiteral("canon/connectionProfile"));
    applyCanonSheet(dialog->bodyWidget(), [] { return QString::fromLatin1(kConnectionStyle) + canonIndicatorRules(); });
    auto* layout = new QVBoxLayout(dialog->bodyWidget());
    layout->addWidget(makeCanonHeader(dialog->windowTitle()));
    auto* form = new QFormLayout;
    auto* name = new QLineEdit(dialog);
    name->setObjectName(QStringLiteral("connectionProfileName"));
    name->setAccessibleName(tr("Profile name"));
    name->setMaxLength(128);
    name->setText(original.value("name").toString() + (duplicate ? tr(" copy") : QString()));
    if (collection == QLatin1String("connections") && original.value("serial").toString() == SimBackend::demoSerial()) {
        name->setReadOnly(true);
        name->setAccessibleDescription(tr("The simulator keeps its safety label."));
    }
    form->addRow(tr("Name:"), name);
    if (collection == QLatin1String("stations") && newRecord && !duplicate) {
        auto* suggestions = new QHBoxLayout;
        for (const QString& suggestion : {tr("POTA"), tr("Club"), tr("Cabin"), tr("RV")}) {
            auto* choice = new QPushButton(suggestion, dialog);
            choice->setAutoDefault(false);
            suggestions->addWidget(choice);
            connect(choice, &QPushButton::clicked, name, [name, suggestion] { name->setText(suggestion); name->setFocus(); });
        }
        form->addRow(tr("Suggestions:"), suggestions);
    }
    auto* email = new QLineEdit(dialog);
    email->setObjectName(QStringLiteral("connectionAccountEmail"));
    email->setAccessibleName(tr("SmartLink account email"));
    email->setText(original.value("email").toString());
    email->setReadOnly(!newRecord);
    if (collection == QLatin1String("accounts")) { form->addRow(tr("Email:"), email); }
    else { email->hide(); }

    auto* copyFrom = new QComboBox(dialog);
    copyFrom->setAccessibleName(tr("Start from operator profile"));
    auto* input = new QComboBox(dialog);
    auto* output = new QComboBox(dialog);
    input->setObjectName(QStringLiteral("connectionProfileInput"));
    output->setObjectName(QStringLiteral("connectionProfileOutput"));
    input->setAccessibleName(tr("Operator microphone"));
    output->setAccessibleName(tr("Operator audio output"));
    auto* panLayout = new QComboBox(dialog);
    panLayout->setObjectName(QStringLiteral("connectionProfileLayout"));
    panLayout->setAccessibleName(tr("Operator panadapter arrangement"));
    auto* lowBandwidth = new QCheckBox(tr("Use low bandwidth mode for this connection"), dialog);
    lowBandwidth->setChecked(original.value("lowBandwidth").toBool());
    if (collection == QLatin1String("connections") && !renameOnly) { form->addRow(lowBandwidth); }
    else { lowBandwidth->hide(); }
    if (collection == QLatin1String("operators")) {
        copyFrom->addItem(tr("App defaults"), ConnectionWorkspace::defaultOperatorPreferences());
        copyFrom->addItem(tr("Current audio and layout preferences"), ConnectionWorkspace::captureOperatorPreferences());
        for (const QJsonValue& value : m_workspace.value("operators").toArray()) {
            const QJsonObject profile = value.toObject();
            copyFrom->addItem(profile.value("name").toString(), profile.value("preferences").toObject());
        }
        auto populateDevices = [](QComboBox* combo, const QList<QAudioDevice>& devices) {
            combo->addItem(QObject::tr("System default"), QString());
            for (const QAudioDevice& device : devices) {
                combo->addItem(device.description(), QString::fromLatin1(device.id().toBase64()));
            }
        };
        populateDevices(input, QMediaDevices::audioInputs());
        populateDevices(output, QMediaDevices::audioOutputs());
        for (const QString& arrangement : ConnectionWorkspace::operatorLayouts()) {
            panLayout->addItem(arrangement, arrangement);
        }
        const auto setPreferences = [input, output, panLayout](const QJsonObject& preferences) {
            for (const auto& pair : {qMakePair(input, QStringLiteral("inputDeviceId")), qMakePair(output, QStringLiteral("outputDeviceId"))}) {
                const QString deviceId = preferences.value(pair.second).toString();
                int index = pair.first->findData(deviceId);
                if (index < 0) {
                    pair.first->addItem(QObject::tr("Unavailable saved device — choose a replacement"), deviceId);
                    index = pair.first->count() - 1;
                }
                pair.first->setCurrentIndex(index);
            }
            panLayout->setCurrentIndex(qMax(0, panLayout->findData(preferences.value("layout").toString("1"))));
        };
        setPreferences(original.value("preferences").toObject().isEmpty()
            ? ConnectionWorkspace::captureOperatorPreferences() : original.value("preferences").toObject());
        copyFrom->setCurrentIndex(1);
        connect(copyFrom, &QComboBox::currentIndexChanged, dialog, [copyFrom, setPreferences](int) {
            setPreferences(copyFrom->currentData().toJsonObject());
        });
        if (newRecord) { form->addRow(tr("Start from:"), copyFrom); }
        else { copyFrom->hide(); }
        form->addRow(tr("Microphone:"), input);
        form->addRow(tr("Audio output:"), output);
        form->addRow(tr("Pan arrangement:"), panLayout);
    } else {
        for (QComboBox* widget : {copyFrom, input, output, panLayout}) { widget->hide(); }
    }
    for (QComboBox* combo : {copyFrom, input, output, panLayout}) { applyComboStyle(combo); }
    applyStyle(name, "QLineEdit { color: {{color.canon.ink}}; background: {{color.canon.control}};"
        " border: 1px solid {{color.canon.lineHi}}; border-radius: 4px; padding: 6px; }");
    applyStyle(email, "QLineEdit { color: {{color.canon.ink}}; background: {{color.canon.control}};"
        " border: 1px solid {{color.canon.lineHi}}; border-radius: 4px; padding: 6px; }");
    layout->addLayout(form);
    layout->addWidget(makeWrappedLabel(tr("Profiles save connection details and client preferences. Radio-owned operating state and account credentials are not copied."), kHintLabelStyle));
    auto* error = makeWrappedLabel(QString(), kErrorLabelStyle);
    error->setAccessibleName(tr("Profile validation error"));
    layout->addWidget(error);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, dialog);
    buttons->button(QDialogButtonBox::Save)->setObjectName(QStringLiteral("connectionProfileSave"));
    buttons->button(QDialogButtonBox::Save)->setAccessibleName(tr("Save connection profile"));
    buttons->button(QDialogButtonBox::Save)->setDefault(true);
    if (newRecord && collection == QLatin1String("operators")) {
        buttons->button(QDialogButtonBox::Save)->setText(tr("Create and use profile"));
    }
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    const QString stationId = m_workspace.value("selectedStation").toString();
    connect(buttons, &QDialogButtonBox::accepted, dialog,
        [this, dialog, collection, original, newRecord, duplicate, stationId, name, email, input, output, panLayout, lowBandwidth, error, renameOnly] {
        if (collection == QLatin1String("accounts") && newRecord && m_smartLink && m_smartLink->accountLocked()) {
            error->setText(tr("Disconnect the SmartLink radio before adding another account."));
            return;
        }
        QJsonObject next = m_workspace;
        QJsonArray current = next.value(collection).toArray();
        if (collection == QLatin1String("connections")) {
            current = ConnectionWorkspace::find(next.value("stations").toArray(), stationId).value("connections").toArray();
        }
        const QString existingId = newRecord ? QString() : original.value("id").toString();
        QJsonArray namePeers;
        for (const QJsonValue& value : current) {
            const QJsonObject peer = value.toObject();
            if (collection == QLatin1String("connections") && !original.value("serial").toString().isEmpty()
                && peer.value("serial") == original.value("serial") && peer.value("family") == original.value("family")) { continue; }
            namePeers.append(peer);
        }
        if (collection == QLatin1String("operators") && newRecord) {
            if (const QString blocked = operatorSwitchBlocked(); !blocked.isEmpty()) { error->setText(blocked); return; }
        }
        if (!ConnectionWorkspace::uniqueName(namePeers, name->text(), existingId)) {
            error->setText(tr("Choose a unique, nonempty name (up to 128 characters).")); return;
        }
        QJsonObject record = original;
        record["id"] = newRecord ? ConnectionWorkspace::newId() : existingId;
        record["name"] = name->text().trimmed();
        if (collection == QLatin1String("connections") && original.value("serial").toString() == SimBackend::demoSerial()) {
            record["name"] = original.value("name");
        }
        if (collection == QLatin1String("stations") && newRecord && !duplicate) { record["connections"] = QJsonArray(); }
        if (collection == QLatin1String("accounts")) {
            const QString address = email->text().trimmed();
            if ((newRecord || !address.isEmpty()) && (!address.contains('@') || address.size() > 254)) {
                error->setText(tr("Enter the account's email address.")); return;
            }
            record["email"] = address;
            if (newRecord) { record["id"] = ConnectionWorkspace::accountId(address); }
        }
        if (collection == QLatin1String("operators")) {
            record["preferences"] = QJsonObject{{"inputDeviceId", input->currentData().toString()},
                {"outputDeviceId", output->currentData().toString()}, {"layout", panLayout->currentData().toString()}};
        }
        if (collection == QLatin1String("connections")) { record["lowBandwidth"] = lowBandwidth->isChecked(); }
        bool replaced = false;
        for (qsizetype i = 0; i < current.size(); ++i) {
            if (!newRecord && current[i].toObject().value("id").toString() == existingId) { current[i] = record; replaced = true; }
            else if (renameOnly && collection == QLatin1String("connections") && !original.value("serial").toString().isEmpty()
                && current[i].toObject().value("serial") == original.value("serial")
                && current[i].toObject().value("family") == original.value("family")) {
                QJsonObject path = current[i].toObject(); path["name"] = record.value("name"); current[i] = path;
            }
        }
        if (!replaced) { current.append(record); }
        if (collection == QLatin1String("connections")) {
            QJsonArray stations = next.value("stations").toArray();
            for (qsizetype i = 0; i < stations.size(); ++i) {
                QJsonObject station = stations[i].toObject();
                if (station.value("id").toString() == stationId) { station["connections"] = current; stations[i] = station; }
            }
            next["stations"] = stations;
        } else {
            next[collection] = current;
            // Editing an operator never switches to it; only Use profile or
            // Create and use recalls operator preferences.
            if (collection == QLatin1String("stations") || newRecord) {
                next[collection == QLatin1String("stations") ? "selectedStation" : collection == QLatin1String("operators") ? "selectedOperator" : "selectedAccount"] = record.value("id");
            }
        }
        if (persistWorkspace(next)) {
            if (collection == QLatin1String("accounts") && newRecord) { activateWorkspaceAccount(record.value("id").toString()); }
            if (collection == QLatin1String("operators") && newRecord) { applyWorkspaceOperator(); }
            dialog->accept();
        } else { error->setText(tr("The profile could not be saved. See the connection status.")); }
    });
    dialog->resize(530, collection == QLatin1String("operators") ? 410 : 250);
    prepareProfileEntry(dialog);
    dialog->show();
    name->setFocus();
}

void ConnectionPanel::showWorkspaceMenu(bool location, const QPoint& position)
{
    const QString id = location ? m_workspace.value("selectedStation").toString()
        : m_workspacePath->currentData().toJsonObject().value("id").toString();
    if (id.isEmpty()) { return; }
    auto* menu = new QMenu(this);
    menu->setObjectName(location ? QStringLiteral("connectionLocationMenu") : QStringLiteral("connectionRadioMenu"));
    applyCanonSheet(menu, [] { return QString::fromLatin1(kConnectionStyle); });
    connect(menu, &QMenu::aboutToHide, menu, &QObject::deleteLater);
    const QString collection = location ? QStringLiteral("stations") : QStringLiteral("connections");
    const bool saved = location || !m_workspacePath->currentData().toJsonObject().value("nearby").toBool();
    if (!location) {
        auto* connectAction = menu->addAction(m_connected ? tr("Switch to this radio…") : tr("Connect"));
        connectAction->setObjectName(QStringLiteral("connectionRadioConnect"));
        connectAction->setEnabled(m_workspaceConnect->isEnabled());
        connectAction->setStatusTip(m_workspaceConnect->accessibleDescription());
        connect(connectAction, &QAction::triggered, this, &ConnectionPanel::connectWorkspaceSelection);
        auto* disconnectAction = menu->addAction(tr("Disconnect"));
        disconnectAction->setObjectName(QStringLiteral("connectionRadioDisconnect"));
        const bool selectedIsActive = m_connected && id == m_connectedTarget.value("path").toObject().value("id").toString();
        disconnectAction->setEnabled(selectedIsActive);
        disconnectAction->setStatusTip(selectedIsActive ? tr("Disconnect this radio and retain its workspace tab.") : tr("This saved connection is not active."));
        connect(disconnectAction, &QAction::triggered, this, &ConnectionPanel::disconnectRequested);
        menu->addSeparator();
        const QJsonObject target = connectionTarget(id);
        const QJsonObject switcher = QJsonDocument::fromJson(AppSettings::instance().value("RadioSwitcher", "{}").toString().toUtf8()).object();
        const bool hidden = switcher.value("hiddenRadios").toArray().contains(target.value("id"));
        auto* restore = menu->addAction(hidden ? tr("Add to tabs") : tr("Show in tabs"));
        restore->setObjectName(QStringLiteral("connectionRadioRestoreTab"));
        restore->setEnabled(saved);
        restore->setStatusTip(saved ? tr("Restore this saved radio's workspace tab.") : tr("Save this radio to a Location first."));
        connect(restore, &QAction::triggered, this, [this, target] {
            emit tabVisibilityRequested(target.value("id").toString(), true);
        });
    }
    auto* edit = menu->addAction(tr("Edit"));
    edit->setObjectName(location ? QStringLiteral("connectionLocationEdit") : QStringLiteral("connectionRadioEdit"));
    edit->setEnabled(saved);
    edit->setStatusTip(saved ? tr("Edit saved settings.") : tr("Save this radio to a location first."));
    connect(edit, &QAction::triggered, this, [this, location, id] {
        if (location) { editWorkspaceProfile("stations", id); }
        else { findChild<QPushButton*>("connectionEditSaved")->click(); }
    });
    if (location) {
        auto* move = menu->addMenu(tr("Move"));
        const QJsonArray locations = m_workspace.value("stations").toArray();
        int current = -1;
        for (qsizetype i = 0; i < locations.size(); ++i) {
            if (locations[i].toObject().value("id").toString() == id) { current = static_cast<int>(i); }
        }
        for (int offset : {-1, 1}) {
            auto* action = move->addAction(offset < 0 ? tr("Move up") : tr("Move down"));
            action->setEnabled(current + offset >= 0 && current + offset < locations.size());
            action->setStatusTip(tr("Reorder locations in the list."));
            connect(action, &QAction::triggered, this, [this, id, offset] {
                QJsonObject next = m_workspace;
                QJsonArray records = next.value("stations").toArray();
                for (qsizetype i = 0; i < records.size(); ++i) {
                    if (records[i].toObject().value("id").toString() == id && i + offset >= 0 && i + offset < records.size()) {
                        const QJsonValue record = records[i];
                        records.removeAt(i);
                        records.insert(i + offset, record);
                        next["stations"] = records;
                        persistWorkspace(next);
                        break;
                    }
                }
            });
        }
    } else {
        auto* move = menu->addAction(tr("Move"));
        move->setObjectName(QStringLiteral("connectionRadioMove"));
        move->setEnabled(saved && m_workspace.value("stations").toArray().size() > 1);
        move->setStatusTip(tr("Move this radio and its saved paths to another location."));
        connect(move, &QAction::triggered, this, &ConnectionPanel::moveWorkspaceRadio);
    }
    auto* rename = menu->addAction(tr("Rename"));
    rename->setObjectName(location ? QStringLiteral("connectionLocationRename") : QStringLiteral("connectionRadioRename"));
    const bool fixedDemoName = !location && m_workspacePath->currentData().toJsonObject().value("serial").toString() == SimBackend::demoSerial();
    rename->setEnabled(saved && !fixedDemoName);
    rename->setStatusTip(fixedDemoName ? tr("The simulator keeps its safety label.") : saved ? tr("Change the saved display name.") : tr("Save this radio to a location first."));
    connect(rename, &QAction::triggered, this, [this, collection, id] { editWorkspaceProfile(collection, id, false, true); });
    menu->addSeparator();
    auto* remove = menu->addAction(tr("Remove"));
    remove->setObjectName(location ? QStringLiteral("connectionLocationRemove") : QStringLiteral("connectionRadioRemove"));
    remove->setEnabled(saved);
    remove->setStatusTip(tr("Ask for confirmation before removing saved entries."));
    connect(remove, &QAction::triggered, this, [this, collection, id] { removeWorkspaceProfile(collection, id); });
    menu->popup(position);
}

void ConnectionPanel::moveWorkspaceRadio()
{
    const QString sourceId = m_workspace.value("selectedStation").toString();
    const QJsonArray paths = m_workspaceRadioList->currentItem()
        ? m_workspaceRadioList->currentItem()->data(Qt::UserRole + 1).toJsonArray() : QJsonArray();
    if (paths.isEmpty()) { return; }
    auto* dialog = new CanonWindow(tr("Move radio"), this);
    dialog->setObjectName(QStringLiteral("connectionMoveRadio"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    applyCanonSheet(dialog->bodyWidget(), [] { return QString::fromLatin1(kConnectionStyle); });
    auto* layout = new QVBoxLayout(dialog->bodyWidget());
    layout->addWidget(makeCanonHeader(tr("Move radio")));
    layout->addWidget(makeWrappedLabel(tr("Move this radio and its saved connection paths to another location.")));
    auto* destination = new QComboBox(dialog);
    destination->setObjectName(QStringLiteral("connectionMoveDestination"));
    destination->setAccessibleName(tr("Destination location"));
    applyComboStyle(destination);
    for (const QJsonValue& value : m_workspace.value("stations").toArray()) {
        const QJsonObject record = value.toObject();
        if (record.value("id").toString() != sourceId) { destination->addItem(record.value("name").toString(), record.value("id")); }
    }
    layout->addWidget(destination);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("Move"));
    buttons->button(QDialogButtonBox::Ok)->setObjectName(QStringLiteral("connectionConfirmMove"));
    buttons->button(QDialogButtonBox::Ok)->setDefault(true);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, dialog, [this, dialog, sourceId, paths, destination] {
        const QString targetId = destination->currentData().toString();
        if (targetId.isEmpty() || ConnectionWorkspace::find(m_workspace.value("stations").toArray(), targetId).isEmpty()) { return; }
        QSet<QString> ids;
        for (const QJsonValue& value : paths) { ids.insert(value.toObject().value("id").toString()); }
        QJsonObject next = m_workspace;
        QJsonArray records = next.value("stations").toArray();
        QJsonArray moved;
        for (qsizetype i = 0; i < records.size(); ++i) {
            QJsonObject record = records[i].toObject();
            if (record.value("id").toString() != sourceId) { continue; }
            QJsonArray remaining;
            for (const QJsonValue& value : record.value("connections").toArray()) {
                if (ids.contains(value.toObject().value("id").toString())) { moved.append(value); }
                else { remaining.append(value); }
            }
            record["connections"] = remaining;
            records[i] = record;
        }
        if (moved.isEmpty()) { dialog->reject(); return; }
        for (qsizetype i = 0; i < records.size(); ++i) {
            QJsonObject record = records[i].toObject();
            if (record.value("id").toString() != targetId) { continue; }
            QJsonArray connections = record.value("connections").toArray();
            for (const QJsonValue& value : moved) { connections.append(value); }
            record["connections"] = connections;
            records[i] = record;
        }
        next["stations"] = records;
        next["selectedStation"] = targetId;
        if (persistWorkspace(next)) { dialog->accept(); }
    });
    prepareProfileEntry(dialog);
    dialog->resize(440, 230);
    dialog->show();
}

void ConnectionPanel::importAddressHistory()
{
    auto* dialog = new CanonWindow(tr("Import address history"), this);
    dialog->setObjectName(QStringLiteral("connectionHistoryImport"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    applyCanonSheet(dialog->bodyWidget(), [] { return QString::fromLatin1(kConnectionStyle); });
    auto* layout = new QVBoxLayout(dialog->bodyWidget());
    layout->addWidget(makeCanonHeader(tr("Import address history")));
    auto* addresses = new QListWidget(dialog);
    addresses->setObjectName(QStringLiteral("connectionHistoryAddresses"));
    addresses->setAccessibleName(tr("Previous radio addresses"));
    for (const QJsonValue& value : m_workspace.value("addressHistory").toArray()) { addresses->addItem(value.toString()); }
    layout->addWidget(addresses);
    auto* family = new QComboBox(dialog);
    family->setObjectName(QStringLiteral("connectionHistoryFamily"));
    family->setAccessibleName(tr("Radio type for imported address"));
    family->setPlaceholderText(tr("Choose radio type"));
    for (int i = 0; i < m_manualRadioTypeCombo->count(); ++i) {
        family->addItem(m_manualRadioTypeCombo->itemText(i), m_manualRadioTypeCombo->itemData(i));
    }
    family->setCurrentIndex(-1);
    applyComboStyle(family);
    layout->addWidget(family);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dialog);
    auto* review = buttons->button(QDialogButtonBox::Ok);
    review->setObjectName(QStringLiteral("connectionHistoryReview"));
    review->setText(tr("Review connection…"));
    review->setDefault(true);
    review->setEnabled(false);
    review->setAccessibleDescription(tr("Choose an address and its radio type before reviewing the connection."));
    layout->addWidget(buttons);
    const auto update = [addresses, family, review] { review->setEnabled(addresses->currentItem() && family->currentIndex() >= 0); };
    connect(addresses, &QListWidget::currentRowChanged, dialog, update);
    connect(family, &QComboBox::currentIndexChanged, dialog, update);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, dialog, [this, dialog, addresses, family] {
        if (!addresses->currentItem() || family->currentIndex() < 0) { return; }
        const QString address = addresses->currentItem()->text();
        m_pendingWorkspaceConnection.clear();
        m_pendingWorkspaceStation.clear();
        m_activeIcomCredentialId.clear();
        m_activeIcomCredentialBinding.clear();
        m_allowLegacyIcomCredential = false;
        m_manualIcomPassEdit->clear();
        m_icomPasswordPrefilled = false;
        m_manualConnectionName->clear();
        setCurrentMode(ManualMode);
        m_manualIpEdit->setText(address);
        applySavedSourceSelection(address, false);
        setManualFamily(family->currentData().toString());
        dialog->accept();
    });
    addresses->setCurrentRow(addresses->count() ? 0 : -1);
    prepareProfileEntry(dialog);
    dialog->resize(440, 300);
    dialog->show();
}

void ConnectionPanel::manageOperatorProfiles()
{
    auto* dialog = new CanonWindow(tr("Operators"), this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName(QStringLiteral("connectionOperatorProfiles"));
    theme::setContainer(dialog, QStringLiteral("canon/connectionProfiles"));
    applyCanonSheet(dialog->bodyWidget(), [] { return QString::fromLatin1(kConnectionStyle) + canonIndicatorRules(); });
    auto* layout = new QVBoxLayout(dialog->bodyWidget());
    layout->addWidget(makeCanonHeader(tr("Operators")));
    layout->addWidget(makeWrappedLabel(tr("Switching operators recalls saved computer audio and layout preferences."), kHintLabelStyle));
    auto* list = new QListWidget(dialog);
    list->setObjectName(QStringLiteral("connectionOperatorProfileList"));
    list->setAccessibleName(tr("Saved operator profiles"));
    layout->addWidget(list);
    const auto refill = [this, list] {
        list->clear();
        for (const QJsonValue& value : m_workspace.value("operators").toArray()) {
            const QJsonObject profile = value.toObject();
            const QJsonObject preferences = profile.value("preferences").toObject();
            const QString current = profile.value("id") == m_workspace.value("selectedOperator") ? tr(" · Selected") : QString();
            const QString audio = preferences.value("inputDeviceId").toString().isEmpty()
                && preferences.value("outputDeviceId").toString().isEmpty() ? tr("System audio") : tr("Saved audio devices");
            auto* item = new QListWidgetItem(tr("%1%2\n%3 · Pan arrangement %4").arg(profile.value("name").toString(), current, audio,
                preferences.value("layout").toString()), list);
            item->setData(Qt::UserRole, profile.value("id").toString());
            if (profile.value("id") == m_workspace.value("selectedOperator")) { list->setCurrentItem(item); }
        }
    };
    connect(this, &ConnectionPanel::workspaceChanged, dialog, refill);
    refill();
    auto* actions = new QHBoxLayout;
    static const char* const kOperatorActions[] = {
        QT_TRANSLATE_NOOP("ConnectionPanel", "Create"), QT_TRANSLATE_NOOP("ConnectionPanel", "Edit"),
        QT_TRANSLATE_NOOP("ConnectionPanel", "Duplicate"), QT_TRANSLATE_NOOP("ConnectionPanel", "Remove"),
        QT_TRANSLATE_NOOP("ConnectionPanel", "Use profile")};
    for (const char* source : kOperatorActions) {
        const QString action = QString::fromLatin1(source);
        auto* button = new QPushButton(tr(source), dialog);
        button->setObjectName(QStringLiteral("connectionOperator") + QString(action).remove(' '));
        actions->addWidget(button);
        connect(button, &QPushButton::clicked, dialog, [this, dialog, list, action] {
            const QString id = list->currentItem() ? list->currentItem()->data(Qt::UserRole).toString() : QString();
            if (action == QLatin1String("Create")) { editWorkspaceProfile("operators"); }
            else if (id.isEmpty()) { return; }
            else if (action == QLatin1String("Remove")) { removeWorkspaceProfile("operators", id); }
            else if (action == QLatin1String("Use profile")) { if (selectWorkspaceProfile("operators", id)) { dialog->accept(); } }
            else { editWorkspaceProfile("operators", id, action == QLatin1String("Duplicate")); }
        });
    }
    layout->addLayout(actions);
    dialog->resize(610, 360);
    dialog->show();
}

void ConnectionPanel::removeWorkspaceProfile(const QString& collection, const QString& id, bool confirmed)
{
    if (id.isEmpty()) { return; }
    if (collection == QLatin1String("accounts") && m_smartLink && m_smartLink->accountLocked()) {
        setStatusText(tr("Disconnect the SmartLink radio before removing an account.")); return;
    }
    QJsonObject next = m_workspace;
    QJsonArray records = next.value(collection).toArray();
    const QString stationId = next.value("selectedStation").toString();
    if (collection == QLatin1String("connections")) {
        records = ConnectionWorkspace::find(next.value("stations").toArray(), stationId).value("connections").toArray();
    }
    if (collection != QLatin1String("connections") && collection != QLatin1String("accounts") && records.size() <= 1) {
        setStatusText(tr("Keep at least one location and one operator profile.")); return;
    }
    const QJsonObject original = ConnectionWorkspace::find(records, id);
    if (original.isEmpty()) { return; }
    if (!confirmed) {
        auto* dialog = new CanonWindow(tr("Confirm removal"), this);
        dialog->setObjectName(QStringLiteral("connectionRemoveConfirmation"));
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        applyCanonSheet(dialog->bodyWidget(), [] {
            return QString::fromLatin1(kConnectionStyle) + canonDestructiveButtonRules(QStringLiteral("color.canon.lineHi"));
        });
        auto* layout = new QVBoxLayout(dialog->bodyWidget());
        layout->setContentsMargins(18, 14, 18, 14);
        layout->setSpacing(12);
        layout->addWidget(makeWrappedLabel(tr("Confirm removal"),
            "QLabel { color: {{color.canon.ink}}; font-size: 14px; font-weight: bold; }"));
        const QString explanation = collection == QLatin1String("stations")
            ? tr("Remove “%1” and its saved connections? Radios and saved credentials are kept.")
            : collection == QLatin1String("connections")
                ? tr("Remove “%1” and its saved paths from this location? The radio and saved credentials are kept.")
                : tr("Remove “%1”? This cannot be undone.");
        layout->addWidget(makeWrappedLabel(explanation.arg(original.value("name").toString())));
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, dialog);
        auto* remove = buttons->addButton(tr("Remove"), QDialogButtonBox::DestructiveRole);
        remove->setObjectName(QStringLiteral("connectionConfirmRemove"));
        markCanonDestructive(remove);
        remove->setAutoDefault(false);
        buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
        layout->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
        connect(remove, &QPushButton::clicked, dialog, [this, dialog, collection, id, stationId] {
            if (collection == QLatin1String("connections") && m_workspace.value("selectedStation").toString() != stationId) {
                setStatusText(tr("The selected location changed. Choose the radio again before removing it."));
            } else { removeWorkspaceProfile(collection, id, true); }
            dialog->accept();
        });
        prepareProfileEntry(dialog);
        dialog->setMinimumWidth(420);
        dialog->adjustSize();
        dialog->show();
        return;
    }
    QJsonArray updated;
    const QString serial = original.value("serial").toString();
    for (const QJsonValue& value : records) {
        const QJsonObject record = value.toObject();
        const bool sameRadio = collection == QLatin1String("connections") && !serial.isEmpty()
            && record.value("serial").toString() == serial && record.value("family") == original.value("family");
        if (record.value("id").toString() != id && !sameRadio) { updated.append(value); }
    }
    if (updated.size() == records.size()) { return; }
    const QString selectedKey = collection == QLatin1String("stations") ? "selectedStation"
        : collection == QLatin1String("operators") ? "selectedOperator" : "selectedAccount";
    if (collection == QLatin1String("operators") && next.value(selectedKey).toString() == id) {
        setStatusText(tr("Select another operator profile before removing the current one.")); return;
    }
    if (collection == QLatin1String("connections")) {
        QJsonArray stations = next.value("stations").toArray();
        for (qsizetype i = 0; i < stations.size(); ++i) {
            QJsonObject station = stations[i].toObject();
            if (station.value("id").toString() == stationId) { station["connections"] = updated; stations[i] = station; }
        }
        next["stations"] = stations;
    } else {
        next[collection] = updated;
        if (next.value(selectedKey).toString() == id) { next[selectedKey] = updated.isEmpty() ? QString() : updated.first().toObject().value("id").toString(); }
    }
    if (!persistWorkspace(next)) { return; }
    if (collection == QLatin1String("accounts") && m_smartLink) {
        if (m_smartLink->accountId() != id) {
            m_smartLink->forgetAccount(id);
            return;
        }
        m_smartLink->logout();
        m_wanRadios.clear();
        m_wanList->clear();
        emit smartLinkSignedOut();
        activateWorkspaceAccount(next.value("selectedAccount").toString());
        updateSmartLinkUi();
    }
}

// ── Remote engines (family "aetherd", docs/aetherd-remote-backend.md §3) ─────

void ConnectionPanel::buildRemoteEngineSection(QWidget* parent, QVBoxLayout* layout,
                                               const QString& editStyle, const QString& comboStyle)
{
#ifdef HAVE_WEBSOCKETS
    auto* group = new QGroupBox(tr("Remote engine"), parent);
    group->setObjectName(QStringLiteral("connectionRemoteEngineGroup"));
    auto* groupLayout = new QVBoxLayout(group);
    groupLayout->setContentsMargins(12, 14, 12, 12);
    groupLayout->setSpacing(8);
    groupLayout->addWidget(makeWrappedLabel(
        tr("Mirror a radio whose own aetherd holds it, such as an ANAN G2 front panel. "
           "Start pairing on the radio's screen (Settings, Remote clients, Pair a device), "
           "then enter the code it shows."), kHintLabelStyle));

    auto* form = new QFormLayout;
    m_remoteEngineAddress = new QComboBox(group);
    m_remoteEngineAddress->setObjectName(QStringLiteral("connectionRemoteEngineAddress"));
    m_remoteEngineAddress->setAccessibleName(tr("Remote engine address"));
    m_remoteEngineAddress->setAccessibleDescription(
        tr("An engine advertised on this network, or a wss:// address typed by hand"));
    m_remoteEngineAddress->setEditable(true);
    m_remoteEngineAddress->setInsertPolicy(QComboBox::NoInsert);
    AetherSDR::applyComboStyle(m_remoteEngineAddress, comboStyle);
    m_remoteEngineAddress->lineEdit()->setPlaceholderText(QStringLiteral("wss://192.168.1.50:8443"));
    form->addRow(tr("Address:"), m_remoteEngineAddress);

    m_remoteEngineCode = new QLineEdit(group);
    m_remoteEngineCode->setObjectName(QStringLiteral("connectionRemoteEngineCode"));
    m_remoteEngineCode->setAccessibleName(tr("Pairing code"));
    m_remoteEngineCode->setAccessibleDescription(tr("The ten-digit code shown on the radio's screen"));
    m_remoteEngineCode->setPlaceholderText(QStringLiteral("123 456 7890"));
    m_remoteEngineCode->setMaxLength(16);
    applyStyle(m_remoteEngineCode, editStyle);
    form->addRow(tr("Code:"), m_remoteEngineCode);
    groupLayout->addLayout(form);

    auto* row = new QHBoxLayout;
    m_remoteEngineStatus = makeWrappedLabel(QString(), kHintLabelStyle);
    m_remoteEngineStatus->setObjectName(QStringLiteral("connectionRemoteEngineStatus"));
    if (!aetherd::RemoteEngineStore::persistentStoreAvailable()) {
        m_remoteEngineStatus->setText(tr(
            "This build has no keychain, so a pairing lasts for this session only and each launch "
            "pairs again. The radio's Remote clients list keeps the earlier pairings until you "
            "remove them on the radio's screen."));
    }
    row->addWidget(m_remoteEngineStatus, 1);
    m_remoteEnginePairBtn = new QPushButton(tr("Pair"), group);
    m_remoteEnginePairBtn->setObjectName(QStringLiteral("connectionRemoteEnginePairButton"));
    m_remoteEnginePairBtn->setAccessibleName(tr("Pair with the remote engine"));
    row->addWidget(m_remoteEnginePairBtn, 0, Qt::AlignTop);
    groupLayout->addLayout(row);
    layout->addWidget(group);

    auto* pairing = new aetherd::RemoteEnginePairing(this);
    m_remoteEnginePairing = pairing;
    connect(m_remoteEnginePairBtn, &QPushButton::clicked, this, [this] { startRemoteEnginePairing(); });
    connect(m_remoteEngineCode, &QLineEdit::returnPressed, this, [this] { startRemoteEnginePairing(); });
    connect(pairing, &aetherd::RemoteEnginePairing::failed, this, [this](const QString& reason) {
        m_remoteEnginePairBtn->setEnabled(true);
        applyStyle(m_remoteEngineStatus, QString::fromLatin1(kErrorLabelStyle));
        m_remoteEngineStatus->setText(reason);
    });
    connect(pairing, &aetherd::RemoteEnginePairing::paired, this,
            [this](const aetherd::RemoteEngineRecord& paired) {
        m_remoteEnginePairBtn->setEnabled(true);
        m_remoteEngineCode->clear();
        aetherd::RemoteEngineRecord record = paired;
        if (const auto advert = m_remoteEngineAdverts.constFind(record.engineId);
            advert != m_remoteEngineAdverts.constEnd() && record.name.isEmpty()) {
            record.name = advert->name;
        }
        const quint64 generation = m_remotePairingGeneration;
        applyStyle(m_remoteEngineStatus, QString::fromLatin1(kInfoLabelStyle));
        m_remoteEngineStatus->setText(tr("Paired. Saving the token in the keychain…"));
        aetherd::RemoteEngineStore::save(record, this, [this, generation](bool persisted) {
            if (generation != m_remotePairingGeneration) { return; }
            m_remoteEngineStatus->setText(persisted
                ? tr("Paired. Select the engine in the list and connect.")
                : tr("Paired for this session. Select the engine in the list and connect. "
                     "The radio keeps this pairing until you remove it from Remote clients."));
        });
        if (const auto saved = aetherd::RemoteEngineCredentials::session(record.engineId)) {
            publishRemoteEngine(*saved);
        }
    });

    if (m_remoteDiscovery == RemoteDiscovery::Enabled) {
        m_remoteEngineDiscovery = new aetherd::RemoteEngineDiscovery(this);
        connect(m_remoteEngineDiscovery, &aetherd::RemoteEngineDiscovery::engineFound,
                this, &ConnectionPanel::onRemoteEngineAdvert);
        m_remoteEngineProbeTimer = new QTimer(this);
        m_remoteEngineProbeTimer->setInterval(5000);
        const auto probeIfVisible = [this] {
            if (isVisible()) { m_remoteEngineDiscovery->probe(); }
        };
        connect(m_remoteEngineProbeTimer, &QTimer::timeout, this, probeIfVisible);
        connect(this, &ConnectionPanel::retryDiscoveryRequested, this, probeIfVisible);
    }

    // Engines paired earlier: their tokens come out of the keychain into the
    // session cache before they are listed, so a connect never waits on it.
    aetherd::RemoteEngineStore::primeSessions(this, [this](int) {
        for (const aetherd::RemoteEngineRecord& record : aetherd::RemoteEngineStore::records()) {
            if (const auto session = aetherd::RemoteEngineCredentials::session(record.engineId);
                session && session->usable()) {
                publishRemoteEngine(*session);
            }
        }
        offerStartupRemoteEngine();
    });
#else
    QTimer::singleShot(0, this, &ConnectionPanel::offerStartupRemoteEngine);
    Q_UNUSED(parent);
    Q_UNUSED(layout);
    Q_UNUSED(editStyle);
    Q_UNUSED(comboStyle);
#endif
}

void ConnectionPanel::offerStartupRemoteEngine()
{
    auto& settings = AppSettings::instance();
    if (settings.value("AutoConnectToLastRadio", "True").toString() != QLatin1String("True")) { return; }
    const QString serial = settings.value("LastConnectedRadioSerial").toString();
    if (!aetherd::RemoteEngineCredentials::validEngineId(aetherd::RemoteEngineCredentials::engineIdOf(serial))) {
        return;
    }
#ifdef HAVE_WEBSOCKETS
    if (m_remoteEngineRows.contains(serial)) {
        for (const RadioInfo& radio : std::as_const(m_radios)) {
            if (radio.serial == serial) {
                const RadioInfo restored = radio;
                emit remoteEngineRestored(restored);
                return;
            }
        }
    }
    emit startupConnectUnavailable(tr("The last remote engine needs pairing on this machine."));
#else
    emit startupConnectUnavailable(tr("This build has no Qt WebSockets, so it cannot reach a remote engine."));
#endif
}

void ConnectionPanel::onRemoteEngineAdvert(const aetherd::RemoteEngineDiscovery::Advert& advert)
{
    constexpr qsizetype kMaximumAdvertisedEngines = 64;
    const auto session = aetherd::RemoteEngineCredentials::session(advert.certificateSha256);
    if (session && session->usable()) {
        const QUrl pairedUrl(session->lanUrl);
        if (!QHostAddress(pairedUrl.host()).isEqual(advert.address, QHostAddress::ConvertV4MappedToIPv4)
            || pairedUrl.port() != advert.port) { return; }
    }
    const bool known = m_remoteEngineAdverts.contains(advert.certificateSha256);
    if (!known && m_remoteEngineAdverts.size() >= kMaximumAdvertisedEngines) { return; }
    m_remoteEngineAdverts.insert(advert.certificateSha256, advert);
    if (session && session->usable()) {
        publishRemoteEngine(*session);
        return;
    }
    if (!m_remoteEngineAddress) { return; }
    const QString label = tr("%1 — remote engine (%2)")
        .arg(advert.model.isEmpty() ? tr("Radio") : advert.model, advert.name);
    constexpr int kFingerprintRole = Qt::UserRole + 1;
    const int index = m_remoteEngineAddress->findData(advert.certificateSha256, kFingerprintRole);
    if (index >= 0) {
        m_remoteEngineAddress->setItemData(index, advert.wssUrl);
        return;
    }
    m_remoteEngineAddress->addItem(label, advert.wssUrl);
    m_remoteEngineAddress->setItemData(m_remoteEngineAddress->count() - 1,
                                       advert.certificateSha256, kFingerprintRole);
    if (m_remoteEngineAddress->count() == 1) { m_remoteEngineAddress->setCurrentIndex(0); }
}

void ConnectionPanel::startRemoteEnginePairing()
{
#ifdef HAVE_WEBSOCKETS
    auto* pairing = qobject_cast<aetherd::RemoteEnginePairing*>(m_remoteEnginePairing);
    if (!pairing || pairing->running()) { return; }
    // An advertised entry carries its URL; a typed one is the text itself.
    const int index = m_remoteEngineAddress->currentIndex();
    const bool typed = index < 0 || m_remoteEngineAddress->currentText() != m_remoteEngineAddress->itemText(index);
    const QString url = typed ? m_remoteEngineAddress->currentText().trimmed()
                              : m_remoteEngineAddress->itemData(index).toString();
    QString engineName;
    for (const auto& advert : std::as_const(m_remoteEngineAdverts)) {
        if (advert.wssUrl == url) { engineName = advert.name; }
    }
    ++m_remotePairingGeneration;
    m_remoteEnginePairBtn->setEnabled(false);
    applyStyle(m_remoteEngineStatus, QString::fromLatin1(kHintLabelStyle));
    m_remoteEngineStatus->setText(tr("Pairing…"));
    pairing->start(url, m_remoteEngineCode->text(), QSysInfo::machineHostName(), engineName);
#endif
}

RadioInfo ConnectionPanel::remoteEngineRadioInfo(const aetherd::RemoteEngineRecord& record) const
{
    RadioInfo info;
    info.family = QString::fromLatin1(kFamilyAetherd);
    info.serial = record.engineId;
    const QUrl url(record.lanUrl);
    info.address = QHostAddress(url.host());
    info.port = quint16(url.port());
    info.nickname = record.name.isEmpty() ? url.host() : record.name;
    if (const auto advert = m_remoteEngineAdverts.constFind(record.engineId);
        advert != m_remoteEngineAdverts.constEnd()
        && info.address.isEqual(advert->address, QHostAddress::ConvertV4MappedToIPv4)
        && info.port == advert->port) {
        info.model = advert->model;
    }
    // Never in use: an engine holding its radio is the normal case
    // (ConnectionSharingPolicy.h does not grow).
    info.inUse = false;
    return info;
}

void ConnectionPanel::publishRemoteEngine(const aetherd::RemoteEngineRecord& record)
{
    m_remoteEngineRows.insert(record.engineId);
    onRadioDiscovered(remoteEngineRadioInfo(record));
    // The tailnet path is its own entry, so the operator picks the route.
    const QString tailnetSerial = record.engineId + aetherd::RemoteEngineCredentials::kTailnetSuffix;
    if (!record.tailnetUrl.isEmpty()) {
        RadioInfo tailnet = remoteEngineRadioInfo(record);
        const QUrl url(record.tailnetUrl);
        tailnet.serial = tailnetSerial;
        tailnet.address = QHostAddress(url.host());
        tailnet.port = quint16(url.port());
        tailnet.nickname += tr(" (tailnet)");
        m_remoteEngineRows.insert(tailnetSerial);
        onRadioDiscovered(tailnet);
    } else {
        removeRemoteEngineEntry(tailnetSerial);
    }
}

void ConnectionPanel::removeRemoteEngineEntry(const QString& serial)
{
    if (m_remoteEngineRows.remove(serial)) { onRadioLost(serial); }
}

void ConnectionPanel::forgetRemoteEngine(const QString& engineId)
{
    ++m_remotePairingGeneration;
    aetherd::RemoteEngineStore::forget(engineId);
    removeRemoteEngineEntry(engineId);
    removeRemoteEngineEntry(engineId + aetherd::RemoteEngineCredentials::kTailnetSuffix);
    if (m_remoteEngineStatus) {
        applyStyle(m_remoteEngineStatus, QString::fromLatin1(kHintLabelStyle));
        m_remoteEngineStatus->setText(tr(
            "Forgotten on this machine. Remove it from the radio's Remote clients list on the radio's screen."));
    }
    updateLocalPageState();
    emit radioAvailabilityChanged();
}

void ConnectionPanel::editRemoteEngineTailnet(const QString& engineId)
{
    const std::optional<aetherd::RemoteEngineRecord> record = aetherd::RemoteEngineStore::record(engineId);
    if (!record) { return; }
    bool ok = false;
    const QString url = QInputDialog::getText(this, tr("Tailnet Address"),
        tr("A ws:// address on the engine's tailnet, used only over Tailscale or WireGuard.\n"
           "Leave empty to remove it."),
        QLineEdit::Normal, record->tailnetUrl, &ok).trimmed();
    if (!ok) { return; }
    if (!aetherd::RemoteEngineStore::setTailnetUrl(engineId, url)) {
        if (m_remoteEngineStatus) {
            applyStyle(m_remoteEngineStatus, QString::fromLatin1(kErrorLabelStyle));
            m_remoteEngineStatus->setText(tr("A tailnet address is ws://<IP address>:<port>."));
        }
        return;
    }
    if (const auto session = aetherd::RemoteEngineCredentials::session(engineId); session && session->usable()) {
        publishRemoteEngine(*session);
    }
}

} // namespace AetherSDR

#include "SettingsBrowserDialog.h"
#include "ScopedChildWidget.h"
#include "CanonIndicators.h"
#include "CanonMessageBox.h"
#include "CanonScrollBarStyle.h"
#include "CanonTableStyle.h"
#include "FramelessResizer.h"
#include "ModemChrome.h"
#include "core/AppSettings.h"
#include "core/SettingsSanitizer.h"
#include "core/ThemeManager.h"

#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QLabel>
#include <QLineEdit>
#include <QStyle>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QShortcut>
#include <QShowEvent>
#include <QSplitter>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QTreeWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <functional>

namespace AetherSDR {

namespace {

// Tree/table item data roles for the scope coordinates a row addresses.
constexpr int kRoleKind = Qt::UserRole;          // int(ScopeKind)
constexpr int kRoleFamily = Qt::UserRole + 1;
constexpr int kRoleRadioId = Qt::UserRole + 2;
constexpr int kRoleKey = Qt::UserRole + 3;       // app/station key, or feature
constexpr int kRoleSecret = Qt::UserRole + 4;    // bool: rendered masked
// The document row's stored bytes, so the viewer can tell a CORRUPT document
// (present, unparseable) from an ABSENT one — both read back as an empty
// object through the typed API (PR #4631 review, NF0T). Feature rows only;
// never carries a flat value, so no plaintext is stashed for a copy action.
constexpr int kRoleRawValue = Qt::UserRole + 5;

// What the shared canon dialog sheet (fields, buttons, combo boxes) leaves
// out, after the canon table rules: the scope tree and the document pane on
// nested cards; the table's selection ink; the "Advanced" banner, a warning
// on a nested card; the status line, whose tone (info or error) is a property
// the sheet matches; and right-click menus, children of the fields and panes
// that the sheet's transparent rule would otherwise leave with no panel.
constexpr const char* kSettingsBrowserRules = R"(
QTreeWidget {
    color: {{color.canon.inkSoft}};
    background: {{color.canon.nested}};
    border: 1px solid {{color.canon.line}};
    border-radius: 6px;
    outline: none;
}
QTreeWidget::item {
    min-height: 22px;
    padding: 1px 4px;
}
QTreeWidget::item:selected {
    color: {{color.canon.ink}};
    background: {{color.canon.control}};
}
QTreeWidget::item:hover:!selected {
    background: {{color.canon.raised}};
}
QTableView::item:selected {
    color: {{color.canon.ink}};
}
QPlainTextEdit {
    color: {{color.canon.inkSoft}};
    background: {{color.canon.nested}};
    border: 1px solid {{color.canon.line}};
    border-radius: 8px;
    font-family: "SF Mono", "Menlo", "Consolas", monospace;
    selection-background-color: {{color.canon.control}};
    selection-color: {{color.canon.ink}};
}
QLineEdit {
    selection-background-color: {{color.canon.cyan}};
    selection-color: {{color.canon.onAccent}};
}
QLabel#settingsBrowserBanner {
    color: {{color.accent.warning}};
    background: {{color.canon.nested}};
    border: 1px solid {{color.accent.warning}};
    border-radius: 6px;
    padding: 5px 8px;
    font-size: 11px;
}
QLabel#settingsBrowserStatus {
    color: {{color.canon.cyan}};
    font-size: 11px;
}
QLabel#settingsBrowserStatus[resultTone="error"] {
    color: {{color.accent.danger}};
}
QPushButton:default {
    color: {{color.canon.cyan}};
    border-color: {{color.canon.cyan}};
}
QMenu {
    color: {{color.canon.inkSoft}};
    background: {{color.canon.raised}};
    border: 1px solid {{color.canon.lineHi}};
}
QMenu::item {
    padding: 4px 18px;
}
QMenu::item:selected {
    color: {{color.canon.keyOnInk|color.canon.onAccent}};
    background: {{color.canon.tabOn|color.canon.cyan}};
}
QMenu::item:disabled {
    color: {{color.control.unavailable}};
}
QMenu::separator {
    height: 1px;
    margin: 4px 8px;
    background: {{color.canon.line}};
}
)";

QString settingsBrowserSheet()
{
    return ModemChrome::styleSheet(ModemChrome::Scale::Dialog, ModemChrome::Look::Canon)
         + canonTableRules() + canonScrollBarRules()
         + QString::fromLatin1(kSettingsBrowserRules);
}

// A canon notice with one OK button, for the browser's refusals.
void showNotice(QWidget* parent, const QString& title, const QString& text)
{
    ScopedChildWidget<CanonMessageBox> box(title, text, parent);
    box.get()->setDefaultButton(box.get()->addButton(QStringLiteral("OK"),
                                                     CanonMessageBox::Role::Accept));
    box.get()->exec();
}

// A canon question whose default is Cancel: true only when the operator chose
// `confirm`. Return, Esc and the ✕ answer no.
bool confirmCanon(QWidget* parent, const QString& title, const QString& text,
                  const QString& informative, const QString& confirm,
                  CanonMessageBox::Role role)
{
    ScopedChildWidget<CanonMessageBox> owner(title, text, parent);
    CanonMessageBox& box = *owner.get();
    if (!informative.isEmpty())
        box.setInformativeText(informative);
    auto* cancel = box.addButton(QStringLiteral("Cancel"), CanonMessageBox::Role::Reject);
    auto* yes = box.addButton(confirm, role);
    box.setDefaultButton(cancel);
    box.exec();
    return owner && box.clickedButton() == yes;
}

// A canon sub-dialog in the browser's scope, with the canon header.
CanonWindow* makeCanonSubDialog(ScopedChildWidget<CanonWindow>& owner, const QString& title,
                                QVBoxLayout** bodyLayout)
{
    CanonWindow& dlg = *owner.get();
    dlg.setModal(true);
    applyCanonSheet(dlg.bodyWidget(), [] { return settingsBrowserSheet(); });
    auto* layout = new QVBoxLayout(dlg.bodyWidget());
    layout->setContentsMargins(14, 12, 14, 14);
    layout->setSpacing(8);
    layout->addWidget(makeCanonHeader(title));
    *bodyLayout = layout;
    return &dlg;
}

const char* kAdvancedBannerText =
    "Advanced — edits apply immediately and bypass each feature's own "
    "validation. Prefer the feature's UI when one exists.";

const char* kCredentialRefusedText =
    "Credentials are never stored in the settings database — they belong in "
    "the OS keychain, via the owning feature's own UI.";

// Values that are exactly "True"/"False" (the store's boolean convention) get
// a two-entry combo instead of free text, so a typo can't produce "Ture".
class BoolAwareValueDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QWidget* createEditor(QWidget* parent, const QStyleOptionViewItem& option,
                          const QModelIndex& index) const override
    {
        const QString value = index.data(Qt::EditRole).toString();
        if (value == QLatin1String("True") || value == QLatin1String("False")) {
            auto* combo = new QComboBox(parent);
            combo->addItems({QStringLiteral("True"), QStringLiteral("False")});
            combo->setCurrentText(value);
            return combo;
        }
        return QStyledItemDelegate::createEditor(parent, option, index);
    }

    void setModelData(QWidget* editor, QAbstractItemModel* model,
                      const QModelIndex& index) const override
    {
        if (auto* combo = qobject_cast<QComboBox*>(editor)) {
            model->setData(index, combo->currentText(), Qt::EditRole);
            return;
        }
        QStyledItemDelegate::setModelData(editor, model, index);
    }
};

QString scopeLabelForRadioId(const QString& radioId)
{
    return radioId.isEmpty() ? QStringLiteral("(family-wide defaults)") : radioId;
}

// Display name for a radio scope: the nickname from its Identity document
// when one exists (family-agnostic — driven by the data, not the backend).
QString nicknameFor(const QList<AppSettings::RadioFeatureEntry>& rows,
                    const QString& family, const QString& radioId)
{
    for (const auto& row : rows) {
        if (row.family != family || row.radioId != radioId
            || row.feature != QLatin1String("Identity")) {
            continue;
        }
        const QJsonDocument doc = QJsonDocument::fromJson(row.value.toUtf8());
        return doc.object().value(QLatin1String("nickname")).toString();
    }
    return {};
}

} // namespace

SettingsBrowserDialog::SettingsBrowserDialog(QWidget* parent)
    : CanonWindow(QStringLiteral("Settings Browser"), parent, Kind::Workspace)
{
    setObjectName(QStringLiteral("SettingsBrowserDialog"));
    theme::setContainer(this, QStringLiteral("canon/settingsBrowser"));
    // Size and position persist under the key it used as a PersistentDialog,
    // so saved geometry carries over; it resizes from every edge.
    setGeometryKey(QStringLiteral("SettingsBrowserDialogGeometry"));
    FramelessResizer::install(this);
    applyCanonSheet(bodyWidget(), [] { return settingsBrowserSheet(); });

    auto* root = new QVBoxLayout(bodyWidget());
    root->setContentsMargins(14, 12, 14, 14);
    root->setSpacing(9);
    root->addWidget(makeCanonHeader(QStringLiteral("Settings Browser")));

    m_banner = new QLabel(kAdvancedBannerText);
    m_banner->setObjectName(QStringLiteral("settingsBrowserBanner"));
    m_banner->setWordWrap(true);
    root->addWidget(m_banner);

    auto* splitter = new QSplitter(Qt::Horizontal);
    splitter->setChildrenCollapsible(false);

    m_tree = new QTreeWidget;
    m_tree->setHeaderHidden(true);
    m_tree->setMinimumWidth(190);
    m_tree->setAccessibleName("Settings scopes");
    m_tree->setAccessibleDescription(
        "Scopes in the settings store: application, station, and each "
        "radio's feature documents");
    connect(m_tree, &QTreeWidget::currentItemChanged, this,
            [this] { populateTable(); });
    splitter->addWidget(m_tree);

    auto* rightHost = new QWidget;
    auto* right = new QVBoxLayout(rightHost);
    right->setContentsMargins(0, 0, 0, 0);
    right->setSpacing(6);

    m_search = new QLineEdit;
    m_search->setPlaceholderText("Filter keys and values…");
    m_search->setClearButtonEnabled(true);
    m_search->setAccessibleName("Settings filter");
    m_search->setAccessibleDescription(
        "Case-insensitive substring match over the keys and values of the "
        "selected scope");
    connect(m_search, &QLineEdit::textChanged, this,
            [this] { applyFilter(); });
    right->addWidget(m_search);

    m_table = new QTableWidget;
    m_table->setColumnCount(2);
    m_table->verticalHeader()->setVisible(false);
    m_table->horizontalHeader()->setStretchLastSection(true);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::DoubleClicked
                             | QAbstractItemView::EditKeyPressed);
    m_table->setItemDelegateForColumn(1, new BoolAwareValueDelegate(m_table));
    m_table->setAccessibleName("Settings for selected scope");
    connect(m_table, &QTableWidget::itemChanged, this,
            &SettingsBrowserDialog::onTableItemChanged);
    // ONLY doubleClicked — not activated. Both fire from
    // QAbstractItemView::mouseDoubleClickEvent(), and `activated` also fires
    // on a SINGLE click under styles where ActivateItemOnSingleClick is true
    // (Breeze, some GTK themes), which would pop this modal on a stray click.
    // Keyboard open is bound explicitly below instead (PR #4631 review, NF0T).
    connect(m_table, &QTableWidget::cellDoubleClicked, this,
            [this](int row, int) { onTableActivated(row); });
    for (const int key : {Qt::Key_Return, Qt::Key_Enter}) {   // Enter = numpad
        auto* openDocShortcut = new QShortcut(QKeySequence(key), m_table);
        openDocShortcut->setContext(Qt::WidgetShortcut);
        connect(openDocShortcut, &QShortcut::activated, this,
                [this] { onTableActivated(m_table->currentRow()); });
    }
    connect(m_table, &QTableWidget::itemSelectionChanged, this,
            [this] { updateButtonState(); });
    right->addWidget(m_table, 1);

    splitter->addWidget(rightHost);
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    root->addWidget(splitter, 1);

    m_status = new QLabel;
    m_status->setObjectName(QStringLiteral("settingsBrowserStatus"));
    m_status->setTextFormat(Qt::PlainText);
    m_status->setVisible(false);
    m_status->setWordWrap(true);
    root->addWidget(m_status);

    auto* buttons = new QHBoxLayout;
    m_addBtn = new QPushButton("Add Key…");
    m_addBtn->setAccessibleName("Add settings key");
    connect(m_addBtn, &QPushButton::clicked, this,
            &SettingsBrowserDialog::addKey);
    buttons->addWidget(m_addBtn);

    m_deleteBtn = new QPushButton("Delete");
    m_deleteBtn->setAccessibleName("Delete selected setting");
    connect(m_deleteBtn, &QPushButton::clicked, this,
            &SettingsBrowserDialog::deleteSelected);
    buttons->addWidget(m_deleteBtn);

    m_refreshBtn = new QPushButton("Refresh");
    m_refreshBtn->setAccessibleName("Refresh settings view");
    connect(m_refreshBtn, &QPushButton::clicked, this,
            [this] { rebuildTree(); });
    buttons->addWidget(m_refreshBtn);

    buttons->addStretch();

    m_exportBtn = new QPushButton("Export Sanitized…");
    m_exportBtn->setAccessibleName("Export sanitized settings dump");
    m_exportBtn->setAccessibleDescription(
        "Writes the secret-redacted diagnostic dump — not a restorable backup");
    connect(m_exportBtn, &QPushButton::clicked, this,
            &SettingsBrowserDialog::exportSanitized);
    buttons->addWidget(m_exportBtn);
    root->addLayout(buttons);

    // 40 px taller than before for the canon header, and never smaller than
    // the layout needs.
    resize(900, 600);
    setMinimumSize(QSize(760, 520).expandedTo(minimumSizeHint()));

    rebuildTree();
}

void SettingsBrowserDialog::showEvent(QShowEvent* event)
{
    CanonWindow::showEvent(event);
    // The store changes underneath us (features write documents debounced) —
    // re-read on every show so a re-raised dialog isn't showing stale rows.
    rebuildTree();
}

void SettingsBrowserDialog::rebuildTree()
{
    const Scope remembered = currentScope();
    auto& s = AppSettings::instance();

    m_storeWritable = s.storeWritable();
    if (m_storeWritable) {
        m_banner->setText(kAdvancedBannerText);
    } else {
        const QString notice = s.loadNotice();
        m_banner->setText(
            "This settings store is read-only this session"
            + (notice.isEmpty() ? QString(".") : QString(": ") + notice));
    }

    m_populating = true;
    m_tree->clear();

    auto* appItem = new QTreeWidgetItem(
        m_tree, {QStringLiteral("App Settings (%1)")
                     .arg(s.allKeysForDiagnostics().size())});
    appItem->setData(0, kRoleKind, int(ScopeKind::App));

    auto* stationItem = new QTreeWidgetItem(
        m_tree, {QStringLiteral("Station: %1 (%2)")
                     .arg(s.stationName())
                     .arg(s.stationKeysForDiagnostics().size())});
    stationItem->setData(0, kRoleKind, int(ScopeKind::Station));

    const QList<AppSettings::RadioFeatureEntry> rows =
        s.radioFeatureEntriesForDiagnostics();
    if (!rows.isEmpty()) {
        auto* radiosItem = new QTreeWidgetItem(m_tree, {QStringLiteral("Radios")});
        radiosItem->setFlags(radiosItem->flags() & ~Qt::ItemIsSelectable);

        // family -> ordered unique radioIds ('' first when present)
        QMap<QString, QStringList> radiosByFamily;
        for (const auto& row : rows) {
            QStringList& ids = radiosByFamily[row.family];
            if (!ids.contains(row.radioId)) {
                ids.append(row.radioId);
            }
        }
        for (auto it = radiosByFamily.cbegin(); it != radiosByFamily.cend();
             ++it) {
            auto* familyItem = new QTreeWidgetItem(radiosItem, {it.key()});
            familyItem->setFlags(familyItem->flags() & ~Qt::ItemIsSelectable);
            QStringList ids = it.value();
            ids.sort();
            for (const QString& radioId : ids) {
                const QString nickname = nicknameFor(rows, it.key(), radioId);
                const QString label =
                    nickname.isEmpty()
                        ? scopeLabelForRadioId(radioId)
                        : QStringLiteral("%1 (%2)").arg(nickname, radioId);
                auto* radioItem = new QTreeWidgetItem(familyItem, {label});
                radioItem->setData(0, kRoleKind, int(ScopeKind::RadioScope));
                radioItem->setData(0, kRoleFamily, it.key());
                radioItem->setData(0, kRoleRadioId, radioId);
            }
        }
        radiosItem->setExpanded(true);
        for (int i = 0; i < radiosItem->childCount(); ++i) {
            radiosItem->child(i)->setExpanded(true);
        }
    }

    // Select while m_populating still holds so currentItemChanged's populate
    // no-ops — one explicit populate below, not two (PR #4631 review).
    selectScopeItem(remembered.kind == ScopeKind::None
                        ? Scope{ScopeKind::App, {}, {}}
                        : remembered);
    m_populating = false;
    populateTable();
}

SettingsBrowserDialog::Scope SettingsBrowserDialog::currentScope() const
{
    Scope scope;
    const QTreeWidgetItem* item = m_tree->currentItem();
    if (item == nullptr || item->data(0, kRoleKind).isNull()) {
        return scope;
    }
    scope.kind = ScopeKind(item->data(0, kRoleKind).toInt());
    scope.family = item->data(0, kRoleFamily).toString();
    scope.radioId = item->data(0, kRoleRadioId).toString();
    return scope;
}

void SettingsBrowserDialog::selectScopeItem(const Scope& scope)
{
    std::function<QTreeWidgetItem*(QTreeWidgetItem*)> find =
        [&](QTreeWidgetItem* item) -> QTreeWidgetItem* {
        if (item != nullptr && !item->data(0, kRoleKind).isNull()
            && ScopeKind(item->data(0, kRoleKind).toInt()) == scope.kind
            && item->data(0, kRoleFamily).toString() == scope.family
            && item->data(0, kRoleRadioId).toString() == scope.radioId) {
            return item;
        }
        for (int i = 0; item != nullptr && i < item->childCount(); ++i) {
            if (QTreeWidgetItem* hit = find(item->child(i))) {
                return hit;
            }
        }
        return nullptr;
    };
    for (int i = 0; i < m_tree->topLevelItemCount(); ++i) {
        if (QTreeWidgetItem* hit = find(m_tree->topLevelItem(i))) {
            m_tree->setCurrentItem(hit);
            return;
        }
    }
    if (m_tree->topLevelItemCount() > 0) {
        m_tree->setCurrentItem(m_tree->topLevelItem(0));
    }
}

void SettingsBrowserDialog::populateTable()
{
    if (m_populating) {
        return;
    }
    const Scope scope = currentScope();
    auto& s = AppSettings::instance();

    m_populating = true;
    m_table->clearContents();
    m_table->setRowCount(0);

    const bool docScope = scope.kind == ScopeKind::RadioScope;
    m_table->setColumnCount(docScope ? 3 : 2);
    m_table->setHorizontalHeaderLabels(
        docScope ? QStringList{"Feature", "Schema", "Document"}
                 : QStringList{"Key", "Value"});

    auto addRow = [this](const QString& key, const QString& value,
                         bool editable) {
        const int row = m_table->rowCount();
        m_table->insertRow(row);
        // Editing a masked value would commit "[REDACTED]" over the real
        // one, so masked rows are read-only.
        const bool secret = SettingsSanitizer::hidesSecret(key, value);

        auto* keyItem = new QTableWidgetItem(key);
        keyItem->setFlags(keyItem->flags() & ~Qt::ItemIsEditable);
        keyItem->setData(kRoleKey, key);
        m_table->setItem(row, 0, keyItem);

        // Only masked rows go through the sanitizer. redactedValue() also
        // re-serialises clean JSON (QJsonObject sorts keys, numbers
        // normalise), so routing every row through it would leave an
        // EDITABLE row displaying something other than the stored bytes,
        // and committing would persist the re-serialisation. Masked rows
        // are read-only, so there the divergence is the point; everywhere
        // else display now equals stored truth (PR #4631, NF0T).
        auto* valueItem = new QTableWidgetItem(
            secret ? SettingsSanitizer::redactedValue(key, value) : value);
        valueItem->setData(kRoleSecret, secret);
        if (secret || !editable || !m_storeWritable) {
            valueItem->setFlags(valueItem->flags() & ~Qt::ItemIsEditable);
        }
        if (secret) {
            valueItem->setToolTip(
                QStringLiteral("Credential-shaped values are masked and read-only "
                               "here — credentials belong in the OS keychain, not "
                               "this store. To remove this row, quit AetherSDR and "
                               "run: AetherSDR --config unset %1")
                    .arg(key));
        }
        m_table->setItem(row, 1, valueItem);
    };

    switch (scope.kind) {
    case ScopeKind::App: {
        const QStringList keys = s.allKeysForDiagnostics();
        for (const QString& key : keys) {
            addRow(key, s.value(key).toString(), true);
        }
        break;
    }
    case ScopeKind::Station: {
        const QStringList keys = s.stationKeysForDiagnostics();
        for (const QString& key : keys) {
            addRow(key, s.stationValue(key).toString(), true);
        }
        break;
    }
    case ScopeKind::RadioScope: {
        const QList<AppSettings::RadioFeatureEntry> rows =
            s.radioFeatureEntriesForDiagnostics();
        for (const auto& entry : rows) {
            if (entry.family != scope.family
                || entry.radioId != scope.radioId) {
                continue;
            }
            const int row = m_table->rowCount();
            m_table->insertRow(row);

            auto* featureItem = new QTableWidgetItem(entry.feature);
            featureItem->setFlags(featureItem->flags() & ~Qt::ItemIsEditable);
            featureItem->setData(kRoleKey, entry.feature);
            featureItem->setData(kRoleRawValue, entry.value);
            m_table->setItem(row, 0, featureItem);

            auto* versionItem = new QTableWidgetItem(
                QStringLiteral("v%1").arg(entry.schemaVersion));
            versionItem->setFlags(versionItem->flags() & ~Qt::ItemIsEditable);
            m_table->setItem(row, 1, versionItem);

            auto* docItem = new QTableWidgetItem(
                SettingsSanitizer::redactedDocument(entry.feature, entry.value));
            docItem->setFlags(docItem->flags() & ~Qt::ItemIsEditable);
            docItem->setToolTip("Double-click to view the document");
            m_table->setItem(row, 2, docItem);
        }
        break;
    }
    case ScopeKind::None:
        break;
    }

    m_table->resizeColumnToContents(0);
    if (docScope) {
        m_table->resizeColumnToContents(1);
    }
    m_populating = false;
    applyFilter();
    updateButtonState();
}

void SettingsBrowserDialog::applyFilter()
{
    const QString needle = m_search->text().trimmed();
    for (int row = 0; row < m_table->rowCount(); ++row) {
        bool match = needle.isEmpty();
        for (int col = 0; !match && col < m_table->columnCount(); ++col) {
            const QTableWidgetItem* item = m_table->item(row, col);
            match = item != nullptr
                    && item->text().contains(needle, Qt::CaseInsensitive);
        }
        m_table->setRowHidden(row, !match);
    }
}

void SettingsBrowserDialog::onTableItemChanged(QTableWidgetItem* item)
{
    if (m_populating || item == nullptr || item->column() != 1) {
        return;
    }
    const Scope scope = currentScope();
    if (scope.kind != ScopeKind::App && scope.kind != ScopeKind::Station) {
        return;
    }
    const QTableWidgetItem* keyItem = m_table->item(item->row(), 0);
    if (keyItem == nullptr) {
        return;
    }
    const QString key = keyItem->data(kRoleKey).toString();
    const QString newValue = item->text();
    auto& s = AppSettings::instance();

    // Revert IN PLACE rather than repopulating: we are inside this item's own
    // itemChanged emission (rebuilding would delete the emitting item
    // mid-signal), and an in-place revert also keeps the filter, selection,
    // and scroll position.
    const auto revert = [this, item, &scope, &key, &s] {
        const QString truth = scope.kind == ScopeKind::App
                                  ? s.value(key).toString()
                                  : s.stationValue(key).toString();
        const bool wasPopulating = m_populating;
        m_populating = true;   // the revert must not re-enter this handler
        // Same display rule as addRow(): stored bytes verbatim unless the
        // row is masked (an editable row's text must equal stored truth).
        item->setText(item->data(kRoleSecret).toBool()
                          ? SettingsSanitizer::redactedValue(key, truth)
                          : truth);
        m_populating = wasPopulating;
    };

    // A value the browser would mask is a credential, and is never stored.
    if (SettingsSanitizer::hidesSecret(key, newValue)) {
        setStatus(QStringLiteral("%1 was NOT written — the value holds a "
                                 "credential-shaped field, and credentials "
                                 "belong in the OS keychain")
                      .arg(key),
                  true);
        revert();
        return;
    }

    if (scope.kind == ScopeKind::App) {
        s.setValue(key, newValue);
    } else {
        s.setStationValue(key, newValue);
    }
    s.save();

    // Verify from the DATABASE FILE, not the cache: a failed save() keeps the
    // change in memory for retry, so a cache re-read would report "Saved" for
    // a write that never reached disk (PR #4631 review, NF0T). This is what
    // `--config set` does, and what AGENTS.md means by checking the write
    // result — the credential-divert case is caught either way, but a genuine
    // commit failure is only visible on disk.
    QString stored;
    const bool onDisk = scope.kind == ScopeKind::App
                            ? s.readAppRowFromDisk(key, stored)
                            : s.readStationRowFromDisk(key, stored);
    if (onDisk && stored == newValue) {
        setStatus(QStringLiteral("Saved %1").arg(key), false);
    } else {
        setStatus(QStringLiteral("%1 was NOT written to the store — value "
                                 "reverted")
                      .arg(key),
                  true);
        revert();
    }
}

void SettingsBrowserDialog::onTableActivated(int row)
{
    const Scope scope = currentScope();
    if (scope.kind != ScopeKind::RadioScope) {
        return;   // app/station rows edit inline via the delegate
    }
    const QTableWidgetItem* featureItem = m_table->item(row, 0);
    if (featureItem == nullptr) {
        return;
    }
    // A double-click delivers cellActivated AND cellDoubleClicked on some
    // platforms — one viewer per gesture (PR #4631 review). Both arrive
    // before the deferred open below runs, so the flag is claimed here and
    // released by openDocumentViewer() when its modal loop ends.
    if (m_docViewerOpen) {
        return;
    }
    const QString feature = featureItem->data(kRoleKey).toString();
    const QString rawValue = featureItem->data(kRoleRawValue).toString();
    // Let QAbstractItemView finish dispatching the double-click before a
    // modal loop can delete its table. Snapshot the document, not its row.
    m_docViewerOpen = true;
    QTimer::singleShot(0, this, [this, scope, feature, rawValue] {
        openDocumentViewer(scope.family, scope.radioId, feature, rawValue);
    });
}

void SettingsBrowserDialog::openDocumentViewer(const QString& family,
                                               const QString& radioId,
                                               const QString& feature,
                                               const QString& rawValue)
{
    // m_docViewerOpen is claimed by onTableActivated() before this call is
    // deferred; it is released after exec() below.
    auto& s = AppSettings::instance();
    int schemaVersion = 0;
    const QJsonObject doc =
        s.radioFeatureExact(family, radioId, feature, &schemaVersion);

    // A row that is PRESENT but unparseable reads back as an empty object
    // through the typed API, indistinguishable from an absent row — and
    // saving over it would write {} at v0 across someone's damaged-but-
    // recoverable document. Detect it from the stored bytes and refuse to
    // edit (PR #4631 review, NF0T).
    QJsonParseError storedError{};
    const QJsonDocument storedDoc =
        QJsonDocument::fromJson(rawValue.toUtf8(), &storedError);
    // Mirror radioFeatureExact()'s OWN condition, including !isObject(): a
    // stored JSON *array* parses cleanly, so a parse-only check calls it
    // healthy while the API returns {} at version 0 — Edit enabled, Save
    // writing {} and downgrading the row's schema_version to 0, with no
    // guard downstream (setRadioFeature has no version check; the upsert
    // takes excluded.schema_version). Same threat model as the redaction
    // work: foreign, hand-edited, or older-build stores (PR #4631, NF0T).
    const bool corrupt = !rawValue.trimmed().isEmpty()
                         && (storedDoc.isNull()
                             || storedError.error != QJsonParseError::NoError
                             || !storedDoc.isObject());

    // The preview column's predicate, applied to the text shown here: the
    // stored bytes of a damaged document, else the document just read.
    const QString shownText =
        corrupt ? rawValue
                : QString::fromUtf8(QJsonDocument(doc).toJson(QJsonDocument::Compact));
    const bool hasSecret = SettingsSanitizer::documentHidesSecret(feature, shownText);
    QString displayText =
        corrupt ? rawValue : QString::fromUtf8(QJsonDocument(doc).toJson(QJsonDocument::Indented));
    if (hasSecret) {
        displayText = SettingsSanitizer::redactedDocument(feature, shownText);
        const QJsonDocument redacted = QJsonDocument::fromJson(displayText.toUtf8());
        if (!corrupt && redacted.isObject()) {
            displayText = QString::fromUtf8(redacted.toJson(QJsonDocument::Indented));
        }
    }

    const QPointer<SettingsBrowserDialog> self(this);
    const QString viewerTitle = QStringLiteral("%1 — %2 / %3").arg(
        feature, family, scopeLabelForRadioId(radioId));
    ScopedChildWidget<CanonWindow> viewerOwner(viewerTitle, this);
    QVBoxLayout* layout = nullptr;
    CanonWindow& viewer = *makeCanonSubDialog(viewerOwner, viewerTitle, &layout);
    viewer.setObjectName(QStringLiteral("settingsDocumentViewer"));
    // Return in the JSON editor is a newline, never a click.
    viewer.setReturnClicksDefault(false);

    auto* header = new QLabel(
        QStringLiteral("%1 / %2 / %3 — schema v%4%5")
            .arg(family, scopeLabelForRadioId(radioId), feature)
            .arg(schemaVersion)
            .arg(corrupt ? (hasSecret ? QStringLiteral("  ·  DOES NOT PARSE, masked — read-only")
                                      : QStringLiteral("  ·  DOES NOT PARSE — read-only"))
                 : hasSecret ? QStringLiteral("  ·  credential-shaped content masked, read-only")
                             : QString()));
    layout->addWidget(header);

    auto* text = new QPlainTextEdit;
    text->setPlainText(
        corrupt ? QStringLiteral(
                      "This document is stored but does not parse as JSON "
                      "(%1 at offset %2), so it cannot be edited here without "
                      "overwriting it.\n\nStored bytes:\n\n%3")
                      .arg(storedError.errorString())
                      .arg(storedError.offset)
                      .arg(displayText)
                : displayText);
    text->setReadOnly(true);
    text->setAccessibleName(
        QStringLiteral("%1 document contents").arg(feature));
    layout->addWidget(text, 1);

    auto* buttons = new QHBoxLayout;
    auto* editBtn = new QPushButton("Edit Raw JSON…");
    // Editing a redacted buffer would save "[REDACTED]" over the live
    // credential — documents holding one are read-only here, matching the
    // masked flat rows. (Delete stays available: a whole-document delete is
    // the sanctioned remediation for a legacy store that still carries a
    // credential-bearing document, and destroys rather than corrupts.)
    editBtn->setEnabled(m_storeWritable && !hasSecret && !corrupt);
    if (corrupt) {
        editBtn->setToolTip(
            "This document does not parse — editing here would overwrite "
            "recoverable bytes. Delete it to let the owning feature start "
            "fresh.");
    } else if (hasSecret) {
        editBtn->setToolTip(
            "This document holds credential-shaped content — edit it "
            "through the owning feature's UI, which keeps any secret in the "
            "OS keychain");
    }
    editBtn->setAccessibleDescription(editBtn->toolTip());
    auto* saveBtn = new QPushButton("Save");
    saveBtn->setEnabled(false);
    auto* closeBtn = new QPushButton("Close");
    for (QPushButton* b : {editBtn, saveBtn, closeBtn})
        b->setAutoDefault(false);
    buttons->addWidget(editBtn);
    buttons->addStretch();
    buttons->addWidget(saveBtn);
    buttons->addWidget(closeBtn);
    layout->addLayout(buttons);
    viewer.resize(620, 520);
    viewer.setMinimumSize(QSize(520, 460).expandedTo(viewer.minimumSizeHint()));
    // A separate frameless top-level: CanonWindow only moves it, and the
    // browser's own resizer does not own this window, so the viewer installs
    // its own to keep its edges draggable, as the framed QDialog's were.
    FramelessResizer::install(&viewer);

    connect(editBtn, &QPushButton::clicked, &viewer, [text, saveBtn, editBtn] {
        text->setReadOnly(false);
        saveBtn->setEnabled(true);
        editBtn->setEnabled(false);
        text->setFocus();
    });
    connect(closeBtn, &QPushButton::clicked, &viewer, &QDialog::reject);
    connect(saveBtn, &QPushButton::clicked, &viewer,
            [this, &viewer, text, family, radioId, feature, schemaVersion,
             openTimeDoc = doc] {
        QJsonParseError parseError{};
        const QJsonDocument parsed = QJsonDocument::fromJson(
            text->toPlainText().toUtf8(), &parseError);
        if (parsed.isNull() || !parsed.isObject()) {
            showNotice(
                &viewer, "Invalid JSON",
                parseError.error != QJsonParseError::NoError
                    ? QStringLiteral("Not saved — %1 at offset %2.")
                          .arg(parseError.errorString())
                          .arg(parseError.offset)
                    : QStringLiteral(
                          "Not saved — the document must be a JSON object."));
            return;
        }
        // A document this viewer would mask is a credential, never stored.
        if (SettingsSanitizer::documentHidesSecret(
                feature, QString::fromUtf8(parsed.toJson(QJsonDocument::Compact)))) {
            showNotice(&viewer, "Credential Refused",
                       QStringLiteral("Not saved — the document would hold a "
                                      "credential-shaped field. %1")
                           .arg(QString::fromUtf8(kCredentialRefusedText)));
            return;
        }
        // The store changes underneath an open viewer (features write
        // debounced). Compare CONTENT, not just the schema version: a
        // feature rewriting its document at the same version is the common
        // case by a wide margin, and a version-only check would pass it
        // through and commit the open-time buffer over the newer content —
        // a guard that reads right and checks the wrong quantity (PR #4631,
        // NF0T, same class as the cache-vs-disk finding).
        int nowVersion = 0;
        const QJsonObject nowDoc = AppSettings::instance().radioFeatureExact(
            family, radioId, feature, &nowVersion);
        if (nowVersion != schemaVersion || nowDoc != openTimeDoc) {
            showNotice(
                &viewer, "Document Changed",
                "This document was rewritten by its owning feature while the "
                "viewer was open. Nothing saved — close and re-open to edit "
                "the current version.");
            return;
        }
        if (!AppSettings::instance().setRadioFeature(
                family, radioId, feature, schemaVersion, parsed.object())) {
            showNotice(
                &viewer, "Write Refused",
                "The store refused this write (read-only session, or the "
                "stored document is from a newer version). Nothing changed.");
            return;
        }
        setStatus(QStringLiteral("Saved document %1").arg(feature), false);
        viewer.accept();
    });

    viewer.exec();
    if (!self) {
        return;
    }
    m_docViewerOpen = false;
    populateTable();
}

void SettingsBrowserDialog::addKey()
{
    const Scope scope = currentScope();
    if (scope.kind != ScopeKind::App && scope.kind != ScopeKind::Station) {
        return;
    }
    const QString scopeName = scope.kind == ScopeKind::App
                                  ? QStringLiteral("App Settings")
                                  : QStringLiteral("Station: %1").arg(
                                        AppSettings::instance().stationName());

    const QPointer<SettingsBrowserDialog> self(this);
    ScopedChildWidget<CanonWindow> dialogOwner(QStringLiteral("Add Key"), this);
    QVBoxLayout* addLayout = nullptr;
    CanonWindow& dlg = *makeCanonSubDialog(dialogOwner, QStringLiteral("Add Key"), &addLayout);
    dlg.setObjectName(QStringLiteral("settingsAddKeyDialog"));
    auto* form = new QFormLayout;
    addLayout->addLayout(form);
    auto* keyEdit = new QLineEdit;
    keyEdit->setAccessibleName("New key name");
    auto* valueEdit = new QLineEdit;
    valueEdit->setAccessibleName("New key value");
    form->addRow(new QLabel(QStringLiteral("Scope: %1").arg(scopeName)));
    form->addRow("Key:", keyEdit);
    form->addRow("Value:", valueEdit);
    // Cancel, then OK at the far right, as CanonMessageBox lays out its row.
    // OK is the default: Return in a field adds the key.
    auto* buttonRow = new QHBoxLayout;
    buttonRow->addStretch(1);
    auto* cancelBtn = new QPushButton(QStringLiteral("Cancel"));
    cancelBtn->setAutoDefault(false);
    auto* okBtn = new QPushButton(QStringLiteral("OK"));
    okBtn->setDefault(true);
    connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);
    connect(okBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
    buttonRow->addWidget(cancelBtn);
    buttonRow->addWidget(okBtn);
    addLayout->addLayout(buttonRow);
    dlg.setMinimumWidth(qMax(420, dlg.minimumSizeHint().width()));
    // The canon header's ✕ comes first in the focus chain; without this the
    // operator's first keystrokes land on it instead of the key name.
    keyEdit->setFocus();
    const int result = dlg.exec();
    if (!self || !dialogOwner || result != QDialog::Accepted) {
        return;
    }

    const QString key = keyEdit->text().trimmed();
    if (key.isEmpty()) {
        return;
    }
    auto& s = AppSettings::instance();
    // A row the browser would mask is a credential, by its name or its value.
    const QString previousValue = scope.kind == ScopeKind::App
                               ? s.value(key).toString() : s.stationValue(key).toString();
    if (SettingsSanitizer::hidesSecret(key, previousValue)
        || SettingsSanitizer::hidesSecret(key, valueEdit->text())) {
        showNotice(this, "Credential Refused", QString::fromUtf8(kCredentialRefusedText));
        return;
    }
    const bool exists = scope.kind == ScopeKind::App
                            ? s.contains(key)
                            : s.stationKeysForDiagnostics().contains(key);
    if (!exists
        && !confirmCanon(this, QStringLiteral("Create Raw Key?"),
                         QStringLiteral("Create %1 in %2?").arg(key, scopeName),
                         QStringLiteral("This writes a raw key the app may never read."),
                         QStringLiteral("Create"), CanonMessageBox::Role::Accept)) {
        return;
    }
    if (!self || !dialogOwner) {
        return;
    }
    if (scope.kind == ScopeKind::App) {
        s.setValue(key, valueEdit->text());
    } else {
        s.setStationValue(key, valueEdit->text());
    }
    s.save();
    // Same on-disk verification as the inline-edit path — "Added" must mean
    // the row reached the database, not just the cache (PR #4631 review).
    QString stored;
    const bool onDisk = scope.kind == ScopeKind::App
                            ? s.readAppRowFromDisk(key, stored)
                            : s.readStationRowFromDisk(key, stored);
    if (onDisk && stored == valueEdit->text()) {
        setStatus(QStringLiteral("Added %1").arg(key), false);
    } else {
        setStatus(QStringLiteral("%1 was NOT written to the store").arg(key),
                  true);
    }
    populateTable();
}

void SettingsBrowserDialog::deleteSelected()
{
    const QPointer<SettingsBrowserDialog> self(this);
    const Scope scope = currentScope();
    const int row = m_table->currentRow();
    if (row < 0) {
        return;
    }
    const QTableWidgetItem* keyItem = m_table->item(row, 0);
    if (keyItem == nullptr) {
        return;
    }
    const QString key = keyItem->data(kRoleKey).toString();
    auto& s = AppSettings::instance();

    QString prompt;
    switch (scope.kind) {
    case ScopeKind::App:
        prompt = QStringLiteral("Delete app setting %1?").arg(key);
        break;
    case ScopeKind::Station:
        prompt = QStringLiteral("Delete station setting %1?").arg(key);
        break;
    case ScopeKind::RadioScope:
        prompt = QStringLiteral(
                     "Delete the %1 document for %2 / %3?\n\nThe owning "
                     "feature will start from scratch — for a radio-state "
                     "document that means the radio's remembered operating "
                     "state is gone.")
                     .arg(key, scope.family, scopeLabelForRadioId(scope.radioId));
        break;
    case ScopeKind::None:
        return;
    }
    // Destructive: Cancel is the default, so Return, Esc and the ✕ delete
    // nothing (QMessageBox's Yes / No defaulted to Yes).
    const QStringList parts = prompt.split(QStringLiteral("\n\n"));
    const bool confirmed = confirmCanon(this, QStringLiteral("Delete Setting?"), parts.value(0),
                                        parts.mid(1).join(QStringLiteral("\n\n")),
                                        QStringLiteral("Delete"),
                                        CanonMessageBox::Role::Destructive);
    if (!self || !confirmed) {
        return;
    }

    switch (scope.kind) {
    case ScopeKind::App:
        s.remove(key);
        s.save();
        break;
    case ScopeKind::Station:
        s.removeStationValue(key);
        s.save();
        break;
    case ScopeKind::RadioScope:
        if (!s.removeRadioFeature(scope.family, scope.radioId, key)) {
            setStatus(QStringLiteral("Delete of %1 was refused").arg(key),
                      true);
            return;
        }
        break;
    case ScopeKind::None:
        return;
    }
    setStatus(QStringLiteral("Deleted %1").arg(key), false);
    rebuildTree();
}

void SettingsBrowserDialog::exportSanitized()
{
    const QPointer<SettingsBrowserDialog> self(this);
    const QString path = QFileDialog::getSaveFileName(
        this, "Export Sanitized Settings",
        QDir::home().filePath(QStringLiteral("AetherSDR-settings.txt")),
        "Text files (*.txt);;All files (*)");
    if (!self || path.isEmpty()) {
        return;
    }
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        setStatus(QStringLiteral("Could not write %1: %2")
                      .arg(path, file.errorString()),
                  true);
        return;
    }
    const QByteArray payload = SettingsSanitizer::dump().toUtf8();
    const bool wrote = file.write(payload) == payload.size() && file.flush();
    file.close();
    if (!wrote || file.error() != QFileDevice::NoError) {
        setStatus(QStringLiteral("Export to %1 failed: %2 — file may be "
                                 "truncated")
                      .arg(path, file.errorString()),
                  true);
        return;
    }
    setStatus(QStringLiteral("Exported sanitized dump to %1").arg(path), false);
}

void SettingsBrowserDialog::setStatus(const QString& text, bool error)
{
    m_status->setProperty("resultTone", error ? "error" : "info");
    m_status->style()->unpolish(m_status);
    m_status->style()->polish(m_status);
    m_status->setText(text);
    m_status->setVisible(!text.isEmpty());
}

void SettingsBrowserDialog::updateButtonState()
{
    const Scope scope = currentScope();
    const bool flatScope = scope.kind == ScopeKind::App
                           || scope.kind == ScopeKind::Station;
    m_addBtn->setEnabled(m_storeWritable && flatScope);

    bool deletable = false;
    const int row = m_table->currentRow();
    if (m_storeWritable && row >= 0 && scope.kind != ScopeKind::None) {
        const QTableWidgetItem* valueItem = m_table->item(row, 1);
        // A masked flat row is fully read-only here; `--config unset`
        // removes it. A whole document stays deletable even when masked.
        deletable = scope.kind == ScopeKind::RadioScope
                    || valueItem == nullptr
                    || !valueItem->data(kRoleSecret).toBool();
    }
    m_deleteBtn->setEnabled(deletable);
}

} // namespace AetherSDR

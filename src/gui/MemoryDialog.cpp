#include "MemoryDialog.h"
#include "CanonIndicators.h"
#include "CanonMessageBox.h"
#include "CanonScrollBarStyle.h"
#include "CanonTableStyle.h"
#include "FramelessResizer.h"
#include "MemoryFilterPolicy.h"
#include "MemoryCommands.h"
#include "core/MemoryCsvCompat.h"
#include "core/MemoryFieldValues.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"
#include "ScopedChildWidget.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QPushButton>
#include <QComboBox>
#include <QStyledItemDelegate>
#include <QIntValidator>
#include <QDoubleValidator>
#include <QLineEdit>
#include <QLabel>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QDebug>
#include <QProgressBar>
#include <QProgressDialog>
#include <QPointer>
#include <QShortcut>
#include <QSaveFile>
#include <QSharedPointer>
#include <QWeakPointer>
#include <QVariant>
#include <optional>
#include <QTimer>
#include <QCloseEvent>
#include <QKeyEvent>
#include <QtGlobal>

#include <functional>
#include "core/ThemeManager.h"

namespace AetherSDR {

namespace {

// A notice with one OK button, for the window's errors and results.
void showMemoryMessage(QWidget* parent, const QString& title, const QString& text)
{
    ScopedChildWidget<CanonMessageBox> boxOwner(title, text, parent);
    CanonMessageBox& box = *boxOwner.get();
    box.setDefaultButton(box.addButton(QStringLiteral("OK"), CanonMessageBox::Role::Accept));
    box.exec();
}

// Why a button is unavailable (or what it does), for the mouse and for
// screen readers alike.
void setButtonReason(QPushButton* button, const QString& reason)
{
    button->setToolTip(reason);
    button->setAccessibleDescription(reason);
}

// The window's own widgets on the canon palette; the table takes the shared
// canonTableRules() after it.
constexpr const char* kMemoryStyle = R"(
QLabel {
    background: transparent;
    color: {{color.canon.inkSoft}};
}
QLabel#memorySelectionHint {
    color: {{color.canon.muted}};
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
QLineEdit,
QComboBox {
    color: {{color.canon.ink}};
    background: {{color.canon.control}};
    border: 1px solid {{color.canon.lineHi}};
    border-radius: 4px;
    padding: 4px 6px;
    selection-background-color: {{color.canon.cyan}};
    selection-color: {{color.canon.onAccent}};
}
QLineEdit:focus,
QComboBox:focus {
    border-color: {{color.canon.aqua}};
}
QLineEdit:disabled,
QComboBox:disabled {
    color: {{color.canon.muted}};
    border-color: {{color.canon.line}};
}
QComboBox QAbstractItemView {
    color: {{color.canon.inkSoft}};
    background: {{color.canon.nested}};
    border: 1px solid {{color.canon.lineHi}};
    selection-background-color: {{color.canon.cyan}};
    selection-color: {{color.canon.onAccent}};
}
)";

// The table's selection ink and paddings, after the shared canon table rules.
// A cell editor (a field or a one-click list) takes the field rules above.
constexpr const char* kMemoryTableStyle = R"(
QTableView::item:selected {
    color: {{color.canon.ink}};
}
QTableView::item {
    padding: 2px 6px;
}
QHeaderView::section {
    padding: 5px 6px;
}
)";

class MemoryTableItem : public QTableWidgetItem {
public:
    using QTableWidgetItem::QTableWidgetItem;

    bool operator<(const QTableWidgetItem& other) const override
    {
        const QVariant lhs = data(Qt::UserRole);
        const QVariant rhs = other.data(Qt::UserRole);
        if (lhs.isValid() && rhs.isValid())
            return lhs.toDouble() < rhs.toDouble();
        return QTableWidgetItem::operator<(other);
    }
};

// Combo-box editor for constrained memory fields (Mode, Offset Dir, Tone Mode,
// Tone Value, Step, Group). For strict fields the combo is locked to the known
// values; editable fields seed common values but still accept typed input
// (validated by the radio on commit). The list pops open immediately so picking
// a value is effectively one click once the cell is being edited.
class MemoryFieldDelegate : public QStyledItemDelegate {
public:
    enum class Validator { None, Int, Double };

    MemoryFieldDelegate(std::function<QStringList()> provider,
                        bool editable,
                        Validator validator,
                        QObject* parent)
        : QStyledItemDelegate(parent),
          m_provider(std::move(provider)),
          m_editable(editable),
          m_validator(validator)
    {
    }

    QWidget* createEditor(QWidget* parent,
                          const QStyleOptionViewItem& /*option*/,
                          const QModelIndex& /*index*/) const override
    {
        auto* combo = new QComboBox(parent);
        combo->setEditable(m_editable);
        combo->setInsertPolicy(QComboBox::NoInsert);
        if (m_provider)
            combo->addItems(m_provider());
        if (m_editable && m_validator == Validator::Int) {
            combo->setValidator(new QIntValidator(combo));
        } else if (m_editable && m_validator == Validator::Double) {
            auto* dv = new QDoubleValidator(combo);
            dv->setNotation(QDoubleValidator::StandardNotation);
            dv->setLocale(QLocale::c());
            combo->setValidator(dv);
        }
        // Drop the list open right away so it reads as a one-click pick.
        QTimer::singleShot(0, combo, [combo]() {
            if (combo)
                combo->showPopup();
        });
        return combo;
    }

    void setEditorData(QWidget* editor, const QModelIndex& index) const override
    {
        auto* combo = qobject_cast<QComboBox*>(editor);
        if (!combo) {
            QStyledItemDelegate::setEditorData(editor, index);
            return;
        }
        const QString value = index.data(Qt::EditRole).toString();
        const int found = combo->findText(value, Qt::MatchFixedString);
        if (found >= 0)
            combo->setCurrentIndex(found);
        else if (m_editable)
            combo->setEditText(value);
        else {
            // Preserve an out-of-list value (e.g. a legacy/corrupt mode) so the
            // operator can see it rather than having it silently swapped.
            combo->insertItem(0, value);
            combo->setCurrentIndex(0);
        }
    }

    void setModelData(QWidget* editor,
                      QAbstractItemModel* model,
                      const QModelIndex& index) const override
    {
        auto* combo = qobject_cast<QComboBox*>(editor);
        if (!combo) {
            QStyledItemDelegate::setModelData(editor, model, index);
            return;
        }
        model->setData(index, combo->currentText().trimmed(), Qt::EditRole);
    }

private:
    std::function<QStringList()> m_provider;
    bool m_editable;
    Validator m_validator;
};

bool buildMemoryFieldUpdate(int col, const QTableWidgetItem* item, MemoryPatch& patch)
{
    if (!item) { return false; }
    const QString value = item->text();
    const auto integer = [&value](std::optional<int>& field) {
        bool ok = false;
        const int parsed = value.toInt(&ok);
        if (ok) { field = parsed; }
        return ok;
    };
    const auto number = [&value](std::optional<double>& field) {
        bool ok = false;
        const double parsed = value.toDouble(&ok);
        if (ok) { field = parsed; }
        return ok;
    };
    switch (col) {
    case 0: patch.group = value; break;
    case 1: patch.owner = value; break;
    case 2: if (!number(patch.freq)) { return false; } break;
    case 3: patch.name = value; break;
    case 4: patch.mode = value; break;
    case 5: if (!integer(patch.step)) { return false; } break;
    case 6: patch.offsetDir = value; break;
    case 7: if (!number(patch.repeaterOffset)) { return false; } break;
    case 8: patch.toneMode = value; break;
    case 9: if (!number(patch.toneValue)) { return false; } break;
    case 10: patch.squelch = item->checkState() == Qt::Checked; break;
    case 11: if (!integer(patch.squelchLevel)) { return false; } break;
    case 12: if (!integer(patch.rxFilterLow)) { return false; } break;
    case 13: if (!integer(patch.rxFilterHigh)) { return false; } break;
    case 14: if (!integer(patch.rttyMark)) { return false; } break;
    case 15: if (!integer(patch.rttyShift)) { return false; } break;
    case 16: if (!integer(patch.diglOffset)) { return false; } break;
    case 17: if (!integer(patch.diguOffset)) { return false; } break;
    default: return false;
    }
    return patch.valid();
}

QString defaultExportFilePath()
{
    const QString baseName = QString("AetherSDR_Memories_%1_v%2.csv")
        .arg(QDateTime::currentDateTime().toString("MM-dd-yy_hh_mm"))
        .arg(QCoreApplication::applicationVersion());
    return QDir::home().filePath(QString("Documents/%1").arg(baseName));
}

QList<MemoryCsvRecord> currentExportRecords(const QMap<int, MemoryEntry>& memories,
                                            const QString& filterProfile)
{
    QList<MemoryCsvRecord> records;
    for (auto it = memories.cbegin(); it != memories.cend(); ++it) {
        const MemoryEntry& memory = it.value();
        if (!filterProfile.isEmpty() && memory.group != filterProfile)
            continue;
        records << MemoryCsvCompat::fromMemoryEntry(memory);
    }

    std::sort(records.begin(), records.end(),
              [](const MemoryCsvRecord& lhs, const MemoryCsvRecord& rhs) {
        if (!qFuzzyCompare(lhs.memory.freq + 1.0, rhs.memory.freq + 1.0))
            return lhs.memory.freq < rhs.memory.freq;
        return lhs.memory.index < rhs.memory.index;
    });
    return records;
}

QString selectionHintText(bool writable)
{
    if (!writable) {
        return QStringLiteral("Tip: Double-click tunes. Shift-click selects a range; "
                              "use the Sync Memories button to refresh channels from the radio.");
    }
#if defined(Q_OS_MACOS)
    return "Tip: Double-click tunes. Click a selected cell (or F2) to edit; Tab moves between fields. Shift-click selects a range; Command-click adds or removes rows.";
#else
    return "Tip: Double-click tunes. Click a selected cell (or F2) to edit; Tab moves between fields. Shift-click selects a range; Ctrl-click adds or removes rows.";
#endif
}

QString describeMemory(const MemoryEntry& memory)
{
    const QString label = memory.name.trimmed().isEmpty()
        ? QString("Memory %1").arg(memory.index)
        : memory.name.trimmed();
    return QString("%1 (%2 MHz)").arg(label, QString::number(memory.freq, 'f', 6));
}

QString describeImportedMemory(const MemoryEntry& memory)
{
    const QString label = memory.name.trimmed();
    if (!label.isEmpty())
        return QString("%1 (%2 MHz)").arg(label, QString::number(memory.freq, 'f', 6));
    if (memory.freq > 0.0)
        return QString("%1 MHz").arg(QString::number(memory.freq, 'f', 6));
    return "Unnamed memory";
}

QString formatImportIssue(const QString& rowLabel,
                          const QString& message,
                          const QString& detail = QString())
{
    const QString normalizedDetail = detail.simplified();
    return normalizedDetail.isEmpty()
        ? QString("%1: %2").arg(rowLabel, message)
        : QString("%1: %2 (%3)").arg(rowLabel, message, normalizedDetail);
}

} // namespace

static const QStringList COLUMNS = {
    "Group", "Owner", "Frequency", "Name", "Mode", "Step",
    "Offset Dir", "Repeater Offset", "Tone Mode", "Tone Value",
    "Squelch", "Squelch Level", "RX Filter Low", "RX Filter High",
    "RTTY Mark", "RTTY Shift", "DIGL Offset", "DIGU Offset"
};

MemoryDialog::MemoryDialog(RadioModel* model, QWidget* parent)
    : CanonWindow(QStringLiteral("Memory Channels"), parent, Kind::Workspace),
      m_model(model)
{
    theme::setContainer(this, QStringLiteral("canon/memory"));
    // Size and position persist under the key it used as a PersistentDialog,
    // so saved geometry carries over; it resizes from every edge. 40 px
    // taller than before for the canon header.
    setGeometryKey(QStringLiteral("MemoryDialogGeometry"));
    resize(1000, 540);
    FramelessResizer::install(this);
    applyCanonSheet(bodyWidget(), [] {
        return QString::fromLatin1(kMemoryStyle) + canonTableRules()
             + QString::fromLatin1(kMemoryTableStyle) + canonScrollBarRules()
             + canonItemCheckRules(QStringLiteral("QTableWidget"));
    });

    auto* root = new QVBoxLayout(bodyWidget());
    root->setContentsMargins(14, 12, 14, 14);
    root->setSpacing(10);
    root->addWidget(makeCanonHeader(QStringLiteral("Memory Channels")));

    // ── Search + profile filter ──────────────────────────────────────────
    auto* filterRow = new QHBoxLayout;
    filterRow->addWidget(new QLabel("Search:"));
    m_searchEdit = new QLineEdit;
    m_searchEdit->setPlaceholderText("Type a memory name and press Enter");
    m_searchEdit->setClearButtonEnabled(true);
    m_searchEdit->setAccessibleName(QStringLiteral("Search memories"));
    m_searchEdit->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_searchEdit->installEventFilter(this);
    filterRow->addWidget(m_searchEdit, 1);
    m_filterLabel = new QLabel("Profile:");
    filterRow->addWidget(m_filterLabel);
    m_filterCombo = new QComboBox;
    m_filterCombo->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    m_filterCombo->setAccessibleName(QStringLiteral("Profile filter"));
    rebuildFilterCombo();
    filterRow->addWidget(m_filterCombo);
    root->addLayout(filterRow);

    connect(m_searchEdit, &QLineEdit::textChanged,
            this, [this](const QString&) { populateTable(); });
    connect(m_searchEdit, &QLineEdit::returnPressed,
            this, [this]() { activateMemoryRow(m_table ? m_table->currentRow() : -1); });
    connect(m_filterCombo, &QComboBox::currentIndexChanged,
            this, [this](int) {
        populateTable();
        updateSelectionActions();
    });

    // ── Table ─────────────────────────────────────────────────────────────
    m_table = new QTableWidget(0, COLUMNS.size());
    m_table->setHorizontalHeaderLabels(COLUMNS);
    m_table->setAccessibleName(QStringLiteral("Memory channels"));
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    // Cells edit in place: click a selected cell, press F2/Enter on the keyboard
    // focus, or just start typing. Double-click stays reserved for "tune", so it
    // is deliberately not an edit trigger.
    m_table->setEditTriggers(QAbstractItemView::SelectedClicked
                             | QAbstractItemView::EditKeyPressed
                             | QAbstractItemView::AnyKeyPressed);
    m_table->setTabKeyNavigation(true);
    m_table->horizontalHeader()->setStretchLastSection(true);
    m_table->verticalHeader()->setVisible(false);
    m_table->setAlternatingRowColors(true);
    m_table->setSortingEnabled(false);
    m_table->installEventFilter(this);
    m_table->viewport()->installEventFilter(this);
    auto* header = m_table->horizontalHeader();
    header->setSectionsClickable(true);
    header->setSortIndicatorShown(false);
    header->resizeSection(2, 110);
    connect(header, &QHeaderView::sectionClicked, this, [this, header](int section) {
        if (!isSortableColumn(section)) return;
        if (m_sortColumn == section)
            m_sortOrder = (m_sortOrder == Qt::AscendingOrder)
                ? Qt::DescendingOrder : Qt::AscendingOrder;
        else {
            m_sortColumn = section;
            m_sortOrder = Qt::AscendingOrder;
        }
        header->setSortIndicatorShown(true);
        header->setSortIndicator(m_sortColumn, m_sortOrder);
        m_table->sortItems(m_sortColumn, m_sortOrder);
    });

    // One-click dropdowns for the constrained columns. Strict lists for Mode,
    // Offset Dir and Tone Mode; editable (type-or-pick) lists for Step, Tone
    // Value and Group, which seed common values but still accept free input.
    using Validator = MemoryFieldDelegate::Validator;
    auto staticList = [](const QStringList& values) {
        return [values]() { return values; };
    };
    m_table->setItemDelegateForColumn(0, new MemoryFieldDelegate(
        [this]() {
            QStringList groups;
            for (const auto& m : m_model->memories()) {
                const QString g = m.group.trimmed();
                appendMemoryFilterName(groups, g);
            }
            const RadioCapabilities capabilities = m_model->backendCapabilities();
            return memoryFilterSpec(capabilities, groups,
                                    m_model->globalProfiles(),
                                    m_model->transmitModel().profileList(),
                                    m_model->usesLocalMemoryBank()).names;
        }, true, Validator::None, this));
    m_table->setItemDelegateForColumn(4, new MemoryFieldDelegate(
        staticList(MemoryFields::modes()), false, Validator::None, this));
    m_table->setItemDelegateForColumn(5, new MemoryFieldDelegate(
        staticList(MemoryFields::tuningSteps()), true, Validator::Int, this));
    m_table->setItemDelegateForColumn(6, new MemoryFieldDelegate(
        staticList(MemoryFields::offsetDirectionsDisplay()), false, Validator::None, this));
    m_table->setItemDelegateForColumn(8, new MemoryFieldDelegate(
        staticList(MemoryFields::toneModesDisplay()), false, Validator::None, this));
    m_table->setItemDelegateForColumn(9, new MemoryFieldDelegate(
        staticList(MemoryFields::ctcssTones()), true, Validator::Double, this));

    root->addWidget(m_table);
    m_selectionHintLabel = new QLabel;
    m_selectionHintLabel->setObjectName(QStringLiteral("memorySelectionHint"));
    root->addWidget(m_selectionHintLabel);
    updateEditingAvailability();

    // ── Buttons ───────────────────────────────────────────────────────────
    auto* btnRow = new QHBoxLayout;
    m_importBtn = new QPushButton("Import...");
    m_exportBtn = new QPushButton("Export...");
    m_syncBtn = new QPushButton("Sync Memories");
    m_syncStatusLabel = new QLabel;
    m_addBtn = new QPushButton("Add");
    m_selectionLabel = new QLabel("0 selected");
    m_selectBtn = new QPushButton("Tune");
    m_selectAllBtn = new QPushButton("Select All");
    m_removeBtn = new QPushButton("Remove");
    btnRow->addWidget(m_addBtn);
    btnRow->addWidget(m_selectBtn);
    btnRow->addWidget(m_selectAllBtn);
    btnRow->addWidget(m_syncBtn);
    btnRow->addWidget(m_importBtn);
    btnRow->addWidget(m_exportBtn);
    btnRow->addWidget(m_syncStatusLabel);
    btnRow->addStretch();
    btnRow->addWidget(m_selectionLabel);
    btnRow->addWidget(m_removeBtn);
    root->addLayout(btnRow);

    for (QPushButton* button : {m_addBtn, m_selectBtn, m_selectAllBtn, m_syncBtn,
                                m_importBtn, m_exportBtn, m_removeBtn}) {
        button->setAutoDefault(false);
        button->setDefault(false);
    }
    connect(m_importBtn, &QPushButton::clicked, this, &MemoryDialog::onImport);
    connect(m_exportBtn, &QPushButton::clicked, this, &MemoryDialog::onExport);
    connect(m_syncBtn, &QPushButton::clicked, this, [this]() {
        m_model->refreshMemories(m_filterCombo->currentData().toString());
    });
    connect(m_addBtn, &QPushButton::clicked, this, &MemoryDialog::onAdd);
    connect(m_selectBtn, &QPushButton::clicked, this, &MemoryDialog::onSelect);
    connect(m_selectAllBtn, &QPushButton::clicked, this, &MemoryDialog::onSelectAll);
    connect(m_removeBtn, &QPushButton::clicked, this, &MemoryDialog::onRemove);
    connect(m_table, &QTableWidget::cellDoubleClicked,
            this, [this](int row, int) { activateMemoryRow(row); });
    connect(m_table->selectionModel(), &QItemSelectionModel::selectionChanged,
            this, &MemoryDialog::updateSelectionActions);
    connect(m_table->selectionModel(), &QItemSelectionModel::currentRowChanged,
            this, [this](const QModelIndex&, const QModelIndex&) {
        updateSelectionActions();
    });
    new QShortcut(QKeySequence::Find, this, [this]() {
        if (!m_searchEdit)
            return;
        m_searchEdit->setFocus(Qt::ShortcutFocusReason);
        m_searchEdit->selectAll();
    });
    new QShortcut(QKeySequence::New, this, [this]() { onAdd(); });
    new QShortcut(QKeySequence(Qt::Key_F2), this, [this]() { editCurrentCell(); });
    new QShortcut(QKeySequence(QStringLiteral("Ctrl+E")), this, [this]() { editCurrentCell(); });
    new QShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+A")), this, [this]() { onSelectAll(); });

    // Existing local/Flex profile lists still drive their filter. Native
    // radio memories rebuild from their model-owned groups instead.
    connect(model, &RadioModel::globalProfilesChanged,
            this, &MemoryDialog::rebuildFilterCombo);
    connect(&model->transmitModel(), &TransmitModel::profileListChanged,
            this, &MemoryDialog::rebuildFilterCombo);

    // Listen for live memory updates while dialog is open
    connect(model, &RadioModel::memoryChanged,
            this, [this](int) { scheduleTableRefresh(); });
    connect(model, &RadioModel::memoryRemoved,
            this, [this](int) { scheduleTableRefresh(); });
    connect(model, &RadioModel::memoriesCleared,
            this, [this]() {
        rebuildFilterCombo();
        populateTable();
    });
    connect(model, &RadioModel::capabilitiesChanged, this,
            [this](bool, const RadioCapabilities&) {
        rebuildFilterCombo();
        updateEditingAvailability();
        updateSelectionActions();
    });
    connect(model, &RadioModel::memoryRefreshStarted, this, [this](int total) {
        m_syncInProgress = true;
        m_syncBtn->setEnabled(false);
        m_syncStatusLabel->setText(QStringLiteral("Syncing: 0/%1").arg(total));
    });
    connect(model, &RadioModel::memoryRefreshProgress, this,
            [this](int completed, int total) {
        m_syncStatusLabel->setText(
            QStringLiteral("Syncing: %1/%2").arg(completed).arg(total));
    });
    connect(model, &RadioModel::memoryRefreshFinished, this,
            [this](bool success, int completed, int total) {
        m_syncInProgress = false;
        updateSelectionActions();
        const QString finalStatus = success
            ? QStringLiteral("Synced %1 slots").arg(total)
            : QStringLiteral("Sync incomplete: %1/%2").arg(completed).arg(total);
        m_syncStatusLabel->setText(finalStatus);
        QTimer::singleShot(5000, this, [this, finalStatus]() {
            if (!m_syncInProgress && m_syncStatusLabel->text() == finalStatus) {
                m_syncStatusLabel->clear();
            }
        });
    });

    // Send edits to the radio when any cell changes
    connect(m_table, &QTableWidget::cellChanged, this, [this](int row, int col) {
        submitCellEdit(row, col);
    });
    // Double-click tunes to the selected memory.
    // Editing is explicit via the Edit button to avoid accidental cell mutations.

    // The radio doesn't support "sub memory all" or "memory list".
    // Populate from RadioModel cache (filled from status pushes during connect).
    // If cache is empty, memories may not have been pushed yet. As a fallback,
    // new memories created via Add will populate the table immediately.
    populateTable();
}

void MemoryDialog::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Escape) {
        if (m_searchEdit && !m_searchEdit->text().isEmpty()) {
            m_searchEdit->clear();
            m_searchEdit->setFocus(Qt::ShortcutFocusReason);
        } else {
            reject();
        }
        return;
    }

    CanonWindow::keyPressEvent(event);
}

bool MemoryDialog::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::KeyPress) {
        auto* keyEvent = static_cast<QKeyEvent*>(event);
        const int key = keyEvent->key();

        if ((watched == m_searchEdit || watched == m_table) && key == Qt::Key_Escape) {
            if (m_searchEdit && !m_searchEdit->text().isEmpty()) {
                m_searchEdit->clear();
                m_searchEdit->setFocus(Qt::ShortcutFocusReason);
            } else {
                reject();
            }
            return true;
        }

        if (watched == m_searchEdit) {
            if (key == Qt::Key_Up || key == Qt::Key_Down) {
                const int rowCount = m_table ? m_table->rowCount() : 0;
                if (rowCount <= 0)
                    return true;

                const int currentRow = qMax(0, m_table->currentRow());
                const int nextRow = (key == Qt::Key_Down)
                    ? qMin(currentRow + 1, rowCount - 1)
                    : qMax(currentRow - 1, 0);
                m_table->selectRow(nextRow);
                m_table->setCurrentCell(nextRow, 0);
                return true;
            }
            if (key == Qt::Key_Return || key == Qt::Key_Enter) {
                int row = m_table ? m_table->currentRow() : -1;
                if (m_table && row < 0 && m_table->rowCount() > 0) {
                    row = 0;
                    m_table->selectRow(row);
                    m_table->setCurrentCell(row, 0);
                }
                activateMemoryRow(row);
                return true;
            }
        }

        if (m_table && watched == m_table && (key == Qt::Key_Return || key == Qt::Key_Enter)) {
            // Don't intercept Enter while editing a cell — let the delegate handle it.
            // QAbstractItemView::state() is protected, so check for an active editor
            // via indexWidget on the current index instead.
            QModelIndex idx = m_table->currentIndex();
            if (selectedMemoryIndices().size() == 1
                && !m_table->indexWidget(idx)
                && !m_table->isPersistentEditorOpen(m_table->currentItem())) {
                activateMemoryRow(m_table->currentRow());
                return true;
            }
        }

        if (m_table && watched == m_table && (key == Qt::Key_Delete || key == Qt::Key_Backspace)) {
            if (!selectedMemoryIndices().isEmpty()) {
                onRemove();
                return true;
            }
        }

        if (m_table && watched == m_table && key == Qt::Key_A
            && (keyEvent->modifiers() & (Qt::ControlModifier | Qt::MetaModifier))) {
            onSelectAll();
            return true;
        }
    }

    return CanonWindow::eventFilter(watched, event);
}

void MemoryDialog::showEvent(QShowEvent* event)
{
    CanonWindow::showEvent(event);
    updateEditingAvailability();
    if (m_searchEdit)
        m_searchEdit->setFocus(Qt::OtherFocusReason);
}

void MemoryDialog::scheduleTableRefresh()
{
    if (m_tableRefreshPending) {
        return;
    }
    m_tableRefreshPending = true;
    QTimer::singleShot(50, this, [this]() {
        m_tableRefreshPending = false;
        rebuildFilterCombo();
        populateTable();
    });
}

void MemoryDialog::updateEditingAvailability()
{
    const bool writable = m_model->memoriesWritable();
    if (m_table) {
        m_table->setEditTriggers(writable
            ? QAbstractItemView::EditTriggers(QAbstractItemView::SelectedClicked
                                              | QAbstractItemView::EditKeyPressed
                                              | QAbstractItemView::AnyKeyPressed)
            : QAbstractItemView::NoEditTriggers);
    }
    if (m_selectionHintLabel) {
        m_selectionHintLabel->setText(selectionHintText(writable));
    }
}

void MemoryDialog::activateMemoryRow(int row)
{
    if (row < 0)
        return;

    auto* indexItem = m_table->item(row, 0);
    if (!indexItem)
        return;

    const int idx = indexItem->data(Qt::UserRole).toInt();
    if (m_model->memories().constFind(idx) == m_model->memories().constEnd())
        return;

    m_table->setCurrentCell(row, 0);
    focusTableOnCurrentRow();
    emit memoryActivated(idx);
}

void MemoryDialog::beginEditingMemoryName(int memoryIndex)
{
    if (!m_model->memoriesWritable())
        return;
    if (!m_table)
        return;

    for (int row = 0; row < m_table->rowCount(); ++row) {
        auto* indexItem = m_table->item(row, 0);
        auto* nameItem = m_table->item(row, 3);
        if (!indexItem || !nameItem)
            continue;
        if (indexItem->data(Qt::UserRole).toInt() != memoryIndex)
            continue;

        if (auto* selectionModel = m_table->selectionModel()) {
            selectionModel->select(
                m_table->model()->index(row, 0),
                QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        }
        m_table->setCurrentCell(row, 3, QItemSelectionModel::NoUpdate);
        m_table->scrollToItem(nameItem, QAbstractItemView::PositionAtCenter);
        m_table->setFocus(Qt::OtherFocusReason);
        updateSelectionActions();
        m_table->editItem(nameItem);
        return;
    }
}

void MemoryDialog::focusTableOnCurrentRow()
{
    if (!m_table)
        return;

    if (m_table->currentRow() < 0 && m_table->rowCount() > 0)
        m_table->setCurrentCell(0, 0, QItemSelectionModel::NoUpdate);
    m_table->setFocus(Qt::OtherFocusReason);
}

void MemoryDialog::populateTable()
{
    updateEditingAvailability();
    const QSignalBlocker blocker(m_table);
    const QSet<int> previousSelection = selectedMemoryIndices();
    const int currentMemoryIndex = (m_table->currentRow() >= 0 && m_table->item(m_table->currentRow(), 0))
        ? m_table->item(m_table->currentRow(), 0)->data(Qt::UserRole).toInt()
        : -1;
    m_table->setSortingEnabled(false);
    m_table->setRowCount(0);
    const auto& memories = m_model->memories();
    const RadioCapabilities capabilities = m_model->backendCapabilities();
    // Radio sync folds rows into the shared writable AetherSDR bank. Once
    // imported they use the same durable schema and recall path as manual/CSV
    // rows, rather than replacing the dialog with a transient radio-only view.
    const bool usesNativeMemorySchema = capabilities.family == QLatin1String("icom")
        && capabilities.persistsMemories;
    for (int column = 0; column < COLUMNS.size(); ++column) {
        m_table->horizontalHeaderItem(column)->setText(COLUMNS.at(column));
        m_table->setColumnHidden(column, false);
    }
    if (usesNativeMemorySchema) {
        const QStringList nativeHeaders{
            capabilities.memoryGroupColumnTitle, "Channel", "Frequency", "Name", "Mode", "Filter",
            "Duplex", "Repeater Offset", "Tone Mode", "TX Tone",
            "RX Tone", "Data Mode"};
        for (int column = 0; column < nativeHeaders.size(); ++column) {
            m_table->horizontalHeaderItem(column)->setText(nativeHeaders.at(column));
        }
        for (int column = nativeHeaders.size(); column < COLUMNS.size(); ++column) {
            m_table->setColumnHidden(column, true);
        }
    }
    const QString filterProfile = m_filterCombo->currentData().toString();
    const QString nameFilter = m_searchEdit ? m_searchEdit->text().trimmed() : QString();
    bool hasRows = false;

    for (auto it = memories.begin(); it != memories.end(); ++it) {
        const auto& m = it.value();

        // Apply profile filter: skip memories whose group doesn't match
        if (!filterProfile.isEmpty() && m.group != filterProfile) {
            continue;
        }
        if (!nameFilter.isEmpty() && !m.name.contains(nameFilter, Qt::CaseInsensitive)) {
            continue;
        }
        int row = m_table->rowCount();
        m_table->insertRow(row);
        hasRows = true;

        int col = 0;
        m_table->setItem(row, col++, new QTableWidgetItem(m.group));
        m_table->setItem(row, col++, new QTableWidgetItem(
            usesNativeMemorySchema ? m.channel : m.owner));
        // Show the full MHz value so the last 3 digits (Hz) are not lost.
        auto* freqItem = new MemoryTableItem(QString::number(m.freq, 'f', 6));
        freqItem->setData(Qt::UserRole, m.freq);
        m_table->setItem(row, col++, freqItem);
        m_table->setItem(row, col++, new QTableWidgetItem(m.name));
        m_table->setItem(row, col++, new QTableWidgetItem(m.mode));
        m_table->setItem(row, col++, new QTableWidgetItem(usesNativeMemorySchema
            ? QStringLiteral("FIL%1").arg(m.nativeFilter)
            : QString::number(m.step)));
        m_table->setItem(row, col++, new QTableWidgetItem(
            MemoryFields::offsetDirToDisplay(m.offsetDir)));
        m_table->setItem(row, col++, new QTableWidgetItem(
            QString::number(m.repeaterOffset, 'f', 1)));
        m_table->setItem(row, col++, new QTableWidgetItem(
            MemoryFields::toneModeToDisplay(m.toneMode)));
        m_table->setItem(row, col++, new QTableWidgetItem(
            QString::number(m.toneValue, 'f', 1)));

        if (usesNativeMemorySchema) {
            m_table->setItem(row, col++, new QTableWidgetItem(
                QString::number(m.rxToneValue, 'f', 1)));
        } else {
            // Squelch checkbox column
            auto* sqItem = new QTableWidgetItem();
            sqItem->setCheckState(m.squelch ? Qt::Checked : Qt::Unchecked);
            m_table->setItem(row, col++, sqItem);
        }

        m_table->setItem(row, col++, new QTableWidgetItem(
            usesNativeMemorySchema ? (m.dataMode ? QStringLiteral("On")
                                            : QStringLiteral("Off"))
                              : QString::number(m.squelchLevel)));
        m_table->setItem(row, col++, new QTableWidgetItem(
            QString::number(m.rxFilterLow)));
        m_table->setItem(row, col++, new QTableWidgetItem(
            QString::number(m.rxFilterHigh)));
        m_table->setItem(row, col++, new QTableWidgetItem(
            QString::number(m.rttyMark)));
        m_table->setItem(row, col++, new QTableWidgetItem(
            QString::number(m.rttyShift)));
        m_table->setItem(row, col++, new QTableWidgetItem(
            QString::number(m.diglOffset)));
        m_table->setItem(row, col++, new QTableWidgetItem(
            QString::number(m.diguOffset)));

        // Store memory index in first column's data for retrieval
        m_table->item(row, 0)->setData(Qt::UserRole, m.index);
        m_table->item(row, 0)->setData(Qt::UserRole + 1, QVariant::fromValue(m_model->memorySlotRevision(m.index)));

        // Radio-backed Icom memories are read-only in the initial support
        // phase. Flex and the local bank retain their existing edit behavior.
        // The native schema deliberately reuses columns 5, 10, and 11 for
        // Filter, RX Tone, and Data Mode. Replace these numeric roles before
        // any Icom profile ever enables canWriteMemories.
        // Squelch column (10) uses checkbox — keep it user-checkable.
        for (int c = 0; c < m_table->columnCount(); ++c) {
            auto* item = m_table->item(row, c);
            if (item && c != 10 && m_model->memoriesWritable())
                item->setFlags(item->flags() | Qt::ItemIsEditable);
            else if (item && !m_model->memoriesWritable())
                item->setFlags(item->flags() & ~Qt::ItemIsEditable
                               & ~Qt::ItemIsUserCheckable);
        }
    }

    m_table->resizeColumnsToContents();
    // resizeColumnsToContents is a couple of pixels too tight on macOS — short
    // values like "CW" elide to a single character — and it leaves the headers
    // cramped. Pad every column for breathing room (idempotent: the resize above
    // recomputes from content each time, so padding never accumulates).
    constexpr int kColumnPadding = 18;
    for (int c = 0; c < m_table->columnCount(); ++c)
        m_table->setColumnWidth(c, m_table->columnWidth(c) + kColumnPadding);

    // Measure with the TABLE's font (the theme may scale it larger than the
    // dialog's) so a dropdown column always fits its widest possible value plus
    // the cell margins and the combo arrow shown while editing.
    const QFontMetrics fm = m_table->fontMetrics();
    auto floorWidth = [this](int col, int minPx) {
        m_table->setColumnWidth(col, std::max(m_table->columnWidth(col), minPx));
    };
    auto floorForValues = [&](int col, const QStringList& values) {
        int widest = m_table->horizontalHeaderItem(col)
            ? fm.horizontalAdvance(m_table->horizontalHeaderItem(col)->text()) : 0;
        for (const QString& v : values)
            widest = std::max(widest, fm.horizontalAdvance(v));
        floorWidth(col, widest + 34); // margins + combo arrow + slack
    };
    floorWidth(2, 110);                                          // Frequency
    floorWidth(3, fm.horizontalAdvance(QString(20, QChar('M')))); // Name
    floorForValues(4, MemoryFields::modes());                    // Mode
    if (!usesNativeMemorySchema)
        floorForValues(5, MemoryFields::tuningSteps());          // Step
    floorForValues(6, MemoryFields::offsetDirectionsDisplay());  // Offset Dir
    floorForValues(8, MemoryFields::toneModesDisplay());         // Tone Mode
    floorForValues(9, MemoryFields::ctcssTones());               // Tone Value
    auto* tableHeader = m_table->horizontalHeader();
    for (int column = 0; column < COLUMNS.size(); ++column) {
        tableHeader->setSectionResizeMode(column, QHeaderView::Interactive);
    }
    tableHeader->setStretchLastSection(!usesNativeMemorySchema);
    if (usesNativeMemorySchema) {
        // Data Mode is the last visible IC-9700 field, but it is a tiny flag —
        // stretching the last section made it consume the entire remainder of
        // a wide persisted dialog. Let the human-readable Name field absorb
        // spare width and keep every protocol field content-sized.
        tableHeader->setSectionResizeMode(3, QHeaderView::Stretch);
    }
    if (isSortableColumn(m_sortColumn)) {
        tableHeader->setSortIndicatorShown(true);
        tableHeader->setSortIndicator(m_sortColumn, m_sortOrder);
        m_table->sortItems(m_sortColumn, m_sortOrder);
    }
    m_table->setSortingEnabled(isSortableColumn(m_sortColumn));

    if (hasRows) {
        bool restoredSelection = false;
        int currentRow = -1;
        int firstSelectedRow = -1;
        for (int row = 0; row < m_table->rowCount(); ++row) {
            auto* item = m_table->item(row, 0);
            if (!item)
                continue;

            const int memoryIndex = item->data(Qt::UserRole).toInt();
            if (previousSelection.contains(memoryIndex)) {
                m_table->selectionModel()->select(
                    m_table->model()->index(row, 0),
                    QItemSelectionModel::Select | QItemSelectionModel::Rows);
                restoredSelection = true;
                if (firstSelectedRow < 0)
                    firstSelectedRow = row;
            }
            if (memoryIndex == currentMemoryIndex)
                currentRow = row;
        }

        if (!restoredSelection) {
            currentRow = currentRow >= 0 ? currentRow : 0;
            m_table->selectRow(currentRow);
        } else if (currentRow < 0) {
            currentRow = firstSelectedRow;
        }

        if (currentRow >= 0)
            m_table->setCurrentCell(currentRow, 0, QItemSelectionModel::NoUpdate);
    }

    updateSelectionActions();

    if (m_pendingEditMemoryIndex >= 0 && m_pendingEditRetries > 0) {
        const int pendingMemoryIndex = m_pendingEditMemoryIndex;
        --m_pendingEditRetries;
        QTimer::singleShot(0, this, [this, pendingMemoryIndex]() {
            beginEditingMemoryName(pendingMemoryIndex);
        });
        if (m_pendingEditRetries == 0)
            m_pendingEditMemoryIndex = -1;
    }
}

bool MemoryDialog::isSortableColumn(int column) const
{
    return column == 2 || column == 3 || column == 4;
}

void MemoryDialog::submitCellEdit(int row, int col)
{
    if (!m_model->memoriesWritable())
        return;
    auto* indexItem = m_table->item(row, 0);
    auto* item = m_table->item(row, col);
    if (!indexItem || !item)
        return;

    MemoryPatch patch;
    if (!buildMemoryFieldUpdate(col, item, patch)) {
        populateTable();
        return;
    }

    const int memIdx = indexItem->data(Qt::UserRole).toInt();
    if (col == 3 && memIdx == m_pendingEditMemoryIndex) {
        m_pendingEditMemoryIndex = -1;
        m_pendingEditRetries = 0;
    }
    RadioModel* const model = m_model;
    const QPointer<MemoryDialog> dialogGuard(this);
    MemoryRequest request{MemoryRequest::Action::Update, memIdx, patch};
    request.expectedRevision = indexItem->data(Qt::UserRole + 1).toULongLong();
    model->requestMemory(request, this,
        [dialogGuard](const RadioControlReply& result) {
        if (result.kind != RadioControlReply::Kind::Accepted && dialogGuard) {
            dialogGuard->populateTable();
        }
    });
}

void MemoryDialog::onAdd()
{
    if (!m_model->memoriesWritable())
        return;
    const auto slices = m_model->slices();
    if (slices.isEmpty())
        return;

    SliceModel* active = nullptr;
    for (auto* candidate : slices) {
        if (candidate && candidate->isActive()) {
            active = candidate;
            break;
        }
    }
    if (!active)
        active = slices.first();
    if (!active)
        return;

    createMemoryFromSlice(m_model, active, QString(), this,
        [this](int code, const QString&, int memoryIndex) {
        if (code != 0 || memoryIndex < 0)
            return;

        m_pendingEditMemoryIndex = memoryIndex;
        m_pendingEditRetries = 3;
        populateTable();
    });
}

void MemoryDialog::onExport()
{
    const QPointer<MemoryDialog> self(this);
    const QPointer<RadioModel> modelGuard(m_model);
    const QString filterProfile = m_filterCombo->currentData().toString();
    const QList<MemoryCsvRecord> records =
        currentExportRecords(m_model->memories(), filterProfile);

    if (records.isEmpty()) {
        showMemoryMessage(this, "Export Memories",
                                 filterProfile.isEmpty()
                                     ? "There are no memories to export."
                                     : "There are no memories in the current filter to export.");
        return;
    }

    const QString path = QFileDialog::getSaveFileName(
        this,
        "Export Memories",
        defaultExportFilePath(),
        "CSV Files (*.csv)");
    if (!self || !modelGuard || self->m_model != modelGuard.data() || path.isEmpty()) {
        return;
    }

    const QByteArray csv = MemoryCsvCompat::serialize(records);
    const MemoryCsvParseResult validation = MemoryCsvCompat::parse(csv);
    if (!validation.ok()) {
        showMemoryMessage(this, "Export Memories",
                             QString("The generated SmartSDR CSV failed validation:\n%1")
                                 .arg(validation.errors.join('\n')));
        return;
    }

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        showMemoryMessage(this, "Export Memories",
                             QString("Couldn't open %1 for writing.")
                                 .arg(QDir::toNativeSeparators(path)));
        return;
    }

    if (file.write(csv) != csv.size()) {
        showMemoryMessage(this, "Export Memories",
                             QString("Couldn't write the SmartSDR CSV to %1.")
                                 .arg(QDir::toNativeSeparators(path)));
        return;
    }

    if (!file.commit()) {
        showMemoryMessage(this, "Export Memories",
                             QString("Couldn't save %1.")
                                 .arg(QDir::toNativeSeparators(path)));
        return;
    }

    showMemoryMessage(this, "Export Memories",
                             QString("Exported %1 memories to %2.")
                                 .arg(records.size())
                                 .arg(QDir::toNativeSeparators(QFileInfo(path).fileName())));
}

void MemoryDialog::onImport()
{
    if (!m_model->memoriesWritable())
        return;
    const QPointer<MemoryDialog> self(this);
    const QPointer<RadioModel> modelGuard(m_model);
    const RadioControlSession session = m_model->controlSession();
    const bool localStore = m_model->usesLocalMemoryBank();
    const QString path = QFileDialog::getOpenFileName(
        this,
        "Import Memories",
        QDir::home().filePath("Documents"),
        "CSV Files (*.csv)");
    if (!self || !modelGuard || self->m_model != modelGuard.data() || path.isEmpty()
        || modelGuard->controlSession() != session || modelGuard->usesLocalMemoryBank() != localStore) {
        return;
    }

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        showMemoryMessage(this, "Import Memories",
                             QString("Couldn't open %1 for reading.")
                                 .arg(QDir::toNativeSeparators(path)));
        return;
    }

    const MemoryCsvParseResult parsed = MemoryCsvCompat::parse(file.readAll());
    startImport(parsed, QFileInfo(path).fileName(), session, localStore);
}

void MemoryDialog::startImport(const MemoryCsvParseResult& parsed, const QString& fileName,
                               const RadioControlSession& session, bool localStore)
{

    struct ImportState {
        QList<MemoryCsvRecord> records;
        QStringList issues;
        QString fileName;
        MemoryCsvFormat format{MemoryCsvFormat::Unknown};
        int nextRecord{0};
        int processedCount{0};
        int importedCount{0};
    };

    const auto state = QSharedPointer<ImportState>::create();
    state->records = parsed.records;
    state->issues = parsed.errors;
    state->fileName = fileName;
    state->format = parsed.format;

    const QPointer<MemoryDialog> dialogGuard(this);
    auto showSummary = [dialogGuard, state]() {
        if (!dialogGuard) {
            return;
        }

        dialogGuard->populateTable();

        ScopedChildWidget<CanonMessageBox> summaryOwner(
            QStringLiteral("Import Memories"),
            QString("Imported %1 %2 from %3 (%4 format).")
                .arg(state->importedCount)
                .arg(state->importedCount == 1 ? "record" : "records")
                .arg(state->fileName)
                .arg(MemoryCsvCompat::formatName(state->format)),
            dialogGuard.data());
        CanonMessageBox& summary = *summaryOwner.get();
        if (!state->issues.isEmpty()) {
            summary.setInformativeText(
                QString("%1 %2 skipped or couldn't be imported:")
                    .arg(state->issues.size())
                    .arg(state->issues.size() == 1 ? "row was" : "rows were"));
            summary.setDetailedText(state->issues.join('\n'));
        }
        summary.setDefaultButton(summary.addButton(QStringLiteral("OK"),
                                                   CanonMessageBox::Role::Accept));
        summary.exec();
        if (dialogGuard && summaryOwner)
            dialogGuard->focusTableOnCurrentRow();
    };

    if (state->records.isEmpty()) {
        showSummary();
        return;
    }

    auto* progressDialog = new QProgressDialog(
        QString("Importing 0 of %1 memories...").arg(state->records.size()),
        QString(), 0, state->records.size(), this);
    auto* progressBar = new QProgressBar(progressDialog);
    progressBar->setTextVisible(false);
    progressDialog->setBar(progressBar);
    progressDialog->setWindowTitle("Import Memories");
    progressDialog->setWindowModality(Qt::WindowModal);
    progressDialog->setMinimumDuration(0);
    progressDialog->setAutoClose(false);
    progressDialog->setAutoReset(false);
    progressDialog->setCancelButton(nullptr);
    progressDialog->setWindowFlag(Qt::WindowCloseButtonHint, false);
    progressDialog->setMinimumWidth(420);
    progressDialog->setValue(0);
    progressDialog->show();

    const QPointer<RadioModel> model(m_model);
    const QPointer<QProgressDialog> progressGuard(progressDialog);
    auto advanceProgress = [state, progressGuard]() {
        ++state->processedCount;
        if (progressGuard)
            progressGuard->setValue(state->processedCount);
    };
    const auto runNext = QSharedPointer<std::function<void()>>::create();
    const QWeakPointer<std::function<void()>> weakNext(runNext);
    *runNext = [model, session, localStore, dialogGuard, state, weakNext, showSummary, progressGuard, advanceProgress]() {
        const auto runNext = weakNext.toStrongRef();
        if (!dialogGuard || !model || !runNext) {
            return;
        }
        if (model->controlSession() != session || model->usesLocalMemoryBank() != localStore) {
            for (int row = state->nextRecord; row < state->records.size(); ++row) {
                state->issues << formatImportIssue(describeImportedMemory(state->records.at(row).memory),
                    "not attempted because the original memory session ended", {});
            }
            state->nextRecord = state->records.size();
        }

        if (state->nextRecord >= state->records.size()) {
            if (progressGuard) {
                progressGuard->setValue(progressGuard->maximum());
                progressGuard->close();
            }
            showSummary();
            return;
        }

        const MemoryCsvRecord record = state->records.at(state->nextRecord++);
        const QString rowLabel = describeImportedMemory(record.memory);
        const MemoryEntry entry = record.memory;
        if (progressGuard) {
            const int currentRecord = state->processedCount + 1;
            const int percent = state->records.isEmpty()
                ? 0
                : qRound((double(currentRecord) * 100.0) / double(state->records.size()));
            const QString percentText = QString::number(percent) + QLatin1Char('%');
            progressGuard->setLabelText(
                QString("Importing %1 of %2 memories (%3)...\n\n%4")
                    .arg(currentRecord)
                    .arg(state->records.size())
                    .arg(percentText)
                    .arg(rowLabel));
        }

        model->createMemory(entry, dialogGuard,
            [model, dialogGuard, session, localStore, state, runNext, rowLabel, advanceProgress]
            (const RadioControlReply& result, int) {
            if (!model || !dialogGuard) { return; }
            if (result.kind == RadioControlReply::Kind::Accepted) {
                ++state->importedCount;
            } else {
                state->issues << formatImportIssue(rowLabel, "couldn't import memory", result.message);
            }
            if (result.kind == RadioControlReply::Kind::Cancelled || result.code == -1
                || model->controlSession() != session || model->usesLocalMemoryBank() != localStore) {
                for (int row = state->nextRecord; row < state->records.size(); ++row) {
                    state->issues << formatImportIssue(describeImportedMemory(state->records.at(row).memory),
                        "not attempted because the original operation stopped", {});
                }
                state->nextRecord = state->records.size();
            }
            advanceProgress();
            QTimer::singleShot(0, dialogGuard, [runNext] { (*runNext)(); });
        }, session);
    };

    (*runNext)();
}

void MemoryDialog::onSelect()
{
    if (selectedMemoryIndices().size() != 1)
        return;

    activateMemoryRow(m_table->currentRow());
}

void MemoryDialog::editCurrentCell()
{
    if (!m_table || !m_model->memoriesWritable())
        return;

    const QModelIndex current = m_table->currentIndex();
    if (!current.isValid()) {
        if (m_table->rowCount() <= 0)
            return;
        m_table->setCurrentCell(0, 0);
    }
    if (auto* item = m_table->currentItem())
        m_table->editItem(item);
}

void MemoryDialog::onSelectAll()
{
    if (!m_table || m_table->rowCount() <= 0)
        return;

    m_table->selectAll();
    if (m_table->currentRow() < 0)
        m_table->setCurrentCell(0, 0, QItemSelectionModel::NoUpdate);
    focusTableOnCurrentRow();
    updateSelectionActions();
}

void MemoryDialog::onRemove()
{
    if (!m_model->memoriesWritable())
        return;
    const QSet<int> selectedIndices = selectedMemoryIndices();
    if (selectedIndices.isEmpty())
        return;

    QList<int> indices = selectedIndices.values();
    std::sort(indices.begin(), indices.end());

    QStringList memoryDescriptions;
    memoryDescriptions.reserve(indices.size());
    for (int idx : indices) {
        const auto it = m_model->memories().constFind(idx);
        memoryDescriptions << (it != m_model->memories().constEnd()
            ? describeMemory(it.value())
            : QString("Memory %1").arg(idx));
    }

    const QPointer<MemoryDialog> dialogGuard(this);
    const QPointer<RadioModel> modelGuard(m_model);
    const RadioControlSession session = m_model->controlSession();
    QMap<int, quint64> revisions;
    for (const int index : indices) { revisions.insert(index, m_model->memorySlotRevision(index)); }
    ScopedChildWidget<CanonMessageBox> confirmOwner(
        indices.size() == 1 ? QStringLiteral("Delete Memory") : QStringLiteral("Delete Memories"),
        indices.size() == 1
            ? QString("Delete %1?").arg(memoryDescriptions.value(0, "the selected memory"))
            : QString("Delete %1 selected memories?").arg(indices.size()),
        this);
    CanonMessageBox& confirm = *confirmOwner.get();
    confirm.setInformativeText("This can't be undone.");
    if (memoryDescriptions.size() > 1)
        confirm.setDetailedText(memoryDescriptions.join('\n'));
    confirm.setDefaultButton(confirm.addButton(QStringLiteral("Cancel"),
                                               CanonMessageBox::Role::Reject));
    QPushButton* deleteButton =
        confirm.addButton(QStringLiteral("Delete"), CanonMessageBox::Role::Destructive);
    confirm.exec();
    if (!dialogGuard || !modelGuard || dialogGuard->m_model != modelGuard.data() || !confirmOwner
        || modelGuard->controlSession() != session) {
        return;
    }
    if (confirm.clickedButton() != deleteButton) {
        dialogGuard->focusTableOnCurrentRow();
        return;
    }

    const QPointer<RadioModel> model(modelGuard);
    struct RemovalState {
        QList<int> indices;
        QStringList descriptions;
        int nextIndex{0};
        int processedCount{0};
        int failed{0};
        QStringList failedDescriptions;
    };
    const auto state = QSharedPointer<RemovalState>::create();
    state->indices = indices;
    state->descriptions = memoryDescriptions;

    auto* progressDialog = new QProgressDialog(
        QString("Deleting 0 of %1 memories...").arg(indices.size()),
        QString(), 0, indices.size(), this);
    auto* progressBar = new QProgressBar(progressDialog);
    progressBar->setTextVisible(false);
    progressDialog->setBar(progressBar);
    progressDialog->setWindowTitle(indices.size() == 1 ? "Delete Memory" : "Delete Memories");
    progressDialog->setWindowModality(Qt::WindowModal);
    progressDialog->setMinimumDuration(0);
    progressDialog->setAutoClose(false);
    progressDialog->setAutoReset(false);
    progressDialog->setCancelButton(nullptr);
    progressDialog->setWindowFlag(Qt::WindowCloseButtonHint, false);
    progressDialog->setMinimumWidth(420);
    progressDialog->setValue(0);
    progressDialog->show();

    const QPointer<QProgressDialog> progressGuard(progressDialog);
    auto advanceProgress = [state, progressGuard]() {
        ++state->processedCount;
        if (progressGuard)
            progressGuard->setValue(state->processedCount);
    };

    const auto runNext = QSharedPointer<std::function<void()>>::create();
    const QWeakPointer<std::function<void()>> weakNext(runNext);
    *runNext = [model, session, revisions, dialogGuard, state, weakNext, progressGuard, advanceProgress]() {
        const auto runNext = weakNext.toStrongRef();
        if (!dialogGuard || !model || !runNext) {
            return;
        }
        if (model->controlSession() != session) {
            state->failed += state->indices.size() - state->nextIndex;
            state->failedDescriptions << QStringLiteral("Original memory session ended.");
            state->nextIndex = state->indices.size();
        }

        if (state->nextIndex >= state->indices.size()) {
            if (progressGuard) {
                progressGuard->setValue(progressGuard->maximum());
                progressGuard->close();
            }
            dialogGuard->populateTable();
            if (state->failed > 0) {
                ScopedChildWidget<CanonMessageBox> failureOwner(
                    state->failed == 1 ? QStringLiteral("Delete Memory")
                                       : QStringLiteral("Delete Memories"),
                    state->failed == 1
                        ? QString("Couldn't delete %1.").arg(state->failedDescriptions.value(0))
                        : QString("Couldn't delete %1 memories.").arg(state->failed),
                    dialogGuard.data());
                CanonMessageBox& failure = *failureOwner.get();
                if (state->failedDescriptions.size() > 1)
                    failure.setDetailedText(state->failedDescriptions.join('\n'));
                failure.setDefaultButton(failure.addButton(QStringLiteral("OK"),
                                                           CanonMessageBox::Role::Accept));
                failure.exec();
                if (!dialogGuard || !failureOwner) {
                    return;
                }
            }
            dialogGuard->focusTableOnCurrentRow();
            return;
        }

        const int idx = state->indices.at(state->nextIndex);
        const QString description = state->descriptions.value(
            state->nextIndex, QString("Memory %1").arg(idx));
        ++state->nextIndex;

        if (progressGuard) {
            const int currentRecord = state->processedCount + 1;
            const int percent = state->indices.isEmpty()
                ? 0
                : qRound((double(currentRecord) * 100.0) / double(state->indices.size()));
            const QString percentText = QString::number(percent) + QLatin1Char('%');
            progressGuard->setLabelText(
                QString("Deleting %1 of %2 memories (%3)...\n\n%4")
                    .arg(currentRecord)
                    .arg(state->indices.size())
                    .arg(percentText)
                    .arg(description));
        }

        MemoryRequest request{MemoryRequest::Action::Remove, idx, {}};
        request.expectedRevision = revisions.value(idx);
        model->requestMemory(request, dialogGuard,
            [model, dialogGuard, session, description, state, runNext, advanceProgress]
            (const RadioControlReply& result) {
            if (!model || !dialogGuard) { return; }
            if (result.kind != RadioControlReply::Kind::Accepted) {
                ++state->failed;
                state->failedDescriptions << description;
            }
            if (result.kind == RadioControlReply::Kind::Cancelled || result.code == -1
                || model->controlSession() != session) {
                state->failed += state->indices.size() - state->nextIndex;
                for (int row = state->nextIndex; row < state->indices.size(); ++row) {
                    state->failedDescriptions << state->descriptions.value(row)
                        + QStringLiteral(" (not attempted because the original operation stopped)");
                }
                state->nextIndex = state->indices.size();
            }
            advanceProgress();
            QTimer::singleShot(0, dialogGuard, [runNext] { (*runNext)(); });
        }, session);
    };

    (*runNext)();
}

void MemoryDialog::rebuildFilterCombo()
{
    const QSignalBlocker blocker(m_filterCombo);
    const QString previous = m_filterCombo->currentData().toString();
    m_filterCombo->clear();

    // "All" shows every memory regardless of group
    m_filterCombo->addItem("All Memories", QString());

    QStringList storedGroups;
    for (const MemoryEntry& memory : m_model->memories()) {
        appendMemoryFilterName(storedGroups, memory.group);
    }
    const RadioCapabilities capabilities = m_model->backendCapabilities();
    const MemoryFilterSpec filterSpec = memoryFilterSpec(
        capabilities, storedGroups, m_model->globalProfiles(),
        m_model->transmitModel().profileList(), m_model->usesLocalMemoryBank());
    m_filterLabel->setText(filterSpec.label);

    for (const QString& name : filterSpec.names) {
        m_filterCombo->addItem(name, name);
    }

    // Restore previous selection if still present
    int idx = m_filterCombo->findData(previous);
    if (idx >= 0) {
        m_filterCombo->setCurrentIndex(idx);
    }
}

QSet<int> MemoryDialog::selectedMemoryIndices() const
{
    QSet<int> indices;
    if (!m_table || !m_table->selectionModel())
        return indices;

    const QModelIndexList rows = m_table->selectionModel()->selectedRows(0);
    for (const QModelIndex& row : rows)
        indices.insert(row.data(Qt::UserRole).toInt());
    return indices;
}

void MemoryDialog::updateSelectionActions()
{
    const int selectedCount = selectedMemoryIndices().size();
    const int visibleCount = m_table ? m_table->rowCount() : 0;
    if (m_selectionLabel) {
        m_selectionLabel->setText(QString("%1 of %2 selected").arg(selectedCount).arg(visibleCount));
    }
    if (m_selectBtn) {
        bool recallable = false;
        bool needsConnection = false;
        if (selectedCount == 1) {
            const int index = *selectedMemoryIndices().constBegin();
            const auto memory = m_model->memories().constFind(index);
            recallable = memory != m_model->memories().constEnd() && memory->recallable;
            needsConnection = recallable && memory->nativeFilter > 0 && !m_model->isConnected();
        }
        m_selectBtn->setEnabled(selectedCount == 1 && recallable && !needsConnection);
        setButtonReason(m_selectBtn, needsConnection
            ? "Connect to a radio before recalling a synced native memory."
            : selectedCount == 1 && !recallable
            ? "Split, reverse-split, DV, and DD memories are display-only."
            : (selectedCount == 1 ? QString()
                                  : "Tune is available when exactly one memory is highlighted."));
    }
    if (m_selectAllBtn) {
        m_selectAllBtn->setEnabled(visibleCount > 0 && selectedCount < visibleCount);
        setButtonReason(m_selectAllBtn, visibleCount > 0
            ? "Select every memory in the current search/filter result."
            : QString());
    }
    if (m_removeBtn) {
        m_removeBtn->setEnabled(m_model->memoriesWritable() && selectedCount > 0);
        m_removeBtn->setText(selectedCount > 1 ? "Remove Selected" : "Remove");
        setButtonReason(m_removeBtn,
                        !m_model->memoriesWritable()
                            ? QStringLiteral("Radio memories are read-only in this version.")
                            : selectedCount == 0
                            ? QStringLiteral("Select one or more memories to remove.")
                            : QString());
    }
    const bool writable = m_model->memoriesWritable();
    if (m_addBtn) {
        m_addBtn->setEnabled(writable);
        setButtonReason(m_addBtn, writable ? QString()
                                     : "Radio memories are read-only in this version.");
    }
    if (m_importBtn) {
        m_importBtn->setEnabled(writable);
        setButtonReason(m_importBtn, writable ? QString()
                                        : "Writing radio memories is not available yet.");
    }
    if (m_exportBtn) {
        m_exportBtn->setEnabled(!m_model->memories().isEmpty());
        setButtonReason(m_exportBtn, QStringLiteral("Export the displayed memories to CSV."));
    }
    if (m_syncBtn) {
        const bool refreshable = m_model->memoriesRefreshable();
        const RadioCapabilities capabilities = m_model->backendCapabilities();
        const bool hasRequiredGroup = memoryRefreshSelectionValid(
            capabilities, m_filterCombo->currentData().toString());
        m_syncBtn->setVisible(refreshable);
        m_syncBtn->setEnabled(refreshable && hasRequiredGroup && !m_syncInProgress);
        setButtonReason(m_syncBtn, hasRequiredGroup
            ? QStringLiteral("Read the current memory channels from the radio.")
            : QStringLiteral("Choose an IC-705 memory group before reading."));
    }
}

} // namespace AetherSDR

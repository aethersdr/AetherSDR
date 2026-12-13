#pragma once

#include "CanonWindow.h"
#include "models/NetEntry.h"

#include <QList>

#include <QDateTime>
#include <functional>

class QPushButton;
class QLabel;
class QTableWidget;

namespace AetherSDR {

class NetScheduleService;

// Personal net-schedule manager. Mirrors MemoryDialog's table + button-row
// layout and its import/export affordances, but the rows are recurring nets
// (recurrence rule + reminder + tuning preset) persisted client-side as JSON,
// not radio memory slots.
//
// Edits carry the revision captured when the editor opened.
// Tune Now remains a separate, explicit operator action.
//
// A CanonWindow workspace (style guide, RFC #6226), like AetherRX and AetherTX:
// always frameless, so MainWindow creates it directly rather than through
// showOrRaisePersistent().
class NetSchedulerDialog : public CanonWindow {
    Q_OBJECT

public:
    // capture: returns the current VFO state as a tuning preset (freq/mode/
    // filter/tone) so a net can be seeded from "what I'm listening to now".
    // Returns a freq<=0 MemoryEntry when no slice is available.
    using CaptureFn = std::function<MemoryEntry()>;

    explicit NetSchedulerDialog(NetScheduleService& service, CaptureFn capture,
                                QWidget* parent = nullptr);

    QList<NetEntry> entries() const;
    void selectReminder(const QString& id, const QDateTime& occurrence = {});

Q_SIGNALS:
    void tuneRequested(const AetherSDR::NetEntry& entry);

private:
    void populateTable();
    void updateMinimumSize();
    void updateButtons();
    int selectedRow() const;
    bool writeEntry(const QString& action, const NetEntry& entry);

    void onAdd();
    void onEdit();
    void onRemove();
    void onToggleEnabled();
    void onTuneNow();
    void onImport();
    void onExport();

    NetScheduleService& m_service;
    QLabel* m_source{nullptr};
    QDateTime m_selectedOccurrence;
    CaptureFn m_capture;
    QTableWidget* m_table{nullptr};
    QPushButton* m_editBtn{nullptr};
    QPushButton* m_removeBtn{nullptr};
    QPushButton* m_toggleBtn{nullptr};
    QPushButton* m_tuneBtn{nullptr};
};

} // namespace AetherSDR

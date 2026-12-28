#pragma once

#ifdef HAVE_MIDI

#include "CanonWindow.h"

#include <QTableWidget>
#include <QComboBox>
#include <QLabel>
#include <QPushButton>

namespace AetherSDR {

class MidiControlManager;
struct MidiBinding;

// MIDI Mapping dialog — dedicated settings window for configuring MIDI
// controller bindings. Opened from Settings → Controllers → MIDI Mapping.
// Shows device selector, binding table with Learn mode, and profile
// save/load. All bindings stored in ~/.config/AetherSDR/midi.settings.
// A canon workspace (RFC #6226, #7040) for the MIDI device, the parameter
// bindings and their profiles.
class MidiMappingDialog : public CanonWindow {
    Q_OBJECT

public:
    explicit MidiMappingDialog(MidiControlManager* manager, QWidget* parent = nullptr);

protected:
    // Re-enumerate on show in case a retained instance was hidden while the
    // device list changed. Normal MainWindow close deletes the dialog via
    // WA_DeleteOnClose; the next open constructs a fresh instance.
    void showEvent(QShowEvent* event) override;
    // Every close path ends in a hide (Esc and Ctrl+W send no close event):
    // a Learn still armed then would capture the next controller message
    // with no window left to save it. A minimise or app-hide does not.
    void hideEvent(QHideEvent* event) override;

private:
    // Repopulates m_portCombo from a live enumeration, carrying each port's
    // NAME in Qt::UserRole item data and reselecting by that name rather than
    // by row.  Safe to call repeatedly.
    void refreshPortList();
    // Opens the port the combo currently NAMES, resolving that name against a
    // fresh enumeration at click time.  Returns false (and reports why) when
    // the named port is no longer there.
    bool connectToSelectedPort();
    void setPortStatus(const QString& text, const QString& colorToken);
    // A canon notice with one OK button; `details`, if any, in its list.
    void showNotice(const QString& title, const QString& text,
                    const QString& informative = {}, const QString& details = {});
    bool saveCurrentBindings();
    void updateSaveWarning();
    void showUnsavedNotice(const QString& consequence);
    void refreshBindingTable();
    void refreshProfileList();
    // Manual add/edit form (#4760). One form serves both the "Manual…" button
    // (existing == nullptr) and the per-row edit button (existing == the row's
    // current binding). Commits through the same addBinding()/save path as Learn.
    void openManualEditor(const QString& paramId, const MidiBinding* existing);
    // Profile file import/export (#4888). Import accepts the native
    // <MidiProfile> XML or a SmartSDR iOS/Mac ".map" (auto-detected), stores
    // a new profile (suffix on name collision) and selects it in the combo;
    // Export writes the current bindings as a shareable profile XML.
    void importProfileFromFile();
    void exportProfileToFile();

    MidiControlManager* m_manager;

    QComboBox*    m_portCombo;
    QPushButton*  m_connectBtn;
    QLabel*       m_statusLabel;
    QLabel*       m_activityLabel;
    QLabel*       m_saveWarning;
    QTableWidget* m_bindingTable;
    QComboBox*    m_paramCombo;
    QComboBox*    m_categoryCombo;
    QComboBox*    m_profileCombo;
    bool          m_savesBlockedNoticeShown{false};
};

} // namespace AetherSDR

#endif // HAVE_MIDI

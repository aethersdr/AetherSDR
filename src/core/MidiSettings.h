#pragma once

#ifdef HAVE_MIDI

#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>
#include "MidiControlManager.h"

namespace AetherSDR {

// Result of importing a profile file. Import policy: import what maps,
// name what doesn't, never silently drop — every row that cannot become a
// binding is either a named skip (the file parsed, that row has no target
// here) or a file-level error (nothing was written).
struct MidiImportResult {
    int importedCount{0};
    QString profileName;             // store name the profile was saved under
    QStringList skippedUnknownParam; // functions/params with no target here
    QStringList skippedBadType;      // out-of-range type/channel/number rows
    QStringList duplicates;          // rows dropped as later duplicates
    QStringList errors;              // file-level problems; nothing written
    bool ok() const { return errors.isEmpty(); }
};

struct MidiExportResult {
    int exportedCount{0};
    QString error;
    bool ok() const { return error.isEmpty(); }
};

// Dedicated settings file for MIDI controller configuration.
// Stored at ~/.config/AetherSDR/midi.settings (XML format).
// Keeps MIDI bindings, device preferences, and profiles separate
// from the main AetherSDR.settings file.
class MidiSettings {
public:
    static MidiSettings& instance();

    // Load/save the default settings file. Saves replace the file atomically
    // and return false on open, serialization, or commit failure. Preference
    // saves also refuse to replace existing bindings after a read/parse failure.
    void load();
    bool save();

    // Binding saves use the same atomic write and failure reporting. (#5160)
    QVector<MidiBinding> loadBindings() const;
    bool saveBindings(const QVector<MidiBinding>& bindings);

    // Startup hydration. Returns the bindings that could be read. When an
    // existing midi.settings cannot be read or parsed, every save() and
    // saveBindings() after it is refused, so the damaged file stays on disk
    // for the operator to restore instead of being replaced by the partial
    // set. Each call re-evaluates the file; the app calls it once. (#6683)
    QVector<MidiBinding> loadStartupBindings();
    bool savesBlocked() const { return m_savesBlocked; }
    bool hasUnsavedChanges() const { return m_bindingsUnsaved || m_preferencesUnsaved; }

    // Device preferences
    QString lastDevice() const { return m_lastDevice; }
    void setLastDevice(const QString& name) { m_lastDevice = name; }

    bool autoConnect() const { return m_autoConnect; }
    void setAutoConnect(bool on) { m_autoConnect = on; }

    // Profile management (~/.config/AetherSDR/midi/<name>.xml)
    QStringList availableProfiles() const;
    // Returns false when the name is refused or the file could not be
    // written, so a caller can report the outcome instead of assuming it. (#5077)
    bool saveProfile(const QString& name, const QVector<MidiBinding>& bindings);
    QVector<MidiBinding> loadProfile(const QString& name) const;
    void deleteProfile(const QString& name);

    // A profile name is a name, not a path: the store concatenates it into
    // profileDir(), so all three operations above refuse a name this predicate
    // rejects (separators, a leading dot — hidden-file semantics that would
    // drop the file from the listing — and empty). Public so the GUI can
    // validate against the same rule it will be held to.
    static bool isValidProfileName(const QString& name);

    // Where the named profiles live. Public so the GUI can name the location
    // in a failed-write message. (#5077)
    static QString profileDir();

    // Whether a profile of this name is already on disk — answered by the
    // filesystem, not by a string compare, so it agrees with what saveProfile()
    // is about to do on every platform (case-insensitive APFS/NTFS overwrite
    // "foo" when asked for "Foo"; case-sensitive ext4 creates a second file).
    // Refused names are never "existing". (#5077)
    static bool profileExists(const QString& name);

    // Import a profile file into the store. Accepts the native <MidiProfile>
    // XML or a SmartSDR iOS/Mac ".map" (auto-detected by content). The store
    // name derives from the file name; an existing name gets a " (2)" style
    // suffix rather than being overwritten. paramValidator returns true when
    // the action registry knows the id (the GUI passes a findParam() check;
    // tests inject a fixed set); an empty validator accepts every id.
    MidiImportResult importProfile(
        const QString& filePath,
        const std::function<bool(const QString&)>& paramValidator = {});

    // Export bindings as a shareable <MidiProfile> XML — the same document
    // importProfile() reads back, so Export → Import round-trips.
    MidiExportResult exportProfile(const QString& filePath,
                                   const QVector<MidiBinding>& bindings) const;

private:
    MidiSettings() = default;
    QString settingsFilePath() const;

    enum class ReadOutcome { Absent, Parsed, Failed };
    static QVector<MidiBinding> parseBindingsFromXml(const QString& filePath,
                                                    ReadOutcome* outcome = nullptr);
    static bool writeBindingsToXml(const QString& filePath,
                                   const QVector<MidiBinding>& bindings);
    bool writeSettingsDocument(const QString& filePath,
                                const QVector<MidiBinding>& bindings);

    QString m_lastDevice;
    bool    m_autoConnect{true};
    bool    m_savesBlocked{false};
    bool    m_bindingsUnsaved{false};
    bool    m_preferencesUnsaved{false};
};

} // namespace AetherSDR

#endif // HAVE_MIDI

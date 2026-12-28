#pragma once

#include <QByteArray>
#include <QCoreApplication>
#include <QMap>
#include <QString>

namespace AetherSDR {

// The settings file of 4O3A's Antenna Genius utility: antennas, bands and
// output groups as JSON. Field meanings: docs/antenna-genius-settings-file.md.
class AntennaGeniusSettingsFile {
    Q_DECLARE_TR_FUNCTIONS(AntennaGeniusSettingsFile)

public:
    using Fields = QMap<QString, QString>;
    // Keyed and spelled as the device lists them: "antenna 3" -> tx=0FFE.
    using Records = QMap<QString, Fields>;

    static constexpr qint64 kMaxBytes = 256 * 1024;

    struct Contents {
        Records records;         // names keep the file's spaces; outputs have no hotkey
        bool hasGroups{false};   // the file lists the output groups, perhaps none
        bool unknownFields{false};
    };

    // Reads an untrusted file. Every record is one `device` can hold; on any
    // fault `error` says why and nothing is returned.
    static Contents read(const QByteArray& json, const Records& device, QString* error);
    // Empty, with `error` set, if the device holds something the format is not
    // known to express. `skippedOutputs` counts outputs that are in no group.
    static QByteArray write(const Records& device, QString* error, int* skippedOutputs = nullptr);

    // A character a name can carry in a device command.
    static bool isNameCharacter(QChar c);
};

} // namespace AetherSDR

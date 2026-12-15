#pragma once

#include <QString>
#include <QStringList>

namespace AetherSDR::SettingsCli {

// `AetherSDR --config <command>`: shows, changes, deletes and exports settings
// without the GUI. It is the recovery path when a stored value stops the GUI
// from starting, so it needs a console, not a window. A running AetherSDR
// keeps its own copy of the settings and won't see these edits until restart.
//
// `args` are the words after `--config`. Needs a QCoreApplication; loads
// AppSettings itself. Appends what it prints to `out` and `err` and returns
// the exit code.
int run(const QStringList& args, QString& out, QString& err);

} // namespace AetherSDR::SettingsCli

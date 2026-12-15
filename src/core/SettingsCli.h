#pragma once

#include <QString>
#include <QStringList>

#include <functional>

namespace AetherSDR::SettingsCli {

// `AetherSDR --config <command>`: shows, changes, deletes and exports settings
// without the GUI. It is the recovery path when a stored value stops the GUI
// from starting, so it needs a console, not a window. A running AetherSDR
// keeps its own copy of the settings and won't see these edits until restart.
//
// Receives each piece of output as it is produced, so a run that dies part
// way has still printed what came before.
using Sink = std::function<void(const QString&)>;

// `args` are the words after `--config`. Needs a QCoreApplication; loads
// AppSettings itself. Writes to `out` and `err` and returns the exit code.
int run(const QStringList& args, const Sink& out, const Sink& err);

} // namespace AetherSDR::SettingsCli

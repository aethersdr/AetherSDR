// Included ahead of every WSJT-X source, which stay as they are: what Qt 5 and WSJT-X's own build give them and Qt 6 doesn't.
#pragma once
#include <QDataStream>
#include <QDateTime>
#include <QIODevice>
#include <QRegExp>
#include <QStandardPaths>
#include <cstddef>

#define DataLocation AppLocalDataLocation   // QStandardPaths::DataLocation, gone in Qt 6
typedef size_t fortran_charlen_t;           // wsjtx_config.h

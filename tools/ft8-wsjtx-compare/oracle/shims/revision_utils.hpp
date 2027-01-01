// The part of WSJT-X's revision_utils.hpp that the compiled files call.
#pragma once
#include <QString>
QString version (bool include_patch = true);
QString revision (QString const& svn_rev_string = QString {});

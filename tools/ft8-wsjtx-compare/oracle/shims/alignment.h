// For models/Bands.cpp: Qt 6 has no operator+ for two Qt::AlignmentFlag values, and Bands.cpp adds them for a
// text-alignment role that nothing here reads. Its Qt headers come first, then the names become ints with the same bits.
#pragma once
#include <QAbstractTableModel>
#include <QList>
#include <QObject>
#include <QString>
#include <QVariant>
#include <Qt>
#include <algorithm>
namespace Qt
{
  inline constexpr int AlignHCenterInt = static_cast<int> (AlignHCenter);
  inline constexpr int AlignVCenterInt = static_cast<int> (AlignVCenter);
  inline constexpr int AlignRightInt = static_cast<int> (AlignRight);
}
#define AlignHCenter AlignHCenterInt
#define AlignVCenter AlignVCenterInt
#define AlignRight AlignRightInt

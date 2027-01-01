// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
// Stands in for WSJT-X's Configuration, which is its settings dialog, serial port and audio setup in one. It only holds
// values: no logic that the comparison is about. The defaults are those of Configuration.cpp in WSJT-X 3.0.2.
#pragma once

#include <QDir>
#include <QNetworkAccessManager>
#include <QString>

#include "Network/LotWUsers.hpp"
#include "models/Bands.hpp"
#include "models/DecodeHighlightingModel.hpp"

class Configuration final
{
public:
  // The enumerators of Configuration.hpp:318, in its order.
  enum class SpecialOperatingActivity {NONE, NA_VHF, EU_VHF, FIELD_DAY, RTTY, WW_DIGI, FOX, HOUND, ARRL_DIGI, Q65_PILEUP};

  // What the comparison sets.
  QDir dataDir;
  QString myCall;
  QString myGrid;
  bool byMode {false};
  bool onlyFields {false};
  bool also73 {true};
  bool includeWae {false};
  bool countryNames {false};

  SpecialOperatingActivity special_op_id () const {return SpecialOperatingActivity::NONE;}
  QDir data_dir () const {return dataDir;}
  QString my_callsign () const {return myCall;}
  QString my_grid () const {return myGrid;}
  QString opCall () const {return {};}
  bool highlight_by_mode () const {return byMode;}
  bool highlight_only_fields () const {return onlyFields;}
  bool highlight_73 () const {return also73;}
  bool include_WAE_entities () const {return includeWae;}
  bool show_country_names () const {return countryNames;}
  bool GridMap () const {return false;}
  bool GridMapAll () const {return false;}
  bool NCCC_Sprint () const {return false;}
  bool decodes_from_top () const {return false;}
  bool align () const {return true;}
  int align_steps () const {return 2;}
  int align_steps2 () const {return 0;}

  // Audible alerts are off.
  bool alert_Enabled () const {return false;}
  bool alert_MyCall () const {return false;}
  bool alert_DXCC () const {return false;}
  bool alert_DXCCOB () const {return false;}
  bool alert_Grid () const {return false;}
  bool alert_GridOB () const {return false;}
  bool alert_Continent () const {return false;}
  bool alert_ContinentOB () const {return false;}
  bool alert_CQZ () const {return false;}
  bool alert_CQZOB () const {return false;}
  bool alert_ITUZ () const {return false;}
  bool alert_ITUZOB () const {return false;}
  bool alert_CQ () const {return false;}
  QString voicesPath () const {return {};}

  DecodeHighlightingModel const& decode_highlighting () const {return highlighting_;}
  DecodeHighlightingModel& decode_highlighting () {return highlighting_;}
  LotWUsers const& lotw_users () const {return lotw_users_;}
  LotWUsers& lotw_users () {return lotw_users_;}
  Bands * bands () {return &bands_;}
  Bands const * bands () const {return &bands_;}

private:
  Bands bands_;
  DecodeHighlightingModel highlighting_;
  QNetworkAccessManager network_manager_;   // LotWUsers takes one; nothing is ever downloaded
  LotWUsers lotw_users_ {&network_manager_};
};

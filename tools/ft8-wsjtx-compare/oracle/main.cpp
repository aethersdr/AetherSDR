// Runs decode lines through WSJT-X 3.0.2's own DisplayText, log and LoTW code, unchanged, and prints how it shows each.
//   wsjtx_highlight_oracle <input.json>
// It reads the same file as ft8_window_driver, and of each case the `wsjtx` settings. Nothing of the user's is read, and
// nothing goes over the network.
#include "Configuration.hpp"
#include "Decoder/decodedtext.h"
#include "logbook/logbook.h"
#include "widgets/displaytext.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QThread>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <functional>

namespace
{
  void print (QJsonObject const& o)
  {
    std::printf ("%s\n", QJsonDocument (o).toJson (QJsonDocument::Compact).constData ());
  }

  [[noreturn]] void die (QString const& why)
  {
    std::fprintf (stderr, "wsjtx_highlight_oracle: %s\n", qPrintable (why));
    std::exit (2);
  }

  bool wait_for (std::function<bool ()> done)
  {
    QElapsedTimer t;
    t.start ();
    while (!done () && t.elapsed () < 10000)
      {
        QCoreApplication::processEvents (QEventLoop::AllEvents, 20);
        QThread::msleep (2);
      }
    return done ();
  }

  DecodeHighlightingModel::Highlight highlight_type (QString const& name)
  {
    using H = DecodeHighlightingModel::Highlight;
    static QMap<QString, H> const types {
      {"CQ", H::CQ}, {"MyCall", H::MyCall}, {"Tx", H::Tx}, {"DXCC", H::DXCC}, {"DXCCBand", H::DXCCBand}, {"Grid", H::Grid}
      , {"GridBand", H::GridBand}, {"Call", H::Call}, {"CallBand", H::CallBand}, {"Continent", H::Continent}
      , {"ContinentBand", H::ContinentBand}, {"CQZone", H::CQZone}, {"CQZoneBand", H::CQZoneBand}, {"ITUZone", H::ITUZone}
      , {"ITUZoneBand", H::ITUZoneBand}, {"LotW", H::LotW}};
    if (!types.contains (name)) die ("unknown highlight type " + name);
    return types.value (name);
  }

  QBrush brush (QJsonValue const& color) {return color.isString () ? QBrush {QColor {color.toString ()}} : QBrush {};}
  QString name (QBrush const& b) {return Qt::NoBrush == b.style () ? QString {} : b.color ().name ();}
}

int main (int argc, char * argv[])
{
  // A home of its own, so WSJT-X's log and settings folders are empty ones.
  QTemporaryDir home;
  qputenv ("HOME", home.path ().toUtf8 ());
  qputenv ("CFFIXED_USER_HOME", home.path ().toUtf8 ());
  qputenv ("QT_QPA_PLATFORM", "offscreen");
  QStandardPaths::setTestModeEnabled (true);
  QApplication app {argc, argv};
  QDir const data {QStandardPaths::writableLocation (QStandardPaths::AppLocalDataLocation)};
  if (!home.isValid () || !(data.path ().startsWith (home.path ()) || data.path ().startsWith (QDir {home.path ()}.canonicalPath ())))
    die ("the data folder is not a private one: " + data.path ());
  QDir {}.mkpath (data.path ());

  QFile in {argc > 1 ? QString::fromLocal8Bit (argv[1]) : QString {}};
  if (!in.open (QIODevice::ReadOnly)) die ("usage: wsjtx_highlight_oracle <input.json>");
  auto const doc = QJsonDocument::fromJson (in.readAll ()).object ();
  // WSJT-X reads both from its data folder.
  if (!QFile::copy (doc.value ("adif").toString (), data.absoluteFilePath ("wsjtx_log.adi"))
      || !QFile::copy (doc.value ("ctyFile").toString (), data.absoluteFilePath ("cty.dat"))) die ("can't place the log or cty.dat");

  Configuration config;
  config.dataDir = data;
  std::atomic<bool> lotw {false};
  QObject::connect (&config.lotw_users (), &LotWUsers::load_finished, [&lotw] {lotw = true;});
  config.lotw_users ().set_local_file_path (doc.value ("lotw").toString ());
  config.lotw_users ().set_age_constraint (365);
  config.lotw_users ().load ("", false);
  if (!wait_for ([&] {return lotw.load ();})) die ("the LoTW list was not read");
  LogBook book {&config};
  bool loaded {false};
  QObject::connect (&book, &LogBook::finished_loading, [&loaded] {loaded = true;});
  if (!wait_for ([&] {return loaded;})) die ("the log was not read");

  for (auto const& value : doc.value ("cases").toArray ())
    {
      auto const c = value.toObject ();
      auto const s = c.value ("wsjtx").toObject ();
      config.myCall = s.value ("myCall").toString ();
      config.myGrid = s.value ("myGrid").toString ();
      config.byMode = s.value ("byMode").toBool ();
      config.onlyFields = s.value ("onlyFields").toBool ();
      config.also73 = s.value ("also73").toBool ();
      config.includeWae = s.value ("includeWae").toBool ();
      config.countryNames = s.value ("countryNames").toBool ();
      DecodeHighlightingModel::HighlightItems items;
      for (auto const& v : s.value ("rules").toArray ())
        {
          auto const r = v.toObject ();
          items << DecodeHighlightingModel::HighlightInfo {
              highlight_type (r.value ("type").toString ()), r.value ("enabled").toBool (), brush (r.value ("fg")), brush (r.value ("bg"))};
        }
      config.decode_highlighting ().items (items);

      DisplayText display;
      display.set_configuration (&config, true);
      int i {0};
      for (auto const& line : c.value ("lines").toArray ())
        {
          // As mainwindow.cpp:6937 calls it, with no contest and "CQ only" off.
          display.displayDecodedText (DecodedText {line.toString ()}, config.my_callsign (), "FT8", s.value ("showDxcc").toBool ()
                                      , book, doc.value ("band").toString (), s.value ("principalPrefix").toBool ()
                                      , false, false, 0.0, false, 0, QString {}, false);
          auto const block = display.document ()->lastBlock ();
          auto const text = block.text ();
          auto const end = text.indexOf (QChar::Nbsp);   // WSJT-X's separator between the decode and the country
          print ({{"case", c.value ("name")}, {"i", i++}
              , {"text", (end < 0 ? text : text.left (end)).mid (24).simplified ()}
              , {"country", end < 0 ? QString {} : text.mid (end + 1).trimmed ()}
              , {"bg", name (block.blockFormat ().background ())}
              , {"fg", block.begin () == block.end () ? QString {} : name (block.begin ().fragment ().charFormat ().foreground ())}});
        }
    }
  return 0;
}

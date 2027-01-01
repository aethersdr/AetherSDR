// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
// Functions the compiled WSJT-X files call and the comparison never needs.
#include "FileDownload.hpp"

#include <QString>

QString version (bool) {return QStringLiteral ("3.0.2");}
QString revision (QString const&) {return {};}
QString app_sounds_directory (QString const&) {return {};}

// LotWUsers owns a downloader. The list is read from a local file, so it is never asked for one.
FileDownload::FileDownload () : QObject {nullptr}, manager_ {nullptr}, url_valid_ {false}, redirect_count_ {0} {}
FileDownload::~FileDownload () {}
void FileDownload::configure (QNetworkAccessManager *, QString const&, QString const&, QString const&) {}
void FileDownload::start_download () {}
void FileDownload::download (QUrl) {}
void FileDownload::store () {}
void FileDownload::abort () {}
void FileDownload::downloadComplete (QNetworkReply *) {}
void FileDownload::downloadProgress (qint64, qint64) {}
void FileDownload::errorOccurred (QNetworkReply::NetworkError) {}
void FileDownload::replyComplete () {}

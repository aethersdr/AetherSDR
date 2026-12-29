#pragma once

#include "SupportBundle.h"

#include <QString>
#include <QUrl>

namespace AetherSDR {

// Pre-filled GitHub issue body (#3705): the AI-prompt template's sections (What
// happened / Expected / Steps / Radio / OS) with the SupportBundle snapshot and
// placeholders. A log tail goes in a ```text block, or an "omitted, see support
// bundle" note. The tail is passed through redactPii() here at the render
// boundary even though on-disk lines are already redacted (GHSA-ccrg-j8cp-qhc4);
// radio serial/IP are scrubbed, callsign/model kept. Depends only on redactPii,
// so issue_report_test covers the contract.

// Last N lines of the recent log to include in the issue body.
inline constexpr int kIssueLogTailLines = 100;

// Conservative ceiling on the assembled issues/new URL.  A pre-filled URL
// can only carry text in the query string and browsers/GitHub reject or
// truncate over-long URLs; above this prepareIssueSubmission() drops the log
// block (the bundle has it), then hands the report over on the clipboard.
inline constexpr int kIssueUrlMaxBytes = 8000;

// Build the headed-Markdown issue body.  logTail empty => log block replaced
// by the omission note.  Non-empty => redacted and embedded in a fenced
// block headed "last kIssueLogTailLines lines, secret-redacted".
// userDescription is the operator's own Markdown (#8076): when it has any text
// it is redacted and stands in for the What happened / Expected / Steps
// placeholders; the generated sections still follow it.
QString buildIssueReport(const SupportBundle::SystemInfo& sys,
                         const SupportBundle::RadioInfo& radio,
                         const QString& logTail,
                         const QString& userDescription = {});

// What Submit Bug Report hands to the browser. clipboardText is empty unless
// the report is too long for the link even without the log; then it holds the
// whole report and the linked body only asks for it to be pasted.
struct IssueSubmission {
    QUrl url;
    QString clipboardText;
};

// Assemble the issues/new link. A "### Title: ..." first line in
// userDescription becomes the issue title and leaves the body.
IssueSubmission prepareIssueSubmission(const SupportBundle::SystemInfo& sys,
                                       const SupportBundle::RadioInfo& radio,
                                       const QString& logTail,
                                       const QString& userDescription);

} // namespace AetherSDR

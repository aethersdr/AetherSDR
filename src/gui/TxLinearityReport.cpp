#include "TxLinearityReport.h"

#include "CanonIndicators.h"
#include "CanonScrollBarStyle.h"
#include "core/ThemeManager.h"
#include "models/TxLinearityModel.h"

#include <QClipboard>
#include <QDateTime>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLocale>
#include <QPushButton>
#include <QScrollBar>
#include <QTextBrowser>
#include <QTextCursor>
#include <QVBoxLayout>

namespace AetherSDR {

namespace {

QString tr(const char* text) { return TxLinearityReportDialog::tr(text); }

QString db(double value)
{
    const QString text = QString::number(value, 'f', 1);
    return text == QLatin1String("-0.0") ? QStringLiteral("0.0") : text;
}

QString clock(qint64 ms)
{
    return QLocale().toString(QDateTime::fromMSecsSinceEpoch(ms).time(), QLocale::ShortFormat);
}

QString heading(const QString& text) { return QStringLiteral("<h3>%1</h3>").arg(text.toHtmlEscaped()); }
QString paragraph(const QString& text)
{
    return text.isEmpty() ? QString() : QStringLiteral("<p>%1</p>").arg(text.toHtmlEscaped());
}

class Table
{
public:
    void row(const QStringList& cells, const char* tag = "td")
    {
        m_rows += QStringLiteral("<tr>");
        for (const QString& cell : cells) {
            m_rows += QStringLiteral("<%1 align=\"left\">%2</%1>").arg(QLatin1String(tag), cell.toHtmlEscaped());
        }
        m_rows += QStringLiteral("</tr>");
    }
    [[nodiscard]] QString html() const
    {
        return QStringLiteral("<table cellspacing=\"0\" cellpadding=\"3\">%1</table>").arg(m_rows);
    }

private:
    QString m_rows;
};

QString sideText(const txlin::SpillSide& side)
{
    if (!side.valid) {
        return tr("not measured");
    }
    QString text = side.limitedByFloor
        ? tr("below the noise (%1 dB)").arg(db(side.shoulderDb))
        : tr("%1 dB at %2 Hz").arg(db(side.shoulderDb)).arg(qRound(side.shoulderHz));
    if (side.adjacentValid) {
        text += tr(", next channel %1 dB").arg(db(side.adjacentDb));
    }
    if (side.otherSignals) {
        text += tr(" (other signal left out)");
    }
    return text;
}

QString voice(const txlin::LiveSnapshot& s)
{
    QString out = heading(tr("Your voice"));
    if (!s.figuresValid) {
        return out + paragraph(s.reason.empty() ? tr("Nothing measured yet")
                                                : QString::fromStdString(s.reason));
    }
    Table t;
    t.row({tr("Below your filter"), sideText(s.lower)});
    t.row({tr("Above your filter"), sideText(s.upper)});
    t.row({tr("Occupied bandwidth"), tr("%1 Hz (99 % of the power)").arg(qRound(s.occupiedHz()))});
    t.row({tr("Peak over average"), s.powerValid ? tr("%1 dB").arg(db(s.peakToAverageDb))
                                                : tr("not in this mode")});
    t.row({tr("Noise floor"), tr("%1 dB").arg(db(s.noiseFloorDb))});
    if (s.events.empty()) {
        t.row({tr("Splatter bursts"), tr("none in 10 s")});
    } else {
        const txlin::SplatterEvent& e = s.events.back();
        t.row({tr("Splatter bursts"), tr("%1 in 10 s, newest %2 dB %3")
                                          .arg(s.events.size())
                                          .arg(db(e.levelDb), e.upper ? tr("above") : tr("below"))});
    }
    return out + t.html() + paragraph(QString::fromStdString(s.reason));
}

QString twoTone(const TxLinearityModel::Diagnostic& d)
{
    QString out = heading(tr("Two-tone test"));
    if (!d.latest) {
        return out + paragraph(d.reason.isEmpty() ? tr("No test yet") : d.reason);
    }
    const txlin::LinearityResult& r = d.latest->measurement;
    out += paragraph(tr("At %1. %2").arg(clock(d.latest->measuredAtMs), QString::fromStdString(d.latest->limits.text)));
    if (r.valid) {
        Table products;
        products.row({tr("Product"), tr("From one tone"), tr("From PEP"), tr("Limit")}, "th");
        for (const txlin::ImdProduct& p : r.products) {
            const QString name = tr("IMD%1 %2").arg(p.order).arg(p.upper ? tr("upper") : tr("lower"));
            const QString limit = tr("%1 dB").arg(db(txlin::csiLimitDbcPerTone(p.order)));
            products.row(p.limitedByNoiseFloor
                ? QStringList{name, tr("below the noise"), QString(), limit}
                : QStringList{name, tr("%1 dB").arg(db(p.dbcPerTone)), tr("%1 dB").arg(db(p.dbcPep)), limit});
        }
        out += products.html();
        Table rest;
        const auto band = [&](const QString& name, const std::optional<txlin::BandPower>& low,
                              const std::optional<txlin::BandPower>& high) {
            if (low && high) {
                const auto one = [](const txlin::BandPower& b) {
                    return (b.limitedByNoiseFloor ? QStringLiteral("< %1") : QStringLiteral("%1")).arg(db(b.dbcPerTone));
                };
                rest.row({name, tr("%1 dB below, %2 dB above").arg(one(*low), one(*high))});
            }
        };
        band(tr("Shoulder"), r.shoulderLow, r.shoulderHigh);
        band(tr("Adjacent channel"), r.acprLow, r.acprHigh);
        rest.row({tr("Noise floor"), tr("%1 dB")
                                         .arg(db(r.noiseFloorDb - 0.5 * (r.tone1.powerDb + r.tone2.powerDb)))});
        rest.row({tr("Gain at the peaks"), r.envelope.valid
            ? tr("%1 dB, phase shift %2 degrees")
                  .arg(db(r.envelope.compressionDb), db(r.envelope.phaseShiftDeg))
            : QString::fromStdString(r.envelope.invalidReason)});
        out += rest.html();
        out += paragraph(tr("Limits: %1")
                             .arg(QString::fromLatin1(txlin::csiSource())));
    }
    return out;
}

QString predistortion(const TxLinearityModel::Diagnostic& d)
{
    QString out = heading(tr("Predistortion (APD)")) + paragraph(d.correction.text);
    if (!d.correction.available) {
        return out;
    }
    if (!d.comparison.valid) {
        return out + paragraph(d.comparison.reason);
    }
    Table t;
    t.row({tr("Product"), tr("On minus off")}, "th");
    for (const auto& [order, change] : {std::pair{3, d.comparison.imd3Db}, {5, d.comparison.imd5Db}, {7, d.comparison.imd7Db}}) {
        t.row({tr("IMD%1").arg(order), change
            ? tr("%1%2 dB").arg(*change > 0.0 ? QStringLiteral("+") : QString(), db(*change))
            : tr("below the noise")});
    }
    return out + t.html();
}

} // namespace

QString txLinearityReport(const TxLinearityModel& model, const txlin::LiveSnapshot& figures)
{
    const TxLinearityModel::Diagnostic& d = model.diagnostic();
    const TxLinearityModel::Feedback& f = model.feedback();

    QString setup = heading(tr("Setup"));
    Table t;
    t.row({tr("TX output"), model.transmitOutput().isEmpty() ? tr("none") : model.transmitOutput()});
    t.row({tr("Sampler input"), model.feedbackInput().isEmpty() ? tr("None") : model.feedbackInput()});
    t.row({tr("Feedback"), f.text});
    t.row({tr("Tune power"), QString::number(d.tunePower)});
    setup += t.html();

    QString notes;
    for (const QString& warning : d.warnings) {
        notes += paragraph(warning);
    }
    return voice(figures) + twoTone(d) + predistortion(d) + setup + notes;
}

TxLinearityReportDialog::TxLinearityReportDialog(QWidget* parent)
    : PersistentDialog(tr("Linearity report"), QStringLiteral("TxLinearityReportGeometry"), parent)
{
    setObjectName(QStringLiteral("txLinearityReport"));
    applyCanonSheet(this, [] { return QStringLiteral(
        "QDialog { background: {{color.canon.ground}}; }"
        "QTextBrowser { color: {{color.canon.ink}}; background: {{color.canon.nested}};"
        " border: 1px solid {{color.canon.line}}; border-radius: 8px; padding: 6px; font-size: 12px;"
        " selection-background-color: {{color.canon.control}}; selection-color: {{color.canon.ink}}; }"
        "QPushButton { color: {{color.canon.ink}}; background: {{color.canon.nested}};"
        " border: 1px solid {{color.canon.lineHi}}; border-radius: 6px; padding: 4px 12px;"
        " font-size: 11px; font-weight: 600; }"
        "QPushButton:hover { border-color: {{color.canon.cyan}}; }"
        "QPushButton:focus { border: 2px solid {{color.canon.ink}}; padding: 3px 11px; }")
        + canonScrollBarRules(); });
    auto* col = new QVBoxLayout(bodyWidget());
    m_text = new QTextBrowser(bodyWidget());
    m_text->setObjectName(QStringLiteral("txLinearityReportText"));
    m_text->setAccessibleName(tr("Linearity report"));
    m_text->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    col->addWidget(m_text, 1);
    auto* row = new QHBoxLayout;
    auto* copy = new QPushButton(tr("Copy"), bodyWidget());
    copy->setObjectName(QStringLiteral("txLinearityReportCopy"));
    copy->setAccessibleDescription(tr("Copies the whole report as text"));
    auto* close = new QPushButton(tr("Close"), bodyWidget());
    for (QPushButton* button : {copy, close}) {
        button->setAutoDefault(false);
    }
    row->addWidget(copy);
    row->addStretch(1);
    row->addWidget(close);
    col->addLayout(row);
    connect(copy, &QPushButton::clicked, this, [this] {
        QGuiApplication::clipboard()->setText(m_text->toPlainText());
    });
    connect(close, &QPushButton::clicked, this, &QWidget::close);
    setMinimumSize(360, 300);
    resize(520, 620);
}

void TxLinearityReportDialog::setReport(const QString& html)
{
    if (html == m_shown || m_text->textCursor().hasSelection()) {
        return;
    }
    m_shown = html;
    const int place = m_text->verticalScrollBar()->value();
    m_text->setHtml(html);
    m_text->verticalScrollBar()->setValue(place);
}

} // namespace AetherSDR

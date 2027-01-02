#include "TxLinearityReport.h"

#include "CanonIndicators.h"
#include "CanonScrollBarStyle.h"
#include "RoundedMenu.h"
#include "FramelessResizer.h"
#include "TxLinearityReportView.h"
#include "core/ThemeManager.h"
#include "models/TxLinearityModel.h"

#include <QClipboard>
#include <QDateTime>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLocale>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QStackedWidget>
#include <QTextBrowser>
#include <QTextCursor>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {

using Run = TxLinearityRun;
using Level = TxLinearityRun::Level;
using Report = TxLinearityReport;

QString tr(const char* text) { return TxLinearityReportDialog::tr(text); }

QString number(double value, int decimals)
{
    const QString text = QString::number(value, 'f', decimals);
    return text.startsWith(QLatin1Char('-')) && text.toDouble() == 0.0 ? text.mid(1) : text;
}

QString signedNumber(double value, int decimals)
{
    const QString text = number(value, decimals);
    return text.toDouble() > 0.0 ? QLatin1Char('+') + text : text;
}

QString clock(qint64 ms)
{
    return QLocale().toString(QDateTime::fromMSecsSinceEpoch(ms).time(), QLocale::ShortFormat);
}

// One figure of one side. A bound says "no more than this".
struct Figure {
    double value{0.0};
    bool bound{false};
};
using Maybe = std::optional<Figure>;

Maybe from(const Level& level)
{
    return level.valid() ? Maybe({level.mean(), level.bound()}) : std::nullopt;
}

struct Unit {
    QString name;
    int decimals{1};
};

QString shown(const Maybe& f, const Unit& unit)
{
    return !f ? QStringLiteral("--")
              : (f->bound ? QStringLiteral("< ") : QString()) + number(f->value, unit.decimals)
                    + QLatin1Char(' ') + unit.name;
}

// B less A. With one of them a bound, so is the difference; with both there is
// none to give.
QString difference(const Maybe& a, const Maybe& b, int decimals)
{
    if (!a || !b || (a->bound && b->bound)) {
        return {};
    }
    const QString by = signedNumber(b->value - a->value, decimals);
    return b->bound ? QStringLiteral("< ") + by : a->bound ? QStringLiteral("> ") + by : by;
}

QString inWatts(double watts) { return tr("%1 W").arg(number(watts, watts < 9.95 ? 1 : 0)); }

QString powerRatio(double a, double b)
{
    return a > 0.0 && b > 0.0 ? tr("%1 dB").arg(signedNumber(10.0 * std::log10(b / a), 1)) : QString();
}

Maybe stronger(const std::array<Level, 2>& sides)
{
    const Maybe low = from(sides[0]);
    const Maybe high = from(sides[1]);
    return !low ? high : !high ? low : low->value > high->value ? low : high;
}

const txlin::ImdProduct* product(const Run& run, int order, bool upper)
{
    const auto it = std::find_if(run.tones.products.begin(), run.tones.products.end(),
                                 [=](const txlin::ImdProduct& p) { return p.order == order && p.upper == upper; });
    return it == run.tones.products.end() ? nullptr : &*it;
}

Maybe productLevel(const Run& run, int order, bool upper)
{
    const txlin::ImdProduct* p = run.hasTones() ? product(run, order, upper) : nullptr;
    return p ? Maybe({p->dbcPerTone, p->limitedByNoiseFloor}) : std::nullopt;
}

Maybe worstProduct(const Run& run, int order)
{
    const Maybe low = productLevel(run, order, false);
    const Maybe high = productLevel(run, order, true);
    return !low ? high : !high ? low : low->value > high->value ? low : high;
}

// The two sides of a row; the second is null while there is one.
struct Pair {
    const Run* a{nullptr};
    const Run* b{nullptr};
    bool two{false};

    template <class Of> void add(Report::Section& into, const QString& label, const Unit& unit, Of of) const
    {
        const Maybe left = a ? of(*a) : std::nullopt;
        const Maybe right = b ? of(*b) : std::nullopt;
        if (left || right) {
            const QString by = difference(left, right, unit.decimals);
            into.rows << Report::Row{label, shown(left, unit), two ? shown(right, unit) : QString(),
                                     by.isEmpty() ? by : by + QLatin1Char(' ') + unit.name};
        }
    }
    template <class Of> void words(Report::Section& into, const QString& label, Of of) const
    {
        const QString left = a ? of(*a) : QString();
        const QString right = b ? of(*b) : QString();
        if (!left.isEmpty() || !right.isEmpty()) {
            const auto said = [](const QString& s) { return s.isEmpty() ? QStringLiteral("--") : s; };
            into.rows << Report::Row{label, said(left), two ? said(right) : QString(),
                                     a && b && left != right ? tr("changed") : QString()};
        }
    }
};

struct Meter {
    QString source;
    QString name;
};

// Every meter that one of the runs has, once.
QList<Meter> metersOf(const Pair& pair, Run::Powers Run::*which)
{
    QList<Meter> out;
    for (const Run* run : {pair.a, pair.b}) {
        if (!run) {
            continue;
        }
        for (const Run::Power& p : run->*which) {
            if (std::ranges::find(out, p.source, &Meter::source) == out.end()) {
                out << Meter{p.source, p.name};
            }
        }
    }
    return out;
}

void addPower(Report::Section& into, const Pair& pair, Run::Powers Run::*which)
{
    for (const Meter& meter : metersOf(pair, which)) {
        const auto of = [&](const Run* run) { return run ? Run::powerOf(run->*which, meter.source) : nullptr; };
        const Run::Power* a = of(pair.a);
        const Run::Power* b = of(pair.b);
        const bool left = a && a->watts.valid();
        const bool right = b && b->watts.valid();
        if (!left && !right) {
            continue;
        }
        const auto row = [&](const QString& label, double first, double second) {
            const auto cell = [](bool there, double watts) { return there ? inWatts(watts) : QStringLiteral("--"); };
            into.rows << Report::Row{label.arg(meter.name), cell(left, first),
                                     pair.two ? cell(right, second) : QString(),
                                     left && right ? powerRatio(first, second) : QString()};
        };
        row(tr("%1, average"), left ? a->watts.mean() : 0.0, right ? b->watts.mean() : 0.0);
        row(tr("%1, peak"), left ? a->peakWatts : 0.0, right ? b->peakWatts : 0.0);
    }
}

Report::Section voiceSection(const Pair& pair)
{
    const Unit dB{tr("dB")};
    Report::Section s{tr("Voice"), {}};
    addPower(s, pair, &Run::voicePower);
    pair.add(s, tr("Peak over average"), dB, [](const Run& r) { return from(r.peakToAverageDb); });
    pair.add(s, tr("Occupied bandwidth"), {tr("Hz"), 0}, [](const Run& r) { return from(r.occupiedHz); });
    pair.add(s, tr("Spill below your filter"), dB, [](const Run& r) { return from(r.spillDb[0]); });
    pair.add(s, tr("Spill above your filter"), dB, [](const Run& r) { return from(r.spillDb[1]); });
    pair.add(s, tr("Next channel below"), dB, [](const Run& r) { return from(r.adjacentDb[0]); });
    pair.add(s, tr("Next channel above"), dB, [](const Run& r) { return from(r.adjacentDb[1]); });
    pair.words(s, tr("Splatter bursts"), [](const Run& r) {
        return r.hasVoice() ? tr("%1 in %2 s").arg(r.bursts).arg(qRound(r.voiceSeconds)) : QString();
    });
    for (Report::Row& row : s.rows) {
        if (row.label == tr("Splatter bursts")) {
            row.change.clear();   // of different lengths
        }
    }
    pair.add(s, tr("Noise floor"), dB, [](const Run& r) { return from(r.noiseFloorDb); });
    return s;
}

Report::Section toneSection(const Pair& pair)
{
    const Unit dB{tr("dB")};
    Report::Section s{tr("Two-tone test"), {}};
    pair.words(s, tr("Verdict"), [](const Run& r) {
        return r.hasTones() ? QString::fromStdString(r.limits.text) : QString();
    });
    if (!s.rows.isEmpty()) {
        s.rows.first().change.clear();
    }
    addPower(s, pair, &Run::tonePower);
    for (const int order : {3, 5, 7}) {
        for (const bool upper : {false, true}) {
            pair.add(s, tr("IMD%1 %2, limit %3").arg(order).arg(upper ? tr("upper") : tr("lower"))
                            .arg(qRound(txlin::csiLimitDbcPerTone(order))),
                     dB, [=](const Run& r) { return productLevel(r, order, upper); });
        }
    }
    const auto band = [&](const QString& label, std::optional<txlin::BandPower> txlin::LinearityResult::*which) {
        pair.add(s, label, dB, [=](const Run& r) -> Maybe {
            const std::optional<txlin::BandPower>& b = r.tones.*which;
            return r.hasTones() && b ? Maybe({b->dbcPerTone, b->limitedByNoiseFloor}) : std::nullopt;
        });
    };
    band(tr("Shoulder below"), &txlin::LinearityResult::shoulderLow);
    band(tr("Shoulder above"), &txlin::LinearityResult::shoulderHigh);
    band(tr("Next channel below"), &txlin::LinearityResult::acprLow);
    band(tr("Next channel above"), &txlin::LinearityResult::acprHigh);
    const auto envelope = [&](const QString& label, const Unit& unit, double txlin::EnvelopeResult::*which) {
        pair.add(s, label, unit, [=](const Run& r) -> Maybe {
            return r.hasTones() && r.tones.envelope.valid ? Maybe({r.tones.envelope.*which, false}) : std::nullopt;
        });
    };
    envelope(tr("Gain at the peaks"), dB, &txlin::EnvelopeResult::compressionDb);
    envelope(tr("Phase at the peaks"), {tr("deg")}, &txlin::EnvelopeResult::phaseShiftDeg);
    pair.add(s, tr("Noise floor"), dB, [](const Run& r) -> Maybe {
        return r.hasTones() ? Maybe({r.tones.noiseFloorDb - 0.5 * (r.tones.tone1.powerDb + r.tones.tone2.powerDb), false})
                            : std::nullopt;
    });
    return s;
}

QString inMegahertz(double hz) { return tr("%1 MHz").arg(number(hz * 1e-6, 4)); }
QString correctionText(const Run::Setup& s)
{
    return !s.correction ? tr("not available") : *s.correction ? tr("on") : tr("off");
}
QString chainText(const Run::Setup& s) { return s.chain.isEmpty() ? tr("none") : s.chain.join(QStringLiteral(", ")); }

Report::Section setupSection(const Pair& pair)
{
    Report::Section s{tr("Setup"), {}};
    const auto line = [&](const QString& label, auto of) {
        pair.words(s, label, [&](const Run& r) { return r.setup ? of(*r.setup) : QString(); });
    };
    line(tr("Frequency"), [](const Run::Setup& x) { return inMegahertz(x.carrierHz); });
    line(tr("Mode"), [](const Run::Setup& x) { return x.mode; });
    line(tr("TX output"), [](const Run::Setup& x) { return x.output; });
    line(tr("Sampler input"), [](const Run::Setup& x) { return x.input.isEmpty() ? tr("None") : x.input; });
    line(tr("RF power"), [](const Run::Setup& x) { return QString::number(x.rfPower); });
    line(tr("Tune power"), [](const Run::Setup& x) { return QString::number(x.tunePower); });
    line(tr("APD"), correctionText);
    line(tr("AetherTX stages"), chainText);
    return s;
}

QList<Report::Tile> tiles(const Pair& pair, const QString& chosen)
{
    QList<Report::Tile> out;
    const auto detail = [&](const QString& a, const QString& b) {
        return pair.two ? QStringLiteral("%1 \u2192 %2").arg(a, b) : QString();
    };
    const auto tile = [&](const QString& caption, const Unit& unit, auto of) {
        const Maybe a = pair.a ? of(*pair.a) : std::nullopt;
        const Maybe b = pair.b ? of(*pair.b) : std::nullopt;
        if (!pair.two && a) {
            out << Report::Tile{caption, (a->bound ? QStringLiteral("< ") : QString()) + number(a->value, unit.decimals),
                                unit.name, {}};
        } else if (const QString by = difference(a, b, unit.decimals); !by.isEmpty()) {
            out << Report::Tile{caption, by, unit.name, detail(shown(a, unit), shown(b, unit))};
        }
    };
    // The meter chosen beside the power bar, or one that both runs have.
    QList<Meter> meters = metersOf(pair, &Run::voicePower);
    std::ranges::reverse(meters);   // the radio last
    std::ranges::stable_partition(meters, [&](const Meter& m) { return m.source == chosen; });
    for (const Meter& meter : meters) {
        const auto watts = [&](const Run* run) -> const Level* {
            const Run::Power* p = run ? Run::powerOf(run->voicePower, meter.source) : nullptr;
            return p && p->watts.valid() && p->watts.mean() > 0.0 ? &p->watts : nullptr;
        };
        const Level* a = watts(pair.a);
        const Level* b = watts(pair.b);
        if (a && !pair.two) {
            out << Report::Tile{tr("Average power"), number(a->mean(), a->mean() < 9.95 ? 1 : 0), tr("W"),
                                meter.name};
            break;
        }
        if (a && b) {
            out << Report::Tile{tr("Average power"), signedNumber(10.0 * std::log10(b->mean() / a->mean()), 1),
                                tr("dB"), detail(inWatts(a->mean()), inWatts(b->mean()))};
            break;
        }
    }
    const Unit dB{tr("dB")};
    tile(tr("Peak over average"), dB, [](const Run& r) { return from(r.peakToAverageDb); });
    tile(tr("Strongest spill"), dB, [](const Run& r) { return stronger(r.spillDb); });
    tile(tr("IMD3"), dB, [](const Run& r) { return worstProduct(r, 3); });
    if (out.size() < 4) {
        tile(tr("Occupied bandwidth"), {tr("Hz"), 0}, [](const Run& r) { return from(r.occupiedHz); });
    }
    return out;
}

Report::Side side(const QString& badge, const QString& name, const Run* run, bool recording)
{
    Report::Side out{badge, name, {}, {}, {}, {}, recording, {}};
    if (!run) {
        out.when = recording ? tr("Recording: transmit now") : tr("Not recorded");
        return out;
    }
    out.run = *run;
    QStringList made;
    if (recording) {
        made << tr("Recording");
    } else {
        made << clock(run->startedAtMs);
    }
    if (run->hasVoice()) {
        made << tr("%1 s of voice").arg(qRound(run->voiceSeconds));
    }
    if (run->hasTones()) {
        made << tr("two-tone test");
    }
    const QString dot = QStringLiteral("  \u00b7  ");
    out.when = made.join(dot);
    if (const auto& s = run->setup) {
        out.path = QStringList{inMegahertz(s->carrierHz), s->mode,
                               s->input.isEmpty() ? s->output : QStringLiteral("%1 \u2192 %2").arg(s->output, s->input)}
                       .join(dot);
        out.settings = QStringList{tr("RF %1").arg(s->rfPower), tr("Tune %1").arg(s->tunePower),
                                   tr("APD %1").arg(correctionText(*s))}.join(dot);
        out.chain = s->chain.isEmpty() ? tr("No AetherTX stage on") : s->chain.join(dot);
    }
    return out;
}

} // namespace

TxLinearityReport txLinearityReport(const TxLinearityModel& model, const txlin::LiveSnapshot& figures)
{
    using Slot = TxLinearityModel::RunSlot;
    TxLinearityReport out;
    const TxLinearityModel::Diagnostic& d = model.diagnostic();
    const Run* a = model.run(Slot::A);
    const Run* b = model.run(Slot::B);
    const auto recording = model.recordingRun();
    Pair pair{a, b, true};
    Run now;
    if (a || b || recording) {
        out.sides << side(tr("A"), tr("Run A"), a, recording == Slot::A)
                  << side(tr("B"), tr("Run B"), b, recording == Slot::B);
    } else {
        now.setup = model.setup();
        now.startedAtMs = figures.measuredAtMs;
        now.addVoice(figures);
        now.bursts = int(figures.events.size());
        now.voiceSeconds = 10.0;   // how long bursts are kept
        if (model.transmitting() && !d.latest) {
            for (const TxLinearityModel::PowerSource& source : model.powerSources()) {
                if (const auto reading = model.power(source.id); reading.watts) {
                    Run::addPower(now.voicePower, source.id, source.name, *reading.watts, reading.peakWatts);
                }
            }
        }
        if (d.latest && d.latest->measurement.valid) {
            now.tones = d.latest->measurement;
            now.limits = d.latest->limits;
            now.bandEdge = d.latest->bandEdge;
        }
        out.sides << side(QString(), tr("Now"), &now, false);
        out.sides.first().when = now.empty() ? tr("Nothing measured yet") : tr("The last measurement");
        pair = {&now, nullptr, false};
    }
    out.tiles = tiles(pair, model.powerSource());
    for (const Report::Section& s : {voiceSection(pair), toneSection(pair), setupSection(pair)}) {
        if (!s.rows.isEmpty()) {
            out.sections << s;
        }
    }
    for (const auto& [run, name] : {std::pair{a, tr("Run A")}, {b, tr("Run B")}}) {
        if (run && run->setupChanged) {
            out.notes << tr("%1: settings changed while it was recorded").arg(name);
        }
    }
    for (const auto& [run, name] : {std::pair{a, tr("Run A")}, {b, tr("Run B")},
                                    {static_cast<const Run*>(&now), tr("Two-tone test")}}) {
        for (const QString& warning : run && run->hasTones() ? run->bandEdge : QStringList()) {
            out.notes << tr("%1: %2").arg(name, warning);
        }
    }
    if ((a && a->hasTones()) || (b && b->hasTones()) || now.hasTones()) {
        out.notes << tr("IMD from one tone; from PEP it is 6 dB lower. Limits: %1").arg(QString::fromLatin1(txlin::csiSource()));
    }
    if (d.latest && !d.latest->measurement.valid) {
        out.notes << tr("Last two-tone test: %1").arg(QString::fromStdString(d.latest->measurement.invalidReason));
    } else if (d.latest && out.compares() && !(a && a->tonesAtMs == d.latest->measuredAtMs)
               && !(b && b->tonesAtMs == d.latest->measuredAtMs)) {
        out.notes << tr("Two-tone test at %1, in neither run: %2")
                         .arg(clock(d.latest->measuredAtMs), QString::fromStdString(d.latest->limits.text));
    }
    if (!d.reason.isEmpty()) {
        out.notes << d.reason;
    }
    if (!figures.reason.empty()) {
        out.notes << QString::fromStdString(figures.reason);
    }
    out.notes += d.warnings;
    out.notes.removeDuplicates();
    return out;
}

QString TxLinearityReport::text() const
{
    const QString tab = QStringLiteral("\t");
    QStringList lines;
    for (const Side& s : sides) {
        lines << s.name + QStringLiteral(": ") + s.when;
    }
    for (const Section& s : sections) {
        lines << QString() << (compares() ? QStringList{s.title, sides[0].name, sides[1].name, tr("B - A")}.join(tab)
                                          : s.title);
        for (const Row& r : s.rows) {
            lines << (compares() ? QStringList{r.label, r.a, r.b, r.change} : QStringList{r.label, r.a}).join(tab);
        }
    }
    if (!notes.isEmpty()) {
        lines << QString() << notes;
    }
    return lines.join(QLatin1Char('\n'));
}

QString TxLinearityReport::html() const
{
    QString out;
    for (const Side& s : sides) {
        out += QStringLiteral("<p><b>%1</b> %2</p>").arg(s.name.toHtmlEscaped(), s.when.toHtmlEscaped());
    }
    const auto line = [this](const QStringList& cells, const char* tag) {
        QString row = QStringLiteral("<tr>");
        for (qsizetype i = 0; i < (compares() ? 4 : 2); ++i) {
            row += QStringLiteral("<%1 align=\"left\">%2</%1>").arg(QLatin1String(tag), cells.value(i).toHtmlEscaped());
        }
        return row + QStringLiteral("</tr>");
    };
    for (const Section& s : sections) {
        out += QStringLiteral("<h3>%1</h3><table cellspacing=\"0\" cellpadding=\"3\">").arg(s.title.toHtmlEscaped());
        if (compares()) {
            out += line({QString(), sides[0].name, sides[1].name, tr("B \u2212 A")}, "th");
        }
        for (const Row& r : s.rows) {
            out += line({r.label, r.a, r.b, r.change}, "td");
        }
        out += QStringLiteral("</table>");
    }
    for (const QString& note : notes) {
        out += QStringLiteral("<p>%1</p>").arg(note.toHtmlEscaped());
    }
    return out;
}

TxLinearityReportDialog::TxLinearityReportDialog(QWidget* parent)
    : CanonWindow(tr("TX Linearity report"), parent, Kind::Workspace)
{
    theme::setContainer(this, QStringLiteral("canon/aetherTx"));
    setGeometryKey(QStringLiteral("TxLinearityReportGeometry"));
    FramelessResizer::install(this);
    setObjectName(QStringLiteral("txLinearityReport"));
    applyCanonSheet(bodyWidget(), [] { return QStringLiteral(
        "QWidget#canonBody { background: transparent; }"
        "QScrollArea, QScrollArea > QWidget > QWidget { background: transparent; border: none; }"
        "QTextBrowser { color: {{color.canon.ink}}; background: {{color.canon.nested}};"
        " border: 1px solid {{color.canon.line}}; border-radius: 8px; padding: 6px; font-size: 12px;"
        " selection-background-color: {{color.canon.control}}; selection-color: {{color.canon.ink}}; }"
        "QPushButton { color: {{color.canon.ink}}; background: {{color.canon.key|color.canon.nested}};"
        " border: 1px solid {{color.canon.lineHi}}; border-radius: 6px; padding: 4px 12px;"
        " font-size: 11px; font-weight: 600; }"
        "QPushButton:hover { border-color: {{color.canon.cyan}}; }"
        "QPushButton:checked { color: {{color.canon.keyOnInk|color.canon.onAccent}}; background: {{color.canon.keyOn|color.canon.cyan}};"
        " border-color: {{color.canon.cyan}}; }"
        "QPushButton:focus { border: 2px solid {{color.canon.ink}}; padding: 3px 11px; }")
        // The main window's sheet would fill the pages on glass.
        + (glassMenus() ? QStringLiteral("QStackedWidget, QScrollArea > QWidget { background: transparent; }") : QString())
        + canonScrollBarRules(); });
    auto* col = new QVBoxLayout(bodyWidget());
    col->setContentsMargins(14, 12, 14, 14);
    col->setSpacing(10);
    col->addWidget(makeCanonHeader(tr("TX Linearity report")));
    m_pages = new QStackedWidget(bodyWidget());
    auto* scroll = new QScrollArea(m_pages);
    scroll->setObjectName(QStringLiteral("txLinearityReportScroll"));
    scroll->setAccessibleName(tr("TX Linearity report"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_view = new TxLinearityReportView(scroll);
    scroll->setWidget(m_view);
    m_text = new QTextBrowser(m_pages);
    m_text->setObjectName(QStringLiteral("txLinearityReportText"));
    m_text->setAccessibleName(tr("TX Linearity report"));
    m_text->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    m_pages->addWidget(scroll);
    m_pages->addWidget(m_text);
    col->addWidget(m_pages, 1);
    auto* row = new QHBoxLayout;
    auto* copy = new QPushButton(tr("Copy"), bodyWidget());
    copy->setObjectName(QStringLiteral("txLinearityReportCopy"));
    copy->setAccessibleDescription(tr("Copies the whole report as text"));
    m_asText = new QPushButton(tr("Text"), bodyWidget());
    m_asText->setObjectName(QStringLiteral("txLinearityReportAsText"));
    m_asText->setCheckable(true);
    m_asText->setAccessibleName(tr("Show as text"));
    for (QPushButton* button : {copy, m_asText}) {
        button->setAutoDefault(false);
    }
    row->addWidget(copy);
    row->addWidget(m_asText);
    row->addStretch(1);
    col->addLayout(row);
    connect(copy, &QPushButton::clicked, this, [this] {
        QGuiApplication::clipboard()->setText(m_report.text());
    });
    connect(m_asText, &QPushButton::toggled, this, [this](bool on) {
        updateText();
        m_pages->setCurrentIndex(on ? 1 : 0);
        m_pages->currentWidget()->setFocus();
    });
    scroll->setFocus();   // the arrow keys read it
    setMinimumSize(460, 360);
    resize(780, 900);
}

void TxLinearityReportDialog::setReport(const TxLinearityReport& report)
{
    m_report = report;
    m_view->setReport(m_report);
    updateText();
}

void TxLinearityReportDialog::updateText()
{
    const QString html = m_report.html();
    if (html == m_shown || m_text->textCursor().hasSelection()) {
        return;
    }
    m_shown = html;
    const int place = m_text->verticalScrollBar()->value();
    m_text->setHtml(html);
    m_text->verticalScrollBar()->setValue(place);
}

} // namespace AetherSDR

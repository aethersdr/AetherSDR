// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#include "Ft8ConfigDialog.h"

#include "CanonIndicators.h"
#include "CanonScrollBarStyle.h"
#include "Ft8ConfigStyle.h"
#include "FramelessResizer.h"
#include "ModemChrome.h"
#include "core/DxccColorProvider.h"
#include "models/Ft8FrequencyList.h"
#include "models/Ft8ReceiveModel.h"
#include "models/Ft8Jt9Version.h"
#include "models/Ft8Message.h"
#include "models/Ft8Saver.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QtConcurrent/QtConcurrentRun>
#include <QFontDialog>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QTimeZone>
#include <QTableWidget>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {

QLabel* hint(const QString& text)
{
    auto* l = new QLabel(text);
    l->setObjectName(QStringLiteral("ft8CfgHint"));
    l->setWordWrap(true);
    return l;
}

QLabel* errorLabel(const char* name)
{
    auto* l = new QLabel;
    l->setObjectName(QLatin1String(name));
    l->setWordWrap(true);
    return l;
}

// "Label  [field]  [error]" on one line.
QWidget* formRow(const QString& label, QWidget* field, QLabel* error = nullptr)
{
    auto* w = new QWidget;
    auto* h = new QHBoxLayout(w);
    h->setContentsMargins(0, 0, 0, 0);
    auto* l = new QLabel(label);
    l->setBuddy(field);
    field->setAccessibleName(label);
    l->setMinimumWidth(150);
    h->addWidget(l);
    h->addWidget(field);
    if (error) h->addWidget(error, 1);
    else h->addStretch(1);
    return w;
}

QGroupBox* makeGroup(const QString& title, QVBoxLayout** layout)
{
    auto* g = new QGroupBox(title);
    *layout = new QVBoxLayout(g);
    (*layout)->setContentsMargins(12, 10, 12, 12);
    (*layout)->setSpacing(8);
    return g;
}

QPushButton* plainButton(const QString& text)
{
    auto* b = new QPushButton(text);
    b->setAutoDefault(false);
    return b;
}

QComboBox* makeCombo(const QStringList& options, int current = 0)
{
    auto* c = new QComboBox;
    c->addItems(options);
    c->setCurrentIndex(current);
    return c;
}

// A page: groups stacked in a scroll area.
QWidget* scrollPage(const QList<QWidget*>& parts)
{
    auto* content = new QWidget;
    auto* v = new QVBoxLayout(content);
    v->setContentsMargins(0, 0, 8, 0);
    v->setSpacing(10);
    for (QWidget* p : parts) v->addWidget(p);
    v->addStretch(1);
    auto* area = new QScrollArea;
    area->setWidgetResizable(true);
    area->setFrameShape(QFrame::NoFrame);
    area->setWidget(content);
    return area;
}

bool gridOk(const QString& g)
{
    if (g.isEmpty()) return true;
    if (g.size() != 4 && g.size() != 6) return false;
    if (!Ft8Message::isGrid(g.left(4))) return false;
    static const QRegularExpression sub(QStringLiteral("^[A-X]{2}$"));
    return g.size() == 4 || sub.match(g.mid(4)).hasMatch();
}

} // namespace

Ft8ConfigDialog::Ft8ConfigDialog(const Ft8ToolConfig& current, const QString& radioCall,
                                 const QString& gpsGrid, QWidget* parent)
    : CanonWindow(QStringLiteral("FT8/FT4 Settings"), parent)
    , m_result(current)
    , m_original(current)
    , m_radioCall(radioCall)
    , m_gpsGrid(gpsGrid)
{
    setObjectName(QStringLiteral("Ft8ConfigDialog"));
    setAccessibleName(tr("FT8/FT4 Settings"));
    theme::setContainer(this, QStringLiteral("canon/ft8"));
    setGeometryKey(QStringLiteral("Ft8ConfigDialogGeometry"));
    setReturnClicksDefault(false);   // Return in the search box must not press OK
    FramelessResizer::install(this);
    setMinimumSize(720, 520);
    resize(920, 660);
    applyCanonSheet(bodyWidget(), [] {
        return ModemChrome::styleSheet(ModemChrome::Scale::Dialog, ModemChrome::Look::Canon)
               + ft8ConfigRules() + canonScrollBarRules() + canonSpinArrowRules() + canonIndicatorRules();
    });

    auto* layout = new QVBoxLayout(bodyWidget());
    layout->setContentsMargins(22, 18, 22, 20);
    layout->setSpacing(10);
    layout->addWidget(makeCanonHeader(tr("FT8/FT4 Settings")));

    auto* search = new QLineEdit;
    search->setObjectName(QStringLiteral("ft8CfgSearch"));
    search->setPlaceholderText(tr("Search settings"));
    search->setClearButtonEnabled(true);
    search->setMinimumHeight(38);
    layout->addWidget(search);

    auto* content = new QSplitter(Qt::Horizontal);
    content->setChildrenCollapsible(false);
    m_nav = new QTreeWidget;
    m_nav->setObjectName(QStringLiteral("ft8CfgNav"));
    m_nav->setHeaderHidden(true);
    m_nav->setRootIsDecorated(false);
    m_nav->setMinimumWidth(220);
    m_nav->setMaximumWidth(320);
    content->addWidget(m_nav);

    auto* pageHost = new QWidget;
    auto* pageLayout = new QVBoxLayout(pageHost);
    pageLayout->setContentsMargins(16, 4, 4, 4);
    pageLayout->setSpacing(10);
    m_pageTitle = new QLabel;
    m_pageTitle->setObjectName(QStringLiteral("ft8CfgTitle"));
    pageLayout->addWidget(m_pageTitle);
    m_pages = new QStackedWidget;
    m_pages->setObjectName(QStringLiteral("ft8CfgPages"));
    pageLayout->addWidget(m_pages, 1);
    content->addWidget(pageHost);
    content->setStretchFactor(1, 1);
    content->setSizes({240, 660});
    layout->addWidget(content, 1);

    connect(m_nav, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* item) {
        if (!item || item->data(0, Qt::UserRole).isNull()) return;
        m_pages->setCurrentIndex(item->data(0, Qt::UserRole).toInt());
        m_pageTitle->setText(item->data(0, Qt::UserRole + 2).toString());
    });
    connect(search, &QLineEdit::textChanged, this, [this](const QString& text) {
        const QString needle = text.trimmed().toLower();
        QTreeWidgetItem* first = nullptr;
        for (int c = 0; c < m_nav->topLevelItemCount(); ++c) {
            QTreeWidgetItem* cat = m_nav->topLevelItem(c);
            bool any = false;
            for (int i = 0; i < cat->childCount(); ++i) {
                QTreeWidgetItem* page = cat->child(i);
                const bool match = needle.isEmpty()
                    || page->data(0, Qt::UserRole + 2).toString().toLower().contains(needle)
                    || page->data(0, Qt::UserRole + 1).toString().contains(needle);
                page->setHidden(!match);
                if (match && !first) first = page;
                any |= match;
            }
            cat->setHidden(!any);
        }
        m_firstMatch = needle.isEmpty() ? nullptr : first;
    });
    connect(search, &QLineEdit::returnPressed, this, [this] {
        if (m_firstMatch) m_nav->setCurrentItem(m_firstMatch);
    });
    buildPages();

    auto* buttons = new QHBoxLayout;
    buttons->addStretch(1);
    auto* cancel = plainButton(tr("Cancel"));
    cancel->setObjectName(QStringLiteral("ft8CfgCancel"));
    auto* ok = new QPushButton(tr("OK"));
    ok->setObjectName(QStringLiteral("ft8CfgOk"));
    ok->setDefault(true);
    buttons->addWidget(cancel);
    buttons->addWidget(ok);
    layout->addLayout(buttons);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);   // Escape does the same
    connect(ok, &QPushButton::clicked, this, &Ft8ConfigDialog::onOk);
}

// Builds every page and the navigation from m_result.
void Ft8ConfigDialog::buildPages()
{
    const QString radioCall = m_radioCall, gpsGrid = m_gpsGrid;

    auto addCategory = [this](const char* name) {
        auto* item = new QTreeWidgetItem(m_nav, {QString::fromLatin1(name)});
        item->setFlags(Qt::ItemIsEnabled);
        QFont f = item->font(0);
        f.setBold(true);
        item->setFont(0, f);
        return item;
    };
    QTreeWidgetItem* station = addCategory("STATION");
    QTreeWidgetItem* receive = addCategory("RECEIVE");
    QTreeWidgetItem* operating = addCategory("OPERATING");
    QTreeWidgetItem* reporting = addCategory("REPORTING");

    m_stationPage = addPage(station, tr("Station"), QStringLiteral("call grid autogrid iaru region compound band selector"),
                            buildStationPage(radioCall, gpsGrid));
    m_decoderPage = addPage(receive, tr("Decoder"), QStringLiteral("decode depth fast normal deep ap jt9 program thread"),
                            buildDecoderPage());
    m_decodeListsPage = addPage(receive, tr("Decode Lists"),
                                QStringLiteral("decode list display dxcc grid worked before blank line font distance miles azimuth state erase"),
                                buildDecodeListsPage());
    m_waterfallPage = addPage(receive, tr("Waterfall"),
                              QStringLiteral("waterfall frequency start end range decode"),
                              buildWaterfallPage());
    m_frequenciesPage = addPage(operating, tr("Frequencies"),
                                QStringLiteral("frequency frequencies band mode working reset defaults"),
                                buildFrequenciesPage());
    m_savingPage = addPage(reporting, tr("Saving"),
                           QStringLiteral("save saving wav audio all.txt directory folder files remove split yearly monthly"),
                           buildSavingPage());

    m_nav->expandAll();
    m_nav->setCurrentItem(m_stationPage);
}

QTreeWidgetItem* Ft8ConfigDialog::addPage(QTreeWidgetItem* category, const QString& name,
                                          const QString& keywords, QWidget* content)
{
    const int index = m_pages->addWidget(content);
    auto* item = new QTreeWidgetItem(category, {name});
    item->setData(0, Qt::UserRole, index);
    item->setData(0, Qt::UserRole + 1, keywords);
    item->setData(0, Qt::UserRole + 2, name);
    item->setToolTip(0, keywords);
    return item;
}

QWidget* Ft8ConfigDialog::buildStationPage(const QString& radioCall, const QString& gpsGrid)
{
    QVBoxLayout* v = nullptr;
    QGroupBox* details = makeGroup(tr("Station Details"), &v);

    const Ft8ToolConfig::Station& s = m_result.station;
    const QString suggested = tr("Suggested from the radio. Saved when you press OK; "
                                 "after that, the radio never changes it.");
    m_myCall = new QLineEdit(s.myCall.isEmpty() ? radioCall.trimmed().toUpper() : s.myCall);
    m_myCall->setObjectName(QStringLiteral("ft8CfgMyCall"));
    m_myCall->setMaxLength(11);
    m_callError = errorLabel("ft8CfgCallError");
    v->addWidget(formRow(tr("My Call:"), m_myCall, m_callError));
    if (s.myCall.isEmpty() && !radioCall.isEmpty()) v->addWidget(hint(suggested));

    m_myGrid = new QLineEdit(s.myGrid.isEmpty() ? gpsGrid.trimmed().toUpper().left(6) : s.myGrid);
    m_myGrid->setObjectName(QStringLiteral("ft8CfgMyGrid"));
    m_myGrid->setMaxLength(6);
    m_gridError = errorLabel("ft8CfgGridError");
    v->addWidget(formRow(tr("My Grid:"), m_myGrid, m_gridError));
    if (s.myGrid.isEmpty() && !gpsGrid.isEmpty()) v->addWidget(hint(suggested));

    m_autoGrid = new QCheckBox(tr("AutoGrid"));
    m_autoGrid->setObjectName(QStringLiteral("ft8CfgAutoGrid"));
    m_autoGrid->setToolTip(tr("Use the radio's GPS grid when it has one"));
    m_autoGrid->setChecked(s.autoGrid);
    v->addWidget(m_autoGrid);

    QVBoxLayout* rv = nullptr;
    QGroupBox* region = makeGroup(tr("Region and message generation"), &rv);
    m_region = makeCombo(Ft8FrequencyList::regionNames(), s.iaruRegion);
    m_region->setObjectName(QStringLiteral("ft8CfgRegion"));
    m_region->setToolTip(tr("Which working frequencies the band selector offers: those for this IARU "
                            "region and those for all regions"));
    rv->addWidget(formRow(tr("IARU Region"), m_region));
    return scrollPage({details, region});
}

QWidget* Ft8ConfigDialog::buildDecoderPage()
{
    QVBoxLayout* v = nullptr;
    QGroupBox* decode = makeGroup(tr("Decode"), &v);
    auto* row = new QHBoxLayout;
    m_depth = new QButtonGroup(this);
    const char* names[] = {"Fast", "Normal", "Deep"};
    for (int i = 0; i < 3; ++i) {
        auto* r = new QRadioButton(tr(names[i]));
        r->setObjectName(QStringLiteral("ft8CfgDepth%1").arg(QLatin1String(names[i])));
        r->setChecked(m_result.decoder.depth == i + 1);
        m_depth->addButton(r, i + 1);
        row->addWidget(r);
    }
    row->addStretch(1);
    v->addLayout(row);
    m_enableAp = new QCheckBox(tr("Enable AP"));
    m_enableAp->setObjectName(QStringLiteral("ft8CfgEnableAp"));
    m_enableAp->setChecked(m_result.decoder.enableAp);
    v->addWidget(m_enableAp);
    // WSJT-X shows Rx in its main window; here it is a setting too (a click on the waterfall sets it).
    m_rxOffset = new QSpinBox;
    m_rxOffset->setObjectName(QStringLiteral("ft8CfgRxOffset"));
    m_rxOffset->setRange(m_result.waterfall.startHz, m_result.waterfall.endHz);
    m_rxOffset->setSuffix(tr(" Hz"));
    m_rxOffset->setValue(m_result.decoder.rxOffsetHz);
    m_rxOffset->setToolTip(tr("The Rx audio offset: the RX/QSO pane's center, and the frequency "
                              "jt9 favors. A click on the waterfall sets it."));
    auto* rxRow = new QHBoxLayout;
    rxRow->addWidget(new QLabel(tr("Rx offset")));
    rxRow->addWidget(m_rxOffset);
    rxRow->addStretch(1);
    v->addLayout(rxRow);
    m_disableClicks = new QCheckBox(tr("Disable clicks on waterfall"));
    m_disableClicks->setObjectName(QStringLiteral("ft8CfgDisableClicks"));
    m_disableClicks->setToolTip(tr("A click on the waterfall no longer sets the Rx offset "
                                   "(Alt+click still does)."));
    m_disableClicks->setChecked(m_result.decoder.disableWaterfallClicks);
    v->addWidget(m_disableClicks);
    v->addWidget(hint(tr("WSJT-X: Decode menu")));

    QVBoxLayout* pv = nullptr;
    QGroupBox* program = makeGroup(tr("Decoder program"), &pv);
    m_jt9Path = new QLineEdit(m_result.decoder.jt9Path);
    m_jt9Path->setObjectName(QStringLiteral("ft8CfgJt9Path"));
    m_jt9Path->setAccessibleName(tr("jt9 program"));
    m_jt9Path->setPlaceholderText(Ft8ReceiveModel::defaultJt9Path());
    auto* browse = plainButton(tr("Browse..."));
    browse->setObjectName(QStringLiteral("ft8CfgJt9Browse"));
    connect(browse, &QPushButton::clicked, this, [this] {
        const QString f = QFileDialog::getOpenFileName(this, tr("jt9 program"), m_jt9Path->text());
        if (!f.isEmpty()) m_jt9Path->setText(f);
    });
    m_jt9Version = new QLabel;
    m_jt9Version->setObjectName(QStringLiteral("ft8CfgJt9Version"));
    auto* pathRow = new QHBoxLayout;
    pathRow->addWidget(m_jt9Path, 1);
    pathRow->addWidget(browse);
    pv->addLayout(pathRow);
    pv->addWidget(m_jt9Version);
    pv->addWidget(hint(tr("Takes effect the next time the window opens")));

    QVBoxLayout* fv = nullptr;
    QGroupBox* freq = makeGroup(tr("Frequency"), &fv);
    fv->addWidget(hint(tr("jt9 decodes the range the Waterfall page sets (Start to End), as WSJT-X "
                          "decodes the span its Wide Graph shows.")));

    QVBoxLayout* dv = nullptr;
    QGroupBox* display = makeGroup(tr("Display"), &dv);
    m_hideAp = new QCheckBox(tr("Hide AP information"));
    m_hideAp->setObjectName(QStringLiteral("ft8CfgHideAp"));
    m_hideAp->setToolTip(tr("Show decoded messages without the a1..a9 tag and the '?'."));
    m_hideAp->setChecked(m_result.decoder.hideAp);
    dv->addWidget(m_hideAp);

    // WSJT-X's Decode menu: the multithreaded FT8 decoder and its Parameters submenu.
    QVBoxLayout* mv = nullptr;
    QGroupBox* multi = makeGroup(tr("Multithreaded FT8 decoder"), &mv);
    const Ft8MultithreadSettings& mt = m_result.decoder.multithread;
    m_mtEnabled = new QCheckBox(tr("Use multithreaded FT8 decoder"));
    m_mtEnabled->setObjectName(QStringLiteral("ft8CfgMtEnabled"));
    m_mtEnabled->setChecked(mt.enabled);
    mv->addWidget(m_mtEnabled);
    auto* form = new QFormLayout;
    m_mtThreads = makeCombo({tr("Auto"), QStringLiteral("1"), QStringLiteral("2"), QStringLiteral("3"),
                             QStringLiteral("4"), QStringLiteral("5"), QStringLiteral("6"), QStringLiteral("7"),
                             QStringLiteral("8"), QStringLiteral("9"), QStringLiteral("10"), QStringLiteral("11"),
                             QStringLiteral("12")}, mt.threads);
    m_mtThreads->setObjectName(QStringLiteral("ft8CfgMtThreads"));
    form->addRow(tr("Number of threads"), m_mtThreads);
    m_mtCycles = makeCombo({QStringLiteral("1"), QStringLiteral("2"), QStringLiteral("3")}, mt.cycles - 1);
    m_mtCycles->setObjectName(QStringLiteral("ft8CfgMtCycles"));
    form->addRow(tr("Decoding cycles"), m_mtCycles);
    m_mtSensitivity = makeCombo({tr("Minimum"), tr("Use low thresholds"), tr("Use subpass")}, mt.sensitivity - 1);
    m_mtSensitivity->setObjectName(QStringLiteral("ft8CfgMtSensitivity"));
    form->addRow(tr("Decoder sensitivity"), m_mtSensitivity);
    m_mtStart = makeCombo({tr("2-Stage"), tr("3-Stage"), tr("Early"), tr("Normal"), tr("Late")}, mt.decoderStart);
    m_mtStart->setObjectName(QStringLiteral("ft8CfgMtStart"));
    form->addRow(tr("Decoder start"), m_mtStart);
    m_mtRxSens = makeCombo({tr("Low"), tr("Medium"), tr("High")}, mt.rxFreqSensitivity - 1);
    m_mtRxSens->setObjectName(QStringLiteral("ft8CfgMtRxSens"));
    form->addRow(tr("QSO RX freq sensitivity"), m_mtRxSens);
    mv->addLayout(form);
    m_mtWideDx = new QCheckBox(tr("Wideband DX Call search"));
    m_mtWideDx->setObjectName(QStringLiteral("ft8CfgMtWideDx"));
    m_mtWideDx->setChecked(mt.wideDxSearch);
    mv->addWidget(m_mtWideDx);
    m_mtHideDupes = new QCheckBox(tr("Hide FT8 dupe messages"));
    m_mtHideDupes->setObjectName(QStringLiteral("ft8CfgMtHideDupes"));
    m_mtHideDupes->setChecked(mt.hideDupes);
    mv->addWidget(m_mtHideDupes);
    mv->addWidget(hint(tr("WSJT-X uses these only with the multithreaded decoder, which needs the jt9 "
                          "from WSJT-X 3.0.2 (3.0.0's fails live). Takes effect at the next slot.")));
    // The jt9 in use: the typed path, else the platform default. Its WSJT-X release gates the group:
    // below 3.0.2, or unknown, the options are disabled and a stored "on" stays as it is.
    const auto syncMt = [this](const Ft8Jt9Version& v) {
        const QString release = v.valid() ? tr("WSJT-X %1").arg(v.text()) : tr("WSJT-X version not known");
        m_jt9Version->setText(v.supported() ? release
                                            : tr("%1: not supported (use WSJT-X %2)").arg(release, Ft8Jt9Version::supportedText()));
        const bool allowed = v.supportsMultithread();
        const QString why = allowed ? QString()
            : v.valid() ? tr("Needs WSJT-X 3.0.2; this jt9 is %1").arg(v.text())
                        : tr("Needs WSJT-X 3.0.2; this jt9's version could not be read");
        const bool on = m_mtEnabled->isChecked();
        m_mtEnabled->setEnabled(allowed);
        m_mtEnabled->setToolTip(why);
        m_mtEnabled->setAccessibleDescription(why);
        for (QWidget* w : {static_cast<QWidget*>(m_mtThreads), static_cast<QWidget*>(m_mtCycles),
                           static_cast<QWidget*>(m_mtSensitivity), static_cast<QWidget*>(m_mtStart),
                           static_cast<QWidget*>(m_mtRxSens), static_cast<QWidget*>(m_mtWideDx),
                           static_cast<QWidget*>(m_mtHideDupes)}) {
            w->setEnabled(allowed && on);
            w->setAccessibleDescription(allowed && !on ? tr("Enable multithreaded decoding first") : why);
            // m_mtStart carries its own explanation; keep it when the group is allowed.
            if (w != m_mtStart) w->setToolTip(why);
            else w->setToolTip(allowed ? tr("When jt9 decodes in the slot: 2-Stage at 11.8 and 14.1 s, "
                                            "3-Stage at 11.8, 13.2 and 14.4 s, Early 13.8 s, Normal 14.1 s, "
                                            "Late 14.4 s.") : why);
        }
    };
    const auto probe = [this, syncMt] {
        const QString input = m_jt9Path->text().trimmed();
        const QString jt9 = input.isEmpty() ? Ft8ReceiveModel::defaultJt9Path() : input;
        const QFileInfo file(jt9);
        const QString name = file.fileName().toLower();
        syncMt({});
        if (!file.isFile() || (name != QLatin1String("jt9") && name != QLatin1String("jt9.exe"))) { return; }
        auto* watcher = new QFutureWatcher<Ft8Jt9Version>(this);
        connect(watcher, &QFutureWatcher<Ft8Jt9Version>::finished, this, [this, watcher, input, syncMt] {
            watcher->deleteLater();
            if (input == m_jt9Path->text().trimmed()) { syncMt(watcher->result()); }
        });
        watcher->setFuture(QtConcurrent::run([jt9] { return Ft8Jt9Version::detect(jt9); }));
    };
    connect(m_mtEnabled, &QCheckBox::toggled, this, probe);
    connect(m_jt9Path, &QLineEdit::editingFinished, this, probe);
    connect(browse, &QPushButton::clicked, this, probe);
    probe();

    QList<QWidget*> parts = {decode, program, freq, display, multi};
    return scrollPage(parts);
}

QWidget* Ft8ConfigDialog::buildDecodeListsPage()
{
    const Ft8ToolConfig::Display& d = m_result.display;
    auto check = [](const char* name, const QString& text, bool on, const QString& tip = QString()) {
        auto* c = new QCheckBox(text);
        c->setObjectName(QLatin1String(name));
        c->setChecked(on);
        if (!tip.isEmpty()) c->setToolTip(tip);
        return c;
    };

    QVBoxLayout* v = nullptr;
    QGroupBox* display = makeGroup(tr("Display"), &v);
    m_showDxcc = check("ft8CfgShowDxcc", tr("Show the DXCC entity"), d.showDxcc,
                       tr("Show the Country column."));
    m_insertBlank = check("ft8CfgInsertBlank", tr("Blank line between decoding periods"), d.insertBlank,
                          tr("A separator row between periods in Band activity."));
    m_detailedBlank = check("ft8CfgDetailedBlank", tr("Show blank line with time stamp"), d.detailedBlank,
                            tr("The separator row shows the period's time, band and decode counts."));
    m_fromTop = check("ft8CfgFromTop", tr("Start new period decodes at top"), d.decodesFromTop,
                      tr("A new period's decodes start at the top of Band activity and do not scroll off "
                         "it, so a decode can be read while decoding goes on."));
    m_principalPrefix = check("ft8CfgPrincipalPrefix", tr("Show principal prefix instead of country name"),
                              d.principalPrefix);
    m_dxccAll = check("ft8CfgDxccAll", tr("Show DXCC for all messages"), d.dxccAllMessages,
                      tr("Otherwise the country is shown on CQ messages only."));
    m_miles = check("ft8CfgMiles", tr("Display distance in miles"), d.miles,
                    tr("Show distance to the DX station in miles rather than kilometers."));
    for (QWidget* w : {static_cast<QWidget*>(m_showDxcc), static_cast<QWidget*>(m_insertBlank),
                       static_cast<QWidget*>(m_detailedBlank), static_cast<QWidget*>(m_fromTop)})
        v->addWidget(w);
    for (QWidget* w : {static_cast<QWidget*>(m_principalPrefix), static_cast<QWidget*>(m_dxccAll),
                       static_cast<QWidget*>(m_miles)})
        v->addWidget(w);
    // WSJT-X: both follow the DXCC check box.
    auto syncDxcc = [this](bool on) {
        m_principalPrefix->setEnabled(on);
        m_dxccAll->setEnabled(on);
    };
    connect(m_showDxcc, &QCheckBox::toggled, this, syncDxcc);
    syncDxcc(m_showDxcc->isChecked());

    m_font = QFont(d.fontFamily);
    if (d.fontPt > 0) m_font.setPointSize(d.fontPt);
    m_fontFamily = d.fontFamily;
    m_fontPt = d.fontPt;
    m_fontButton = plainButton(tr("Decoded Text Font..."));
    m_fontButton->setObjectName(QStringLiteral("ft8CfgFontButton"));
    m_fontLabel = hint(QString());
    m_fontLabel->setObjectName(QStringLiteral("ft8CfgFontLabel"));
    auto showFont = [this] {
        m_fontLabel->setText(m_fontFamily.isEmpty() && m_fontPt == 0
                                 ? tr("Default")
                                 : tr("%1, %2").arg(m_fontFamily.isEmpty() ? tr("default family") : m_fontFamily)
                                       .arg(m_fontPt == 0 ? tr("default size") : QString::number(m_fontPt)));
    };
    showFont();
    connect(m_fontButton, &QPushButton::clicked, this, [this, showFont] {
        bool ok = false;
        const QFont f = QFontDialog::getFont(&ok, m_font, this, tr("Decoded Text Font"));
        if (!ok) return;
        m_font = f;
        m_fontFamily = f.family();
        m_fontPt = f.pointSize() > 0 ? f.pointSize() : 0;
        showFont();
    });
    auto* fontRow = new QHBoxLayout;
    fontRow->addWidget(m_fontButton);
    fontRow->addWidget(m_fontLabel, 1);
    v->addLayout(fontRow);

    QVBoxLayout* av = nullptr;
    QGroupBox* extra = makeGroup(tr("Additional features"), &av);
    m_showDistance = check("ft8CfgShowDistance", tr("Show distance in messages with grid"), d.showDistance,
                           tr("If a station sends a locator, show the distance in Band activity."));
    m_showAzimuth = check("ft8CfgShowAzimuth", tr("Show azimuth in messages with grid"), d.showAzimuth,
                          tr("If a station sends a locator, show the bearing to it in Band activity."));
    av->addWidget(m_showDistance);
    av->addWidget(m_showAzimuth);
    auto* align = new QCheckBox(tr("Align DXCC/distance/azimuth"));
    align->setObjectName(QStringLiteral("ft8CfgAlign"));
    align->setChecked(true);
    align->setEnabled(false);
    align->setToolTip(tr("Always: AetherSDR shows these in columns"));
    align->setAccessibleDescription(align->toolTip());
    av->addWidget(align);
    m_eraseOnBand = check("ft8CfgEraseOnBand", tr("Erase decodes after band change"), d.eraseOnBandChange,
                          tr("Erase Band activity and the RX/QSO pane when the band changes."));
    m_alternateErase = check("ft8CfgAlternateErase", tr("Alternate Erase button behavior"), d.alternateErase,
                             tr("Clear chip: click erases Band activity, right-click the RX/QSO pane, "
                                "double-click both. Unchecked: click erases the RX/QSO pane, "
                                "double-click both."));
    av->addWidget(m_eraseOnBand);
    av->addWidget(m_alternateErase);
    return scrollPage({display, extra});
}

QWidget* Ft8ConfigDialog::buildWaterfallPage()
{
    QVBoxLayout* v = nullptr;
    QGroupBox* freq = makeGroup(tr("Frequency"), &v);
    const Ft8ToolConfig::Waterfall& w = m_result.waterfall;
    m_startHz = new QSpinBox;
    m_startHz->setObjectName(QStringLiteral("ft8CfgStartHz"));
    m_startHz->setRange(0, 3000);
    m_startHz->setSingleStep(50);
    m_startHz->setSuffix(tr(" Hz"));
    m_startHz->setValue(w.startHz);
    m_endHz = new QSpinBox;
    m_endHz->setObjectName(QStringLiteral("ft8CfgEndHz"));
    m_endHz->setRange(500, 3200);
    m_endHz->setSingleStep(50);
    m_endHz->setSuffix(tr(" Hz"));
    m_endHz->setValue(w.endHz);
    m_rangeError = errorLabel("ft8CfgRangeError");
    v->addWidget(formRow(tr("Start"), m_startHz));
    v->addWidget(formRow(tr("End"), m_endHz, m_rangeError));
    v->addWidget(hint(tr("Also the decode range")));
    // The Rx offset (Decoder page) stays inside this range.
    const auto keepRxInRange = [this] { m_rxOffset->setRange(m_startHz->value(), m_endHz->value()); };
    connect(m_startHz, &QSpinBox::valueChanged, this, keepRxInRange);
    connect(m_endHz, &QSpinBox::valueChanged, this, keepRxInRange);

    auto* note = hint(tr("Palette, levels, time span and callsign labels are on the waterfall card's "
                         "Display panel, and change at once."));
    return scrollPage({freq, note});
}

// ---- the Frequencies page -------------------------------------------

namespace {

enum FrequencyColumn { ColMode, ColFrequency, ColRegion, ColDescription, ColSource, ColStart, ColEnd,
                       ColPreferred, ColFrequencyCount };

constexpr const char* kDateFormat = "yyyy-MM-dd HH:mm:ss";

QString dateText(const QDateTime& t)
{
    return t.isValid() ? t.toUTC().toString(QLatin1String(kDateFormat)) : QString();
}

// A UTC date and time as the table shows it; the time (or seconds) may be left off.
// Empty is no date (ok, invalid).
QDateTime parseDate(const QString& text, bool* ok)
{
    *ok = true;
    const QString t = text.trimmed();
    if (t.isEmpty()) return QDateTime();
    for (const char* format : {kDateFormat, "yyyy-MM-dd HH:mm", "yyyy-MM-dd"}) {
        QDateTime d = QDateTime::fromString(t, QLatin1String(format));
        if (d.isValid()) {
            d.setTimeZone(QTimeZone::utc());
            return d;
        }
    }
    *ok = false;
    return QDateTime();
}

// "14.074" or "14,074" (MHz) to Hz, rounded to the hertz.
bool parseMhz(const QString& text, qint64* hz)
{
    bool ok = false;
    const double mhz = QLocale::c().toDouble(QString(text).replace(QLatin1Char(','), QLatin1Char('.')).trimmed(), &ok);
    if (!ok || !std::isfinite(mhz) || std::abs(mhz) > 1.0e6) return false;
    *hz = qint64(std::llround(mhz * 1.0e6));
    return true;
}

QString mhzText(qint64 hz)
{
    return QString::number(double(hz) / 1.0e6, 'f', 6);
}

QComboBox* tableCombo(const QStringList& options, const QString& current)
{
    auto* c = new QComboBox;
    c->addItems(options);
    c->setCurrentText(current);
    c->setFocusPolicy(Qt::StrongFocus);
    return c;
}

QTableWidget* makeEditTable(const char* name, const QStringList& headers)
{
    auto* t = new QTableWidget(0, int(headers.size()));
    t->setObjectName(QLatin1String(name));
    t->setHorizontalHeaderLabels(headers);
    t->horizontalHeader()->setStretchLastSection(true);
    t->setSelectionBehavior(QAbstractItemView::SelectRows);
    t->setSelectionMode(QAbstractItemView::ExtendedSelection);
    return t;
}

// The rows to delete: the selected ones, else the current one.
QList<int> rowsToDelete(const QTableWidget* t)
{
    QList<int> rows;
    for (const QModelIndex& i : t->selectionModel()->selectedRows()) rows.append(i.row());
    if (rows.isEmpty() && t->currentRow() >= 0) rows.append(t->currentRow());
    std::sort(rows.begin(), rows.end(), std::greater<int>());
    return rows;
}

} // namespace

QWidget* Ft8ConfigDialog::buildFrequenciesPage()
{
    QVBoxLayout* v = nullptr;
    QGroupBox* working = makeGroup(tr("Working Frequencies"), &v);
    v->addWidget(hint(tr("WSJT-X's built-in list until you change it. The band selector offers the "
                         "FT8 rows for the IARU region (Station page): the preferred ones first, then "
                         "the others. Frequencies are dial frequencies in MHz; dates are UTC.")));

    m_freqFilter = new QComboBox;
    m_freqFilter->setObjectName(QStringLiteral("ft8CfgFreqFilter"));
    m_freqFilter->addItem(tr("All modes"), QString());
    for (const QString& m : Ft8FrequencyList::modes()) m_freqFilter->addItem(m, m);
    m_freqFilter->setCurrentIndex(m_freqFilter->findData(QStringLiteral("FT8")));
    m_freqFilter->setToolTip(tr("Show only the rows of one mode"));
    v->addWidget(formRow(tr("Show"), m_freqFilter));

    m_freqTable = makeEditTable("ft8CfgFreqTable",
        {tr("Mode"), tr("Frequency (MHz)"), tr("Region"), tr("Description"), tr("Source"),
         tr("Start (UTC)"), tr("End (UTC)"), tr("Preferred")});
    m_freqTable->setMinimumHeight(300);
    m_freqTable->horizontalHeader()->setSectionResizeMode(ColDescription, QHeaderView::Stretch);
    m_freqTable->horizontalHeader()->setStretchLastSection(false);
    m_freqTable->horizontalHeader()->setSectionResizeMode(ColSource, QHeaderView::ResizeToContents);
    m_freqTable->setColumnWidth(ColMode, 90);
    m_freqTable->setColumnWidth(ColFrequency, 120);
    m_freqTable->setColumnWidth(ColRegion, 100);
    m_freqTable->setColumnWidth(ColStart, 150);
    m_freqTable->setColumnWidth(ColEnd, 150);
    m_freqTable->horizontalHeaderItem(ColPreferred)->setToolTip(
        tr("A preferred row is in the band selector's first group"));
    for (const Ft8FrequencyItem& i : m_result.frequencies.list) addFrequencyRow(i);
    applyFrequencyFilter();
    v->addWidget(m_freqTable);

    auto* buttons = new QHBoxLayout;
    QPushButton* add = plainButton(tr("Add"));
    add->setObjectName(QStringLiteral("ft8CfgFreqAdd"));
    QPushButton* del = plainButton(tr("Delete"));
    del->setObjectName(QStringLiteral("ft8CfgFreqDelete"));
    QPushButton* reset = plainButton(tr("Reset to WSJT-X defaults"));
    reset->setObjectName(QStringLiteral("ft8CfgFreqReset"));
    reset->setToolTip(tr("Replace the whole list with WSJT-X's built-in one (applied when you press OK)"));
    buttons->addWidget(add);
    buttons->addWidget(del);
    buttons->addStretch(1);
    buttons->addWidget(reset);
    v->addLayout(buttons);
    m_freqError = errorLabel("ft8CfgFreqError");
    v->addWidget(m_freqError);
    connect(m_freqFilter, &QComboBox::currentIndexChanged, this, [this] { applyFrequencyFilter(); });
    connect(add, &QPushButton::clicked, this, [this] {
        Ft8FrequencyItem item;
        item.mode = m_freqFilter->currentData().toString().isEmpty() ? QStringLiteral("FT8")
                                                                      : m_freqFilter->currentData().toString();
        addFrequencyRow(item);
        applyFrequencyFilter();
        const int row = m_freqTable->rowCount() - 1;
        m_freqTable->setCurrentCell(row, ColFrequency);
        m_freqTable->scrollToItem(m_freqTable->item(row, ColFrequency));
        m_freqTable->editItem(m_freqTable->item(row, ColFrequency));
    });
    connect(del, &QPushButton::clicked, this, [this] {
        for (int row : rowsToDelete(m_freqTable)) m_freqTable->removeRow(row);
    });
    connect(reset, &QPushButton::clicked, this, [this] {
        m_freqTable->setRowCount(0);
        for (const Ft8FrequencyItem& i : Ft8FrequencyList::defaults()) addFrequencyRow(i);
        applyFrequencyFilter();
    });

    return scrollPage({working});
}

void Ft8ConfigDialog::addFrequencyRow(const Ft8FrequencyItem& item)
{
    const int row = m_freqTable->rowCount();
    m_freqTable->insertRow(row);
    m_freqTable->setCellWidget(row, ColMode, tableCombo(Ft8FrequencyList::modes(), item.mode));
    m_freqTable->setItem(row, ColFrequency, new QTableWidgetItem(item.hz > 0 ? mhzText(item.hz) : QString()));
    m_freqTable->setCellWidget(row, ColRegion, tableCombo(Ft8FrequencyList::regionNames(),
                                                          Ft8FrequencyList::regionName(item.region)));
    m_freqTable->setItem(row, ColDescription, new QTableWidgetItem(item.description));
    m_freqTable->setItem(row, ColSource, new QTableWidgetItem(item.source));
    m_freqTable->setItem(row, ColStart, new QTableWidgetItem(dateText(item.start)));
    m_freqTable->setItem(row, ColEnd, new QTableWidgetItem(dateText(item.end)));
    auto* preferred = new QTableWidgetItem;
    preferred->setFlags((preferred->flags() | Qt::ItemIsUserCheckable) & ~Qt::ItemIsEditable);
    preferred->setCheckState(item.preferred ? Qt::Checked : Qt::Unchecked);
    m_freqTable->setItem(row, ColPreferred, preferred);
}

// Hides the rows of other modes than the "Show" choice (rows are filtered here, never dropped).
void Ft8ConfigDialog::applyFrequencyFilter()
{
    const QString mode = m_freqFilter->currentData().toString();
    for (int r = 0; r < m_freqTable->rowCount(); ++r) {
        const auto* combo = qobject_cast<QComboBox*>(m_freqTable->cellWidget(r, ColMode));
        m_freqTable->setRowHidden(r, !mode.isEmpty() && combo && combo->currentText() != mode);
    }
}

bool Ft8ConfigDialog::readFrequencies(QList<Ft8FrequencyItem>* out, QString* error) const
{
    out->clear();
    for (int r = 0; r < m_freqTable->rowCount(); ++r) {
        const QString where = tr("Frequencies, row %1: ").arg(r + 1);
        Ft8FrequencyItem i;
        i.mode = qobject_cast<QComboBox*>(m_freqTable->cellWidget(r, ColMode))->currentText();
        if (!parseMhz(m_freqTable->item(r, ColFrequency)->text(), &i.hz) || i.hz <= 0) {
            *error = where + tr("the frequency must be a number of MHz above 0");
            return false;
        }
        i.region = qobject_cast<QComboBox*>(m_freqTable->cellWidget(r, ColRegion))->currentIndex();
        i.description = m_freqTable->item(r, ColDescription)->text();
        i.source = m_freqTable->item(r, ColSource)->text();
        bool startOk = false, endOk = false;
        i.start = parseDate(m_freqTable->item(r, ColStart)->text(), &startOk);
        i.end = parseDate(m_freqTable->item(r, ColEnd)->text(), &endOk);
        if (!startOk || !endOk) {
            *error = where + tr("a date is written yyyy-MM-dd HH:mm (UTC), or left empty");
            return false;
        }
        if (i.start.isValid() && i.end.isValid() && !(i.start < i.end)) {
            *error = where + tr("the start must be before the end");
            return false;
        }
        i.preferred = m_freqTable->item(r, ColPreferred)->checkState() == Qt::Checked;
        out->append(i);
    }
    return true;
}

// WSJT-X's Save menu (None / Save decoded / Save all, Remove saved files after 30 days, the
// ALL.TXT split) and its Save Directory (mainwindow.ui, Configuration.ui). The directories are
// ours: an empty field means the default under the app's data location.
QWidget* Ft8ConfigDialog::buildSavingPage()
{
    using Saving = Ft8ToolConfig::Saving;
    const Saving& sv = m_result.saving;

    QVBoxLayout* v = nullptr;
    QGroupBox* save = makeGroup(tr("Save"), &v);
    m_saveWav = new QButtonGroup(this);
    auto* wavRow = new QHBoxLayout;
    const struct { const char* name; const char* object; Saving::Wav id; } wavs[] = {
        {"None", "ft8CfgSaveNone", Saving::Wav::None},
        {"Save decoded", "ft8CfgSaveDecoded", Saving::Wav::Decoded},
        {"Save all", "ft8CfgSaveAll", Saving::Wav::All}};
    for (const auto& w : wavs) {
        auto* r = new QRadioButton(tr(w.name));
        r->setObjectName(QLatin1String(w.object));
        r->setChecked(sv.wav == w.id);
        m_saveWav->addButton(r, int(w.id));
        wavRow->addWidget(r);
    }
    wavRow->addStretch(1);
    v->addLayout(wavRow);
    v->addWidget(hint(tr("A slot's audio is saved as a 12 kHz, 16-bit mono .wav named like WSJT-X's, "
                         "yymmdd_hhmmss.wav (UTC). Save decoded keeps only slots that had decodes.")));
    m_removeOld = new QCheckBox(tr("Remove saved files after 30 days"));
    m_removeOld->setObjectName(QStringLiteral("ft8CfgRemoveOld"));
    m_removeOld->setToolTip(tr("Checked when the window opens and once a day. Only .wav files named like the ones "
                               "above, in the save directory, are ever removed."));
    m_removeOld->setChecked(sv.removeOld);
    v->addWidget(m_removeOld);

    QVBoxLayout* av = nullptr;
    QGroupBox* allTxt = makeGroup(tr("ALL.TXT"), &av);
    m_allTxt = new QButtonGroup(this);
    auto* allRow = new QHBoxLayout;
    const struct { const char* name; const char* object; Saving::AllTxt id; } splits[] = {
        {"Don't split", "ft8CfgAllTxtNoSplit", Saving::AllTxt::NoSplit},
        {"Split yearly", "ft8CfgAllTxtYearly", Saving::AllTxt::Yearly},
        {"Split monthly", "ft8CfgAllTxtMonthly", Saving::AllTxt::Monthly},
        {"Disable writing", "ft8CfgAllTxtDisabled", Saving::AllTxt::Disabled}};
    for (const auto& s : splits) {
        auto* r = new QRadioButton(tr(s.name));
        r->setObjectName(QLatin1String(s.object));
        r->setChecked(sv.allTxt == s.id);
        m_allTxt->addButton(r, int(s.id));
        allRow->addWidget(r);
    }
    allRow->addStretch(1);
    av->addLayout(allRow);
    av->addWidget(hint(tr("One line per decode that is shown, in WSJT-X's format: date and time, dial "
                          "frequency in MHz, Rx, FT8, then SNR, DT, Hz and the message.")));

    // A directory row: the field (empty means the default), Select... and Open folder.
    auto directoryGroup = [this](const QString& title, QLineEdit** field, const QString& fallback,
                                 const QString& current, const char* fieldName, const char* selectName,
                                 const char* openName, const QString& dialogTitle) {
        QVBoxLayout* dv = nullptr;
        QGroupBox* box = makeGroup(title, &dv);
        auto* edit = new QLineEdit(current);
        edit->setObjectName(QLatin1String(fieldName));
        edit->setPlaceholderText(fallback);
        *field = edit;
        auto* select = plainButton(tr("Select"));
        select->setObjectName(QLatin1String(selectName));
        connect(select, &QPushButton::clicked, this, [this, edit, fallback, dialogTitle] {
            const QString start = edit->text().isEmpty() ? fallback : edit->text();
            const QString dir = QFileDialog::getExistingDirectory(this, dialogTitle, start);
            if (!dir.isEmpty()) edit->setText(dir);
        });
        auto* open = plainButton(tr("Open folder"));
        open->setObjectName(QLatin1String(openName));
        connect(open, &QPushButton::clicked, this, [edit, fallback] {
            const QString dir = edit->text().trimmed().isEmpty() ? fallback : edit->text().trimmed();
            QDir().mkpath(dir);
            QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
        });
        auto* row = new QHBoxLayout;
        row->addWidget(edit, 1);
        row->addWidget(select);
        row->addWidget(open);
        dv->addLayout(row);
        return box;
    };
    QGroupBox* dir = directoryGroup(tr("Save Directory"), &m_saveDir, Ft8Saver::defaultSaveDir(), sv.saveDir,
                                    "ft8CfgSaveDir", "ft8CfgSaveDirSelect", "ft8CfgSaveDirOpen", tr("Save Directory"));
    qobject_cast<QVBoxLayout*>(dir->layout())->addWidget(hint(tr("The .wav files. Empty: the default shown.")));
    QGroupBox* logDir = directoryGroup(tr("ALL.TXT Directory"), &m_allTxtDir, Ft8Saver::defaultAllTxtDir(),
                                       sv.allTxtDir, "ft8CfgAllTxtDir", "ft8CfgAllTxtDirSelect",
                                       "ft8CfgAllTxtDirOpen", tr("ALL.TXT Directory"));
    qobject_cast<QVBoxLayout*>(logDir->layout())->addWidget(hint(tr("WSJT-X keeps ALL.TXT in its log directory, "
                                                                    "apart from the audio. Empty: the default shown.")));
    m_saveError = errorLabel("ft8CfgSaveError");
    qobject_cast<QVBoxLayout*>(logDir->layout())->addWidget(m_saveError);
    return scrollPage({save, allTxt, dir, logDir});
}

// Selects the page, shows the reason next to the field and keeps the window open.
bool Ft8ConfigDialog::fail(QTreeWidgetItem* page, QLabel* error, const QString& text, QWidget* field)
{
    m_nav->setCurrentItem(page);
    error->setText(text);
    field->setFocus();
    return false;
}

// Every control's value on top of m_result (which carries what has no control). Unvalidated: onOk() checks the
// call, the grid, the range and the exchanges first; false only when a table cell cannot be read.
bool Ft8ConfigDialog::gather(Ft8ToolConfig* out, QString* tableError) const
{
    const QString call = m_myCall->text().trimmed().toUpper();
    const QString grid = m_myGrid->text().trimmed().toUpper();
    QList<Ft8FrequencyItem> frequencies;
    if (!readFrequencies(&frequencies, tableError)) return false;

    Ft8ToolConfig c = m_result;
    c.frequencies.list = frequencies;
    c.saving.wav = Ft8ToolConfig::Saving::Wav(m_saveWav->checkedId());
    c.saving.removeOld = m_removeOld->isChecked();
    c.saving.allTxt = Ft8ToolConfig::Saving::AllTxt(m_allTxt->checkedId());
    c.saving.saveDir = m_saveDir->text();
    c.saving.allTxtDir = m_allTxtDir->text();
    c.station.myCall = call;
    c.station.myGrid = grid;
    c.station.autoGrid = m_autoGrid->isChecked();
    c.station.iaruRegion = m_region->currentIndex();
    c.decoder.depth = m_depth->checkedId();
    c.decoder.enableAp = m_enableAp->isChecked();
    c.decoder.jt9Path = m_jt9Path->text();
    c.waterfall.startHz = m_startHz->value();
    c.waterfall.endHz = m_endHz->value();
    c.decoder.rxOffsetHz = m_rxOffset->value();
    c.decoder.disableWaterfallClicks = m_disableClicks->isChecked();
    c.decoder.hideAp = m_hideAp->isChecked();
    c.decoder.multithread.enabled = m_mtEnabled->isChecked();
    c.decoder.multithread.threads = m_mtThreads->currentIndex();
    c.decoder.multithread.cycles = m_mtCycles->currentIndex() + 1;
    c.decoder.multithread.sensitivity = m_mtSensitivity->currentIndex() + 1;
    c.decoder.multithread.decoderStart = m_mtStart->currentIndex();
    c.decoder.multithread.rxFreqSensitivity = m_mtRxSens->currentIndex() + 1;
    c.decoder.multithread.wideDxSearch = m_mtWideDx->isChecked();
    c.decoder.multithread.hideDupes = m_mtHideDupes->isChecked();
    Ft8ToolConfig::Display& d = c.display;
    d.showDxcc = m_showDxcc->isChecked();
    d.insertBlank = m_insertBlank->isChecked();
    d.detailedBlank = m_detailedBlank->isChecked();
    d.decodesFromTop = m_fromTop->isChecked();
    d.principalPrefix = m_principalPrefix->isChecked();
    d.dxccAllMessages = m_dxccAll->isChecked();
    d.miles = m_miles->isChecked();
    d.showDistance = m_showDistance->isChecked();
    d.showAzimuth = m_showAzimuth->isChecked();
    d.eraseOnBandChange = m_eraseOnBand->isChecked();
    d.alternateErase = m_alternateErase->isChecked();
    d.fontFamily = m_fontFamily;
    d.fontPt = m_fontPt;
    *out = c;
    return true;
}

void Ft8ConfigDialog::onOk()
{
    for (QLabel* e : {m_callError, m_gridError, m_rangeError, m_freqError, m_saveError}) e->clear();

    const QString call = m_myCall->text().trimmed().toUpper();
    const QString grid = m_myGrid->text().trimmed().toUpper();
    if (!call.isEmpty() && !Ft8Message::looksLikeCall(Ft8Message::bareCall(call))) {
        fail(m_stationPage, m_callError, tr("Not a callsign"), m_myCall);
        return;
    }
    if (!gridOk(grid)) {
        fail(m_stationPage, m_gridError, tr("A grid is 4 or 6 characters, like EM13 or EM13xx"), m_myGrid);
        return;
    }
    if (m_endHz->value() < m_startHz->value() + 500) {
        fail(m_waterfallPage, m_rangeError, tr("End must be at least 500 Hz above Start"), m_endHz);
        return;
    }

    for (QLineEdit* dirField : {m_saveDir, m_allTxtDir}) {
        const QString path = dirField->text().trimmed();
        if (!path.isEmpty() && QFileInfo::exists(path) && !QFileInfo(path).isDir()) {
            fail(m_savingPage, m_saveError, tr("%1 is a file, not a directory").arg(path), dirField);
            return;
        }
    }

    QString tableError;
    Ft8ToolConfig c;
    if (!gather(&c, &tableError)) {
        fail(m_frequenciesPage, m_freqError, tableError, m_freqTable);
        return;
    }
    c.normalize();
    m_result = c;
    accept();
}

void Ft8ConfigDialog::reject()
{
    m_result = m_original;
    CanonWindow::reject();
}

} // namespace AetherSDR

// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#include "Ft8ConfigDialog.h"

#include "CanonIndicators.h"
#include "CanonScrollBarStyle.h"
#include "Ft8ConfigStyle.h"
#include "FramelessResizer.h"
#include "GlassColorDialog.h"
#include "ModemChrome.h"
#include "core/AppSettings.h"
#include "core/CtyDatParser.h"
#include "core/DxccColorProvider.h"
#include "core/ThemeManager.h"
#include "models/Ft8AlertPlayer.h"
#include "models/Ft8Alerts.h"
#include "models/Ft8DecodeFilter.h"
#include "models/Ft8FrequencyList.h"
#include "models/Ft8Highlighter.h"
#include "models/Ft8ReceiveModel.h"
#include "models/Ft8Jt9Version.h"
#include "models/Ft8LotwUsers.h"
#include "models/Ft8Message.h"
#include "models/Ft8Saver.h"

#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QColorDialog>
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
#include <QIcon>
#include <QLabel>
#include <QPainter>
#include <QPixmap>
#include <QLineEdit>
#include <QLocale>
#include <QListWidget>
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
#include <functional>
#include <utility>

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

// Qt draws an empty tick box in a table too dark to see on a dark theme. A light one keeps Qt's own.
QString ft8TableCheckRules()
{
    return detail::canonColour(nullptr, "nested").lightness() < 128
        ? canonItemCheckRules(QStringLiteral("QTableWidget")) : QString();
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

// The Filters page's "Country names...": every cty.dat entity as the Territory fields match it,
// searchable, with WSJT-X's abbreviations listed. Short-lived: a pick fills a field and the
// window stays open for the next. Styled like the settings window.
class CountryNamesDialog : public CanonWindow {
public:
    using UseFn = std::function<void(int territory, const QString& name)>;

    CountryNamesDialog(const CtyDatParser* cty, UseFn use, QWidget* parent)
        : CanonWindow(QObject::tr("Country names"), parent)
    {
        setObjectName(QStringLiteral("Ft8CountryNamesDialog"));
        theme::setContainer(this, QStringLiteral("canon/ft8"));
        setGeometryKey(QStringLiteral("Ft8CountryNamesDialogGeometry"));
        setAttribute(Qt::WA_DeleteOnClose);
        FramelessResizer::install(this);
        applyCanonSheet(bodyWidget(), [] {
            return ModemChrome::styleSheet(ModemChrome::Scale::Dialog, ModemChrome::Look::Canon)
                   + ft8ConfigRules() + canonScrollBarRules() + canonSpinArrowRules() + canonIndicatorRules();
        });

        auto* layout = new QVBoxLayout(bodyWidget());
        layout->setContentsMargins(22, 18, 22, 20);
        layout->setSpacing(10);
        layout->addWidget(makeCanonHeader(QObject::tr("Country names")));
        layout->addWidget(hint(QObject::tr(
            "A Territory matches stations whose country name contains its text, anywhere in it "
            "and with the case as written. Names are abbreviated first, as in the list below; "
            "pick one to use it, or type any part of one (for example Is. for every island entity).")));

        auto* search = new QLineEdit;
        search->setObjectName(QStringLiteral("ft8CfgCountrySearch"));
        search->setPlaceholderText(QObject::tr("Search names, prefixes and continents"));
        search->setClearButtonEnabled(true);
        search->setAccessibleName(QObject::tr("Search country names"));
        layout->addWidget(search);

        m_table = new QTableWidget(0, 3);
        m_table->setObjectName(QStringLiteral("ft8CfgCountryTable"));
        m_table->setAccessibleName(QObject::tr("Country names"));
        m_table->setHorizontalHeaderLabels({QObject::tr("Country name"), QObject::tr("Prefix"), QObject::tr("Continent")});
        m_table->horizontalHeader()->setStretchLastSection(true);
        m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
        m_table->verticalHeader()->setVisible(false);
        m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
        m_table->setSelectionMode(QAbstractItemView::SingleSelection);
        m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        if (cty && cty->isLoaded()) {
            const QList<Ft8DecodeFilter::CountryName> names = Ft8DecodeFilter::countryNames(*cty);
            m_table->setRowCount(int(names.size()));
            for (int r = 0; r < names.size(); ++r) {
                m_table->setItem(r, 0, new QTableWidgetItem(names[r].name));
                m_table->setItem(r, 1, new QTableWidgetItem(names[r].prefix));
                m_table->setItem(r, 2, new QTableWidgetItem(names[r].continent));
            }
        } else {
            layout->addWidget(hint(QObject::tr("The country list (cty.dat) is not loaded.")));
        }

        auto* abbrevs = new QTableWidget(0, 2);
        abbrevs->setObjectName(QStringLiteral("ft8CfgAbbrevTable"));
        abbrevs->setAccessibleName(QObject::tr("Abbreviations"));
        abbrevs->setHorizontalHeaderLabels({QObject::tr("Text in the name"), QObject::tr("Becomes")});
        abbrevs->horizontalHeader()->setStretchLastSection(true);
        abbrevs->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
        abbrevs->verticalHeader()->setVisible(false);
        abbrevs->setSelectionMode(QAbstractItemView::NoSelection);
        abbrevs->setEditTriggers(QAbstractItemView::NoEditTriggers);
        const auto& pairs = Ft8DecodeFilter::abbreviations();
        abbrevs->setRowCount(int(pairs.size()));
        for (int r = 0; r < pairs.size(); ++r) {
            abbrevs->setItem(r, 0, new QTableWidgetItem(QStringLiteral("\"%1\"").arg(pairs[r].first)));
            abbrevs->setItem(r, 1, new QTableWidgetItem(pairs[r].second.isEmpty()
                                                            ? QObject::tr("(removed)")
                                                            : QStringLiteral("\"%1\"").arg(pairs[r].second)));
        }

        auto* split = new QSplitter(Qt::Vertical);
        split->setChildrenCollapsible(false);
        split->addWidget(m_table);
        auto* abbrevBox = new QWidget;
        auto* av = new QVBoxLayout(abbrevBox);
        av->setContentsMargins(0, 0, 0, 0);
        av->addWidget(new QLabel(QObject::tr("Abbreviations, applied in this order")));
        av->addWidget(abbrevs, 1);
        split->addWidget(abbrevBox);
        split->setStretchFactor(0, 3);
        split->setStretchFactor(1, 1);
        layout->addWidget(split, 1);

        auto* buttons = new QHBoxLayout;
        for (int i = 1; i <= 4; ++i) {
            QPushButton* b = plainButton(QObject::tr("Use for Territory %1").arg(i));
            b->setObjectName(QStringLiteral("ft8CfgCountryUse%1").arg(i));
            b->setEnabled(false);
            m_use[size_t(i - 1)] = b;
            buttons->addWidget(b);
            QObject::connect(b, &QPushButton::clicked, this, [this, i, use] {
                const int row = m_table->currentRow();
                if (row >= 0 && use) use(i, m_table->item(row, 0)->text());
            });
        }
        buttons->addStretch(1);
        QPushButton* close = plainButton(QObject::tr("Close"));
        close->setObjectName(QStringLiteral("ft8CfgCountryClose"));
        QObject::connect(close, &QPushButton::clicked, this, &QWidget::close);
        buttons->addWidget(close);
        layout->addLayout(buttons);

        QObject::connect(m_table, &QTableWidget::itemSelectionChanged, this, [this] {
            for (QPushButton* b : m_use) b->setEnabled(m_table->currentRow() >= 0 && !m_table->selectedItems().isEmpty());
        });
        ensurePolished();
        setMinimumSize(std::max(520, minimumSizeHint().width()), 460);   // room for the buttons' text
        resize(std::max(600, minimumWidth()), 640);
        QObject::connect(search, &QLineEdit::textChanged, this, [this](const QString& text) {
            const QString needle = text.trimmed();
            for (int r = 0; r < m_table->rowCount(); ++r) {
                bool match = needle.isEmpty();
                for (int c = 0; c < 3 && !match; ++c)
                    match = m_table->item(r, c)->text().contains(needle, Qt::CaseInsensitive);
                m_table->setRowHidden(r, !match);
            }
        });
    }

private:
    QTableWidget* m_table{nullptr};
    std::array<QPushButton*, 4> m_use{};
};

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
                                 const QString& gpsGrid, QWidget* parent,
                                 DxccColorProvider* dxcc, Ft8LotwUsers* lotw, const CtyDatParser* cty,
                                 Ft8AlertPlayer* alertPlayer)
    : CanonWindow(QStringLiteral("FT8/FT4 Settings"), parent)
    , m_result(current)
    , m_original(current)
    , m_radioCall(radioCall)
    , m_gpsGrid(gpsGrid)
    , m_dxcc(dxcc)
    , m_lotw(lotw)
    , m_cty(cty ? cty : (dxcc ? dxcc->ctyParser() : nullptr))
    , m_alertPlayer(alertPlayer)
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
               + ft8ConfigRules() + canonScrollBarRules() + canonSpinArrowRules() + canonIndicatorRules()
               + ft8TableCheckRules();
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
    m_colorsPage = addPage(receive, tr("Colors"),
                           QStringLiteral("colors highlight lotw rescan adif dxcc"),
                           buildColorsPage());
    m_filtersPage = addPage(receive, tr("Filters"),
                            QStringLiteral("filter hide show callsign keyword band activity ignore continent territory whitelist blacklist always pass cq only worked"),
                            buildFiltersPage());
    m_alertsPage = addPage(receive, tr("Alerts"),
                           QStringLiteral("alert audio sound tone voice test new dxcc grid continent zone wanted my call cq"),
                           buildAlertsPage());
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
    m_reduceFalse = new QCheckBox(tr("Reduce false decodes"));
    m_reduceFalse->setObjectName(QStringLiteral("ft8CfgReduceFalse"));
    m_reduceFalse->setToolTip(tr("Hide decodes that WSJT-X's rules judge likely false: odd message shapes "
                                 "at low SNR, and callsigns not in ALLCALL7.TXT below -20 dB."));
    m_reduceFalse->setChecked(m_result.decoder.reduceFalseDecodes);
    dv->addWidget(m_reduceFalse);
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
    m_showDxcc = check("ft8CfgShowDxcc", tr("Show DXCC, grid, and worked-before status"), d.showDxcc,
                       tr("Show the Country column. Worked-before status comes with highlighting."));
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

// ---- the Colors page --------------------------------------------------------------

namespace {

enum RuleColumn { ColRule, ColColor, ColRuleCount };

// A rule's name drawn in its color, made readable on the table's surface (the
// color itself is stored as chosen).
void paintRuleName(QTableWidgetItem* item, const QString& color)
{
    const QColor surface = ThemeManager::instance().color(QStringLiteral("color.canon.nested"));
    item->setForeground(Ft8Highlighter::readable(QColor(color), surface));
}

// A rule's color as a small rounded swatch with a thin border, drawn as the item's icon.
QIcon swatchIcon(const QColor& color)
{
    const qreal dpr = qApp->devicePixelRatio();
    QPixmap pm(QSize(40, 16) * dpr);
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(ThemeManager::instance().color(QStringLiteral("color.canon.lineHi")), 1));
    p.setBrush(color);
    p.drawRoundedRect(QRectF(0.5, 0.5, 39, 15), 3, 3);
    return QIcon(pm);
}

} // namespace

QWidget* Ft8ConfigDialog::buildColorsPage()
{
    const Ft8ToolConfig::Highlight& h = m_result.highlight;
    m_rules = h.rules;

    QVBoxLayout* v = nullptr;
    QGroupBox* box = makeGroup(tr("Highlighting"), &v);
    v->addWidget(hint(tr("The first enabled rule that applies to a message sets its color "
                         "(WSJT-X's order). The same color colors the text in the decode lists, the "
                         "markers on the map and the waterfall labels, adjusted where needed to read on each.")));

    m_ruleTable = new QTableWidget(0, ColRuleCount);
    m_ruleTable->setObjectName(QStringLiteral("ft8CfgRules"));
    m_ruleTable->setAccessibleName(tr("Highlighting rules, in order"));
    m_ruleTable->setHorizontalHeaderLabels({tr("Highlight Type"), tr("Color")});
    m_ruleTable->horizontalHeader()->setStretchLastSection(true);
    m_ruleTable->horizontalHeader()->setSectionResizeMode(ColRule, QHeaderView::Stretch);
    m_ruleTable->verticalHeader()->setVisible(false);
    m_ruleTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_ruleTable->setSelectionMode(QAbstractItemView::SingleSelection);
    m_ruleTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_ruleTable->setMinimumHeight(360);
    m_ruleTable->setIconSize(QSize(40, 16));
    v->addWidget(m_ruleTable);
    connect(m_ruleTable, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* item) {
        if (item->column() != ColRule) return;
        const int row = item->row();
        if (row >= 0 && row < m_rules.size()) m_rules[row].enabled = item->checkState() == Qt::Checked;
        syncFilterHighlights();
    });

    auto* edit = new QHBoxLayout;
    const struct { const char* name; const char* text; } buttons[] = {
        {"ft8CfgRuleColor", "Color..."}, {"ft8CfgRuleDefault", "Default"},
        {"ft8CfgRuleUp", "Move up"},     {"ft8CfgRuleDown", "Move down"},
    };
    for (const auto& b : buttons) {
        QPushButton* btn = plainButton(tr(b.text));
        btn->setObjectName(QLatin1String(b.name));
        edit->addWidget(btn);
        const QString n = QLatin1String(b.name);
        if (n == QLatin1String("ft8CfgRuleColor")) connect(btn, &QPushButton::clicked, this, [this] { chooseRuleColor(); });
        else if (n == QLatin1String("ft8CfgRuleDefault")) connect(btn, &QPushButton::clicked, this, [this] { defaultRuleColor(); });
        else if (n == QLatin1String("ft8CfgRuleUp")) connect(btn, &QPushButton::clicked, this, [this] { moveRule(-1); });
        else connect(btn, &QPushButton::clicked, this, [this] { moveRule(1); });
    }
    edit->addStretch(1);
    v->addLayout(edit);
    refreshRuleTable(0);

    m_hlByMode = new QCheckBox(tr("Highlight by Mode"));
    m_hlByMode->setObjectName(QStringLiteral("ft8CfgHlByMode"));
    m_hlByMode->setToolTip(tr("Worked before means worked in this mode (FT8 counts as a data mode in the log)"));
    m_hlByMode->setChecked(h.byMode);
    m_hlWae = new QCheckBox(tr("Include extra WAE entities"));
    m_hlWae->setObjectName(QStringLiteral("ft8CfgHlWae"));
    m_hlWae->setToolTip(tr("Show and count WAE entities (Sicily, Bear Island, ...) as their own. Off: as their DXCC entity, as the ARRL does"));
    m_hlWae->setChecked(h.includeWae);
    m_hlOnlyFields = new QCheckBox(tr("Only grid Fields sought"));
    m_hlOnlyFields->setObjectName(QStringLiteral("ft8CfgHlOnlyFields"));
    m_hlOnlyFields->setToolTip(tr("A grid is new only when its field (the first two letters) is new"));
    m_hlOnlyFields->setChecked(h.onlyFields);
    m_hl73 = new QCheckBox(tr("Highlight also messages with 73 or RR73"));
    m_hl73->setObjectName(QStringLiteral("ft8CfgHl73"));
    m_hl73->setChecked(h.also73);
    m_hlAllFrom = new QCheckBox(tr("Highlight all messages from a station (not only CQs)"));
    m_hlAllFrom->setObjectName(QStringLiteral("ft8CfgHlAllFrom"));
    m_hlAllFrom->setToolTip(tr("Not in WSJT-X. The worked-before and LoTW rules judge the sender of any "
                               "message, so a station that meets your criteria shows before it calls CQ. "
                               "The grid rules still need a grid in the message."));
    m_hlAllFrom->setChecked(h.allFromStation);
    for (QCheckBox* c : {m_hlByMode, m_hlWae, m_hlOnlyFields, m_hl73, m_hlAllFrom}) v->addWidget(c);

    auto* resets = new QHBoxLayout;
    for (int scheme = 1; scheme <= 2; ++scheme) {
        auto* b = plainButton(tr("Reset Highlighting to Default %1").arg(scheme));
        b->setObjectName(QStringLiteral("ft8CfgReset%1").arg(scheme));
        resets->addWidget(b);
        connect(b, &QPushButton::clicked, this, [this, scheme] {
            m_rules = scheme == 1 ? Ft8ToolConfig::Highlight::scheme1() : Ft8ToolConfig::Highlight::scheme2();
            refreshRuleTable(0);
        });
    }
    resets->addStretch(1);
    v->addLayout(resets);

    // The log the "New ..." rules read is the one the DX Cluster window's spot coloring uses.
    QVBoxLayout* lv = nullptr;
    QGroupBox* log = makeGroup(tr("Log"), &lv);
    auto* adifPath = new QLineEdit(AppSettings::instance().value(QStringLiteral("DxccAdifFilePath"), QString()).toString());
    adifPath->setObjectName(QStringLiteral("ft8CfgAdifPath"));
    adifPath->setReadOnly(true);
    adifPath->setMinimumWidth(320);
    adifPath->setPlaceholderText(tr("No ADIF log chosen: every New rule reads as new"));
    lv->addWidget(formRow(tr("ADIF log:"), adifPath));
    lv->addWidget(hint(tr("Chosen in Settings > SpotHub... > Display (the log the spot colors use).")));
    auto* logRow = new QHBoxLayout;
    auto* rescan = plainButton(tr("Rescan ADIF Log"));
    rescan->setObjectName(QStringLiteral("ft8CfgRescan"));
    auto* logStatus = new QLabel;
    logStatus->setObjectName(QStringLiteral("ft8CfgLogStatus"));
    logRow->addWidget(rescan);
    logRow->addWidget(logStatus, 1);
    lv->addLayout(logRow);
    if (m_dxcc) {
        const auto showCounts = [logStatus](int qsos, int entities) {
            logStatus->setText(tr("%1 QSOs / %2 entities").arg(qsos).arg(entities));
        };
        showCounts(m_dxcc->qsoCount(), m_dxcc->entityCount());
        connect(m_dxcc, &DxccColorProvider::importStarted, this, [logStatus] { logStatus->setText(tr("Updating...")); });
        connect(m_dxcc, &DxccColorProvider::importFinished, this, showCounts);
        connect(rescan, &QPushButton::clicked, this, [this, adifPath, logStatus] {
            if (adifPath->text().isEmpty()) {
                logStatus->setText(tr("Choose a log in Settings > SpotHub... > Display first."));
                return;
            }
            m_dxcc->importAdifFile(adifPath->text());
        });
    } else {
        rescan->setEnabled(false);
        rescan->setToolTip(tr("Needs the running application's log"));
        rescan->setAccessibleDescription(rescan->toolTip());
    }

    QVBoxLayout* tv = nullptr;
    QGroupBox* lotw = makeGroup(tr("Logbook of the World User Validation"), &tv);
    m_lotwUrl = new QLineEdit(h.lotwUrl);
    m_lotwUrl->setObjectName(QStringLiteral("ft8CfgLotwUrl"));
    m_lotwUrl->setMinimumWidth(320);
    tv->addWidget(formRow(tr("Users CSV file URL:"), m_lotwUrl));
    m_lotwDays = new QSpinBox;
    m_lotwDays->setObjectName(QStringLiteral("ft8CfgLotwDays"));
    m_lotwDays->setRange(0, 9999);
    m_lotwDays->setValue(h.lotwDays);
    tv->addWidget(formRow(tr("Age of last upload less than (days):"), m_lotwDays));
    auto* fetchRow = new QHBoxLayout;
    auto* fetch = plainButton(tr("Fetch Now"));
    fetch->setObjectName(QStringLiteral("ft8CfgLotwFetch"));
    auto* lotwStatus = new QLabel;
    lotwStatus->setObjectName(QStringLiteral("ft8CfgLotwStatus"));
    lotwStatus->setWordWrap(true);
    lotwStatus->setTextFormat(Qt::PlainText);   // a failed download quotes the server
    fetchRow->addWidget(fetch);
    fetchRow->addWidget(lotwStatus, 1);
    tv->addLayout(fetchRow);
    tv->addWidget(hint(tr("The list is kept in the app's data folder and refreshed weekly. "
                          "Only the public file is read; nothing is sent.")));
    if (m_lotw) {
        lotwStatus->setText(tr("%1 records").arg(m_lotw->count()));
        connect(m_lotw, &Ft8LotwUsers::loaded, lotwStatus,
                [lotwStatus](int count) { lotwStatus->setText(tr("%1 records").arg(count)); });
        connect(m_lotw, &Ft8LotwUsers::status, lotwStatus, &QLabel::setText);
        connect(fetch, &QPushButton::clicked, this, [this] { m_lotw->fetchNow(m_lotwUrl->text()); });
    } else {
        fetch->setEnabled(false);
        fetch->setToolTip(tr("Needs the running application"));
        fetch->setAccessibleDescription(fetch->toolTip());
    }
    return scrollPage({box, log, lotw});
}

void Ft8ConfigDialog::refreshRuleTable(int select)
{
    const QSignalBlocker block(m_ruleTable);
    m_ruleTable->setRowCount(0);
    m_ruleTable->setRowCount(int(m_rules.size()));
    for (int r = 0; r < m_rules.size(); ++r) {
        const Ft8ToolConfig::Highlight::Rule& rule = m_rules[r];
        auto* name = new QTableWidgetItem(Ft8ToolConfig::Highlight::ruleName(rule.key));
        name->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        name->setCheckState(rule.enabled ? Qt::Checked : Qt::Unchecked);
        paintRuleName(name, rule.color);   // the name in its (readable) color
        m_ruleTable->setItem(r, ColRule, name);
        auto* swatch = new QTableWidgetItem;
        swatch->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        swatch->setData(Qt::DecorationRole, swatchIcon(QColor(rule.color)));   // never the background: selection covers that
        swatch->setToolTip(rule.color);
        swatch->setData(Qt::AccessibleTextRole, rule.color);
        m_ruleTable->setItem(r, ColColor, swatch);
    }
    if (select >= 0 && select < m_rules.size()) m_ruleTable->selectRow(select);
    syncFilterHighlights();
}

// The Filters page's highlight check boxes show the same enabled flags as the Colors table.
void Ft8ConfigDialog::syncFilterHighlights()
{
    for (auto it = m_filterHl.cbegin(); it != m_filterHl.cend(); ++it)
        for (const Ft8ToolConfig::Highlight::Rule& r : m_rules)
            if (r.key == it.key()) {
                const QSignalBlocker block(it.value());
                it.value()->setChecked(r.enabled);
            }
}

void Ft8ConfigDialog::chooseRuleColor()
{
    const int row = m_ruleTable->currentRow();
    if (row < 0 || row >= m_rules.size()) return;
    const QColor c = QColorDialog::getColor(QColor(m_rules[row].color), this, tr("Rule color"), glassColorOptions());
    if (!c.isValid()) return;
    m_rules[row].color = c.name(QColor::HexRgb);
    refreshRuleTable(row);
}

void Ft8ConfigDialog::defaultRuleColor()
{
    const int row = m_ruleTable->currentRow();
    if (row < 0 || row >= m_rules.size()) return;
    m_rules[row].color = Ft8ToolConfig::Highlight::defaultColor(m_rules[row].key);
    refreshRuleTable(row);
}

void Ft8ConfigDialog::moveRule(int delta)
{
    const int row = m_ruleTable->currentRow();
    const int to = row + delta;
    if (row < 0 || to < 0 || to >= m_rules.size()) return;
    m_rules.move(row, to);
    refreshRuleTable(to);
}

// ---- the Filters page -----------------------------------------------------------

namespace {

// An editable list with Add and Delete (WSJT-X has twelve fixed line edits). Entries are
// upper case, as WSJT-X's editingFinished does.
struct ListEditor {
    QWidget* widget = nullptr;
    QListWidget* list = nullptr;
};

ListEditor makeListEditor(const char* name, const QString& label, const QStringList& entries)
{
    ListEditor e;
    e.widget = new QWidget;
    auto* h = new QHBoxLayout(e.widget);
    h->setContentsMargins(0, 0, 0, 0);
    e.list = new QListWidget;
    e.list->setObjectName(QLatin1String(name));
    e.list->setAccessibleName(label);
    e.list->setMaximumHeight(96);
    e.list->setMinimumWidth(220);
    for (const QString& s : entries) {
        auto* item = new QListWidgetItem(s, e.list);
        item->setFlags(item->flags() | Qt::ItemIsEditable);
    }
    QListWidget* list = e.list;
    QObject::connect(list, &QListWidget::itemChanged, list, [list](QListWidgetItem* item) {
        const QString up = item->text().toUpper();
        if (up == item->text()) return;
        const QSignalBlocker block(list);
        item->setText(up);
    });
    auto* buttons = new QVBoxLayout;
    QPushButton* add = plainButton(QObject::tr("Add"));
    add->setObjectName(QLatin1String(name) + QStringLiteral("Add"));
    QPushButton* del = plainButton(QObject::tr("Delete"));
    del->setObjectName(QLatin1String(name) + QStringLiteral("Delete"));
    buttons->addWidget(add);
    buttons->addWidget(del);
    buttons->addStretch(1);
    QObject::connect(add, &QPushButton::clicked, list, [list] {
        auto* item = new QListWidgetItem(QString(), list);
        item->setFlags(item->flags() | Qt::ItemIsEditable);
        list->setCurrentItem(item);
        list->editItem(item);
    });
    QObject::connect(del, &QPushButton::clicked, list, [list] { delete list->takeItem(list->currentRow()); });
    h->addWidget(list, 1);
    h->addLayout(buttons);
    return e;
}

QStringList listEntries(const QListWidget* list)
{
    QStringList out;
    for (int i = 0; i < list->count(); ++i) out.append(list->item(i)->text());
    return out;   // normalize() trims, drops empty and repeated entries
}

} // namespace

QWidget* Ft8ConfigDialog::buildFiltersPage()
{
    const Ft8ToolConfig::Filters& f = m_result.filters;
    auto check = [](const char* name, const QString& text, bool on, const QString& tip = QString()) {
        auto* c = new QCheckBox(text);
        c->setObjectName(QLatin1String(name));
        c->setChecked(on);
        if (!tip.isEmpty()) c->setToolTip(tip);
        return c;
    };

    QVBoxLayout* lv = nullptr;
    QGroupBox* lists = makeGroup(tr("Band Activity filters"), &lv);
    lv->addWidget(hint(tr("Filters for the Band activity list, the map and the waterfall labels. "
                          "RX/QSO follows only the three lists here. Entries are callsigns or keywords.")));
    m_hideListOn = check("ft8CfgHideListOn", tr("Hide messages containing the following callsigns or keywords"),
                         f.hideListOn);
    m_hideList = makeListEditor("ft8CfgHideList", m_hideListOn->text(), f.hideList).list;
    m_showOnlyOn = check("ft8CfgShowOnlyOn", tr("Show only messages containing the following callsigns or keywords"),
                         f.showOnlyOn,
                         tr("With the list empty, nothing is shown (as in WSJT-X)."));
    m_showOnly = makeListEditor("ft8CfgShowOnlyList", m_showOnlyOn->text(), f.showOnly).list;
    m_alwaysPassOn = check("ft8CfgAlwaysPassOn", tr("Always pass messages with the following keywords"), f.alwaysPassOn,
                           tr("Passes the lists, the territories, worked before on band and the continents. "
                              "Worked today and the Ignore List still hide (as in WSJT-X)."));
    m_alwaysPass = makeListEditor("ft8CfgAlwaysPassList", m_alwaysPassOn->text(), f.alwaysPass).list;
    for (const auto& pair : {std::pair<QCheckBox*, QListWidget*>{m_hideListOn, m_hideList},
                       {m_showOnlyOn, m_showOnly}, {m_alwaysPassOn, m_alwaysPass}}) {
        lv->addWidget(pair.first);
        lv->addWidget(pair.second->parentWidget());
    }
    m_callingOnly = check("ft8CfgCallingOnly", tr("Apply filters only to the callsigns of the calling stations"),
                          f.callingOnly,
                          tr("Match the sender's call (the message's second word) from its start, not the whole message."));
    lv->addWidget(m_callingOnly);
    m_twoDays = check("ft8CfgTwoDays",
                      tr("Quick filters: \"worked today and yesterday\" instead of \"worked today\" (UTC)"), f.twoDays);
    lv->addWidget(m_twoDays);

    QVBoxLayout* tv = nullptr;
    QGroupBox* territories = makeGroup(tr("Territories 1-4"), &tv);
    tv->addWidget(hint(tr("A territory matches stations whose country name contains this text, e.g. "
                          "'Germany', 'Is.' (every island entity), 'U.S.A.', 'EU'. Case matters. "
                          "Names are abbreviated as listed under Country names...")));
    for (int i = 0; i < 4; ++i) {
        m_territory[size_t(i)] = new QLineEdit(f.territory[size_t(i)]);
        m_territory[size_t(i)]->setObjectName(QStringLiteral("ft8CfgTerritory%1").arg(i + 1));
        m_territory[size_t(i)]->setMinimumWidth(220);
        auto* count = new QLabel;
        count->setObjectName(QStringLiteral("ft8CfgHint"));
        m_territoryCount[size_t(i)] = count;
        tv->addWidget(formRow(tr("Territory %1").arg(i + 1), m_territory[size_t(i)], count));
        connect(m_territory[size_t(i)], &QLineEdit::textChanged, this, [this] { updateTerritoryCounts(); });
    }
    QPushButton* names = plainButton(tr("Country names..."));
    names->setObjectName(QStringLiteral("ft8CfgCountryNames"));
    names->setToolTip(tr("Every country name as it is matched, with its prefix and continent"));
    connect(names, &QPushButton::clicked, this, [this] { showCountryNames(); });
    auto* namesRow = new QHBoxLayout;
    namesRow->addWidget(names);
    namesRow->addStretch(1);
    tv->addLayout(namesRow);
    updateTerritoryCounts();

    QVBoxLayout* sv = nullptr;
    QGroupBox* show = makeGroup(tr("Show"), &sv);
    m_cqOnly = check("ft8CfgCqOnly", tr("CQ only"), f.cqOnly,
                     tr("Only CQ, CQDX and QRZ messages (and 73 / RR73 when those are highlighted). "
                        "Also the CQ only chip on the Band activity card."));
    sv->addWidget(m_cqOnly);

    QVBoxLayout* hv = nullptr;
    QGroupBox* hide = makeGroup(tr("Hide stations"), &hv);
    m_hideWorkedBand = check("ft8CfgHideWorkedBand", tr("worked before on band"), f.hideWorkedBand,
                             tr("From the ADIF log chosen in Settings > SpotHub... > Display."));
    m_hideWorkedToday = check("ft8CfgHideWorkedToday", tr("worked today or yesterday"), f.hideWorkedToday,
                              tr("Today; with the quick filter above also yesterday. UTC dates of the ADIF log."));
    m_hideIgnored = check("ft8CfgHideIgnored", tr("from the Ignore List"), f.hideIgnored);
    for (QCheckBox* c : {m_hideWorkedBand, m_hideWorkedToday, m_hideIgnored}) hv->addWidget(c);
    const char* continentNames[] = {"Europe", "North America", "South America", "Asia", "Africa", "Oceania", "Antarctica"};
    for (int i = 0; i < Ft8ToolConfig::Filters::continents().size(); ++i) {
        const QString code = Ft8ToolConfig::Filters::continents()[i];
        QCheckBox* c = check(qPrintable(QStringLiteral("ft8CfgHideContinent%1").arg(code)), tr(continentNames[i]),
                             f.hideContinents.contains(code));
        m_hideContinents.insert(code, c);
        hv->addWidget(c);
    }
    for (int i = 0; i < 4; ++i) {
        m_hideTerritory[size_t(i)] = check(qPrintable(QStringLiteral("ft8CfgHideTerritory%1").arg(i + 1)),
                                           tr("Territory %1").arg(i + 1), f.hideTerritory[size_t(i)]);
        hv->addWidget(m_hideTerritory[size_t(i)]);
    }

    QVBoxLayout* hlv = nullptr;
    QGroupBox* highlight = makeGroup(tr("Highlight stations"), &hlv);
    hlv->addWidget(hint(tr("Each is a rule on the Colors page, which sets its color and place in the order.")));
    const struct { const char* key; const char* text; } hl[] = {
        {"workedBand", "callsigns worked before on band"},
        {"worked", "callsigns worked before on any band"},
        {"workedToday", "callsigns worked today or yesterday"},
        {"ignored", "callsigns from the Ignore List"},
        {"territory1", "stations from Territory 1"}, {"territory2", "stations from Territory 2"},
        {"territory3", "stations from Territory 3"}, {"territory4", "stations from Territory 4"},
        {"whitelist", "Whitelist entries"},
    };
    for (const auto& h : hl) {
        const QString key = QLatin1String(h.key);
        auto* c = check(qPrintable(QStringLiteral("ft8CfgHl_%1").arg(key)), tr(h.text), false);
        m_filterHl.insert(key, c);
        hlv->addWidget(c);
        connect(c, &QCheckBox::toggled, this, [this, key](bool on) {
            for (int i = 0; i < m_rules.size(); ++i)
                if (m_rules[i].key == key) {
                    m_rules[i].enabled = on;
                    refreshRuleTable(std::max(0, m_ruleTable->currentRow()));
                    return;
                }
        });
    }
    syncFilterHighlights();

    QVBoxLayout* iv = nullptr;
    QGroupBox* ignore = makeGroup(tr("Ignore List"), &iv);
    iv->addWidget(hint(tr("Callsigns to hide or highlight with the items above. WSJT-X fills this "
                          "from its main window (a file); here it is edited on this page.")));
    m_ignoreList = makeListEditor("ft8CfgIgnoreList", tr("Ignore List"), f.ignoreList).list;
    iv->addWidget(m_ignoreList->parentWidget());

    return scrollPage({lists, territories, show, hide, highlight, ignore});
}

// RECEIVE > Alerts. The categories are WSJT-X's (Configuration.ui), and the checks and the Wanted
// list are stored as `alerts`. The alert is a short tone on the default audio output, one per
// category (Ft8AlertTones), instead of WSJT-X's recorded voices.
QWidget* Ft8ConfigDialog::buildAlertsPage()
{
    const Ft8ToolConfig::Alerts& al = m_result.alerts;
    QVBoxLayout* v = nullptr;
    QGroupBox* box = makeGroup(tr("Audio Alerts"), &v);
    const auto addCategory = [&](const QString& key) {
        auto* c = new QCheckBox(Ft8ToolConfig::Alerts::categoryName(key));
        c->setObjectName(QStringLiteral("ft8CfgAlert_") + key);
        c->setChecked(al.categories.contains(key));
        m_alertCategories.insert(key, c);
        v->addWidget(c);
    };
    addCategory(QStringLiteral("myCall"));
    addCategory(QStringLiteral("cq"));
    addCategory(QStringLiteral("wanted"));
    m_alertWanted = new QLineEdit(al.wanted.join(QStringLiteral(", ")));
    m_alertWanted->setObjectName(QStringLiteral("ft8CfgAlertWanted"));
    m_alertWanted->setAccessibleName(Ft8ToolConfig::Alerts::categoryName(QStringLiteral("wanted")));
    m_alertWanted->setPlaceholderText(tr("K1ABC, VP8;, EM13, DX"));
    m_alertWanted->setToolTip(tr("Separated by commas. An entry is a callsign, a grid, a prefix of two or three "
                                 "letters ending in ; (VP8;), or the word after CQ in a directional call (DX)."));
    v->addWidget(m_alertWanted);
    for (const char* key : {"dxcc", "dxccBand", "grid", "gridBand", "continent", "continentBand", "cqZone",
                            "cqZoneBand", "ituZone", "ituZoneBand"})
        addCategory(QString::fromLatin1(key));
    v->addWidget(hint(tr("The categories from New DXCC to New ITU Zone on Band need \"Show DXCC, grid, "
                         "and worked-before status\" on the Decode Lists page, and look at the same worked-before facts as "
                         "the Colors page. One alert at most is played per decode stage: the most important "
                         "category that applies (My Call, Wanted, then DXCC, continent, CQ zone, ITU zone, "
                         "grid and CQ). A decode that a filter hides is silent, and so is a station on the Ignore "
                         "List, except for My Call.")));

    QVBoxLayout* cv = nullptr;
    QGroupBox* controls = makeGroup(tr("Controls"), &cv);
    m_alertsEnabled = new QCheckBox(tr("Enable Audio Alerts"));
    m_alertsEnabled->setObjectName(QStringLiteral("ft8CfgAlertsEnabled"));
    m_alertsEnabled->setChecked(al.enabled);
    cv->addWidget(m_alertsEnabled);
    m_alertsTest = plainButton(tr("Test"));
    m_alertsTest->setObjectName(QStringLiteral("ft8CfgAlertsTest"));
    m_alertsTest->setToolTip(tr("Play a test tone on the default audio output"));
    m_alertsError = errorLabel("ft8CfgAlertsError");
    connect(m_alertsTest, &QPushButton::clicked, this, [this] {
        if (!m_alertPlayer) m_alertPlayer = new Ft8AlertPlayer(this);
        QString error;
        m_alertsError->setText(m_alertPlayer->play(QStringLiteral("test"), &error) ? QString() : error);
    });
    auto* testRow = new QHBoxLayout;
    testRow->addWidget(m_alertsTest);
    testRow->addWidget(m_alertsError, 1);
    cv->addLayout(testRow);
    cv->addWidget(hint(tr("Alerts are short tones on the default audio output (the loudspeaker of this "
                          "computer), not WSJT-X's spoken words. Do not enable them when your rig is "
                          "connected through the default output.")));
    return scrollPage({box, controls});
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

// "matches N entities" under each Territory field, from the same country list.
void Ft8ConfigDialog::updateTerritoryCounts()
{
    for (size_t i = 0; i < 4; ++i) {
        const QString text = m_territory[i]->text();
        QString note;
        if (text.isEmpty()) note = tr("empty: matches nothing");
        else if (!m_cty || !m_cty->isLoaded()) note = tr("no country list loaded");
        else {
            const int n = Ft8DecodeFilter::territoryMatches(*m_cty, text);
            note = n == 0 ? tr("matches no entity") : n == 1 ? tr("matches 1 entity") : tr("matches %1 entities").arg(n);
        }
        m_territoryCount[i]->setText(note);
    }
}

void Ft8ConfigDialog::showCountryNames()
{
    auto* d = new CountryNamesDialog(m_cty, [this](int territory, const QString& name) {
        m_territory[size_t(territory - 1)]->setText(name);
    }, this);
    d->show();
    d->raise();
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
    c.alerts.enabled = m_alertsEnabled->isChecked();
    c.alerts.categories.clear();
    for (auto it = m_alertCategories.cbegin(); it != m_alertCategories.cend(); ++it)
        if (it.value()->isChecked()) c.alerts.categories.append(it.key());
    c.alerts.wanted = Ft8Alerts::parseWanted(m_alertWanted->text());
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
    c.decoder.reduceFalseDecodes = m_reduceFalse->isChecked();
    c.highlight.rules = m_rules;
    Ft8ToolConfig::Filters& fl = c.filters;
    fl.hideListOn = m_hideListOn->isChecked();
    fl.hideList = listEntries(m_hideList);
    fl.showOnlyOn = m_showOnlyOn->isChecked();
    fl.showOnly = listEntries(m_showOnly);
    fl.alwaysPassOn = m_alwaysPassOn->isChecked();
    fl.alwaysPass = listEntries(m_alwaysPass);
    fl.callingOnly = m_callingOnly->isChecked();
    fl.twoDays = m_twoDays->isChecked();
    for (size_t i = 0; i < 4; ++i) {
        fl.territory[i] = m_territory[i]->text();
        fl.hideTerritory[i] = m_hideTerritory[i]->isChecked();
    }
    fl.cqOnly = m_cqOnly->isChecked();
    fl.hideWorkedBand = m_hideWorkedBand->isChecked();
    fl.hideWorkedToday = m_hideWorkedToday->isChecked();
    fl.hideIgnored = m_hideIgnored->isChecked();
    fl.hideContinents.clear();
    for (auto it = m_hideContinents.cbegin(); it != m_hideContinents.cend(); ++it)
        if (it.value()->isChecked()) fl.hideContinents.append(it.key());
    fl.ignoreList = listEntries(m_ignoreList);
    c.highlight.byMode = m_hlByMode->isChecked();
    c.highlight.includeWae = m_hlWae->isChecked();
    c.highlight.onlyFields = m_hlOnlyFields->isChecked();
    c.highlight.also73 = m_hl73->isChecked();
    c.highlight.allFromStation = m_hlAllFrom->isChecked();
    c.highlight.lotwUrl = m_lotwUrl->text();
    c.highlight.lotwDays = m_lotwDays->value();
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

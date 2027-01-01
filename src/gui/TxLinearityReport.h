#pragma once

#include "CanonWindow.h"
#include "models/TxLinearityRun.h"

#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

class QPushButton;
class QStackedWidget;
class QTextBrowser;

namespace AetherSDR {

class TxLinearityModel;
class TxLinearityReportView;

// What the linearity check has measured, ready to be shown: the two runs beside
// each other and what changed from A to B, or, before any run was recorded,
// what is known now. The picture, the text and the copy are all made from this.
struct TxLinearityReport
{
    struct Side {
        QString badge;            // "A"
        QString name;             // "Run A"
        QString when;
        QString path;             // frequency, mode, antennas
        QString settings;
        QString chain;
        bool recording{false};
        std::optional<TxLinearityRun> run;   // none: not recorded
    };
    struct Tile {
        QString caption;
        QString value;
        QString unit;
        QString detail;           // the two figures it comes from
    };
    struct Row {
        QString label;
        QString a;
        QString b;
        QString change;
    };
    struct Section {
        QString title;
        QList<Row> rows;
    };

    QList<Side> sides;            // one ("Now") or two
    QList<Tile> tiles;
    QList<Section> sections;
    QStringList notes;

    [[nodiscard]] bool compares() const { return sides.size() == 2; }
    [[nodiscard]] QString text() const;   // tabs between the columns
    [[nodiscard]] QString html() const;
};

[[nodiscard]] TxLinearityReport txLinearityReport(const TxLinearityModel& model, const txlin::LiveSnapshot& figures);

// In the same window as AetherTX.
class TxLinearityReportDialog : public CanonWindow
{
    Q_OBJECT
public:
    explicit TxLinearityReportDialog(QWidget* parent);
    // Keeps the reader's place, and a selection as it is.
    void setReport(const TxLinearityReport& report);

private:
    void updateText();

    TxLinearityReport m_report;
    QStackedWidget* m_pages{nullptr};
    TxLinearityReportView* m_view{nullptr};
    QTextBrowser* m_text{nullptr};
    QPushButton* m_asText{nullptr};
    QString m_shown;
};

} // namespace AetherSDR

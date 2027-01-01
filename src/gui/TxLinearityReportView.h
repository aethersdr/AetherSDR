#pragma once

#include "StageLight.h"
#include "TxLinearityReport.h"

#include <QWidget>

class QPainter;

namespace AetherSDR {

// The linearity report as a picture: the runs, what changed between them, both
// spectra over each other, the two-tone products against their limits, and every
// figure in columns. A is cyan and B is amber throughout; both also carry their
// letter.
class TxLinearityReportView : public QWidget
{
    Q_OBJECT
public:
    explicit TxLinearityReportView(QWidget* parent = nullptr);
    void setReport(const TxLinearityReport& report);

    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override;
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    using Palette = stagelight::Palette;
    using Run = TxLinearityRun;

    // Draws from `y` down and returns where it ended; without a painter it
    // only measures.
    double layOut(QPainter* p, const Palette& c, double width) const;
    double paintCards(QPainter* p, const Palette& c, const QRectF& area) const;
    double paintTiles(QPainter* p, const Palette& c, const QRectF& area) const;
    double paintSpectra(QPainter* p, const Palette& c, const QRectF& area) const;
    double paintProducts(QPainter* p, const Palette& c, const QRectF& area) const;
    double paintTable(QPainter* p, const Palette& c, const QRectF& area) const;
    double paintNotes(QPainter* p, const Palette& c, const QRectF& area) const;
    double paintTitle(QPainter* p, const Palette& c, const QRectF& area, const QString& text) const;
    void paintKeys(QPainter& p, const Palette& c, const QRectF& area) const;
    [[nodiscard]] QColor colorOf(const Palette& c, qsizetype side) const;
    [[nodiscard]] QFont sized(int pixels, bool strong = false) const;

    TxLinearityReport m_report;
};

} // namespace AetherSDR

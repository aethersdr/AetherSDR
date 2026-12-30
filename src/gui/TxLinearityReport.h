#pragma once

#include "PersistentDialog.h"
#include "core/txlinearity/LiveSnapshot.h"

#include <QPointer>

class QTextBrowser;

namespace AetherSDR {

class TxLinearityModel;

// Everything the linearity check knows, in words and tables: what does not fit
// beside the picture.
[[nodiscard]] QString txLinearityReport(const TxLinearityModel& model, const txlin::LiveSnapshot& figures);

class TxLinearityReportDialog : public PersistentDialog
{
    Q_OBJECT
public:
    explicit TxLinearityReportDialog(QWidget* parent);
    // Keeps the reader's place, and a selection as it is.
    void setReport(const QString& html);

private:
    QTextBrowser* m_text{nullptr};
    QString m_shown;
};

} // namespace AetherSDR

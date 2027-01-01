#pragma once

#include <QDoubleValidator>
#include <QLocale>

namespace AetherSDR {

// For a number field that shows and parses a decimal point whatever the
// system's region. QDoubleValidator follows the region, and where a point
// separates thousands it rewrites 1.0 as 10 when the field loses focus. A typed
// comma is the operator's decimal mark, so it becomes a point instead of being
// dropped, and digits of other scripts become 0-9. Read the field with
// QString::toDouble().
class DecimalPointValidator final : public QDoubleValidator {
public:
    explicit DecimalPointValidator(QObject* parent) : QDoubleValidator(parent)
    {
        setLocale(QLocale::c());
        setNotation(QDoubleValidator::StandardNotation);
    }
    DecimalPointValidator(double bottom, double top, int decimals, QObject* parent)
        : DecimalPointValidator(parent)
    {
        setRange(bottom, top, decimals);
    }
    State validate(QString& input, int& pos) const override
    {
        for (QChar& c : input) {
            if (c == QLatin1Char(',') || c == QChar(0x066B)) { // 0x066B: Arabic decimal mark
                c = QLatin1Char('.');
            } else if (c.isDigit()) {
                c = QChar('0' + c.digitValue());
            }
        }
        return QDoubleValidator::validate(input, pos);
    }
};

} // namespace AetherSDR

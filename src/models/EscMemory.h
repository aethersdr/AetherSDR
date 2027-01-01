#pragma once

#include <QJsonObject>
#include <QString>

#include <optional>

namespace AetherSDR {

// The ESC setting that worked last, per band, antenna pair and beam heading:
// a good place to start from. One store per radio, for everything that
// remembers ESC, so that no two of them compete.
class EscMemory {
public:
    struct Entry {
        double phaseRad{0.0};
        double gain{1.0};
        bool second{false};  // the second antenna alone, with ESC off
        bool operator==(const Entry&) const = default;
    };

    static inline const QString kFeature = QStringLiteral("EscMemory");
    static constexpr int kSchema = 1;

    // A heading this close is the same one; that far away it still helps.
    static constexpr double kSameHeading = 5.0;
    static constexpr double kNearHeading = 15.0;

    explicit EscMemory(QJsonObject document = {}) : m_document(std::move(document)) {}
    [[nodiscard]] const QJsonObject& document() const { return m_document; }

    // Empty where there is nothing to remember by.
    [[nodiscard]] static QString place(double frequencyMhz, const QString& first, const QString& second);

    [[nodiscard]] static double apart(double a, double b);  // degrees between two headings

    // The nearest one stored with a heading at most that far away.
    [[nodiscard]] std::optional<Entry> recallNear(const QString& place, double heading, double within) const;
    // With a heading the nearest one; failing that, what was stored without.
    [[nodiscard]] std::optional<Entry> recall(const QString& place, std::optional<double> heading) const;
    // False if that is what it has already.
    bool remember(const QString& place, std::optional<double> heading, const Entry& entry);

private:
    QJsonObject m_document;
};

} // namespace AetherSDR

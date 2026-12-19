#pragma once

#include <QComboBox>
#include <QList>
#include <QString>

#include <functional>

namespace AetherSDR {

// DAX CHANNEL in the Configure window of a receiver on the radio (FT8,
// WSPR). A channel another receiver holds reads "N (holder)", as in the
// slice DAX list. A saved channel the list doesn't offer leaves nothing
// selected, under a placeholder that says so, and channel() then returns it,
// so Apply never rewrites it.
class ReceiverDaxCombo : public QComboBox {
    Q_OBJECT

public:
    // `description` is the accessible description; while nothing is
    // selected, the placeholder's notice goes before it and in the tooltip.
    explicit ReceiverDaxCombo(const QString& description, QWidget* parent = nullptr);

    // Rebuild from `choices` (wspr::daxChoices) for `saved`, 0 until the
    // receiver's settings are read, keeping the selection where it is still
    // offered. `holder` names who holds a channel, or returns empty; `own`,
    // the receiver's own channel, is never labeled.
    void fill(const QList<int>& choices, int saved, int own, const std::function<QString(int)>& holder);
    // The channel Apply sends: the selection, else `saved`.
    int channel(int saved) const;

private:
    void updateNotice();

    QString m_description;
};

}  // namespace AetherSDR

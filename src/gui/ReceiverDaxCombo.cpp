#include "ReceiverDaxCombo.h"

#include <QSignalBlocker>

namespace AetherSDR {

ReceiverDaxCombo::ReceiverDaxCombo(const QString& description, QWidget* parent)
    : QComboBox(parent)
    , m_description(description)
{
    setAccessibleName(tr("DAX channel"));
    connect(this, &QComboBox::currentIndexChanged, this, &ReceiverDaxCombo::updateNotice);
    updateNotice();
}

void ReceiverDaxCombo::fill(const QList<int>& choices, int saved, int own,
                            const std::function<QString(int)>& holder)
{
    // Read first: clearing the placeholder with nothing selected makes
    // QComboBox select its first entry, which Apply would then send.
    const int keep = currentIndex() >= 0 ? currentData().toInt() : 0;
    const QSignalBlocker block(this);
    QList<int> shown;
    for (int i = 0; i < count(); ++i) {
        shown.append(itemData(i).toInt());
    }
    if (shown != choices) {
        clear();
        for (const int ch : choices) {
            addItem(QString::number(ch), ch);
        }
    }
    for (int i = 0; i < count(); ++i) {
        const int ch = itemData(i).toInt();
        const QString by = ch != own && holder ? holder(ch) : QString();
        setItemText(i, by.isEmpty() ? QString::number(ch) : tr("%1 (%2)").arg(ch).arg(by));
    }
    setPlaceholderText(saved <= 0                ? tr("Not read from the receiver yet")
                       : choices.contains(saved) ? QString()
                                                 : tr("Saved channel %1 is unavailable").arg(saved));
    int idx = findData(keep);
    if (idx < 0) {
        idx = findData(saved);
    }
    setCurrentIndex(idx);
    updateNotice();
}

int ReceiverDaxCombo::channel(int saved) const
{
    return currentIndex() >= 0 ? currentData().toInt() : saved;
}

void ReceiverDaxCombo::updateNotice()
{
    const QString notice = currentIndex() < 0 ? placeholderText() : QString();
    setToolTip(notice);
    setAccessibleDescription(notice.isEmpty() ? m_description : tr("%1. %2").arg(notice, m_description));
}

}  // namespace AetherSDR

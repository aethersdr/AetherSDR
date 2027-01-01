#pragma once

#include "models/RadioModel.h"

#include "PanMenuGlass.h"

#include <QWidget>

class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;

namespace AetherSDR {

class MemoryBrowsePanel : public QWidget {
    Q_OBJECT

public:
    explicit MemoryBrowsePanel(QWidget* parent = nullptr);

    void setMemories(const QMap<int, MemoryEntry>& memories);
    void setWritable(bool writable);
    void focusClosestToFrequency(double frequencyMhz);

signals:
    void memoryActivated(int memoryIndex);
    void quickAddRequested();

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    panmenu::GlassCard m_card;
    void populateTable();
    void colorRows();
    QColor rowBackground(int memoryIndex, bool highlight) const;
    void scrollToHighlightedRow();

    QMap<int, MemoryEntry> m_memories;
    QLabel* m_emptyLabel{nullptr};
    QLineEdit* m_searchEdit{nullptr};
    QTableWidget* m_table{nullptr};
    QPushButton* m_addBtn{nullptr};
    int m_highlightedMemoryIndex{-1};
};

} // namespace AetherSDR

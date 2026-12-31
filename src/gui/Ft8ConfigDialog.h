// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#pragma once
// The FT8/FT4 tool's settings window, laid out
// like WSJT-X's (same pages, same labels) on the style guide's CanonWindow,
// with Radio Setup's search + navigation + page chrome.
// Edits a copy: config() is the input until OK, then the validated result.

#include "CanonWindow.h"
#include "models/Ft8ToolConfig.h"

#include <QFont>

class QButtonGroup;
class QCheckBox;
class QComboBox;
class QTableWidget;
class QLabel;
class QPushButton;
class QLineEdit;
class QSpinBox;
class QStackedWidget;
class QTreeWidget;
class QTreeWidgetItem;

namespace AetherSDR {

class Ft8ConfigDialog : public CanonWindow {
    Q_OBJECT
public:
    // An empty call or grid in `current` is prefilled from the radio (radioCall,
    // gpsGrid) and saved only if the operator presses OK.
    Ft8ConfigDialog(const Ft8ToolConfig& current, const QString& radioCall,
                    const QString& gpsGrid, QWidget* parent = nullptr);

    // The input until OK has been accepted, then the edited, normalized result.
    Ft8ToolConfig config() const { return m_result; }

    // Cancel (and Escape) leave config() at the input.
    void reject() override;

private:
    void onOk();
    // Every control's value on top of m_result; false (and the reason) when a Frequencies cell cannot be read.
    bool gather(Ft8ToolConfig* out, QString* tableError) const;
    void buildPages();
    bool fail(QTreeWidgetItem* page, QLabel* error, const QString& text, QWidget* field);
    QWidget* buildStationPage(const QString& radioCall, const QString& gpsGrid);
    QWidget* buildDecoderPage();
    QWidget* buildDecodeListsPage();
    QWidget* buildWaterfallPage();
    QWidget* buildFrequenciesPage();
    QWidget* buildSavingPage();
    void addFrequencyRow(const Ft8FrequencyItem& item);
    void applyFrequencyFilter();
    // The table as a list; false (and the reason) when a cell cannot be read.
    bool readFrequencies(QList<Ft8FrequencyItem>* out, QString* error) const;
    QTreeWidgetItem* addPage(QTreeWidgetItem* category, const QString& name,
                             const QString& keywords, QWidget* content);

    Ft8ToolConfig m_result;
    Ft8ToolConfig m_original;           // the input: what Cancel returns
    QString m_radioCall;
    QString m_gpsGrid;
    QTreeWidget* m_nav{nullptr};
    QLabel* m_pageTitle{nullptr};
    QStackedWidget* m_pages{nullptr};
    QTreeWidgetItem* m_firstMatch{nullptr};
    QTreeWidgetItem* m_stationPage{nullptr};
    QTreeWidgetItem* m_decoderPage{nullptr};
    QTreeWidgetItem* m_decodeListsPage{nullptr};
    QTreeWidgetItem* m_waterfallPage{nullptr};
    QTreeWidgetItem* m_frequenciesPage{nullptr};
    QTreeWidgetItem* m_savingPage{nullptr};

    QLineEdit* m_myCall{nullptr};
    QLineEdit* m_myGrid{nullptr};
    QCheckBox* m_autoGrid{nullptr};
    QComboBox* m_region{nullptr};
    QLabel* m_callError{nullptr};
    QLabel* m_gridError{nullptr};
    QButtonGroup* m_depth{nullptr};
    QCheckBox* m_enableAp{nullptr};
    QSpinBox* m_rxOffset{nullptr};
    QCheckBox* m_disableClicks{nullptr};
    QLineEdit* m_jt9Path{nullptr};
    QLabel* m_jt9Version{nullptr};     // the WSJT-X release behind that jt9, read-only
    QSpinBox* m_startHz{nullptr};
    QSpinBox* m_endHz{nullptr};
    QLabel* m_rangeError{nullptr};
    QCheckBox* m_hideAp{nullptr};
    QCheckBox* m_mtEnabled{nullptr};
    QComboBox* m_mtThreads{nullptr};
    QComboBox* m_mtCycles{nullptr};
    QComboBox* m_mtSensitivity{nullptr};
    QComboBox* m_mtStart{nullptr};
    QComboBox* m_mtRxSens{nullptr};
    QCheckBox* m_mtWideDx{nullptr};
    QCheckBox* m_mtHideDupes{nullptr};
    // Decode Lists
    QCheckBox* m_showDxcc{nullptr};
    QCheckBox* m_insertBlank{nullptr};
    QCheckBox* m_detailedBlank{nullptr};
    QCheckBox* m_fromTop{nullptr};
    QCheckBox* m_principalPrefix{nullptr};
    QCheckBox* m_dxccAll{nullptr};
    QCheckBox* m_miles{nullptr};
    QCheckBox* m_showDistance{nullptr};
    QCheckBox* m_showAzimuth{nullptr};
    QCheckBox* m_eraseOnBand{nullptr};
    QCheckBox* m_alternateErase{nullptr};
    QPushButton* m_fontButton{nullptr};
    QLabel* m_fontLabel{nullptr};
    // Frequencies
    QComboBox* m_freqFilter{nullptr};
    QTableWidget* m_freqTable{nullptr};
    QLabel* m_freqError{nullptr};
    // Saving
    QButtonGroup* m_saveWav{nullptr};      // ids are Saving::Wav
    QButtonGroup* m_allTxt{nullptr};       // ids are Saving::AllTxt
    QCheckBox* m_removeOld{nullptr};
    QLineEdit* m_saveDir{nullptr};
    QLineEdit* m_allTxtDir{nullptr};
    QLabel* m_saveError{nullptr};
    QFont m_font;
    QString m_fontFamily;
    int m_fontPt = 0;
};

} // namespace AetherSDR

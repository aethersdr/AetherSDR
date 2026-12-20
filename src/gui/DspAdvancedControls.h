#pragma once

#include "CanonWindow.h"

#include <QMap>
#include <QMetaObject>
#include <QPointer>
#include <QString>
#include <cstddef>
#include <optional>
#include <vector>

class QComboBox;
class QGridLayout;
class QLabel;
class QPushButton;
class QSpinBox;
class QTabBar;
class QTimer;

namespace AetherSDR {
class ControlAvailabilityRegistry;
class RadioModel;
class SliceModel;
enum class DspParameter;
enum class DspParameterResetTarget;
struct DspParameterSpec;
struct RadioControlReply;
struct RadioCapabilities;

class DspAdvancedControls final : public CanonWindow {
    Q_OBJECT
public:
    explicit DspAdvancedControls(QWidget* parent = nullptr);
    void setContext(RadioModel* radio, SliceModel* slice);

signals:
    void contentChanged();

private:
    struct Edit {
        quint64 session;
        quint64 sliceGeneration;
        quint64 observation;
        int original;
        int value;
    };
    struct Row {
        const DspParameterSpec* spec{};
        QLabel* name{};
        QLabel* confirmed{};
        QSpinBox* spin{};
        QComboBox* choices{};
        QWidget* editor{};
        QPushButton* apply{};
        QTimer* timeout{};
        QLabel* error{};
        QString help;
        QString reason;
        std::optional<Edit> edit;
        std::optional<Edit> pressed;
        quint64 pending{0};
        bool accepted{false};
        bool incomplete{false};
        void clear();
    };
    struct ResetIntent {
        DspParameterResetTarget target;
        quint64 session;
        quint64 sliceGeneration;
    };

    void addRow(QGridLayout* grid, const DspParameterSpec& spec);
    void updateHeading();
    void edited(std::size_t index, int value);
    void apply(std::size_t index);
    void reply(std::size_t index, quint64 id, const RadioControlReply& result);
    void resetSelected();
    void refresh();
    void syncRow(Row& row, bool selected, const RadioCapabilities& caps);
    void resetReply(DspParameterResetTarget target, quint64 id, const RadioControlReply& result);
    DspParameterResetTarget selectedAlgorithm() const;
    bool current(const Row& row, const Edit& edit) const;

    QPointer<RadioModel> m_radio;
    QPointer<SliceModel> m_slice;
    QTabBar* m_tabs{};
    QLabel* m_sliceLabel{};
    QLabel* m_reason{};
    QLabel* m_notice{};
    QPushButton* m_reset{};
    QPushButton* m_discard{};
    std::optional<ResetIntent> m_resetIntent;
    QMap<DspParameterResetTarget, quint64> m_resets;
    QMap<DspParameterResetTarget, QString> m_resetErrors;
    std::vector<Row> m_rows;
    std::vector<QMetaObject::Connection> m_connections;
    ControlAvailabilityRegistry* m_availability{};
    quint64 m_binding{0};
    quint64 m_nextRequest{0};
};
} // namespace AetherSDR

#pragma once

#include "core/txlinearity/LiveSnapshot.h"

#include <QWidget>

namespace AetherSDR {

// A plain spectrum plot of a live snapshot: what is in txlin::LiveSnapshot,
// drawn and nothing more.
class TxLinearityLiveView : public QWidget
{
    Q_OBJECT
public:
    explicit TxLinearityLiveView(QWidget* parent = nullptr);
    void setSnapshot(const txlin::LiveSnapshot& snapshot);

    QSize minimumSizeHint() const override { return {180, 110}; }
    QSize sizeHint() const override { return {480, 220}; }

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    txlin::LiveSnapshot m_snapshot;
};

} // namespace AetherSDR

#pragma once

#include "models/PanadapterModel.h"

#include <QPointer>

namespace AetherSDR {

// Snapshot on frame arrival, before receive-presentation delay. A confirmed
// native FFT is cropped to that observation; it cannot be painted against a
// newer range (even if its bin count or eventual center happen to match).
// Flex's independently paced status/data planes retain their existing path.
class PanFrameGuard {
public:
    PanFrameGuard(bool confirmed, PanadapterModel* pan, const PanDelivery& delivery = {})
        : m_delivery(delivery), m_confirmed(confirmed || delivery.ordinal), m_pan(pan),
          m_revision(pan ? pan->geometryRevision() : 0) {}

    const PanDelivery& delivery() const { return m_delivery; }

    bool isCurrent() const {
        return m_delivery.current() && (!m_confirmed || (m_pan && m_pan->centerKnown()
            && m_pan->geometryRevision() == m_revision));
    }

private:
    PanDelivery m_delivery;
    bool m_confirmed;
    QPointer<PanadapterModel> m_pan;
    quint64 m_revision;
};

} // namespace AetherSDR

#pragma once

#include "LocalDisplay.h"

#include <QByteArrayView>
#include <QCryptographicHash>
#include <QDataStream>
#include <QIODevice>

namespace AetherSDR::control::display {

// Opt-in diagnostic. Hash logical fields independently of the shared-memory
// layout so a mistake in either slot encoding or decoding is visible.
inline QByteArray validationDigest(const QString& binding, Plane plane, const Frame& f)
{
    QByteArray metadata;
    QDataStream out(&metadata, QIODevice::WriteOnly);
    out << binding << quint32(plane) << f.geometry << f.emittedNs << f.lowMhz << f.highMhz
        << quint32(f.level) << f.boundsKnown << f.coherent << f.black.has_value()
        << f.black.value_or(0) << f.timecode << f.scaleGeneration << f.minDbm << f.maxDbm
        << quint32(f.samples.size());
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(metadata);
    hash.addData(QByteArrayView(reinterpret_cast<const char*>(f.samples.data()),
                                qsizetype(f.samples.size_bytes())));
    return hash.result().toHex();
}
}

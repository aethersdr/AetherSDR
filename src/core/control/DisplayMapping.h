#pragma once

#include <QString>
#include <QtGlobal>

namespace AetherSDR::control::display {

// The daemon holds the endpoint lock from before recovery until all rings close.
class Mapping final {
public:
    Mapping() = default;
    ~Mapping();
    Mapping(const Mapping&) = delete;
    Mapping& operator=(const Mapping&) = delete;

    static bool supported();
    static quint64 rounded(quint64 bytes);
    static void recover(const QString& endpoint);
    // An empty endpoint opens an existing mapping. Only the creator unlinks it.
    bool map(const QString& name, quint64 bytes, bool writable, const QString& endpoint = {});
    bool unlinkName();
    char* data() const { return m_data; }

private:
#ifdef Q_OS_WIN
    // A mapped view keeps the pages alive, but only a handle preserves the name.
    void* m_creator = nullptr;
#endif
    char* m_data = nullptr;
    quint64 m_size = 0;
    QString m_name;
    QString m_marker;
};

} // namespace AetherSDR::control::display

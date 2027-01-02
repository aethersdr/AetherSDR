#pragma once

#include <QString>
#include <QtGlobal>

#include <atomic>
#include <string>

namespace AetherSDR::control::display {

// The v1 cursor stores plain, eight-byte-aligned words. Xcode 16.0–16.2
// provides the compiler atomics but lacks the C++20 library wrapper.
#if defined(__cpp_lib_atomic_ref)
using CursorWord = std::atomic_ref<quint64>;
inline constexpr bool kCursorSupported = CursorWord::is_always_lock_free
    && CursorWord::required_alignment <= 8;
#else
inline constexpr bool kCursorSupported = __atomic_always_lock_free(sizeof(quint64), nullptr)
    && alignof(quint64) <= 8;
class CursorWord final {
public:
    explicit CursorWord(quint64& value) : m_value(value) {}
    quint64 load() const { return __atomic_load_n(&m_value, __ATOMIC_SEQ_CST); }
    void store(quint64 value) const { __atomic_store_n(&m_value, value, __ATOMIC_SEQ_CST); }
    bool compare_exchange_strong(quint64& expected, quint64 desired) const
    {
        return __atomic_compare_exchange_n(&m_value, &expected, desired, false,
                                           __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    }

private:
    quint64& m_value;
};
#endif

// Keep the access policy independent of native handles so every host can check it.
struct MappingPolicy {
    static QString windowsName(const QString& name) { return QStringLiteral("Local\\") + name; }
    static std::wstring windowsDacl(const wchar_t* userSid)
    {
        return std::wstring(L"D:P(A;;GA;;;") + userSid + L")";
    }
    static bool acceptsPosix(quint64 owner, quint64 user, quint32 mode, qint64 size, quint64 bytes)
    {
        return owner == user && (mode & 0077) == 0 && size >= 0 && quint64(size) == bytes;
    }
};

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

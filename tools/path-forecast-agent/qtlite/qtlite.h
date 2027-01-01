// The part of Qt that the path forecast engine uses, so that
// src/core/PathForecast.cpp and PathForecastModel.cpp compile unchanged without
// Qt. Whatever is not here must not compile. Containers copy when copied.
// Text is one byte per character, and only ASCII letters have a case.
#pragma once

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

using quint8 = std::uint8_t;
using qint16 = std::int16_t;
using quint16 = std::uint16_t;
using qint32 = std::int32_t;
using quint32 = std::uint32_t;
using qint64 = long long;
using quint64 = unsigned long long;
using qsizetype = qint64;

template <std::integral T>
T qFromLittleEndian(const void* source)
{
    const auto* bytes = static_cast<const unsigned char*>(source);
    std::make_unsigned_t<T> value = 0;
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        value = static_cast<std::make_unsigned_t<T>>(
            value | static_cast<std::make_unsigned_t<T>>(bytes[i]) << (8 * i));
    }
    return static_cast<T>(value);
}

class QChar {
public:
    QChar(char c) : m_c(c) {}
    static QChar fromLatin1(char c) { return QChar(c); }
    char16_t unicode() const { return static_cast<unsigned char>(m_c); }
    bool isDigit() const { return m_c >= '0' && m_c <= '9'; }
    QChar toLower() const { return m_c >= 'A' && m_c <= 'Z' ? char(m_c + ('a' - 'A')) : m_c; }
    QChar toUpper() const { return m_c >= 'a' && m_c <= 'z' ? char(m_c - ('a' - 'A')) : m_c; }
    friend bool operator<(QChar a, QChar b) { return a.unicode() < b.unicode(); }
    friend bool operator>(QChar a, QChar b) { return b < a; }

private:
    friend class QString;
    char m_c;
};

class QLatin1String {
public:
    explicit QLatin1String(const char* text) : m_text(text) {}

private:
    friend class QString;
    std::string_view m_text;
};

class QString {
public:
    QString() = default;
    static QString fromLatin1(const char* text)
    {
        QString s;
        s.m_text = text;
        return s;
    }
    std::string toStdString() const { return m_text; }

    qsizetype size() const { return static_cast<qsizetype>(m_text.size()); }
    bool isEmpty() const { return m_text.empty(); }
    QChar operator[](qsizetype i) const { return m_text[static_cast<std::size_t>(i)]; }
    void reserve(qsizetype size) { m_text.reserve(static_cast<std::size_t>(size)); }
    void append(QChar c) { m_text += c.m_c; }
    QString toUpper() const
    {
        QString s = *this;
        std::ranges::transform(s.m_text, s.m_text.begin(),
                               [](char c) { return QChar(c).toUpper().m_c; });
        return s;
    }
    QString trimmed() const
    {
        constexpr const char* kSpaces = " \t\n\v\f\r";
        const std::size_t first = m_text.find_first_not_of(kSpaces);
        QString s;
        if (first != std::string::npos) {
            s.m_text = m_text.substr(first, m_text.find_last_not_of(kSpaces) - first + 1);
        }
        return s;
    }
    // Replaces %1 and %2, which are the only markers there may be.
    QString arg(const QString& first, const QLatin1String& second) const
    {
        QString s;
        for (std::size_t i = 0; i < m_text.size(); ++i) {
            const bool marker = m_text[i] == '%' && i + 1 < m_text.size();
            if (marker && m_text[i + 1] == '1') {
                s.m_text += first.m_text;
                ++i;
            } else if (marker && m_text[i + 1] == '2') {
                s.m_text += second.m_text;
                ++i;
            } else {
                s.m_text += m_text[i];
            }
        }
        return s;
    }

    friend bool operator==(const QString& a, const QString& b) { return a.m_text == b.m_text; }
    friend bool operator==(const QString& a, const QLatin1String& b)
    {
        return a.m_text == b.m_text;
    }
    friend bool operator<(const QString& a, const QString& b) { return a.m_text < b.m_text; }

private:
    std::string m_text;
};

#define QStringLiteral(text) QString::fromLatin1("" text)

template <typename T>
class QVector {
public:
    QVector() = default;
    explicit QVector(qsizetype size) : m_items(static_cast<std::size_t>(size)) {}
    QVector(qsizetype size, const T& value) : m_items(static_cast<std::size_t>(size), value) {}
    template <std::input_iterator Iterator>
    QVector(Iterator first, Iterator last) : m_items(first, last)
    {
    }

    qsizetype size() const { return static_cast<qsizetype>(m_items.size()); }
    bool isEmpty() const { return m_items.empty(); }
    void reserve(qsizetype size) { m_items.reserve(static_cast<std::size_t>(size)); }
    void append(const T& item) { m_items.push_back(item); }
    void append(T&& item) { m_items.push_back(std::move(item)); }
    T& operator[](qsizetype i) { return m_items[static_cast<std::size_t>(i)]; }
    const T& operator[](qsizetype i) const { return m_items[static_cast<std::size_t>(i)]; }
    auto begin() { return m_items.begin(); }
    auto end() { return m_items.end(); }
    auto begin() const { return m_items.begin(); }
    auto end() const { return m_items.end(); }
    qsizetype indexOf(const T& item) const
    {
        const auto it = std::ranges::find(m_items, item);
        return it == m_items.end() ? -1 : it - m_items.begin();
    }
    friend bool operator==(const QVector& a, const QVector& b) { return a.m_items == b.m_items; }

private:
    std::vector<T> m_items;
};

using QStringList = QVector<QString>;

template <std::integral Key, typename T>
class QHash {
public:
    class const_iterator {
    public:
        const T& operator*() const { return m_at->second; }
        bool operator==(const const_iterator&) const = default;

    private:
        friend class QHash;
        explicit const_iterator(typename std::unordered_map<Key, T>::const_iterator at) : m_at(at)
        {
        }
        typename std::unordered_map<Key, T>::const_iterator m_at;
    };

    const_iterator constFind(const Key& key) const { return const_iterator(m_items.find(key)); }
    const_iterator constEnd() const { return const_iterator(m_items.end()); }
    const_iterator insert(const Key& key, const T& value)
    {
        return const_iterator(m_items.insert_or_assign(key, value).first);
    }

private:
    std::unordered_map<Key, T> m_items;
};

class QByteArray {
public:
    QByteArray() = default;
    QByteArray(const char* data, qsizetype size) : m_bytes(data, static_cast<std::size_t>(size)) {}

    qsizetype size() const { return static_cast<qsizetype>(m_bytes.size()); }
    const char* constData() const { return m_bytes.data(); }
    bool startsWith(const char* text) const { return m_bytes.starts_with(text); }
    QByteArray sliced(qsizetype at, qsizetype size) const
    {
        return QByteArray(m_bytes.data() + at, size);
    }

private:
    friend class QFile;
    std::string m_bytes;
};

struct QIODevice {
    enum OpenMode { ReadOnly };
};

class QFile {
public:
    explicit QFile(const QString& path) : m_path(path.toStdString()) {}
    QFile(const QFile&) = delete;
    QFile& operator=(const QFile&) = delete;
    ~QFile()
    {
        if (m_file) {
            std::fclose(m_file);
        }
    }
    bool open(QIODevice::OpenMode)
    {
        if (!m_file) {
            m_file = std::fopen(m_path.c_str(), "rb");
            m_error = m_file ? 0 : errno;
        }
        return m_file != nullptr;
    }
    QString errorString() const { return QString::fromLatin1(std::strerror(m_error)); }
    QByteArray read(qint64 maxSize)
    {
        QByteArray found;
        char block[65536];
        while (m_file && found.size() < maxSize) {
            const auto wanted = std::min<qint64>(sizeof(block), maxSize - found.size());
            const std::size_t got =
                std::fread(block, 1, static_cast<std::size_t>(wanted), m_file);
            if (got == 0) {
                break;
            }
            found.m_bytes.append(block, got);
        }
        return found;
    }

private:
    std::string m_path;
    std::FILE* m_file{nullptr};
    int m_error{0};
};

class QJsonValue;

class QJsonArray {
public:
    inline qsizetype size() const;
    inline const QJsonValue* begin() const;
    inline const QJsonValue* end() const;
    inline QJsonValue at(qsizetype i) const;  // undefined if out of range

private:
    friend class QJsonValue;
    friend class QJsonDocument;
    std::shared_ptr<const std::vector<QJsonValue>> m_items;
};

// Sorted by key, as in Qt.
class QJsonObject {
public:
    class const_iterator;

    inline qsizetype size() const;
    bool isEmpty() const { return size() == 0; }
    inline QStringList keys() const;
    inline QJsonValue value(const QString& key) const;  // undefined if missing
    inline QJsonValue value(const QLatin1String& key) const;
    inline const_iterator begin() const;
    inline const_iterator end() const;

private:
    friend class QJsonValue;
    friend class QJsonDocument;
    std::shared_ptr<const std::map<QString, QJsonValue>> m_items;
};

class QJsonValue {
public:
    QString toString() const { return get<QString>(); }
    QJsonArray toArray() const { return get<QJsonArray>(); }
    QJsonObject toObject() const { return get<QJsonObject>(); }
    double toDouble() const
    {
        const qint64* whole = std::get_if<qint64>(&m_value);
        return whole ? static_cast<double>(*whole) : get<double>();
    }
    qint64 toInteger(qint64 defaultValue = 0) const
    {
        if (const qint64* whole = std::get_if<qint64>(&m_value)) {
            return *whole;
        }
        const double* real = std::get_if<double>(&m_value);
        const bool exact =
            real && *real >= -0x1p63 && *real < 0x1p63 && *real == std::trunc(*real);
        return exact ? static_cast<qint64>(*real) : defaultValue;
    }

private:
    friend class QJsonDocument;
    template <typename T>
    T get() const
    {
        const T* value = std::get_if<T>(&m_value);
        return value ? *value : T{};
    }
    // Empty: undefined, null, true and false, which all read as the default.
    std::variant<std::monostate, qint64, double, QString, QJsonArray, QJsonObject> m_value;
};

qsizetype QJsonArray::size() const
{
    return m_items ? static_cast<qsizetype>(m_items->size()) : 0;
}
const QJsonValue* QJsonArray::begin() const { return m_items ? m_items->data() : nullptr; }
const QJsonValue* QJsonArray::end() const { return begin() + size(); }
QJsonValue QJsonArray::at(qsizetype i) const
{
    return i >= 0 && i < size() ? begin()[i] : QJsonValue();
}

class QJsonObject::const_iterator {
public:
    QString key() const { return m_at->first; }
    QJsonValue value() const { return m_at->second; }
    const_iterator& operator++()
    {
        ++m_at;
        return *this;
    }
    bool operator==(const const_iterator&) const = default;

private:
    friend class QJsonObject;
    std::map<QString, QJsonValue>::const_iterator m_at;
};

qsizetype QJsonObject::size() const
{
    return m_items ? static_cast<qsizetype>(m_items->size()) : 0;
}
QStringList QJsonObject::keys() const
{
    QStringList found;
    for (auto it = begin(); it != end(); ++it) {
        found.append(it.key());
    }
    return found;
}
QJsonValue QJsonObject::value(const QString& key) const
{
    if (!m_items) {
        return {};
    }
    const auto it = m_items->find(key);
    return it == m_items->end() ? QJsonValue() : it->second;
}
QJsonValue QJsonObject::value(const QLatin1String& key) const
{
    return value(QStringLiteral("%2").arg(QString(), key));
}
QJsonObject::const_iterator QJsonObject::begin() const
{
    const_iterator it;
    if (m_items) {
        it.m_at = m_items->begin();
    }
    return it;
}
QJsonObject::const_iterator QJsonObject::end() const
{
    const_iterator it;
    if (m_items) {
        it.m_at = m_items->end();
    }
    return it;
}

// Refuses what is not JSON, and also what the engine's files never contain:
// text outside ASCII, a repeated key and more than 32 levels.
class QJsonDocument {
public:
    static QJsonDocument fromJson(const QByteArray& json)
    {
        QJsonDocument document;
        document.m_at = json.constData();
        document.m_end = document.m_at + json.size();
        QJsonValue root;
        if (!document.readValue(root, 0) || document.next() != '\0'
            || document.m_at != document.m_end) {
            root = {};
        }
        document.m_at = document.m_end = nullptr;
        document.m_root = root;
        return document;
    }
    QJsonObject object() const { return m_root.toObject(); }

private:
    // The next character that is not a space, without taking it. 0 at the end.
    char next()
    {
        while (m_at != m_end && (*m_at == ' ' || *m_at == '\t' || *m_at == '\n' || *m_at == '\r')) {
            ++m_at;
        }
        return m_at == m_end ? '\0' : *m_at;
    }
    bool take(char wanted)
    {
        if (next() != wanted || m_at == m_end) {
            return false;
        }
        ++m_at;
        return true;
    }
    bool takeWord(std::string_view word)
    {
        if (!std::string_view(m_at, static_cast<std::size_t>(m_end - m_at)).starts_with(word)) {
            return false;
        }
        m_at += word.size();
        return true;
    }

    bool readValue(QJsonValue& value, int depth)
    {
        switch (next()) {
        case '{':
            return depth < 32 && readObject(value, depth + 1);
        case '[':
            return depth < 32 && readArray(value, depth + 1);
        case '"': {
            QString text;
            const bool ok = readText(text);
            value.m_value = text;
            return ok;
        }
        case 't':
            return takeWord("true");
        case 'f':
            return takeWord("false");
        case 'n':
            return takeWord("null");
        default:
            return readNumber(value);
        }
    }
    bool readObject(QJsonValue& value, int depth)
    {
        auto items = std::make_shared<std::map<QString, QJsonValue>>();
        take('{');
        if (!take('}')) {
            do {
                QString key;
                QJsonValue item;
                if (next() != '"' || !readText(key) || !take(':') || !readValue(item, depth)
                    || !items->emplace(key, item).second) {
                    return false;
                }
            } while (take(','));
            if (!take('}')) {
                return false;
            }
        }
        QJsonObject object;
        object.m_items = std::move(items);
        value.m_value = object;
        return true;
    }
    bool readArray(QJsonValue& value, int depth)
    {
        auto items = std::make_shared<std::vector<QJsonValue>>();
        take('[');
        if (!take(']')) {
            do {
                QJsonValue item;
                if (!readValue(item, depth)) {
                    return false;
                }
                items->push_back(item);
            } while (take(','));
            if (!take(']')) {
                return false;
            }
        }
        QJsonArray array;
        array.m_items = std::move(items);
        value.m_value = array;
        return true;
    }
    bool readText(QString& text)
    {
        for (++m_at; m_at != m_end; ++m_at) {
            char c = *m_at;
            if (c == '"') {
                ++m_at;
                return true;
            }
            if (c < ' ' || c > '~') {  // also bytes from 0x80, whether char is signed or not
                return false;
            }
            if (c == '\\') {
                if (++m_at == m_end) {
                    return false;
                }
                constexpr std::string_view kEscapes = "\"\\/bfnrt";
                const std::size_t which = kEscapes.find(*m_at);
                if (which == std::string_view::npos) {
                    return false;  // also \u
                }
                c = "\"\\/\b\f\n\r\t"[which];
            }
            text.append(c);
        }
        return false;
    }
    bool readNumber(QJsonValue& value)
    {
        const char* const first = m_at;
        const auto digits = [this] {
            const char* const from = m_at;
            while (m_at != m_end && *m_at >= '0' && *m_at <= '9') {
                ++m_at;
            }
            return m_at - from;
        };
        const auto skip = [this](std::string_view any) {
            const bool found = m_at != m_end && any.find(*m_at) != any.npos;
            m_at += found ? 1 : 0;
            return found;
        };
        skip("-");
        const char* const whole = m_at;
        const auto length = digits();
        if (length == 0 || (length > 1 && *whole == '0')) {
            return false;
        }
        bool real = false;
        if (skip(".")) {
            real = true;
            if (digits() == 0) {
                return false;
            }
        }
        if (skip("eE")) {
            real = true;
            skip("+-");
            if (digits() == 0) {
                return false;
            }
        }
        if (qint64 number = 0; !real && std::from_chars(first, m_at, number).ec == std::errc()) {
            value.m_value = number;
            return true;
        }
        double number = 0.0;
        if (std::from_chars(first, m_at, number).ec != std::errc()) {
            return false;
        }
        value.m_value = number;
        return true;
    }

    const char* m_at{nullptr};
    const char* m_end{nullptr};
    QJsonValue m_root;
};

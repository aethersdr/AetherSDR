#include "DisplayMapping.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QtEndian>

#include <atomic>
#include <cerrno>
#include <limits>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <sddl.h>
#elif defined(Q_OS_MACOS) || defined(Q_OS_LINUX)
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace AetherSDR::control::display {
namespace {

bool validName(const QString& name)
{
    static const QRegularExpression format(QStringLiteral("\\Aad[dc][a-f0-9]{24}\\z"));
    return format.match(name).hasMatch();
}

#ifdef Q_OS_WIN
HANDLE createMapping(const QString& name, DWORD bytes)
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) { return nullptr; }
    alignas(TOKEN_USER) char storage[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD length = 0;
    const BOOL ok = GetTokenInformation(token, TokenUser, storage, sizeof(storage), &length);
    CloseHandle(token);
    LPWSTR sid = nullptr;
    if (!ok || !ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(storage)->User.Sid, &sid)) {
        return nullptr;
    }
    const std::wstring sddl = std::wstring(L"D:P(A;;GA;;;") + sid + L")";
    LocalFree(sid);
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr)) { return nullptr; }
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), descriptor, FALSE};
    HANDLE handle = CreateFileMappingW(INVALID_HANDLE_VALUE, &security, PAGE_READWRITE,
                                        0, bytes, name.toStdWString().c_str());
    const bool collision = GetLastError() == ERROR_ALREADY_EXISTS;
    LocalFree(descriptor);
    if (handle && collision) {
        CloseHandle(handle);
        return nullptr;
    }
    return handle;
}
#elif defined(Q_OS_MACOS) || defined(Q_OS_LINUX)
bool removeOwned(const QString& name)
{
    const QByteArray key = "/" + name.toLatin1();
    const int fd = shm_open(key.constData(), O_RDONLY, 0);
    if (fd < 0) { return errno == ENOENT; }
    struct stat info{};
    const bool ours = fstat(fd, &info) == 0 && info.st_uid == geteuid();
    ::close(fd);
    return ours && shm_unlink(key.constData()) == 0;
}
#endif
} // namespace

bool Mapping::supported()
{
#if defined(Q_OS_WIN) || defined(Q_OS_LINUX) || defined(Q_OS_MACOS)
    return Q_BYTE_ORDER == Q_LITTLE_ENDIAN && sizeof(float) == 4
        && std::numeric_limits<float>::is_iec559 && std::atomic_ref<quint64>::is_always_lock_free
        && std::atomic_ref<quint64>::required_alignment <= 8;
#else
    return false;
#endif
}

quint64 Mapping::rounded(quint64 bytes)
{
    quint64 page = 65536;
#if defined(Q_OS_MACOS) || defined(Q_OS_LINUX)
    const long size = sysconf(_SC_PAGESIZE);
    if (size > 0) { page = static_cast<quint64>(size); }
#endif
    return ((bytes + page - 1) / page) * page;
}

void Mapping::recover(const QString& endpoint)
{
#if defined(Q_OS_MACOS) || defined(Q_OS_LINUX)
    const QFileInfo info(endpoint);
    const QString prefix = info.fileName() + ".pending-";
    const QDir directory = info.absoluteDir();
    const auto entries = directory.entryList({prefix + "ad*"}, QDir::Files | QDir::NoSymLinks);
    for (const QString& file : entries) {
        const QString name = file.mid(prefix.size());
        if (file.startsWith(prefix) && validName(name) && removeOwned(name)) {
            QFile::remove(directory.filePath(file));
        }
    }
#else
    Q_UNUSED(endpoint)
#endif
}

bool Mapping::map(const QString& name, quint64 bytes, bool writable, const QString& endpoint)
{
    if (m_data || !supported() || !validName(name) || !bytes || bytes > 2 * 1024 * 1024) {
        return false;
    }
    const bool create = !endpoint.isEmpty();
    m_size = bytes;
#ifdef Q_OS_WIN
    const QString key = QStringLiteral("Local\\") + name;
    const DWORD access = writable ? FILE_MAP_WRITE : FILE_MAP_READ;
    HANDLE handle = create ? createMapping(key, static_cast<DWORD>(bytes))
                           : OpenFileMappingW(access, FALSE, key.toStdWString().c_str());
    if (!handle) { return false; }
    m_data = static_cast<char*>(MapViewOfFile(handle, access, 0, 0, static_cast<SIZE_T>(bytes)));
    if (m_data && create) {
        m_creator = handle;
    } else {
        CloseHandle(handle);
    }
#elif defined(Q_OS_MACOS) || defined(Q_OS_LINUX)
    const QByteArray key = "/" + name.toLatin1();
    if (create) {
        QFile marker(endpoint + ".pending-" + name);
        if (!marker.open(QIODevice::WriteOnly | QIODevice::NewOnly)) { return false; }
        m_marker = marker.fileName();
    }
    const int flags = create ? O_RDWR | O_CREAT | O_EXCL : (writable ? O_RDWR : O_RDONLY);
    const int fd = shm_open(key.constData(), flags, 0600);
    if (fd < 0) {
        if (create) { QFile::remove(m_marker); }
        return false;
    }
    if (create) { m_name = name; }
    bool ok = !create || ftruncate(fd, static_cast<off_t>(bytes)) == 0;
#ifdef Q_OS_LINUX
    // tmpfs can admit ftruncate and later SIGBUS on a store. Reserve before use.
    if (ok && create) { ok = fallocate(fd, 0, 0, static_cast<off_t>(bytes)) == 0; }
#endif
    struct stat info{};
    ok = ok && fstat(fd, &info) == 0 && info.st_uid == geteuid()
        && (info.st_mode & 0077) == 0 && info.st_size == static_cast<off_t>(bytes);
    if (ok) {
        void* view = mmap(nullptr, bytes, writable ? PROT_READ | PROT_WRITE : PROT_READ,
                          MAP_SHARED, fd, 0);
        if (view != MAP_FAILED) { m_data = static_cast<char*>(view); }
    }
    ::close(fd);
#endif
    return m_data != nullptr;
}

bool Mapping::unlinkName()
{
#ifdef Q_OS_WIN
    if (m_creator) {
        CloseHandle(m_creator);
        m_creator = nullptr;
    }
#elif defined(Q_OS_MACOS) || defined(Q_OS_LINUX)
    if (!m_name.isEmpty()) {
        if (shm_unlink(("/" + m_name.toLatin1()).constData()) && errno != ENOENT) { return false; }
        m_name.clear();
        QFile::remove(m_marker);
    }
#endif
    return true;
}

Mapping::~Mapping()
{
    unlinkName();
#ifdef Q_OS_WIN
    if (m_data) { UnmapViewOfFile(m_data); }
#elif defined(Q_OS_MACOS) || defined(Q_OS_LINUX)
    if (m_data) { munmap(m_data, m_size); }
#endif
}
} // namespace AetherSDR::control::display

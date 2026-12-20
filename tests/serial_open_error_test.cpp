// Serial PTT/CW open-failure classification and advice (#6972). The probe is
// injected: CI runs as root, where access() always succeeds, so the permission
// case can only be exercised through the pure classifier.

#include "core/SerialOpenError.h"

#include <QString>
#include <QtLogging>

#include <cerrno>
#include <cstdio>

using namespace AetherSDR;

namespace {

int g_failures = 0;

void check(bool ok, const char* what)
{
    if (!ok) {
        std::fprintf(stderr, "serial_open_error_test: FAIL: %s\n", what);
        ++g_failures;
    }
}

SerialDeviceProbe deniedDialoutNode()
{
    SerialDeviceProbe p;
    p.exists = true;
    p.accessErrno = EACCES;
    p.groupReadWrite = true;    // crw-rw---- root:dialout
    p.inGroup = false;
    p.groupName = QStringLiteral("dialout");
    return p;
}

void testPermissionWithGroupRemedy()
{
    const SerialDeviceProbe p = deniedDialoutNode();
    check(classifySerialOpenFailure(p, false, true, 0) == SerialOpenFailureKind::Permission,
          "EACCES on an existing node is a permission failure");
    check(serialGroupRemedy(p) == QStringLiteral("dialout"),
          "the node's group is the remedy");

    SerialDeviceProbe uucp = p;
    uucp.groupName = QStringLiteral("uucp");
    check(serialGroupRemedy(uucp) == QStringLiteral("uucp"),
          "the group comes from the node, not a hardcoded dialout");

    SerialOpenFailure f;
    f.kind = SerialOpenFailureKind::Permission;
    f.device = QStringLiteral("/dev/ttyUSB0");
    f.error = QStringLiteral("Permission denied");
    f.nativeCode = EACCES;
    f.group = QStringLiteral("dialout");
    const QString summary = serialOpenFailureSummary(f);
    check(summary.startsWith(QStringLiteral("Permission denied: Can't open /dev/ttyUSB0")),
          "summary keeps the full error and the full device path");
    check(summary.contains(QStringLiteral("%1").arg(EACCES)), "summary carries the errno");
    const QString advice = serialOpenFailureAdvice(f);
    check(advice.contains(QStringLiteral("sudo usermod -aG dialout \"$USER\"")),
          "usermod command for the named group");
    check(advice.contains(QStringLiteral("sudo adduser \"$USER\" dialout")),
          "Debian/Ubuntu adduser alternative");
    check(advice.contains(QStringLiteral("log out")), "logout/login instruction");
}

void testNoGroupAdviceWhenItWouldNotHelp()
{
    SerialDeviceProbe inGroup = deniedDialoutNode();
    inGroup.inGroup = true;   // already a member, still denied: ACL/MAC
    check(serialGroupRemedy(inGroup).isEmpty(), "member of the group: no group advice");

    SerialDeviceProbe noGroupRw = deniedDialoutNode();
    noGroupRw.groupReadWrite = false;   // crw------- root:root
    check(serialGroupRemedy(noGroupRw).isEmpty(), "group cannot rw: no group advice");

    SerialDeviceProbe tty = deniedDialoutNode();
    tty.groupName = QStringLiteral("tty");
    check(serialGroupRemedy(tty).isEmpty(), "never recommend joining tty");

    SerialDeviceProbe allowed = deniedDialoutNode();
    allowed.accessErrno = 0;
    check(serialGroupRemedy(allowed).isEmpty(), "accessible node: no group advice");
    check(classifySerialOpenFailure(allowed, false, true, EACCES)
              == SerialOpenFailureKind::Permission,
          "native permission denial takes precedence over an accessible device node");

    SerialOpenFailure f;
    f.kind = SerialOpenFailureKind::Permission;
    f.device = QStringLiteral("/dev/ttyUSB0");
    f.error = QStringLiteral("Permission denied");
    const QString advice = serialOpenFailureAdvice(f);
    check(!advice.contains(QStringLiteral("usermod")),
          "permission without a known remedy gives no usermod command");
    check(advice.contains(QStringLiteral("/dev/ttyUSB0")), "inspect advice names the device");
}

void testNotFound()
{
    SerialDeviceProbe gone;
    gone.statErrno = ENOENT;
    check(classifySerialOpenFailure(gone, false, false, 0) == SerialOpenFailureKind::NotFound,
          "ENOENT from stat is not found");
    check(classifySerialOpenFailure(SerialDeviceProbe{}, true, false, 0)
              == SerialOpenFailureKind::NotFound,
          "Qt DeviceNotFoundError is not found");

    SerialOpenFailure f;
    f.kind = SerialOpenFailureKind::NotFound;
    f.device = QStringLiteral("/dev/ttyUSB7");
    f.error = QStringLiteral("No such file or directory");
    check(!serialOpenFailureAdvice(f).contains(QStringLiteral("usermod")),
          "not found gives no group advice");
}

void testInUse()
{
    SerialDeviceProbe ok;
    ok.exists = true;   // accessible
    check(classifySerialOpenFailure(ok, false, true, 0) == SerialOpenFailureKind::InUse,
          "Qt PermissionError on an accessible node is a lock/exclusive hold");
    check(classifySerialOpenFailure(ok, false, true, EBUSY) == SerialOpenFailureKind::InUse,
          "EBUSY is in use");

    SerialOpenFailure f;
    f.kind = SerialOpenFailureKind::InUse;
    f.device = QStringLiteral("/dev/ttyUSB0");
    f.error = QStringLiteral("Permission error while locking the device");
    const QString advice = serialOpenFailureAdvice(f);
    check(!advice.contains(QStringLiteral("usermod"))
              && !advice.contains(QStringLiteral("dialout")),
          "in-use gives no misleading dialout advice");
}

void testOtherAndWin32()
{
    SerialDeviceProbe ok;
    ok.exists = true;
    check(classifySerialOpenFailure(ok, false, false, EIO) == SerialOpenFailureKind::Other,
          "an unrelated error is other");
    check(classifyWin32SerialOpenFailure(2) == SerialOpenFailureKind::NotFound, "Win32 2");
    check(classifyWin32SerialOpenFailure(5) == SerialOpenFailureKind::InUse, "Win32 5");
    check(classifyWin32SerialOpenFailure(32) == SerialOpenFailureKind::InUse, "Win32 32");
    check(classifyWin32SerialOpenFailure(31) == SerialOpenFailureKind::Other, "Win32 31");

    SerialOpenFailure f;
    f.kind = SerialOpenFailureKind::Other;
    f.device = QStringLiteral("/dev/ttyUSB0");
    f.error = QStringLiteral("Input/output error");
    check(serialOpenFailureSummary(f).startsWith(QStringLiteral("Input/output error")),
          "other keeps the underlying text verbatim");
    check(!serialOpenFailureAdvice(f).isEmpty(), "advice is never empty");
}


// A port that was open and then closed with an error was unplugged, not
// refused (#7581): it is never worded as an open failure.
void testDeviceLossWording()
{
    SerialOpenFailure f;
    f.kind = SerialOpenFailureKind::NotFound;
    f.device = QStringLiteral("/dev/ttyUSB0");
    f.error = QStringLiteral("Input/output error");

    const SerialFailureText refused = serialFailureText(f, false);
    check(refused.title == QStringLiteral("Serial Port Open Failed")
              && refused.summary == serialOpenFailureSummary(f),
          "a failed open keeps the open-failure title and summary");

    const SerialFailureText lost = serialFailureText(f, true);
    check(lost.title == QStringLiteral("Serial Device Disconnected"),
          "a lost device has its own title");
    check(lost.summary == QStringLiteral("/dev/ttyUSB0 was disconnected: Input/output error"),
          "a lost device names the device and the OS error");
    check(!lost.summary.contains(QStringLiteral("Can't open")),
          "a lost device is not worded as an open failure");

    f.nativeCode = 5;
#ifdef Q_OS_WIN
    const QString suffix = QStringLiteral(" (Windows error 5)");
#else
    const QString suffix = QStringLiteral(" (errno 5)");
#endif
    check(serialFailureText(f, true).summary.endsWith(suffix),
          "a lost device carries the native error code when known");

    f.error.clear();
    f.nativeCode = 0;
    check(serialFailureText(f, true).summary == QStringLiteral("/dev/ttyUSB0 was disconnected"),
          "a lost device without OS text still reads as a disconnect");
}


#ifndef Q_OS_WIN
// An error Qt raises on an open port is classified by the errno behind its
// text (#7581): the device-gone errnos are NotFound with their code, and
// anything else is Other.
void testPortErrorClassification()
{
    for (const int code : {EIO, ENXIO, ENODEV, ENOENT}) {
        const SerialPortLoss loss = classifySerialPortError(qt_error_string(code));
        check(loss.kind == SerialOpenFailureKind::NotFound && loss.nativeCode == code,
              "a device-gone errno is NotFound and carries that errno");
    }
    for (const QString& text : {qt_error_string(EAGAIN), qt_error_string(EBADF),
                                QStringLiteral("Unknown error")}) {
        const SerialPortLoss loss = classifySerialPortError(text);
        check(loss.kind == SerialOpenFailureKind::Other && loss.nativeCode == 0,
              "any other error is Other, with no errno claimed");
    }
}
#endif

} // namespace

int main()
{
    testPermissionWithGroupRemedy();
    testNoGroupAdviceWhenItWouldNotHelp();
    testNotFound();
    testInUse();
    testOtherAndWin32();
    testDeviceLossWording();
#ifndef Q_OS_WIN
    testPortErrorClassification();
#endif
    if (g_failures == 0)
        std::printf("serial_open_error_test: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}

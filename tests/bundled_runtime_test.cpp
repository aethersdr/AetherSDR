// BundledRuntime: AppRun's C++ runtime entry stays out of what AetherSDR
// starts, except its own binaries (src/core/BundledRuntime.h).

#include "core/BundledRuntime.h"

#include <QProcess>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QTest>

using namespace AetherSDR;

namespace {
const QString kTree = QStringLiteral("/tmp/.mount_AetherABC/usr/optional/libstdc++");
const QString kOther = QStringLiteral("/home/op/.local/share/AetherSDR/install/26.12.3/usr/optional/libstdc++");
} // namespace

class BundledRuntimeTest : public QObject {
    Q_OBJECT

private slots:
    void recognizesOnlyTheBundledFolder()
    {
        QVERIFY(BundledRuntime::isBundledEntry(kTree));
        QVERIFY(BundledRuntime::isBundledEntry(kTree + QLatin1Char('/')));
        QVERIFY(!BundledRuntime::isBundledEntry(QString()));
        QVERIFY(!BundledRuntime::isBundledEntry(QStringLiteral("/opt/gcc-16/lib64")));
        QVERIFY(!BundledRuntime::isBundledEntry(QStringLiteral("/usr/optional/libstdc++-old")));
        QVERIFY(!BundledRuntime::isBundledEntry(QStringLiteral("/x/usr/optional/libstdc++/lib")));
    }

    void splitKeepsEverythingElseInOrder()
    {
        const auto s = BundledRuntime::split(kTree + QStringLiteral(":/a:") + kOther
                                             + QStringLiteral("::/b:") + kTree);
        QCOMPARE(s.bundled, QStringList({kTree, kOther}));
        // The empty entry is the user's (the working directory) and stays.
        QCOMPARE(s.kept, QStringLiteral("/a::/b"));

        const auto only = BundledRuntime::split(kTree);
        QCOMPARE(only.bundled, QStringList({kTree}));
        QVERIFY(only.kept.isEmpty());

        const auto none = BundledRuntime::split(QStringLiteral("/a:/b"));
        QVERIFY(none.bundled.isEmpty());
        QCOMPARE(none.kept, QStringLiteral("/a:/b"));
    }

    void withBundledPutsItFirstOnce()
    {
        QCOMPARE(BundledRuntime::withBundled(QString(), {kTree}), kTree);
        QCOMPARE(BundledRuntime::withBundled(QStringLiteral("/a"), {kTree}),
                 kTree + QStringLiteral(":/a"));
        QCOMPARE(BundledRuntime::withBundled(QStringLiteral("/a:") + kTree, {kTree}),
                 kTree + QStringLiteral(":/a"));
        QCOMPARE(BundledRuntime::withBundled(QStringLiteral("/a"), {}), QStringLiteral("/a"));
    }

    // The process environment itself: the last two cases need Linux, where
    // detachFromEnvironment() does its work.
    void untouchedWithoutABundledEntry()
    {
#ifndef Q_OS_LINUX
        QSKIP("LD_LIBRARY_PATH is handled on Linux only");
#else
        qputenv("LD_LIBRARY_PATH", "/a::/b");
        BundledRuntime::detachFromEnvironment();
        QCOMPARE(qgetenv("LD_LIBRARY_PATH"), QByteArray("/a::/b"));
        QVERIFY(BundledRuntime::detachedEntries().isEmpty());
        const auto child = BundledRuntime::forOwnChild();
        QCOMPARE(child.value(QStringLiteral("LD_LIBRARY_PATH")), QStringLiteral("/a::/b"));
#endif
    }

    void detachedForOthersAndGivenBackToOwnChildren()
    {
#ifndef Q_OS_LINUX
        QSKIP("LD_LIBRARY_PATH is handled on Linux only");
#else
        qputenv("LD_LIBRARY_PATH", (kTree + QStringLiteral(":/keep")).toLocal8Bit());
        BundledRuntime::detachFromEnvironment();
        QCOMPARE(qgetenv("LD_LIBRARY_PATH"), QByteArray("/keep"));
        QCOMPARE(BundledRuntime::detachedEntries(), QStringList({kTree}));
        QCOMPARE(QProcessEnvironment::systemEnvironment().value(QStringLiteral("LD_LIBRARY_PATH")),
                 QStringLiteral("/keep"));
        QCOMPARE(BundledRuntime::forOwnChild().value(QStringLiteral("LD_LIBRARY_PATH")),
                 kTree + QStringLiteral(":/keep"));
        QProcessEnvironment bare;
        QCOMPARE(BundledRuntime::forOwnChild(bare).value(QStringLiteral("LD_LIBRARY_PATH")), kTree);

        // What a started program actually receives.
        const QString env = QStandardPaths::findExecutable(QStringLiteral("env"));
        if (env.isEmpty()) {
            QSKIP("no env(1) to start");
        }
        QProcess other;   // an external program: the inherited environment
        other.start(env, {});
        QVERIFY(other.waitForFinished(10000));
        const QByteArray seen = other.readAllStandardOutput();
        QVERIFY(seen.contains("LD_LIBRARY_PATH=/keep\n"));
        QVERIFY(!seen.contains("usr/optional/libstdc++"));

        QProcess own;     // one of ours
        own.setProcessEnvironment(BundledRuntime::forOwnChild());
        own.start(env, {});
        QVERIFY(own.waitForFinished(10000));
        QVERIFY(own.readAllStandardOutput().contains(
            QByteArray("LD_LIBRARY_PATH=") + kTree.toLocal8Bit() + ":/keep\n"));

        // Nothing else left: the variable goes.
        qputenv("LD_LIBRARY_PATH", kTree.toLocal8Bit());
        BundledRuntime::detachFromEnvironment();
        QVERIFY(!qEnvironmentVariableIsSet("LD_LIBRARY_PATH"));
#endif
    }
};

QTEST_GUILESS_MAIN(BundledRuntimeTest)
#include "bundled_runtime_test.moc"

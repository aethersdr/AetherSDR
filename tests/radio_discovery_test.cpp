#include "core/RadioDiscovery.h"

#include <QCoreApplication>
#include <QLoggingCategory>

#include <cstdio>

namespace AetherSDR {
Q_LOGGING_CATEGORY(lcDiscovery, "aether.discovery.test", QtWarningMsg)

class RadioDiscoveryParserTest {
public:
    static RadioInfo parse(RadioDiscovery& discovery, const QByteArray& packet)
    {
        return discovery.parseDiscoveryPacket(packet);
    }
    static void announce(RadioDiscovery& discovery, const char* ip, qint64 now)
    {
        discovery.handleAnnouncement(
            parse(discovery, QByteArray("model=FLEX-6500 serial=1111-2222 port=4992 ip=") + ip),
            now);
    }
    static void sweep(RadioDiscovery& discovery, qint64 now) { discovery.removeStale(now); }
};
}

using namespace AetherSDR;

namespace {

int g_failed = 0;
int g_total = 0;

void report(const char* label, bool ok)
{
    ++g_total;
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", label);
    if (!ok) {
        ++g_failed;
    }
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    RadioDiscovery discovery;
    QByteArray packet("name=GeekJeep model=FLEX-6700 serial=1234-5678 "
                      "version=4.2.18 ip=192.0.2.10 port=4992 status=Available "
                      "nickname=GeekJeep callsign=KI4TTZ inuse=1 mf_enable=1 "
                      "gui_client_stations=AetherSDR");
    packet.append(char(0x7f));
    packet.append("Station gui_client_programs=AetherSDR");
    packet.append(char(0x7f));
    packet.append("Client gui_client_hosts=desk");
    packet.append(char(0x7f));
    packet.append("mac turf_region=USA");
    packet.append('\0');
    packet.append('\0');
    packet.append('\r');

    const RadioInfo info = RadioDiscoveryParserTest::parse(discovery, packet);

    report("trailing discovery padding stripped from turf region",
           info.turfRegion == QStringLiteral("USA"));
    report("DEL separator decoded in GUI client station",
           info.guiClientStations == QStringList{QStringLiteral("AetherSDR Station")});
    report("DEL separator decoded in GUI client program",
           info.guiClientPrograms == QStringList{QStringLiteral("AetherSDR Client")});
    report("DEL separator decoded in GUI client host",
           info.guiClientHosts == QStringList{QStringLiteral("desk mac")});
    report("ordinary discovery fields still parse",
           info.model == QStringLiteral("FLEX-6700")
               && info.nickname == QStringLiteral("GeekJeep")
               && info.callsign == QStringLiteral("KI4TTZ")
               && info.inUse
               && info.multiFlexEnabled);

    report("no bands key -> empty declaration (real Flex radios)",
           info.bands.isEmpty());

    // Radio-declared band set: a gateway presenting non-Flex hardware
    // declares what it can actually tune (validation/dedup against BandDefs
    // happens in RadioModel; discovery just carries the raw value).
    QByteArray gatewayPacket("model=FLEX-6700 serial=GATE9700 nickname=Icom-IC-9700 "
                             "ip=192.0.2.20 port=4992 status=Available "
                             "bands=2m,440,23cm callsign=SDRSIM");
    const RadioInfo gateway = RadioDiscoveryParserTest::parse(discovery, gatewayPacket);

    report("bands= discovery key captured verbatim",
           gateway.bands == QStringLiteral("2m,440,23cm"));
    report("bands= does not disturb neighbouring fields",
           gateway.model == QStringLiteral("FLEX-6700")
               && gateway.nickname == QStringLiteral("Icom-IC-9700")
               && gateway.callsign == QStringLiteral("SDRSIM"));

    // ---- #5594 item 3: capacity keys, and not the availability keys beside them ----
    //
    // A Flex states its capacity outright: observed on a FLEX-8600 running
    // 4.2.20.41343, max_panadapters=4 available_panadapters=4 max_slices=4
    // available_slices=4. `max_*` is hardware and licence and does not move;
    // `available_*` is the FREE count, which falls as any client opens objects.
    // FlexLib keeps all four apart (Discovery.cs:141/154/247/260). Reading the
    // wrong one of a pair is the specific mistake these cases guard against.
    {
        const RadioInfo caps = RadioDiscoveryParserTest::parse(discovery,
            QByteArray("model=FLEX-8600 serial=2125-1213-8600-8895 "
                       "version=4.2.20.41343 ip=192.168.50.100 port=4992 "
                       "status=Available max_panadapters=4 available_panadapters=4 "
                       "max_slices=4 available_slices=4"));
        report("max_panadapters is read", caps.maxPanadapters == 4);
        report("max_slices is read", caps.maxSlices == 4);

        // A busy radio: capacity unchanged, availability down to 1. A parser
        // reading the availability key would report a capacity of 1.
        const RadioInfo busy = RadioDiscoveryParserTest::parse(discovery,
            QByteArray("model=FLEX-6700 max_panadapters=8 available_panadapters=1 "
                       "max_slices=8 available_slices=1"));
        report("a busy radio still declares its full panadapter capacity",
               busy.maxPanadapters == 8);
        report("a busy radio still declares its full slice capacity",
               busy.maxSlices == 8);

        // Older firmware sends neither key.
        const RadioInfo silent = RadioDiscoveryParserTest::parse(discovery,
            QByteArray("model=FLEX-6400 serial=1234 ip=192.168.1.9 port=4992"));
        report("a packet without the capacity keys leaves both at 0",
               silent.maxPanadapters == 0 && silent.maxSlices == 0);
    }

    // ---- #8192: one radio announced at both its LAN and its tailnet address ----
    {
        const char* const lan = "192.168.2.2";
        const char* const tailnet = "100.64.0.10";
        using Test = RadioDiscoveryParserTest;

        // What a listener (the picker, auto-connect) is told, in order.
        struct Heard {
            RadioDiscovery discovery;
            QStringList events;
            Heard()
            {
                QObject::connect(&discovery, &RadioDiscovery::radioDiscovered, &discovery,
                    [this](const RadioInfo& r) { events << "found " + r.address.toString(); });
                QObject::connect(&discovery, &RadioDiscovery::radioUpdated, &discovery,
                    [this](const RadioInfo& r) { events << "updated " + r.address.toString(); });
                QObject::connect(&discovery, &RadioDiscovery::radioLost, &discovery,
                    [this](const QString&) { events << "lost"; });
            }
            QString address() const
            {
                const QList<RadioInfo> radios = discovery.discoveredRadios();
                return radios.size() == 1 ? radios.first().address.toString() : QString();
            }
        };
        const qint64 t0 = 1'000'000;

        {
            Heard h;
            bool neverTailnet = true;
            for (int s = 0; s < 10; ++s) {
                Test::announce(h.discovery, lan, t0 + s * 1000);
                Test::announce(h.discovery, tailnet, t0 + s * 1000 + 100);
                neverTailnet = neverTailnet && h.address() == QLatin1String(lan);
            }
            report("LAN first: the entry keeps the LAN address", neverTailnet);
            report("LAN first: listeners never hear the tailnet address",
                   h.events.filter(QLatin1String(tailnet)).isEmpty());

            // The LAN broadcast stops; its last one was at t0 + 9000.
            Test::announce(h.discovery, tailnet, t0 + 13'999);
            report("LAN silent for under 5 s: still the LAN address",
                   h.address() == QLatin1String(lan));
            // More than 5 s after the last LAN announcement, so only the withheld
            // tailnet copies can be keeping the radio listed.
            Test::sweep(h.discovery, t0 + 14'001);
            Test::announce(h.discovery, tailnet, t0 + 14'001);
            report("LAN silent for 5 s: the tailnet address takes over",
                   h.address() == QLatin1String(tailnet));
            report("the switch never drops the radio from the list",
                   !h.events.contains(QStringLiteral("lost")));
            Test::announce(h.discovery, lan, t0 + 14'500);
            Test::announce(h.discovery, tailnet, t0 + 14'600);
            report("the next LAN announcement switches straight back",
                   h.address() == QLatin1String(lan));
        }
        {
            Heard h;
            Test::announce(h.discovery, tailnet, t0);
            report("tailnet first: not listed yet", h.events.isEmpty());
            Test::announce(h.discovery, lan, t0 + 900);
            report("tailnet first: found at the LAN address, at once",
                   h.events == QStringList{QStringLiteral("found 192.168.2.2")});
        }
        {
            Heard h;
            for (int s = 0; s <= 2; ++s) {
                Test::announce(h.discovery, tailnet, t0 + s * 1000);
            }
            report("tailnet only: found on the first announcement after the hold",
                   h.events == QStringList{QStringLiteral("found 100.64.0.10")});
            Test::sweep(h.discovery, t0 + 8'000);
            report("tailnet only: lost once it goes silent",
                   h.events.last() == QLatin1String("lost") && h.address().isEmpty());
            Test::announce(h.discovery, tailnet, t0 + 9'000);
            report("a radio that returns is held again", h.address().isEmpty());
        }
        {
            Heard h;
            Test::announce(h.discovery, tailnet, t0);
            Test::sweep(h.discovery, t0 + 6'000);
            report("a radio that was only held is not reported lost", h.events.isEmpty());
            Test::announce(h.discovery, tailnet, t0 + 7'000);
            report("a held radio that went silent is held afresh", h.events.isEmpty());
        }
        {
            Heard h;
            Test::announce(h.discovery, lan, t0);
            Test::announce(h.discovery, tailnet, t0 - 3'600'000);
            report("a clock set back does not pin the LAN address",
                   h.address() == QLatin1String(tailnet));
        }
    }

    if (g_failed == 0) {
        std::printf("\nAll %d radio-discovery tests passed.\n", g_total);
        return 0;
    }

    std::printf("\n%d of %d radio-discovery tests failed.\n", g_failed, g_total);
    return 1;
}

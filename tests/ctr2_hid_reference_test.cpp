// Holds the MIT firmware reference (tools/ctr2-firmware-reference, compiled
// as C) to the published vectors and to the application codec: each side
// must decode what the other encodes, and reject the same malformed input.

#include "core/Ctr2HidFraming.h"
#include "ctr2_hid_vectors.h"

extern "C" {
#include "ctr2_link.h"
}

#include <QByteArray>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

using namespace AetherSDR::ctr2hid;

namespace {

int g_failures = 0;

void check(bool condition, const char* message)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    }
}

void collect(void* ctx, const std::uint8_t report[CTR2_REPORT_BYTES])
{
    auto* out = static_cast<std::vector<Report>*>(ctx);
    Report r{};
    std::copy(report, report + CTR2_REPORT_BYTES, r.begin());
    out->push_back(r);
}

QByteArray randomBytes(int size, std::mt19937& rng)
{
    QByteArray out(size, '\0');
    for (int i = 0; i < size; ++i) {
        out[i] = static_cast<char>(rng() & 0xFF);
    }
    return out;
}

void testConstantsAgree()
{
    check(CTR2_REPORT_BYTES == kReportBytes && CTR2_DATA_PER_REPORT == kDataBytesPerReport
              && CTR2_REPORT_ID == kReportId && CTR2_MARKER == kMarker
              && CTR2_VERSION == kVersion && CTR2_COUNTER_MASK == kCounterMask
              && CTR2_MAX_PAYLOAD == kMaxPayloadBytes
              && CTR2_TYPE_DATA == static_cast<int>(MessageType::Data)
              && CTR2_TYPE_HELLO == static_cast<int>(MessageType::Hello)
              && CTR2_TYPE_READY == static_cast<int>(MessageType::Ready)
              && CTR2_TYPE_CLOSED == static_cast<int>(MessageType::Closed)
              && CTR2_TYPE_DATAGRAM == static_cast<int>(MessageType::Datagram)
              && CTR2_MAX_DATAGRAM == kMaxDatagramBytes && CTR2_MAX_MESSAGE == kMaxMessageBytes,
          "reference constants match the application codec");
}

void testVectors()
{
    for (const ctr2vectors::Vector& v : ctr2vectors::kVectors) {
        ctr2_tx tx;
        ctr2_tx_reset(&tx);
        tx.counter = v.counter;
        std::vector<Report> got;
        const size_t n = v.type == CTR2_TYPE_DATAGRAM
            ? ctr2_tx_send_datagram(&tx, v.port, v.payload,
                                    static_cast<std::uint16_t>(v.payloadLength), collect, &got)
            : ctr2_tx_send(&tx, static_cast<std::uint8_t>(v.type), v.payload,
                           static_cast<std::uint16_t>(v.payloadLength), collect, &got);
        bool same = n == static_cast<size_t>(v.reportCount) && got.size() == n;
        for (size_t i = 0; same && i < n; ++i) {
            same = std::equal(got[i].begin(), got[i].end(), v.reports[i]);
        }
        char msg[160];
        std::snprintf(msg, sizeof msg, "reference encodes vector '%s' byte-exact", v.name);
        check(same, msg);

        ctr2_rx rx;
        ctr2_rx_init(&rx);
        if (v.type == CTR2_TYPE_DATA || v.type == CTR2_TYPE_DATAGRAM) {
            const std::uint8_t ready[8] = {0xFF, 0x00,
                                           static_cast<std::uint8_t>((v.counter - 1) & 0x7F),
                                           CTR2_TYPE_READY, 0x00, 0x01, 0x00, 0x00};
            std::uint8_t t;
            const std::uint8_t* p;
            std::uint16_t l;
            ctr2_rx_feed(&rx, ready, &t, &p, &l);
        }
        int messages = 0;
        bool match = false;
        for (int i = 0; i < v.reportCount; ++i) {
            std::uint8_t t = 0xEE;
            const std::uint8_t* p = nullptr;
            std::uint16_t l = 0;
            if (ctr2_rx_feed(&rx, v.reports[i], &t, &p, &l) == CTR2_RX_MESSAGE) {
                ++messages;
                if (t == CTR2_TYPE_DATAGRAM) {
                    match = l == v.payloadLength + 2 && ((p[0] << 8) | p[1]) == v.port
                        && std::equal(p + 2, p + l, v.payload);
                } else {
                    match = t == v.type && l == v.payloadLength
                        && (l == 0 || std::equal(p, p + l, v.payload));
                }
            }
        }
        std::snprintf(msg, sizeof msg, "reference decodes vector '%s'", v.name);
        check(messages == 1 && match, msg);
    }
}

// Reference (firmware role) -> application (host role), then back.
void testCrossInterop()
{
    std::mt19937 rng(2026);
    // Device -> host: HELLO then commands of assorted sizes.
    ctr2_tx tx;
    ctr2_tx_reset(&tx);
    std::vector<Report> wire;
    ctr2_tx_send(&tx, CTR2_TYPE_HELLO, nullptr, 0, collect, &wire);
    QByteArray sent;
    std::vector<QByteArray> sentDatagrams;
    for (int i = 0; i < 400; ++i) {  // wraps the 7-bit counter
        if (i % 7 == 0) {
            const QByteArray dg = randomBytes(1 + static_cast<int>(rng() % CTR2_MAX_DATAGRAM), rng);
            ctr2_tx_send_datagram(&tx, 4992, reinterpret_cast<const std::uint8_t*>(dg.constData()),
                                  static_cast<std::uint16_t>(dg.size()), collect, &wire);
            sentDatagrams.push_back(dg);
        }
        const QByteArray cmd = randomBytes(1 + static_cast<int>(rng() % CTR2_MAX_PAYLOAD), rng);
        ctr2_tx_send(&tx, CTR2_TYPE_DATA, reinterpret_cast<const std::uint8_t*>(cmd.constData()),
                     static_cast<std::uint16_t>(cmd.size()), collect, &wire);
        sent += cmd;
    }
    FrameReassembler host;
    std::vector<Message> msgs;
    bool ok = true;
    for (const Report& r : wire) {
        ok = host.feed(r, &msgs) && ok;
    }
    QByteArray got;
    std::vector<QByteArray> gotDatagrams;
    bool ports = true;
    for (const Message& m : msgs) {
        if (m.type == MessageType::Data) {
            got += m.payload;
        } else if (m.type == MessageType::Datagram) {
            gotDatagrams.push_back(m.payload);
            ports = ports && m.port == 4992;
        }
    }
    check(ok && msgs.front().type == MessageType::Hello && got == sent,
          "application decodes the reference encoder's stream exactly");
    check(ports && gotDatagrams == sentDatagrams,
          "application decodes the reference encoder's datagrams exactly");

    // Host -> device: READY then an arbitrary radio stream.
    FrameEncoder enc;
    std::vector<Report> down;
    enc.encodeControl(MessageType::Ready, &down);
    const QByteArray radio = randomBytes(60000, rng);
    std::vector<QByteArray> downDatagrams;
    for (int pos = 0; pos < radio.size();) {
        const int n = std::min<int>(1 + static_cast<int>(rng() % 3000), radio.size() - pos);
        enc.encodeData(radio.mid(pos, n), &down);
        pos += n;
        const QByteArray dg = randomBytes(1 + static_cast<int>(rng() % CTR2_MAX_DATAGRAM), rng);
        enc.encodeDatagram(4991, dg, &down);
        downDatagrams.push_back(dg);
    }
    enc.encodeControl(MessageType::Closed, &down);
    ctr2_rx rx;
    ctr2_rx_init(&rx);
    QByteArray rebuilt;
    std::vector<QByteArray> rebuiltDatagrams;
    bool dgPorts = true;
    int readies = 0;
    int closeds = 0;
    bool rxOk = true;
    for (const Report& r : down) {
        std::uint8_t t;
        const std::uint8_t* p;
        std::uint16_t l;
        const ctr2_rx_result res = ctr2_rx_feed(&rx, r.data(), &t, &p, &l);
        rxOk = rxOk && res != CTR2_RX_ERROR;
        if (res == CTR2_RX_MESSAGE) {
            readies += t == CTR2_TYPE_READY;
            closeds += t == CTR2_TYPE_CLOSED;
            if (t == CTR2_TYPE_DATA) {
                rebuilt.append(reinterpret_cast<const char*>(p), l);
            } else if (t == CTR2_TYPE_DATAGRAM) {
                dgPorts = dgPorts && ((p[0] << 8) | p[1]) == 4991;
                rebuiltDatagrams.emplace_back(reinterpret_cast<const char*>(p + 2), l - 2);
            }
        }
    }
    check(rxOk && readies == 1 && closeds == 1 && rebuilt == radio,
          "reference decodes the application encoder's stream exactly");
    check(dgPorts && rebuiltDatagrams == downDatagrams,
          "reference decodes the application encoder's datagrams exactly");
}

void testRejectSameInput()
{
    const std::vector<std::vector<Report>> bad = {
        {Report{0x00, 1, 2, 3, 4, 5, 6, 7}},
        {Report{0xFF, 0x01, 0, 0, 0, 2, 0, 1}},
        {Report{0xFF, 0x00, 0x80, 0, 0, 2, 0, 1}},
        {Report{0xFF, 0x00, 0, 5, 0, 1, 0, 0}},
        {Report{0xFF, 0x00, 0, 4, 0, 2, 0, 2}},
        {Report{0xFF, 0x00, 0, 4, 0x00, 0xD4, 0x05, 0xC3}},
        {Report{0xFF, 0x00, 0, 0, 0, 1, 0, 0}},
        {Report{0xFF, 0x00, 0, 1, 0, 2, 0, 1}},
        {Report{0xFF, 0x00, 0, 0, 0, 75, 0x02, 0x01}},
        {Report{0xFF, 0x00, 0, 0, 0, 3, 0, 7}},
        {Report{0xFF, 0x00, 1, 0, 0, 2, 0, 1}},
        {Report{0xFF, 0x00, 0, 0, 0, 3, 0, 10}, Report{0, 1, 2, 3, 4, 5, 6, 7},
         Report{1, 8, 9, 10, 0, 0, 0, 0}},
    };
    const Report hello{0xFF, 0x00, 0x7F, CTR2_TYPE_HELLO, 0, 1, 0, 0};
    int agree = 0;
    for (const auto& seq : bad) {
        FrameReassembler app;
        std::vector<Message> msgs;
        app.feed(hello, &msgs);
        bool appRejected = false;
        for (const Report& r : seq) {
            appRejected = appRejected || !app.feed(r, &msgs);
        }
        ctr2_rx rx;
        ctr2_rx_init(&rx);
        std::uint8_t t;
        const std::uint8_t* p;
        std::uint16_t l;
        ctr2_rx_feed(&rx, hello.data(), &t, &p, &l);
        bool refRejected = false;
        for (const Report& r : seq) {
            refRejected = refRejected || ctr2_rx_feed(&rx, r.data(), &t, &p, &l) == CTR2_RX_ERROR;
        }
        agree += appRejected && refRejected;
    }
    check(agree == static_cast<int>(bad.size()), "reference and application reject the same malformed input");

    ctr2_tx tx;
    ctr2_tx_reset(&tx);
    std::vector<Report> none;
    const std::uint8_t byte = 'x';
    check(ctr2_tx_send(&tx, CTR2_TYPE_DATA, &byte, 0, collect, &none) == 0
              && ctr2_tx_send(&tx, CTR2_TYPE_HELLO, &byte, 1, collect, &none) == 0
              && ctr2_tx_send(&tx, CTR2_TYPE_DATA, &byte, CTR2_MAX_PAYLOAD + 1, collect, &none) == 0
              && ctr2_tx_send(&tx, CTR2_TYPE_DATAGRAM, &byte, 1, collect, &none) == 0
              && ctr2_tx_send_datagram(&tx, 4992, &byte, 0, collect, &none) == 0
              && ctr2_tx_send_datagram(&tx, 4992, &byte, CTR2_MAX_DATAGRAM + 1, collect, &none) == 0
              && none.empty() && tx.counter == 0,
          "reference sender refuses invalid messages without emitting reports");
}

} // namespace

// The C reference and the application codec agree on extensions: constants,
// the capabilities report, and messages in both directions, gated alike.
void testExtensionsAgree()
{
    check(CTR2_EXT_FIRST == kExtensionFirst && CTR2_EXT_LAST == kExtensionLast
              && CTR2_EXT_AUDIO_SPECTRUM == static_cast<int>(MessageType::AudioSpectrum)
              && CTR2_CAP(CTR2_EXT_AUDIO_SPECTRUM) == capabilityBit(MessageType::AudioSpectrum)
              && CTR2_FEATURE_REPORT_ID == capabilities::kReportId
              && CTR2_FEATURE_BYTES == capabilities::kBytes
              && CTR2_SPECTRUM_MAX_BARS == spectrum::kMaxBars
              && CTR2_SPECTRUM_FLOOR_DB == spectrum::kFloorDb
              && CTR2_SPECTRUM_HEADER == spectrum::kHeaderBytes
              && ctr2_ext_max_length(CTR2_EXT_AUDIO_SPECTRUM)
                     == extensionMaxLength(MessageType::AudioSpectrum)
              && ctr2_ext_max_length(0x45) == 0,
          "extension constants and maximum lengths agree");
    check(CTR2_CAP_WIDE_REPORTS == kWideReportsBit && CTR2_WIDE_REPORT_ID == kWideReportId
              && CTR2_WIDE_REPORT_BYTES == kWideReportBytes
              && CTR2_WIDE_REPORTS == kReportsPerWideReport
              && 1 + CTR2_WIDE_REPORTS * CTR2_REPORT_BYTES <= CTR2_WIDE_REPORT_BYTES,
          "the wide report constants agree, and seven reports fit in one");
    std::uint8_t wide[CTR2_WIDE_REPORT_BYTES] = {7};
    check(ctr2_wide_count(wide, sizeof wide) == 7, "a full bundle holds seven reports");
    wide[0] = 0;
    check(ctr2_wide_count(wide, sizeof wide) == 0, "a bundle claiming none is malformed");
    wide[0] = 8;
    check(ctr2_wide_count(wide, sizeof wide) == 0, "a bundle claiming eight is malformed");
    wide[0] = 2;
    check(ctr2_wide_count(wide, 16) == 0 && ctr2_wide_count(wide, 17) == 2,
          "a bundle shorter than its reports is malformed");
    // Both sides place the bars on the same log axis.
    bool edgesAgree = true;
    for (int span : {600, 3000, 6000, 12000}) {
        const int low = spectrum::displayLowHz(span);
        for (int i = 0; i <= 32; ++i) {
            const double cpp = spectrum::bandEdgeHz(low, span, 32, i);
            const double c = ctr2_spectrum_band_edge(std::uint16_t(low), std::uint16_t(span), 32,
                                                     std::uint8_t(i));
            edgesAgree = edgesAgree && std::abs(cpp - c) < 0.01 * cpp + 0.01;
        }
    }
    check(edgesAgree, "the reference and the application agree on every band edge");
    ctr2_rx masked{};
    ctr2_rx_set_extensions(&masked, 0xFFFFFFFFu);
    check(masked.extensions
              == (CTR2_CAP(CTR2_EXT_AUDIO_SPECTRUM) | CTR2_CAP(CTR2_EXT_RELAY_UDP_PORT)
                  | CTR2_CAP(CTR2_EXT_AUDIO_SPECTRUM_LINEAR) | CTR2_CAP(CTR2_EXT_CW_TEXT)
                  | CTR2_CAP(CTR2_EXT_FIRMWARE) | CTR2_CAP_TCI),
          "the reference keeps only defined extension types, and TCI_READY's bit");
    bool linearAgree = CTR2_EXT_AUDIO_SPECTRUM_LINEAR
            == static_cast<int>(MessageType::AudioSpectrumLinear)
        && ctr2_ext_max_length(CTR2_EXT_AUDIO_SPECTRUM_LINEAR)
            == extensionMaxLength(MessageType::AudioSpectrumLinear);
    for (int i = 0; i <= 32; ++i) {
        linearAgree = linearAgree
            && std::abs(spectrum::linearEdgeHz(200, 1000, 32, i)
                        - ctr2_spectrum_linear_edge(200, 1000, 32, std::uint8_t(i))) < 0.01;
    }
    check(linearAgree, "AudioSpectrumLinear agrees: type 0x42, same length, same edges");
    check(CTR2_EXT_CW_TEXT == static_cast<int>(MessageType::CwText)
              && ctr2_ext_max_length(CTR2_EXT_CW_TEXT) == extensionMaxLength(MessageType::CwText)
              && CTR2_CW_TEXT_MAX == cwtext::kMaxChars,
          "CwText agrees: type 0x43, 33 bytes");
    check(CTR2_EXT_RELAY_UDP_PORT == static_cast<int>(MessageType::RelayUdpPort)
              && ctr2_ext_max_length(CTR2_EXT_RELAY_UDP_PORT)
                     == extensionMaxLength(MessageType::RelayUdpPort),
          "RelayUdpPort agrees: type 0x41, 2 bytes");
    const std::uint8_t big[CTR2_SPECTRUM_HEADER + CTR2_SPECTRUM_MAX_BARS + 1] = {};
    std::vector<Report> none;
    ctr2_tx t{};
    check(ctr2_tx_send_extension(&t, CTR2_EXT_AUDIO_SPECTRUM, big, sizeof big, collect, &none) == 0,
          "the reference refuses an over-long spectrum");

    const std::uint32_t caps = capabilityBit(MessageType::AudioSpectrum) | (1u << 7);
    std::uint8_t c[CTR2_FEATURE_BYTES];
    ctr2_caps_encode(caps, c);
    const QByteArray cpp = capabilities::encode(caps);
    check(std::equal(c, c + CTR2_FEATURE_BYTES, reinterpret_cast<const std::uint8_t*>(cpp.data())),
          "capabilities report bytes agree");
    std::uint32_t back = 0;
    check(ctr2_caps_decode(reinterpret_cast<const std::uint8_t*>(cpp.data()), cpp.size(), &back)
              && back == caps,
          "the C decoder reads the application's report");
    check(!ctr2_caps_decode(c, CTR2_FEATURE_BYTES - 1, &back), "the C decoder refuses a short report");
    check(!ctr2_caps_decode(c, CTR2_FEATURE_BYTES + 1, &back), "the C decoder refuses a long report");
    std::uint8_t reserved[CTR2_FEATURE_BYTES];
    std::copy(c, c + CTR2_FEATURE_BYTES, reserved);
    reserved[3] = 0xFF;
    check(!ctr2_caps_decode(reserved, CTR2_FEATURE_BYTES, &back),
          "the C decoder refuses a nonzero reserved byte");

    const QByteArray payload = spectrum::encode(67, 4000, std::vector<float>(32, -30.0f));

    // Application -> C reference (host to device).
    FrameEncoder enc;
    std::vector<Report> reports;
    enc.encodeControl(MessageType::Ready, &reports);
    enc.encodeExtension(MessageType::AudioSpectrum, payload, &reports);
    ctr2_rx rx;
    ctr2_rx_init(&rx);
    ctr2_rx_set_extensions(&rx, CTR2_CAP(CTR2_EXT_AUDIO_SPECTRUM));
    ctr2_rx_reset(&rx);  // negotiated set survives a link restart
    std::uint8_t type = 0;
    const std::uint8_t* data = nullptr;
    std::uint16_t len = 0;
    int messages = 0;
    bool gotSpectrum = false;
    for (const Report& r : reports) {
        const ctr2_rx_result res = ctr2_rx_feed(&rx, r.data(), &type, &data, &len);
        check(res != CTR2_RX_ERROR, "the reference accepts a negotiated extension");
        if (res == CTR2_RX_MESSAGE) {
            ++messages;
            gotSpectrum = gotSpectrum
                || (type == CTR2_EXT_AUDIO_SPECTRUM && len == payload.size()
                    && std::equal(data, data + len,
                                  reinterpret_cast<const std::uint8_t*>(payload.data())));
        }
    }
    check(messages == 2 && gotSpectrum, "the reference reassembles the spectrum unchanged");

    // Init, not storage, makes a receiver plain version 0: dirty memory
    // must not leave a stray extension accepted.
    ctr2_rx plain;
    std::memset(&plain, 0xFF, sizeof plain);
    ctr2_rx_init(&plain);
    check(plain.extensions == 0, "init clears the extension mask of dirty storage");
    bool rejected = false;
    for (const Report& r : reports) {
        rejected = rejected || ctr2_rx_feed(&plain, r.data(), &type, &data, &len) == CTR2_RX_ERROR;
    }
    check(rejected && plain.error == CTR2_ERR_BAD_TYPE,
          "the reference rejects an extension it did not negotiate");

    // C reference -> application (device to host).
    std::vector<Report> fromC;
    ctr2_tx tx{};
    ctr2_tx_reset(&tx);
    ctr2_tx_send(&tx, CTR2_TYPE_READY, nullptr, 0, collect, &fromC);
    check(ctr2_tx_send_extension(&tx, CTR2_EXT_AUDIO_SPECTRUM,
                                 reinterpret_cast<const std::uint8_t*>(payload.data()),
                                 static_cast<std::uint16_t>(payload.size()), collect, &fromC) > 0,
          "the reference sends an extension");
    check(ctr2_tx_send_extension(&tx, CTR2_TYPE_DATA, reinterpret_cast<const std::uint8_t*>("x"), 1,
                                 collect, &fromC) == 0,
          "the reference refuses a version-0 type as an extension");
    FrameReassembler host;
    host.setExtensions(capabilityBit(MessageType::AudioSpectrum));
    std::vector<Message> out;
    bool ok = true;
    for (const Report& r : fromC) {
        ok = host.feed(r, &out) && ok;
    }
    check(ok && out.size() == 2 && out[1].type == MessageType::AudioSpectrum
              && out[1].payload == payload,
          "the application reassembles the reference's extension unchanged");
}

// TCI links (RFC #7720): TCI_READY, both directions, with and without bit 6.
void testTciReadyAgrees()
{
    check(CTR2_EXT_TCI_READY == static_cast<int>(MessageType::TciReady)
              && CTR2_CAP_TCI == kTciBit,
          "the reference and the application agree on TCI_READY and its bit");

    // C reference -> application (device to host): the documented vector.
    std::vector<Report> fromC;
    ctr2_tx tx{};
    ctr2_tx_reset(&tx);
    check(ctr2_tx_send(&tx, CTR2_EXT_TCI_READY, nullptr, 0, collect, &fromC) == 1,
          "the reference sends TCI_READY as one report");
    const Report vector{0xFF, 0x00, 0x00, 0x46, 0x00, 0x01, 0x00, 0x00};
    check(fromC.size() == 1 && fromC[0] == vector, "TCI_READY, counter 0x00: FF 00 00 46 00 01 00 00");
    std::uint8_t byte = 0;
    check(ctr2_tx_send(&tx, CTR2_EXT_TCI_READY, &byte, 1, collect, &fromC) == 0,
          "the reference refuses a TCI_READY with a payload");
    std::vector<Message> out;
    FrameReassembler host;
    host.setExtensions(kTciBit);
    check(host.feed(fromC[0], &out) && out.size() == 1 && out[0].type == MessageType::TciReady,
          "the application takes the reference's TCI_READY under bit 6");
    FrameReassembler plain;
    check(!plain.feed(fromC[0], &out) && plain.error() == FrameReassembler::Error::BadType,
          "and refuses it without bit 6");

    // Application -> C reference: TCI_READY then DATA, and the counter it sets.
    std::vector<Report> fromApp;
    FrameEncoder enc;
    enc.encodeControl(MessageType::TciReady, &fromApp);
    enc.encodeData(QByteArrayLiteral("vfo:0,0,14074000;"), &fromApp);
    ctr2_rx rx;
    ctr2_rx_init(&rx);
    ctr2_rx_set_extensions(&rx, CTR2_CAP_TCI);
    std::uint8_t type = 0;
    const std::uint8_t* data = nullptr;
    std::uint16_t len = 0;
    int tciReady = 0;
    QByteArray text;
    bool ok = true;
    for (const Report& r : fromApp) {
        const ctr2_rx_result res = ctr2_rx_feed(&rx, r.data(), &type, &data, &len);
        ok = ok && res != CTR2_RX_ERROR;
        if (res == CTR2_RX_MESSAGE) {
            tciReady += type == CTR2_EXT_TCI_READY;
            if (type == CTR2_TYPE_DATA) {
                text += QByteArray(reinterpret_cast<const char*>(data), len);
            }
        }
    }
    check(ok && tciReady == 1 && text == QByteArrayLiteral("vfo:0,0,14074000;"),
          "the reference takes the application's TCI_READY under bit 6, then its DATA");
    ctr2_rx none;
    ctr2_rx_init(&none);
    check(ctr2_rx_feed(&none, fromApp[0].data(), &type, &data, &len) == CTR2_RX_ERROR
              && none.error == CTR2_ERR_BAD_TYPE,
          "and refuses TCI_READY without bit 6");
}

// Firmware: the update session and the version report, both directions.
void testFirmwareAgrees()
{
    check(CTR2_EXT_FIRMWARE == static_cast<int>(MessageType::Firmware)
              && ctr2_ext_max_length(CTR2_EXT_FIRMWARE) == extensionMaxLength(MessageType::Firmware)
              && CTR2_FW_CHUNK == firmware::kChunkBytes
              && CTR2_FW_DATA_HEADER == firmware::kDataHeaderBytes
              && CTR2_FW_BEGIN == firmware::kBegin && CTR2_FW_DATA == firmware::kData
              && CTR2_FW_END == firmware::kEnd && CTR2_FW_ABORT == firmware::kAbort
              && CTR2_FW_SWITCH == firmware::kSwitch
              && CTR2_FW_STATUS == firmware::kStatus
              && CTR2_FW_REJECTED == static_cast<int>(firmware::Status::Rejected)
              && CTR2_FW_BAD_MESSAGE == static_cast<int>(firmware::Status::BadMessage)
              && CTR2_INFO_REPORT_ID == deviceinfo::kReportId && CTR2_INFO_BYTES == deviceinfo::kBytes
              && CTR2_INFO_PENDING == deviceinfo::kPending && CTR2_INFO_SIGNED == deviceinfo::kSigned,
          "Firmware agrees: type 0x44, 517 bytes, ops, statuses and the version report");

    const QByteArray sha(32, '\x5A');
    check(firmware::encodeBegin(0x000F1000, sha).size() == CTR2_FW_BEGIN_LEN,
          "Begin is 37 bytes");
    check(firmware::encodeData(0, QByteArray(600, 'x')).size()
              == CTR2_FW_DATA_HEADER + CTR2_FW_CHUNK,
          "Data carries at most one chunk");

    // The host opens the session with Begin in place of Ready; the device
    // starts its receiver at that counter (ctr2_rx_start) and takes it.
    FrameEncoder enc;
    std::vector<Report> reports;
    enc.reset();
    enc.encodeExtension(MessageType::Firmware, firmware::encodeBegin(1234, sha), &reports);
    enc.encodeExtension(MessageType::Firmware, firmware::encodeData(0, QByteArray(512, 'a')),
                        &reports);
    ctr2_rx rx;
    ctr2_rx_init(&rx);
    ctr2_rx_set_extensions(&rx, CTR2_CAP(CTR2_EXT_FIRMWARE));
    ctr2_rx_reset(&rx);
    ctr2_rx_start(&rx, reports[0][2]);
    std::uint8_t type = 0;
    const std::uint8_t* data = nullptr;
    std::uint16_t len = 0;
    int begins = 0, chunks = 0;
    bool clean = true;
    for (const Report& r : reports) {
        const ctr2_rx_result res = ctr2_rx_feed(&rx, r.data(), &type, &data, &len);
        clean = clean && res != CTR2_RX_ERROR;
        if (res == CTR2_RX_MESSAGE && type == CTR2_EXT_FIRMWARE) {
            begins += len == CTR2_FW_BEGIN_LEN && data[0] == CTR2_FW_BEGIN
                && data[1] == 0 && data[2] == 0 && data[3] == 0x04 && data[4] == 0xD2;
            chunks += len == CTR2_FW_DATA_HEADER + 512 && data[0] == CTR2_FW_DATA;
        }
    }
    check(clean && begins == 1 && chunks == 1,
          "the reference takes a session opened by Begin in place of Ready");
    ctr2_rx cold;
    ctr2_rx_init(&cold);
    ctr2_rx_set_extensions(&cold, CTR2_CAP(CTR2_EXT_FIRMWARE));
    check(ctr2_rx_feed(&cold, reports[0].data(), &type, &data, &len) == CTR2_RX_ERROR
              && cold.error == CTR2_ERR_NOT_STARTED,
          "without ctr2_rx_start a session cannot open");

    // Device Status -> application.
    const std::uint8_t status[CTR2_FW_STATUS_LEN] = {CTR2_FW_STATUS, CTR2_FW_DATA, CTR2_FW_OK,
                                                     0x00, 0x01, 0x02, 0x00};
    std::vector<Report> fromC;
    ctr2_tx tx{};
    ctr2_tx_send(&tx, CTR2_TYPE_READY, nullptr, 0, collect, &fromC);
    ctr2_tx_send_extension(&tx, CTR2_EXT_FIRMWARE, status, sizeof status, collect, &fromC);
    FrameReassembler host;
    host.setExtensions(capabilityBit(MessageType::Firmware));
    std::vector<Message> out;
    bool ok = true;
    for (const Report& r : fromC) {
        ok = host.feed(r, &out) && ok;
    }
    firmware::Reply reply;
    check(ok && out.size() == 2 && firmware::decodeStatus(out[1].payload, &reply)
              && reply.op == firmware::kData && reply.status == firmware::Status::Ok
              && reply.value == 0x10200,
          "the application reads the reference's Status");

    // The version report, each way.
    ctr2_info info{};
    info.major = 1;
    info.minor = 2;
    info.patch = 3;
    info.flags = CTR2_INFO_PENDING | CTR2_INFO_SIGNED;
    std::strcpy(info.build, "0a1b2c3d4");
    std::uint8_t raw[CTR2_INFO_BYTES];
    ctr2_info_encode(&info, raw);
    deviceinfo::Info decoded;
    check(deviceinfo::decode(QByteArray(reinterpret_cast<const char*>(raw), CTR2_INFO_BYTES),
                             &decoded)
              && decoded.version() == QStringLiteral("1.2.3") && decoded.pending()
              && (decoded.flags & deviceinfo::kSigned) && decoded.build == QStringLiteral("0a1b2c3d4"),
          "the application reads the reference's version report");
    const QByteArray cppInfo = deviceinfo::encode(decoded);
    ctr2_info back{};
    check(ctr2_info_decode(reinterpret_cast<const std::uint8_t*>(cppInfo.constData()),
                           static_cast<size_t>(cppInfo.size()), &back)
              && back.major == 1 && back.minor == 2 && back.patch == 3
              && back.flags == info.flags && std::strcmp(back.build, "0a1b2c3d4") == 0
              && std::equal(raw, raw + CTR2_INFO_BYTES,
                            reinterpret_cast<const std::uint8_t*>(cppInfo.constData())),
          "the version report is byte-identical both ways");
    raw[10] = 0x07;   // a control character in the build ID
    check(!ctr2_info_decode(raw, CTR2_INFO_BYTES, &back)
              && !deviceinfo::decode(QByteArray(reinterpret_cast<const char*>(raw),
                                                CTR2_INFO_BYTES), &decoded),
          "both refuse a version report with an unprintable build ID");
    check(!ctr2_info_decode(raw, CTR2_INFO_BYTES - 1, &back)
              && !deviceinfo::decode(QByteArray(CTR2_INFO_BYTES - 1, 'F'), &decoded),
          "both refuse a short version report");
}

int main()
{
    testConstantsAgree();
    testExtensionsAgree();
    testFirmwareAgrees();
    testTciReadyAgrees();
    testVectors();
    testCrossInterop();
    testRejectSameInput();
    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("ctr2_hid_reference_test: all checks passed\n");
    return 0;
}

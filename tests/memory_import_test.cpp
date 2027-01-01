#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/LocalMemoryStore.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/icom/IcomCivBackend.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <cstdio>
#include <memory>
#include <utility>

using namespace AetherSDR;

namespace AetherSDR::icom {
struct IcomCivBackendTestAccess {
    static void prepare(IcomCivBackend& backend, std::uint8_t modelId = 0xB6)
    {
        // The fixture selects a model by its CI-V 19 00 model ID, which for
        // every table entry equals that model's factory-default bus address.
        backend.m_model = modelForId(modelId);
        // Never start the session: command construction only, no sockets.
        backend.m_session = std::make_unique<IcomSession>();
    }
    static void setConnected(IcomCivBackend& backend, bool connected)
    {
        backend.m_connected = connected;
    }
    static void prepareDualReceiver(IcomCivBackend& backend, int receiver, CivMode mode)
    {
        backend.m_session->setCivAddress(0x8e);
        backend.m_civModelId = 0x8e;
        backend.m_civReported = 0x8e;
        auto& state = backend.m_receivers[receiver];
        state.mode = mode;
        state.modeKnown = true;
        state.data = 0;
        state.filter = 1;
        state.visible = true;
    }
    static std::vector<std::uint8_t> lastMode(const IcomCivBackend& backend, int receiver)
    {
        std::vector<std::uint8_t> value;
        const auto inspect = [&](const std::vector<std::uint8_t>& bytes) {
            if (const auto f = parseFrame(bytes); f && f->cmd == 0x26 && f->hasSub
                && f->sub == receiver && f->data.size() == 3) {
                value = f->data;
            }
        };
        for (const auto& trace : backend.m_civTrace) {
            if (!trace.outbound) { continue; }
            const auto bytes = QByteArray::fromHex(trace.hex.toLatin1());
            inspect(std::vector<std::uint8_t>(bytes.cbegin(), bytes.cend()));
        }
        for (const auto& queued : backend.m_civScheduler.m_queue) {
            inspect(queued.request.frame);
        }
        return value;
    }
    static void setImportSource(IcomCivBackend& backend)
    {
        backend.m_memoryImportSource = QStringLiteral("icom:ordering-test");
    }
    static void injectFinalMemory(IcomCivBackend& backend, const CivFrame& frame)
    {
        setImportSource(backend);
        backend.m_memoryRefreshActive = true;
        backend.m_memoryRefreshReplies.clear();
        backend.m_memoryRefreshTotal = 1;
        emit backend.memoryRefreshStarted(1);
        // Feed the frame handler directly. The inert session is never started,
        // no scheduler work is queued, and the connection flag is reset before
        // teardown so there is no simulated transport or keying operation.
        backend.m_connected = true;
        backend.onCivFrame(frame, backend.m_sessionGeneration);
        backend.m_connected = false;
    }
};
}

namespace {
int failures = 0;
void check(bool condition, const char* message)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++failures;
    }
}

void seedBank(const QMap<int, MemoryEntry>& entries = {}, int version = 1,
              const QString& savedAt = {})
{
    QJsonObject doc = QJsonDocument::fromJson(
        LocalMemoryStore::serialize(entries, savedAt)).object();
    doc["version"] = version;
    check(AppSettings::instance().setRadioFeature("local", "", "MemoryBank", version, doc),
          "isolated bank seeded");
}

void testModeEdits()
{
    seedBank();
    RadioModel model;
    MemoryDelta imported;
    imported.index = 0;
    imported.importSource = QStringLiteral("icom:mode-edit");
    imported.importKey = QStringLiteral("-1:42");
    imported.mode = QStringLiteral("DIGU");
    imported.dataMode = 1;
    imported.nativeFilter = 2;
    imported.freq = 14.074;
    imported.offsetDir = QStringLiteral("simplex");
    imported.toneMode = QStringLiteral("off");
    model.backend()->memoryChanged(imported);
    for (const QString& mode : {QStringLiteral("USB"), QStringLiteral("DIGU"),
                               QStringLiteral("LSB"), QStringLiteral("DIGL"),
                               QStringLiteral("AM"),  QStringLiteral("DAM"),
                               QStringLiteral("FM"),  QStringLiteral("DFM")}) {
        MemoryPatch patch;
        patch.mode = mode;
        model.requestMemory({MemoryRequest::Action::Update, 0, patch});
        const MemoryEntry edited = model.memories().value(0);
        const bool expectedData = mode == "DIGU" || mode == "DIGL"
                               || mode == "DFM" || mode == "DAM";
        check((edited.dataMode != 0) == expectedData,
              "local mode edit keeps the stored native DATA flag consistent");
        icom::IcomCivBackend backend;
        icom::IcomCivBackendTestAccess::prepare(backend);
        icom::IcomCivBackendTestAccess::setConnected(backend, true);
        backend.setSliceMode(0, edited.mode);
        MemoryRecallDetails details;
        details.filterPreset = edited.nativeFilter;
        details.mode = edited.mode;
        details.dataMode = edited.dataMode;
        details.direction = edited.offsetDir;
        details.toneMode = edited.toneMode;
        check(backend.applyMemoryRecallDetails(details), "edited native recall details accepted");
        // m_dataMode is confirmed radio state. No reply has arrived yet.
        const auto write = icom::IcomCivBackendTestAccess::lastMode(backend, 0);
        check(write.size() == 3 && write[1] == expectedData && write[2] == edited.nativeFilter,
              "native details preserve the operator's edited DATA flag and filter on the wire");
        icom::IcomCivBackendTestAccess::setConnected(backend, false);
    }
    model.localMemoryBank().flush();
    const auto saved = LocalMemoryStore::parse(QJsonDocument(
        AppSettings::instance().radioFeatureExact("local", "", "MemoryBank")).toJson());
    check(saved.memories.value(0).mode == "DFM" && saved.memories.value(0).dataMode == 1,
          "edited native mode and DATA flag persist together");
    MemoryEntry manual;
    manual.mode = QStringLiteral("DIGU");
    manual.freq = 14.1;
    model.createMemory(manual, &model, {});
    check(model.memories().value(1).dataMode == 0,
          "ordinary local memories do not acquire unnecessary native schema fields");
}

void testRefreshResults()
{
    for (const int scenario : {0, 1, 2, 3}) {
        QMap<int, MemoryEntry> entries;
        if (scenario == 1) {
            for (int i = 0; i < LocalMemoryBank::kMaxSlots; ++i) {
                MemoryEntry entry;
                entry.index = i;
                entries.insert(i, entry);
            }
        }
        seedBank(entries, scenario == 2 ? 99 : 1);
        RadioModel model;
        model.publishLocalMemories();
        bool finished = false;
        bool success = false;
        int completed = -1;
        int warnings = 0;
        QObject::connect(&model, &RadioModel::configurationWarning, &model,
                         [&warnings](const QString&) { ++warnings; });
        QObject::connect(&model, &RadioModel::memoryRefreshFinished, &model,
                         [&](bool ok, int count, int) {
            finished = true;
            success = ok;
            completed = count;
            if (scenario == 0 && ok) {
                const auto saved = LocalMemoryStore::parse(QJsonDocument(
                    AppSettings::instance().radioFeatureExact("local", "", "MemoryBank")).toJson());
                check(saved.memories.size() == 1,
                      "success is emitted only after the final row is saved");
            }
        });
        model.backend()->memoryRefreshStarted(1);
        MemoryDelta imported;
        imported.index = 0;
        imported.importSource = QStringLiteral("icom:refresh-result");
        imported.importKey = QStringLiteral("-1:42");
        imported.mode = QStringLiteral("USB");
        imported.freq = 14.25;
        model.backend()->memoryChanged(imported);
        if (scenario == 3) {
            seedBank({}, 1, QStringLiteral("foreign-writer"));
        }
        model.backend()->memoryRefreshProgress(1, 1);
        model.backend()->memoryRefreshFinished(true, 1, 1);
        check(finished && success == (scenario == 0),
              "full, newer-schema and foreign-write refusals cannot report Sync success");
        if (scenario != 0) {
            check(warnings > 0 && completed == 0,
                  "refused Sync reports a warning and no stored slots");
        }
    }
}

void testDisconnectedRecall()
{
    seedBank();
    RadioModel model;
    check(model.automationApplySliceFixture(0, QStringLiteral("A"), nullptr),
          "disconnected-only slice fixture accepted");
    SliceModel* slice = model.slice(0);
    check(slice != nullptr, "disconnected slice fixture created through the model seam");
    if (!slice) {
        return;
    }
    slice->setMode(QStringLiteral("USB"));
    slice->setFrequency(14.25);
    MemoryDelta imported;
    imported.index = 0;
    imported.importSource = QStringLiteral("icom:offline");
    imported.importKey = QStringLiteral("-1:42");
    imported.freq = 7.05;
    imported.mode = QStringLiteral("CWL");
    imported.nativeFilter = 2;
    imported.offsetDir = QStringLiteral("simplex");
    imported.toneMode = QStringLiteral("off");
    model.backend()->memoryChanged(imported);
    int result = -1;
    model.requestMemory({MemoryRequest::Action::Recall, 0}, &model,
        [&](const RadioControlReply& reply) { result = reply.kind == RadioControlReply::Kind::Accepted ? 0 : 1; });
    QCoreApplication::processEvents();
    check(result > 0, "disconnected native recall returns a refusal");
    check(slice->frequency() == 14.25 && slice->mode() == "USB",
          "disconnected native recall refuses before changing the slice");
}

void testNativeRecallKeepsInactiveRegisters()
{
    seedBank();
    RadioModel model;
    auto owned = std::make_unique<icom::IcomCivBackend>();
    auto* backend = owned.get();
    using Access = icom::IcomCivBackendTestAccess;
    Access::prepare(*backend, 0xA4);
    model.setBackendForTest(std::move(owned), QStringLiteral("icom"));
    check(model.automationApplySliceFixture(0, QStringLiteral("A"), nullptr),
          "native recall has an offline slice fixture");
    SliceModel* slice = model.slice(0);
    if (!slice) {
        check(false, "native recall needs a slice");
        return;
    }
    slice->applyRecalledFmRepeaterState("down", 0.6, "ctcss_txrx", 100.0, 88.5, 23, false, true);
    MemoryDelta imported;
    imported.index = 0;
    imported.importSource = QStringLiteral("icom:inactive-registers");
    imported.importKey = QStringLiteral("0:1");
    imported.mode = QStringLiteral("FM");
    imported.freq = 145.25;
    imported.nativeFilter = 2;
    imported.offsetDir = QStringLiteral("simplex");
    imported.repeaterOffset = 5.0;
    imported.toneMode = QStringLiteral("off");
    imported.toneValue = 141.3;
    imported.rxToneValue = 123.0;
    imported.dtcsCode = 47;
    const auto recall = [&] {
        backend->memoryChanged(imported);
        bool accepted = false;
        Access::setConnected(*backend, true);
        model.requestMemory({MemoryRequest::Action::Recall, 0}, &model,
            [&](const RadioControlReply& reply) {
                accepted = reply.kind == RadioControlReply::Kind::Accepted;
            });
        QCoreApplication::processEvents();
        Access::setConnected(*backend, false);
        check(accepted, "native recall reaches the unstarted IC-705 session");
    };
    recall();
    check(slice->repeaterOffsetDir() == "simplex" && slice->fmToneMode() == "off"
              && slice->fmRepeaterOffsetFreq() == 0.6 && slice->fmToneValue() == "100.0"
              && slice->fmToneRxValue() == "88.5" && slice->fmDtcsCode() == 23
              && slice->fmDtcsRxReverse(),
          "simplex with tone off preserves the inactive offset, CTCSS and DTCS registers");
    imported.offsetDir = QStringLiteral("up");
    imported.repeaterOffset = 0.0;
    imported.toneMode = QStringLiteral("ctcss_tx_dtcs_rx");
    recall();
    check(slice->repeaterOffsetDir() == "up" && slice->fmRepeaterOffsetFreq() == 0.0
              && slice->fmToneValue() == "141.3" && slice->fmToneRxValue() == "88.5"
              && slice->fmDtcsCode() == 47 && !slice->fmDtcsRxReverse(),
          "active zero shift and mixed tone recall update only the registers sent");
}

void testIc7851MemoryRecall()
{
    using Access = icom::IcomCivBackendTestAccess;
    struct Choice { const char* mode; std::uint8_t wire; std::uint8_t data; };
    for (const Choice& choice : {Choice{"FM", 5, 0}, Choice{"DIGU", 1, 1}, Choice{"DIGL", 0, 2},
                                 Choice{"DIGU", 1, 3}, Choice{"DAM", 2, 2}, Choice{"RTTY", 4, 0},
                                 Choice{"RTTYR", 8, 0}, Choice{"DIGL", 4, 0}, Choice{"DIGU", 8, 0}}) {
        seedBank();
        RadioModel model;
        auto owned = std::make_unique<icom::IcomCivBackend>();
        auto* backend = owned.get();
        Access::prepare(*backend, 0x8e);
        Access::prepareDualReceiver(*backend, 0, icom::CivMode::Usb);
        model.setBackendForTest(std::move(owned), QStringLiteral("icom"));
        check(model.automationApplySliceFixture(0, QStringLiteral("A"), nullptr),
              "IC-7851 memory recall has a MAIN slice");
        MemoryDelta entry;
        entry.index = 0;
        entry.importSource = QStringLiteral("icom:7851-recall");
        entry.importKey = QStringLiteral("-1:1");
        entry.mode = QString::fromLatin1(choice.mode);
        entry.freq = 14.074;
        entry.nativeFilter = 2;
        entry.dataMode = choice.data;
        entry.offsetDir = QStringLiteral("simplex");
        entry.toneMode = QStringLiteral("off");
        backend->memoryChanged(entry);
        bool accepted = false;
        Access::setConnected(*backend, true);
        model.requestMemory({MemoryRequest::Action::Recall, 0}, &model,
            [&](const RadioControlReply& reply) {
                accepted = reply.kind == RadioControlReply::Kind::Accepted;
            });
        QCoreApplication::processEvents();
        Access::setConnected(*backend, false);
        check(accepted && Access::lastMode(*backend, 0)
                  == std::vector<std::uint8_t>{choice.wire, choice.data, 2}
                  && Access::lastMode(*backend, 1).empty(),
              "native IC-7851 recall uses the saved mode, DATA variant and filter on MAIN");
    }

    icom::IcomCivBackend b;
    Access::prepare(b, 0x8e);
    Access::prepareDualReceiver(b, 0, icom::CivMode::Usb);
    Access::prepareDualReceiver(b, 1, icom::CivMode::Lsb);
    Access::setConnected(b, true);
    b.setSliceMode(1, QStringLiteral("FM"));
    b.setSliceMode(0, QStringLiteral("CW"));
    MemoryRecallDetails details;
    details.sliceId = 1;
    details.filterPreset = 3;
    details.toneMode = QStringLiteral("off");
    details.direction = QStringLiteral("simplex");
    check(b.applyMemoryRecallDetails(details)
              && Access::lastMode(b, 1) == std::vector<std::uint8_t>{5, 0, 3},
          "SUB recall follows its own pending mode before a readback");
    details.dataMode = 4;
    check(!b.applyMemoryRecallDetails(details)
              && Access::lastMode(b, 1) == std::vector<std::uint8_t>{5, 0, 3},
          "invalid DATA variant cannot write a mode");
    Access::setConnected(b, false);
}

void testIcomMemoryCapabilities()
{
    for (const std::uint8_t address : {0xA2, 0xA4, 0xB6, 0x8e}) {
        icom::IcomCivBackend backend;
        icom::IcomCivBackendTestAccess::prepare(backend, address);
        const RadioCapabilities caps = backend.capabilities();
        check(!caps.persistsMemories && !caps.canWriteMemories && caps.canRefreshMemories,
              "IC-9700, IC-705, IC-7300MK2 and IC-7851 use the client bank plus explicit Sync");
    }
}

void testFinalReplyOrdering()
{
    seedBank();
    RadioModel model;
    icom::IcomCivBackend backend;
    icom::IcomCivBackendTestAccess::prepare(backend);
    QObject::connect(&backend, &IRadioBackend::memoryRefreshStarted,
                     model.backend(), &IRadioBackend::memoryRefreshStarted);
    QObject::connect(&backend, &IRadioBackend::memoryChanged,
                     model.backend(), &IRadioBackend::memoryChanged);
    QObject::connect(&backend, &IRadioBackend::memoryRefreshFinished,
                     model.backend(), &IRadioBackend::memoryRefreshFinished);
    int expectedRows = 1;
    int finishes = 0;
    QObject::connect(&model, &RadioModel::memoryRefreshFinished, &model,
                     [&](bool success, int completed, int total) {
        ++finishes;
        check(success && completed == 1 && total == 1, "final reply completes its sweep");
        const auto saved = LocalMemoryStore::parse(QJsonDocument(
            AppSettings::instance().radioFeatureExact("local", "", "MemoryBank")).toJson());
        check(saved.memories.size() == expectedRows,
              "occupied and empty final native replies are saved before completion");
    });
    // IC-7300MK2 documented 47-byte record, ordinary USB/FIL2, channel 42.
    // This is decoder input, never a peer or an on-wire exchange.
    icom::CivFrame frame;
    frame.to = icom::kControllerAddress;
    frame.from = 0xB6;
    frame.cmd = 0x1A;
    frame.hasSub = true;
    frame.sub = 0x00;
    frame.data.resize(47, 0);
    frame.data[1] = 0x42;
    const std::vector<std::uint8_t> freq = icom::encodeFreq(14'250'000);
    std::copy(freq.begin(), freq.end(), frame.data.begin() + 3);
    frame.data[8] = 0x01;
    frame.data[9] = 0x02;
    frame.data[12] = 0x10;
    frame.data[15] = 0x10;
    icom::IcomCivBackendTestAccess::injectFinalMemory(backend, frame);
    expectedRows = 0;
    frame.data = {0x00, 0x42, 0xFF};
    icom::IcomCivBackendTestAccess::injectFinalMemory(backend, frame);
    check(finishes == 2, "both real decoder paths completed");
}

void testRefreshGuards()
{
    icom::IcomCivBackend backend;
    icom::IcomCivBackendTestAccess::prepare(backend, 0xA4);
    int warnings = 0;
    int started = 0;
    QObject::connect(&backend, &IRadioBackend::configurationWarning, &backend,
                     [&](const QString&) { ++warnings; });
    QObject::connect(&backend, &IRadioBackend::memoryRefreshStarted, &backend,
                     [&](int total) { started = total; });
    const QString nativeGroup = backend.capabilities().memoryGroups.value(1);
    check(!nativeGroup.isEmpty(), "IC-705 advertises a native group");
    backend.refreshMemories(nativeGroup);
    check(warnings == 1 && started == 0, "missing stable identity visibly refuses Sync");
    icom::IcomCivBackendTestAccess::setImportSource(backend);
    backend.refreshMemories(QStringLiteral("not a native group"));
    check(warnings == 2 && started == 0, "invalid native group visibly refuses Sync");
    // Scheduler dispatch refuses transport work while disconnected; group
    // resolution and request counting still run on the inert session.
    backend.refreshMemories(QStringLiteral(" %1 ").arg(nativeGroup.toLower()));
    check(warnings == 2 && started == 100,
          "backend accepts the same trimmed case-insensitive native group as the UI");
}
}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("memory-import-test"));
    if (!profile.isValid()) {
        return 1;
    }
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();
    // Seed an exact empty bank so no host-side legacy import is consulted.
    const QJsonObject empty = QJsonDocument::fromJson(LocalMemoryStore::serialize({})).object();
    check(AppSettings::instance().setRadioFeature("local", "", "MemoryBank", 1, empty),
          "isolated bank seeded");

    MemoryDelta imported;
    imported.index = 0; // Deliberately collides with the manual client slot.
    imported.importSource = QStringLiteral("icom:radio-a");
    imported.importKey = QStringLiteral("-1:42");
    imported.name = QStringLiteral("Native name");
    imported.owner = QStringLiteral("IC-7300MK2");
    imported.group = QStringLiteral("Native group");
    imported.mode = QStringLiteral("DIGU");
    imported.freq = 14.074;
    imported.nativeFilter = 2;
    imported.dataMode = 1;
    imported.recallable = false;
    int importedIndex = -1;
    {
        RadioModel model;
        // Inject the real backend signal. No connectRadio, sockets or peer.
        MemoryEntry manual;
        manual.name = QStringLiteral("Manual");
        manual.freq = 7.2;
        manual.mode = QStringLiteral("LSB");
        model.createMemory(manual, &model, {});
        model.backend()->memoryChanged(imported);
        check(model.memories().size() == 2 && model.memories().value(0).name == "Manual",
              "native slot collision allocates a new row and preserves the manual row");
        for (const MemoryEntry& memory : model.memories()) {
            if (memory.importSource == *imported.importSource) {
                importedIndex = memory.index;
            }
        }
        check(importedIndex == 1, "import uses the lowest free client slot");
        MemoryPatch patch;
        patch.name = QStringLiteral("Operator");
        patch.owner = QStringLiteral("Trustee");
        patch.group = QStringLiteral("Local");
        model.requestMemory({MemoryRequest::Action::Update, importedIndex, patch});
        // Include stripped control bytes: lookup and persistence must normalize
        // identically, or the next Sync allocates a duplicate forever.
        imported.importSource->append(QChar(1));
        imported.importKey->append(QChar(0x7f));
        imported.freq = 14.25;
        imported.mode = QStringLiteral("CWL");
        imported.dataMode = 0;
        imported.recallable = true;
        model.backend()->memoryChanged(imported);
        const MemoryEntry updated = model.memories().value(importedIndex);
        check(model.memories().size() == 2 && updated.freq == 14.25,
              "resync updates the existing row instead of duplicating it");
        check(updated.name == "Operator" && updated.owner == "Trustee" && updated.group == "Local",
              "resync preserves operator annotations");
        check(updated.mode == "CWL" && updated.recallable,
              "explicit sync repairs an ordinary CW-R row using the codec decision");
        check(updated.importSource == "icom:radio-a" && updated.importKey == "-1:42",
              "stored provenance matches the normalized lookup");

        MemoryDelta invalid = imported;
        invalid.importSource = QString(QChar(1));
        invalid.index = 0;
        invalid.removed = true;
        model.backend()->memoryChanged(invalid);
        check(model.memories().contains(0) && model.memories().size() == 2,
              "empty normalized identity cannot fall through to a native-slot removal");

        MemoryDelta other = imported;
        other.importSource = QStringLiteral("icom:radio-b");
        model.backend()->memoryChanged(other);
        check(model.memories().size() == 3,
              "same native channel on another radio gets a separate slot");
        other.removed = true;
        model.backend()->memoryChanged(other);
        model.backend()->memoryChanged(other);
        check(model.memories().size() == 2 && model.memories().contains(importedIndex),
              "empty channel removes only its matching source and is idempotent");
    }
    {
        // Resync BEFORE the constructor's queued local-bank publication: the
        // authoritative persisted annotations must survive an empty GUI cache.
        RadioModel reopened;
        imported.freq = 14.3;
        reopened.backend()->memoryChanged(imported);
        check(reopened.memories().value(importedIndex).name == "Operator"
                  && reopened.memories().value(importedIndex).freq == 14.3,
              "resync after restart reuses persisted identity and annotations");
        imported.removed = true;
        reopened.backend()->memoryChanged(imported);
        check(!reopened.memories().contains(importedIndex),
              "cleared native channel removes the imported cache row");
    }
    const QJsonObject saved = AppSettings::instance().radioFeatureExact("local", "", "MemoryBank");
    const auto parsed = LocalMemoryStore::parse(QJsonDocument(saved).toJson());
    check(parsed.memories.size() == 1 && parsed.memories.value(0).name == "Manual",
          "deletion persists and manual row survives restart");
    testModeEdits();
    testRefreshResults();
    testDisconnectedRecall();
    testNativeRecallKeepsInactiveRegisters();
    testIc7851MemoryRecall();
    testIcomMemoryCapabilities();
    testFinalReplyOrdering();
    testRefreshGuards();
    if (failures == 0) {
        std::printf("memory_import_test: all checks passed\n");
    }
    return failures == 0 ? 0 : 1;
}

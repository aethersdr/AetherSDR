#include "models/MemoryAutomation.h"
#include "TestSettingsProfile.h"
#include "RadioSetupControlFixture.h"
#include "core/AppSettings.h"
#include "core/LocalMemoryStore.h"
#include "core/backends/flex/CommandParser.h"
#include "core/backends/sim/SimBackend.h"
#include "models/TransmitModel.h"

#include <QCoreApplication>
#include <QFile>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QEventLoop>
#include <QTimer>
#include <cstdio>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

using namespace AetherSDR;

namespace AetherSDR {
class StoredControlTestAccess {
public:
    static void memory(RadioModel& model, const MemoryDelta& delta) { model.backend()->memoryChanged(delta); }
    static void gui(RadioModel& model, const MemoryDelta& delta) { model.applyMemoryChanges(delta); }
    static void profile(RadioModel& model, const ProfileDelta& delta) { model.applyProfileChanges(delta); }
    static void line(RadioModel& model, const QString& text) { model.handleLineForTest(text); }
    static void capabilitiesChanged(RadioModel& model) { model.refreshCwProfilesOnCapabilityChange(); }
    static bool flush(RadioModel& model) { return model.m_localMemories.flush(); }
    static bool profileHold(const RadioModel& model) { return model.profileLoadRadioStateWritesHeld(); }
};
}

namespace {
int failures{0};
void check(bool ok, const char* message)
{
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); ++failures; }
}
MemoryEntry channel()
{
    MemoryEntry entry;
    entry.name = QStringLiteral("Two meter repeater");
    entry.group = QStringLiteral("Local channels");
    entry.owner = QStringLiteral("N0CALL");
    entry.mode = QStringLiteral("FM"); entry.freq = 146.52;
    entry.offsetDir = QStringLiteral("down"); entry.repeaterOffset = 0.6;
    entry.toneMode = QStringLiteral("ctcss_tx"); entry.toneValue = 88.5;
    entry.rxFilterLow = 100; entry.rxFilterHigh = 3000;
    return entry;
}
void seed()
{
    const QJsonObject document = QJsonDocument::fromJson(LocalMemoryStore::serialize({})).object();
    check(AppSettings::instance().setRadioFeature("local", "", "MemoryBank", 1, document), "isolated bank seeded");
}
void profilePolicyUsesBackendDispatch()
{
    RadioModel model;
    RadioSetupTestBackend* backend = installRadioSetupBackend(model);
    QStringList commands;
    QList<FlexCommandTestAccess::Reply> replies;
    FlexCommandTestAccess::record(*backend, [&](const QString& text, FlexCommandTestAccess::Reply reply) {
        commands.append(text);
        replies.append(std::move(reply));
    });
    int started = 0;
    int completed = 0;
    QObject::connect(&model, &RadioModel::profileLoadStarted, &model, [&] { ++started; });
    QObject::connect(&model, &RadioModel::profileLoadCompleted, &model, [&] { ++completed; });
    check(model.requestProfile({ProfileRequest::Kind::Global, ProfileRequest::Action::Load, "RX layout"})
        == ReceiveDispatch::Dispatched, "global recall uses the production backend dispatcher");
    check(started == 1 && completed == 0 && StoredControlTestAccess::profileHold(model),
        "global recall holds model radio-state writes before its reply");
    check(backend->requestPanDisplay("0x40000000", "0x40000001",
        {PanDisplayField::WaterfallColorGain, 50}) == ReceiveDispatch::Unsupported
        && commands.size() == 1, "backend also suppresses a bypassed profile-owned write");
    const auto answer = replies.first();
    answer(0, {});
    answer(0, {});
    check(completed == 1 && StoredControlTestAccess::profileHold(model),
        "one accepted reply completes recall once and extends its hold");
}
void encoders()
{
    using Kind = ProfileRequest::Kind;
    using Action = ProfileRequest::Action;
    RadioSetupTestBackend backend;
    const std::vector<std::pair<ProfileRequest, QString>> cases{
        {{Kind::Global, Action::Refresh}, "profile global info"},
        {{Kind::Transmit, Action::Refresh}, "profile tx info"},
        {{Kind::Mic, Action::Refresh}, "profile mic info"},
        {{Kind::Global, Action::Load, "My global"}, "profile global load \"My global\""},
        {{Kind::Transmit, Action::Load, "My TX"}, "profile tx load \"My TX\""},
        {{Kind::Mic, Action::Load, "My Mic"}, "profile mic load \"My Mic\""},
        {{Kind::Global, Action::Save, "My global"}, "profile global save \"My global\""},
        {{Kind::Transmit, Action::Create, "My TX*"}, "profile transmit create \"My TX\""},
        {{Kind::Mic, Action::Create, "My Mic"}, "profile mic create \"My Mic\""},
        {{Kind::Global, Action::Remove, "My global"}, "profile global delete \"My global\""},
        {{Kind::Transmit, Action::Remove, "My TX*"}, "profile transmit delete \"My TX\""},
        {{Kind::Mic, Action::Remove, "My Mic"}, "profile mic delete \"My Mic\""},
        {{Kind::Global, Action::AutoSave, {}, true}, "profile autosave on"},
        {{Kind::Global, Action::AutoSave, {}, false}, "profile autosave off"}
    };
    for (const auto& [request, expected] : cases) {
        backend.commands.clear();
        check(backend.requestProfile(request) == ReceiveDispatch::Dispatched
            && backend.commands == QStringList{expected}, "profile encoder matches SDK command");
    }
    backend.commands.clear();
    for (const QString& name : {QString(), QStringLiteral(" "), QStringLiteral("Bad\nname"),
             QStringLiteral("Bad\"name"), QStringLiteral("Bad|name"), QStringLiteral("Bad\\name")}) {
        check(backend.requestProfile({Kind::Global, Action::Save, name}) == ReceiveDispatch::Unsupported,
              "unsafe profile name refused");
    }
    check(backend.requestProfile({Kind::Mic, Action::Create, "***"}) == ReceiveDispatch::Unsupported,
          "normalized-empty profile refused");
    check(backend.requestProfile({Kind::Transmit, Action::Save, "Existing"}) == ReceiveDispatch::Unsupported,
          "TX overwrite cannot be manufactured");
    check(backend.commands.isEmpty(), "invalid profiles have no effects");

    check(backend.requestProfile({Kind::Cw, Action::Refresh}) == ReceiveDispatch::Unsupported
          && backend.commands.isEmpty(), "CW profiles refused before firmware 4.3.16");
    backend.setFirmwareVersionProvider([] { return QStringLiteral("4.2.20.41174"); });
    check(!backend.capabilities().cwProfileControl.has_value()
          && backend.requestProfile({Kind::Cw, Action::Load, "Contest"}) == ReceiveDispatch::Unsupported,
          "CW profiles refused on 4.2 firmware");
    backend.setFirmwareVersionProvider([] { return QStringLiteral("4.3.16.42034"); });
    check(backend.capabilities().cwProfileControl.has_value(), "4.3.16 firmware advertises CW profiles");
    const std::vector<std::pair<ProfileRequest, QString>> cwCases{
        {{Kind::Cw, Action::Refresh}, "profile cw info"},
        {{Kind::Cw, Action::Load, "Contest 30 WPM"}, "profile cw load \"Contest 30 WPM\""},
        {{Kind::Cw, Action::Create, "Contest*"}, "profile cw create \"Contest\""},
        {{Kind::Cw, Action::Remove, "Contest"}, "profile cw delete \"Contest\""},
        {{Kind::Cw, Action::Reset, "Contest"}, "profile cw reset \"Contest\""}
    };
    for (const auto& [request, expected] : cwCases) {
        backend.commands.clear();
        check(backend.requestProfile(request) == ReceiveDispatch::Dispatched
            && backend.commands == QStringList{expected}, "CW profile encoder matches SDK command");
    }
    backend.commands.clear();
    check(backend.requestProfile({Kind::Mic, Action::Reset, "My Mic"}) == ReceiveDispatch::Unsupported
          && backend.requestProfile({Kind::Cw, Action::Save, "Contest"}) == ReceiveDispatch::Unsupported
          && backend.requestProfile({Kind::Cw, Action::AutoSave, {}, true}) == ReceiveDispatch::Unsupported
          && backend.requestProfile({Kind::Cw, Action::Reset, "**"}) == ReceiveDispatch::Unsupported
          && backend.commands.isEmpty(), "reset is CW-only and CW has no save or autosave");

    MemoryRequest update{MemoryRequest::Action::Update, 7, MemoryPatch::fromEntry(channel())};
    backend.requestMemory(update);
    const QString encoded = backend.commands.value(0);
    check(encoded.startsWith("memory set 7 group=Local" + QString(QChar(0x7f)) + "channels owner=N0CALL freq=146.520000"),
          "memory text uses DEL-space and fixed precision");
    check(encoded.contains("repeater=down repeater_offset=0.600000 tone_mode=ctcss_tx tone_value=88.5"),
          "memory repeater fields preserve SDK units");
    check(encoded.endsWith("rtty_mark=2125 rtty_shift=170 digl_offset=2210 digu_offset=1500"),
          "complete memory snapshot carries digital offsets");
    backend.commands.clear();
    MemoryRequest recall{MemoryRequest::Action::Recall, 7, {}};
    recall.sliceId = 3; recall.recall = channel();
    backend.requestMemory(recall);
    check(backend.commands == QStringList{"slice set 3 active=1", "memory apply 7", "slice tune 3 146.520000 autopan=0", "slice set 3 step=100",
        "slice set 3 repeater_offset_dir=down fm_repeater_offset_freq=0.600000 tx_offset_freq=-0.600000 fm_tone_mode=ctcss_tx fm_tone_value=88.5"},
        "recall makes the target active, then preserves ordered retune/step/repeater correction");
    // If the active write is refused (e.g. the profile-load hold drops slice
    // writes), the recall is refused whole: memory apply would land on
    // whatever slice the radio has active.
    backend.commands.clear();
    backend.refusePrefix = QStringLiteral("slice set ");
    check(backend.requestMemory(recall) == ReceiveDispatch::Unsupported && backend.commands.isEmpty(),
          "recall refused before memory apply when the active write cannot be sent");
    backend.refusePrefix.clear();
    backend.commands.clear();
    update.patch.freq = std::numeric_limits<double>::infinity();
    check(backend.requestMemory(update) == ReceiveDispatch::Unsupported && backend.commands.isEmpty(), "nonfinite memory refuses before dispatch");
    update.patch = {}; update.patch.name = QStringLiteral("Bad\nname");
    check(!update.valid(), "control bytes refused in typed memory");
    update.patch = {}; update.patch.diglOffset = -100;
    check(update.valid(), "negative digital offsets retain CSV compatibility");
    for (const QString& mode : {QStringLiteral("FDVU"), QStringLiteral("FDVL"),
             QStringLiteral("FMN"), QStringLiteral("WFM"), QStringLiteral("WBFM"),
             QStringLiteral("CWR"), QStringLiteral("CWU"), QStringLiteral("CWL"),
             QStringLiteral("NT"), QStringLiteral("DRM"), QStringLiteral("DV"), QStringLiteral("DSTAR")}) {
        update.patch = {}; update.patch.mode = mode;
        check(update.valid() && update.patch.appliedTo({}).mode == mode,
              "neutral memories preserve supported modes and aliases");
    }
    update.patch = {}; update.patch.mode = QStringLiteral("WFM");
    update.patch.rxFilterLow = -100000; update.patch.rxFilterHigh = 100000;
    check(update.valid(), "wide FM snapshot fits the storage envelope");
    update.patch.mode = QStringLiteral("FMN");
    update.patch.rxFilterLow = -21600; update.patch.rxFilterHigh = 21600;
    check(update.valid(), "narrow FM snapshot fits the storage envelope");
    for (const QString& mode : {QStringLiteral("NOT_A_MODE"), QStringLiteral("USB\n"),
             QStringLiteral("WFM extra=1"), QStringLiteral("FDV|U")}) {
        update.patch = {}; update.patch.mode = mode;
        check(!update.valid(), "unknown or malformed memory modes remain refused");
    }
    for (const int edge : {-100001, 100001, std::numeric_limits<int>::max(), std::numeric_limits<int>::min()}) {
        update.patch = {}; update.patch.rxFilterLow = edge;
        check(!update.valid(), "out-of-envelope low filter remains refused");
        update.patch = {}; update.patch.rxFilterHigh = edge;
        check(!update.valid(), "out-of-envelope high filter remains refused");
    }
    // MEASURED (#7093, FLEX-8400 firmware 4.3.16.42034): `slice set` keeps a
    // Mark of 0-4000 Hz and a Shift of 0-2000 Hz and refuses one step past each.
    // `memory set` accepted a Mark of 0, 15, 25, 75 and 4000 and a Shift of 2000,
    // and refused a Shift of 2005 (#7264); no memory Mark above 4000 was sent.
    // The edges pinned here (4001, 2001) are the app's ruled range (#7093,
    // MemoryFields::kRtty*), not radio readings.
    for (const int mark : {0, 75, 4000}) {
        update.patch = {}; update.patch.rttyMark = mark;
        check(update.valid(), "RTTY mark inside 0-4000 Hz is storable");
    }
    for (const int mark : {-1, 4001}) {
        update.patch = {}; update.patch.rttyMark = mark;
        check(!update.valid(), "RTTY mark outside 0-4000 Hz remains refused");
    }
    for (const int shift : {0, 2000}) {
        update.patch = {}; update.patch.rttyShift = shift;
        check(update.valid(), "RTTY shift inside 0-2000 Hz is storable");
    }
    for (const int shift : {-1, 2001}) {
        update.patch = {}; update.patch.rttyShift = shift;
        check(!update.valid(), "RTTY shift outside 0-2000 Hz remains refused");
    }
}
void cwProfileState()
{
    RadioModel model;
    ProfileDelta list; list.type = QStringLiteral("cw");
    list.list = QStringList{QStringLiteral("Default"), QStringLiteral("Contest 30 WPM")};
    StoredControlTestAccess::profile(model, list);
    ProfileDelta current; current.type = QStringLiteral("cw");
    current.current = QStringLiteral("Contest 30 WPM");
    StoredControlTestAccess::profile(model, current);
    ProfileDelta dirty; dirty.type = QStringLiteral("cw"); dirty.unsavedChanges = true;
    StoredControlTestAccess::profile(model, dirty);
    const TransmitModel& tx = model.transmitModel();
    check(tx.cwProfileList() == *list.list && tx.activeCwProfile() == *current.current
          && tx.cwProfileUnsaved(), "CW profile status reaches the transmit model");
    check(tx.profileList().isEmpty() && tx.micProfileList().isEmpty(),
          "CW profile status leaves TX and mic lists alone");
    dirty.unsavedChanges = false;
    StoredControlTestAccess::profile(model, dirty);
    check(!tx.cwProfileUnsaved(), "CW unsaved flag clears");
}
void cwProfileRawStatus()
{
    RadioModel model;
    check(model.rebuildBackendForTest(QStringLiteral("flex")), "raw CW status test installs the Flex decoder");
    StoredControlTestAccess::line(model, QStringLiteral("S0|profile cw list=Default^Default Casual^Default Contest"));
    StoredControlTestAccess::line(model, QStringLiteral("S0|profile cw current=Default Contest"));
    StoredControlTestAccess::line(model, QStringLiteral("S0|profile cw unsaved_changes_cw=1"));
    const TransmitModel& tx = model.transmitModel();
    check(tx.cwProfileList() == QStringList{QStringLiteral("Default"), QStringLiteral("Default Casual"),
                                            QStringLiteral("Default Contest")},
          "raw CW list keeps names with spaces");
    check(tx.activeCwProfile() == QStringLiteral("Default Contest") && tx.cwProfileUnsaved(),
          "raw CW current and unsaved flag reach the transmit model");
    StoredControlTestAccess::line(model, QStringLiteral("S0|profile unsaved_changes_cw=0"));
    check(!tx.cwProfileUnsaved(), "space-free unsaved flag clears through the kv path");
}
void cwProfileLateCapability()
{
    // Connect-by-IP: the firmware version arrives after the connect-time refresh.
    RadioModel model;
    RadioSetupTestBackend* backend = installRadioSetupBackend(model);
    model.refreshProfiles();
    check(!backend->commands.contains(QStringLiteral("profile cw info")),
          "no CW refresh before the firmware version is known");
    backend->setFirmwareVersionProvider([] { return QStringLiteral("4.3.16.42034"); });
    StoredControlTestAccess::capabilitiesChanged(model);
    check(backend->commands.count(QStringLiteral("profile cw info")) == 1,
          "CW refresh follows the capability engaging mid-session");
    StoredControlTestAccess::capabilitiesChanged(model);
    check(backend->commands.count(QStringLiteral("profile cw info")) == 1,
          "CW refresh is sent once per session");
}
void localBank()
{
    seed();
    RadioModel model;
    int index = -1; int calls = 0;
    model.createMemory(channel(), &model, [&](const RadioControlReply& result, int created) {
        ++calls; check(result.kind == RadioControlReply::Kind::Accepted, "local create accepted"); index = created;
    });
    check(calls == 0, "local completion is queued, not recursive");
    QCoreApplication::processEvents();
    check(calls == 1 && index >= 0 && model.memories().value(index).name == channel().name, "complete local slot is published");
    MemoryPatch patch; patch.name = QStringLiteral("Changed name");
    check(model.requestMemory({MemoryRequest::Action::Update, index, patch}, &model) == ReceiveDispatch::LocalOnly,
          "local edit has honest local-only receipt");
    check(StoredControlTestAccess::flush(model), "typed bank flushes durably");
    const auto persisted = LocalMemoryStore::parse(QJsonDocument(AppSettings::instance().radioFeatureExact("local", "", "MemoryBank")).toJson());
    check(persisted.memories.value(index).name == "Changed name", "database readback proves persistence");
    MemoryDelta imported; imported.index = 20; imported.importSource = "icom:test"; imported.importKey = "42";
    imported.freq = 14.074; imported.mode = "DIGU"; imported.nativeFilter = 2; imported.dataMode = 1;
    StoredControlTestAccess::memory(model, imported);
    const int importedIndex = model.memories().lastKey();
    MemoryPatch mode; mode.mode = "USB";
    model.requestMemory({MemoryRequest::Action::Update, importedIndex, mode}, &model);
    const MemoryEntry changed = model.memories().value(importedIndex);
    check(changed.dataMode == 0 && changed.nativeFilter == 2 && changed.importKey == "42",
          "typed mode edits preserve provenance and update native DATA flag");
    model.requestMemory({MemoryRequest::Action::Remove, index, {}}, &model);
    check(!model.memories().contains(index), "typed local remove publishes removal");

    for (const QString& mode : {QStringLiteral("FDVU"), QStringLiteral("FDVL"), QStringLiteral("WFM"), QStringLiteral("FMN")}) {
        MemoryEntry snapshot = channel(); snapshot.mode = mode;
        snapshot.rxFilterLow = mode == QLatin1String("WFM") ? -100000 : -21600;
        snapshot.rxFilterHigh = -snapshot.rxFilterLow;
        int added = -1;
        model.createMemory(snapshot, &model, [&](const RadioControlReply& result, int slot) {
            check(result.kind == RadioControlReply::Kind::Accepted, "supported slice snapshot creates a local memory");
            added = slot;
        });
        QCoreApplication::processEvents();
        const MemoryEntry stored = model.memories().value(added);
        check(added >= 0 && stored.mode == mode && stored.rxFilterLow == snapshot.rxFilterLow
            && stored.rxFilterHigh == snapshot.rxFilterHigh, "typed snapshot preserves mode and filter edges");
    }
    check(StoredControlTestAccess::flush(model), "wide-filter snapshots persist");
    const auto snapshots = LocalMemoryStore::parse(QJsonDocument(AppSettings::instance().radioFeatureExact("local", "", "MemoryBank")).toJson());
    check(snapshots.memories == model.memories(), "stored snapshots survive database serialization");
}

void earlySlotReuse()
{
    for (const bool observed : {false, true}) {
        RadioModel model;
        RadioSetupTestBackend* backend = installRadioSetupBackend(model);
        int completions = 0;
        model.createMemory(channel(), &model, [&](const RadioControlReply& result, int index) {
            ++completions;
            check(result.kind == RadioControlReply::Kind::Cancelled && index == 50,
                  "retirement before create reply cancels the population");
        });
        const RadioControlCompletion created = backend->replies.at(0);
        if (observed) {
            MemoryDelta allocated; allocated.index = 50; allocated.name = "Allocated slot";
            StoredControlTestAccess::memory(model, allocated);
        }
        MemoryDelta removed; removed.index = 50; removed.removed = true;
        StoredControlTestAccess::memory(model, removed);
        MemoryDelta replacement; replacement.index = 50; replacement.name = "Another client's important slot";
        replacement.freq = 146.52; replacement.mode = "FM";
        StoredControlTestAccess::memory(model, replacement);
        const MemoryEntry foreign = model.memories().value(50);
        created({RadioControlReply::Kind::Accepted, 0, "50"});
        check(backend->commands == QStringList{"memory create"} && completions == 1,
              "even an uncached retirement fences the delayed create reply");
        if (backend->replies.size() > 1) {
            const RadioControlCompletion populated = backend->replies.at(1);
            populated({RadioControlReply::Kind::Failed, 17, "field refused"});
            if (backend->replies.size() > 2) {
                const RadioControlCompletion cleanup = backend->replies.at(2);
                cleanup({RadioControlReply::Kind::Accepted, 0, {}});
            }
        }
        check(model.memories().value(50) == foreign && backend->commands.size() == 1,
              "early slot reuse never populates or deletes the replacement memory");
        created({RadioControlReply::Kind::Accepted, 0, "50"});
        check(completions == 1, "retired create completion remains once-only");
    }
}

void reentrantPublication()
{
    for (const MemoryRequest::Action action : {MemoryRequest::Action::Update, MemoryRequest::Action::Remove}) {
        RadioModel model;
        RadioSetupTestBackend* backend = installRadioSetupBackend(model);
        MemoryDelta initial; initial.index = 7; initial.name = "Original";
        StoredControlTestAccess::memory(model, initial);
        auto owner = std::make_unique<QObject>();
        int completions = 0;
        const auto retireOwner = [&](int index) { if (index == 7) { owner.reset(); } };
        QObject::connect(&model, &RadioModel::memoryChanged, &model, retireOwner);
        QObject::connect(&model, &RadioModel::memoryRemoved, &model, retireOwner);
        MemoryPatch patch;
        if (action == MemoryRequest::Action::Update) { patch.name = "Changed"; }
        model.requestMemory({action, 7, patch}, owner.get(), [&](const RadioControlReply&) { ++completions; });
        const RadioControlCompletion accepted = backend->replies.at(0);
        accepted({RadioControlReply::Kind::Accepted, 0, {}});
        accepted({RadioControlReply::Kind::Accepted, 0, {}});
        check(!owner && completions == 0, "cache publication cannot complete through a destroyed reply owner");
        check(action == MemoryRequest::Action::Update ? model.memories().value(7).name == "Changed"
              : !model.memories().contains(7), "owner retirement does not undo the accepted cache publication");
    }
    RadioModel model;
    RadioSetupTestBackend* backend = installRadioSetupBackend(model);
    MemoryDelta initial; initial.index = 7; initial.name = "Original";
    StoredControlTestAccess::memory(model, initial);
    QObject::connect(&model, &RadioModel::memoryChanged, &model, [&](int) {
        RadioSetupControlTestAccess::replaceConnectionGeneration(model);
    });
    MemoryPatch patch; patch.name = "Changed";
    int completions = 0;
    model.requestMemory({MemoryRequest::Action::Update, 7, patch}, &model, [&](const RadioControlReply& result) {
        ++completions;
        check(result.kind == RadioControlReply::Kind::Cancelled, "reentrant session replacement cancels the external completion");
    });
    const RadioControlCompletion accepted = backend->replies.at(0);
    accepted({RadioControlReply::Kind::Accepted, 0, {}});
    accepted({RadioControlReply::Kind::Accepted, 0, {}});
    check(completions == 1, "reentrant cancellation completes once");
}
void bridgeMemorySessionSwitch()
{
    RadioModel model;
    RadioSetupTestBackend* backend = installRadioSetupBackend(model);
    RadioSetupControlTestAccess::serial(model, "TEST-A");
    MemoryAutomation service(model);
    QJsonObject listed;
    service.execute("list", {}, [&](const QJsonObject& r) { listed = r; });
    const QString store = listed.value("store").toObject().value("id").toString();
    int replies = 0;
    QJsonObject final;
    service.execute("create", {{"store", store}, {"requestId", "session-switch"},
        {"fields", QJsonObject{{"name","Session fence"}, {"group","Test"}, {"frequencyHz",146520000}, {"mode","FM"}}}},
        [&](const QJsonObject& r) { ++replies; final = r; });
    check(backend->commands == QStringList{"memory create"}, "held create reached only store A");
    if (backend->replies.empty()) { return; }
    const auto delayed = backend->replies.front();
    RadioSetupControlTestAccess::replaceConnectionGeneration(model);
    RadioSetupControlTestAccess::serial(model, "TEST-B");
    service.execute("list", {}, [&](const QJsonObject& r) { listed = r; });
    const QString storeB = listed["store"].toObject()["id"].toString();
    QJsonObject other;
    service.execute("create", {{"store", storeB}, {"requestId", "session-switch"},
        {"fields", QJsonObject{{"name","Other"}, {"group","Test"}, {"frequencyHz",146520000}, {"mode","FM"}}}},
        [&](const QJsonObject& r) { other = r; });
    check(storeB != store && backend->commands.size() == 2, "B independently allocates with the same request ID");
    delayed({RadioControlReply::Kind::Accepted, 0, "42"});
    QCoreApplication::processEvents();
    check(replies == 1 && final.value("outcome") == "cancelled", "late A result cannot complete a B write");
    check(other.isEmpty() && backend->commands == QStringList{"memory create", "memory create"},
          "no populate, cleanup or completion reached B from A");
    backend->replyLast({RadioControlReply::Kind::Accepted, 0, "43"});
    check(backend->commands.size() == 3 && backend->commands.last().startsWith("memory set 43 ")
          && backend->commands.last().contains("rx_filter_low=-8000 rx_filter_high=8000"),
          "only B populates its slot, including the FM default passband");
    backend->replyLast({RadioControlReply::Kind::Refused, 5, "rejected"});
    check(other["outcome"] == "unverified" && other["candidateIndex"].toInt() == 43
          && backend->commands.size() == 3, "rejected population never deletes a partial slot");
}

// Acknowledging the allocation reserves a candidate. Hold its population reply
// beyond the production deadline to exercise the same deferred completion as
// a lost radio reply. No transport or physical radio participates.
void bridgeLostCreate()
{
    RadioModel model;
    RadioSetupTestBackend* backend = installRadioSetupBackend(model);
    RadioSetupControlTestAccess::serial(model, "TEST-A");
    MemoryAutomation service(model, nullptr, 10);
    QJsonObject list;
    service.execute("list", {}, [&](const QJsonObject& reply) { list = reply; });
    const auto storeId = list["store"].toObject()["id"];
    const QJsonObject fields{{"name", "Lost create"}, {"group", "Test"}, {"frequencyHz", 146520000}, {"mode", "FM"}};
    const QJsonObject params{{"store", storeId}, {"requestId", "lost-create"}, {"fields", fields}};
    QJsonObject result;
    QJsonObject missingAllocation;
    QEventLoop loop;
    int completions = 0;
    const auto received = [&] { if (++completions == 2) { loop.quit(); } };
    service.execute("create", params, [&](const QJsonObject& reply) {
        result = reply;
        received();
    });
    if (backend->replies.size() != 1) {
        check(false, "pending create has exactly one allocation request");
        return;
    }
    backend->replyLast({RadioControlReply::Kind::Accepted, 0, "42"});
    if (backend->replies.size() != 2) {
        check(false, "population is pending");
        return;
    }
    const auto latePopulation = backend->replies.back();
    auto second = params;
    second["requestId"] = "lost-allocation";
    service.execute("create", second, [&](const QJsonObject& reply) {
        missingAllocation = reply;
        received();
    });
    const auto lateAllocation = backend->replies.back();
    QTimer::singleShot(1000, &loop, &QEventLoop::quit);
    loop.exec();
    check(completions == 2 && result["outcome"] == "unverified" && result["candidateIndex"].toInt(-1) == 42,
          "lost population reports an unverified original candidate");
    QJsonObject replay;
    service.execute("create", params, [&](const QJsonObject& reply) { replay = reply; });
    check(replay == result, "retry preserves the known candidate");
    service.execute("create", second, [&](const QJsonObject& reply) { replay = reply; });
    latePopulation({RadioControlReply::Kind::Accepted, 0, {}});
    lateAllocation({RadioControlReply::Kind::Accepted, 0, "43"});
    check(replay == missingAllocation && replay["outcome"] == "unverified" && !replay.contains("candidateIndex"),
          "lost allocation has no guessed candidate");
    check(completions == 2 && backend->commands.size() == 3 && !model.memories().contains(43),
          "late replies never duplicate, populate or delete an orphan");
}

void bridgeRadioReadback()
{
    RadioModel model;
    RadioSetupTestBackend* backend = installRadioSetupBackend(model);
    RadioSetupControlTestAccess::serial(model, "TEST-A");
    MemoryDelta delta;
    delta.index = 7;
    delta.name = "Original";
    delta.group = "Original group";
    StoredControlTestAccess::memory(model, delta);
    MemoryAutomation service(model);
    QJsonObject list;
    service.execute("list", {}, [&](const QJsonObject& reply) { list = reply; });
    const auto row = list["entries"].toArray().first().toObject();
    const QJsonObject params{{"id", row["id"]}, {"revision", row["revision"]},
                             {"fields", QJsonObject{{"name", "Updated"}}}};
    QJsonObject result;
    service.execute("update", params, [&](const QJsonObject& reply) { result = reply; });
    backend->replyLast({RadioControlReply::Kind::Accepted, 0, {}});
    check(result.isEmpty() && model.memories().value(7).name == "Original",
          "unverified ACK does not publish requested values for reconciliation");
    MemoryDelta gui;
    gui.index = 7;
    gui.name = "Updated";
    StoredControlTestAccess::gui(model, gui);
    check(model.memories().value(7).name == "Updated", "GUI edit reached the cache");
    QCoreApplication::processEvents();
    check(result.isEmpty(), "GUI cache fill-in cannot stand in for a backend observation");
    MemoryDelta unrelated;
    unrelated.index = 7;
    unrelated.group = "Other group";
    StoredControlTestAccess::memory(model, unrelated);
    QCoreApplication::processEvents();
    check(result.isEmpty(), "a partial echo cannot confirm an unobserved field");
    delta.name = "Updated";
    delta.group.reset();
    StoredControlTestAccess::memory(model, delta);
    QCoreApplication::processEvents();
    const auto edited = result["entry"].toObject();
    check(result["outcome"] == "confirmed" && edited["fields"].toObject()["group"] == "Other group",
          "matching authoritative status confirms the patch and preserves concurrent fields");

    result = {};
    service.execute("update", {{"id", edited["id"]}, {"revision", edited["revision"]},
                    {"fields", QJsonObject{{"toneMode", "ctcss_tx"}, {"offsetDir", "down"}, {"mode", "FM"}}}},
                    [&](const QJsonObject& reply) { result = reply; });
    backend->replyLast({RadioControlReply::Kind::Accepted, 0, {}});
    delta.mode = "fm";
    delta.offsetDir = "DOWN";
    delta.toneMode = "CTCSS_TX";
    backend->memoryChanged(delta);
    QCoreApplication::processEvents();
    const auto normalized = result["entry"].toObject();
    const auto fields = normalized["fields"].toObject();
    check(result["ok"].toBool() && fields["offsetDir"] == "down" && fields["mode"] == "FM"
          && fields["toneMode"] == "ctcss_tx", "equivalent enum spellings confirm and round-trip");
    result = {};
    service.execute("delete", {{"id", normalized["id"]}, {"revision", normalized["revision"]}},
                    [&](const QJsonObject& reply) { result = reply; });
    backend->replyLast({RadioControlReply::Kind::Accepted, 0, {}});
    check(result.isEmpty() && model.memories().contains(7), "deletion waits for the radio to remove the entry");
    delta.removed = true;
    StoredControlTestAccess::memory(model, delta);
    QCoreApplication::processEvents();
    check(result["outcome"] == "confirmed" && !model.memories().contains(7),
          "radio removal status verifies the exact deleted slot");
}

void bridgeMissingEcho()
{
    RadioModel model;
    RadioSetupTestBackend* backend = installRadioSetupBackend(model);
    RadioSetupControlTestAccess::serial(model, "TEST-A");
    MemoryDelta delta;
    delta.index = 3;
    delta.name = "Before";
    backend->memoryChanged(delta);
    MemoryAutomation service(model, nullptr, 10);
    QJsonObject list;
    const auto listed = [&](const QJsonObject& r) { list = r; };
    service.execute("list", {}, listed);
    const auto row = list["entries"].toArray().first().toObject();
    const QJsonObject target{{"id", row["id"]}, {"revision", row["revision"]}};
    auto edit = target;
    edit["fields"] = QJsonObject{{"name", "After"}};
    QEventLoop loop;
    QJsonObject result;
    service.execute("update", edit, [&](const QJsonObject& r) { result = r; loop.quit(); });
    backend->replyLast({RadioControlReply::Kind::Accepted, 0, {}});
    QTimer::singleShot(1000, &loop, &QEventLoop::quit);
    if (result.isEmpty()) { loop.exec(); }
    check(result["outcome"] == "unverified" && result["store"].toObject()["stale"].toBool(),
          "ACK without a status marks the snapshot stale");
    service.execute("list", {}, listed);
    check(list["store"].toObject()["stale"].toBool() && list["entries"].toArray().first() == row,
          "listing cannot turn cached fields into fresh readback");
    service.execute("delete", target, [&](const QJsonObject& r) { result = r; });
    check(result["reason"] == "stale_revision" && backend->commands.size() == 1,
          "an unverified slot cannot be deleted with the pre-write revision");
    RadioSetupControlTestAccess::replaceConnectionGeneration(model);
    delta.name = "After";
    backend->memoryChanged(delta);
    service.execute("list", {}, listed);
    check(!list["store"].toObject()["stale"].toBool()
          && list["entries"].toArray().first().toObject()["fields"].toObject()["name"] == "After",
          "a new session accepts the authoritative dump");
}

void bridgeBankProof()
{
    seed();
    RadioModel model;
    MemoryAutomation service(model);
    auto call = [&](const QString& action, const QJsonObject& params) {
        auto result = std::make_shared<QJsonObject>();
        service.execute(action,params,[result](const QJsonObject& r) { *result = r; });
        QCoreApplication::processEvents();
        return *result;
    };
    const auto list = call("list", {});
    const QString store = list["store"].toObject()["id"].toString();
    const QJsonObject fields{{"name","Club repeater"},{"group","Original group"},{"frequencyHz",146520000},{"mode","FM"}};
    const QJsonObject params{{"store",store},{"requestId","initial-add"},{"fields",fields}};
    check(list["store"].toObject()["complete"].toBool(), "idle local bank is complete");
    model.backend()->memoryRefreshStarted(2);
    check(!call("list", {})["store"].toObject()["complete"].toBool(), "mid-import bank is incomplete");
    model.backend()->memoryRefreshFinished(true, 2, 2);
    check(call("list", {})["store"].toObject()["complete"].toBool(), "bank is complete again after sync");
    for (const auto& bad : {QJsonObject{{"rxFilterLow", 3000}, {"rxFilterHigh", 100}},
                            QJsonObject{{"rxFilterLow", 8000}}, QJsonObject{{"toneValue", 88.55}}}) {
        auto invalid = params;
        auto data = fields;
        for (auto it = bad.begin(); it != bad.end(); ++it) { data.insert(it.key(), it.value()); }
        invalid["fields"] = data;
        const auto refused = call("create", invalid);
        if (bad.contains("toneValue")) {
            check(refused["reason"] == "invalid_field" && refused["error"] == "toneValue",
                  "field refusals use the same error envelope as net reminders");
        }
        check(refused["outcome"] == "refused" && model.memories().isEmpty(),
              "invalid edges and sub-tenth tones cannot create rows or reserve the request ID");
    }
    const auto created = call("create",params);
    const auto row = created["entry"].toObject();
    check(created["ok"].toBool() && !row["id"].toString().isEmpty(), "new channel persisted");
    check(call("create",params)["entry"] == row && model.memories().size()==1,"create retry cannot allocate twice");
    const auto saved = LocalMemoryStore::parse(QJsonDocument(
        AppSettings::instance().radioFeatureExact("local", "", "MemoryBank")).toJson());
    const MemoryEntry persisted = saved.memories.value(row["index"].toInt());
    check(persisted.rxFilterLow == -8000 && persisted.rxFilterHigh == 8000
          && persisted.offsetDir == "simplex" && persisted.toneMode == "off", "minimal FM create persists defaults");
    check(call("update", {{"id", row["id"]}, {"revision", row["revision"]},
                         {"fields", QJsonObject{{"rxFilterHigh", -8000}}}})["reason"] == "invalid_filter",
          "one-edge update validates the retained edge");
    auto changed = call("update",{{"id",row["id"]},{"revision",row["revision"]},{"fields",QJsonObject{{"group","City"}}}});
    auto edited = changed["entry"].toObject();
    check(edited["fields"].toObject()["name"] == "Club repeater" && edited["fields"].toObject()["group"] == "City",
          "patch changes group only");
    check(call("delete",{{"id",row["id"]},{"revision",row["revision"]}})["reason"]=="stale_revision","stale delete refused");
    check(call("delete",{{"id",row["id"]},{"revision",edited["revision"]}})["ok"].toBool()
          && model.memories().isEmpty(),"delete is verified");
    check(call("get",{{"id",row["id"]}})["reason"]=="not_found","deleted entry unavailable");

    // Without edges of its own, a RAD2 memory gets the filter the RADE V2 mode
    // registers; the USB default would do, but is twice as wide as the signal.
    auto rade = params;
    rade["requestId"] = "rad2";
    rade["fields"] = QJsonObject{{"name","RADE net"},{"group","Nets"},{"frequencyHz",14236000},{"mode","RAD2"}};
    const auto radeRow = call("create", rade)["entry"].toObject();
    const MemoryEntry radeEntry = model.memories().value(radeRow["index"].toInt());
    check(radeEntry.mode == "RAD2" && radeEntry.rxFilterLow == 800 && radeEntry.rxFilterHigh == 2200,
          "a RAD2 memory defaults to the mode's own filter");
    check(call("delete",{{"id",radeRow["id"]},{"revision",radeRow["revision"]}})["ok"].toBool()
          && model.memories().isEmpty(), "the RAD2 memory is deleted again");

    auto keep = params;
    keep["requestId"] = "keep";
    const auto kept = call("create", keep)["entry"].toObject();
    const auto before = model.memories();
    const auto revision = model.memorySlotRevision(kept["index"].toInt());
    // Simulate a second writer superseding the loaded document. The bank's
    // normal compare-and-flush guard must prevent a false confirmation.
    const auto foreign = QJsonDocument::fromJson(LocalMemoryStore::serialize({}, "other writer")).object();
    check(AppSettings::instance().setRadioFeature("local", "", "MemoryBank", 1, foreign), "foreign bank seeded");
    auto conflict = params;
    conflict["requestId"] = "foreign-writer";
    const auto failed = call("create", conflict);
    check(failed["outcome"] == "refused" && failed["reason"] == "persist_failed"
          && AppSettings::instance().radioFeatureExact("local", "", "MemoryBank") == foreign,
          "a failed durable save never confirms or replaces the foreign bank");
    QJsonObject edit{{"id", kept["id"]}, {"revision", kept["revision"]}};
    check(call("delete", edit)["reason"] == "persist_failed", "unsaved delete refused");
    edit["fields"] = QJsonObject{{"name", "Uncommitted"}};
    check(call("update", edit)["reason"] == "persist_failed", "unsaved update refused");
    check(model.memories() == before && model.localMemoryBank().entries() == before
          && model.memorySlotRevision(kept["index"].toInt()) == revision && StoredControlTestAccess::flush(model)
          && AppSettings::instance().radioFeatureExact("local", "", "MemoryBank") == foreign,
          "failed edits leave no cache, revision or deferred write behind");
}
void asynchronous()
{
    RadioModel model;
    RadioSetupTestBackend* backend = installRadioSetupBackend(model);
    int completed = 0;
    model.createMemory(channel(), &model, [&](const RadioControlReply& result, int index) {
        ++completed; check(result.kind == RadioControlReply::Kind::Accepted && index == 42, "radio create complete only after populate");
    });
    check(backend->commands == QStringList{"memory create"}, "engine owns create sequence");
    const RadioControlCompletion created = backend->replies.at(0);
    created({RadioControlReply::Kind::Accepted, 0, "42"});
    check(backend->commands.size() == 2 && backend->commands.last().startsWith("memory set 42 ") && completed == 0,
          "create reply starts one population, not early success");
    const RadioControlCompletion populated = backend->replies.at(1);
    populated({RadioControlReply::Kind::Accepted, 0, {}});
    populated({RadioControlReply::Kind::Accepted, 0, {}});
    created({RadioControlReply::Kind::Accepted, 0, "43"});
    check(completed == 1 && backend->commands.size() == 2, "duplicate replies cannot repeat operations");

    backend->commands.clear(); backend->replies.clear();
    model.createMemory(channel(), &model, [&](const RadioControlReply&, int) { ++completed; });
    const RadioControlCompletion stale = backend->replies.at(0);
    RadioSetupControlTestAccess::replaceConnectionGeneration(model);
    stale({RadioControlReply::Kind::Accepted, 0, "43"});
    check(backend->commands == QStringList{"memory create"} && completed == 2, "stale create never populates replacement session");

    backend->commands.clear(); backend->replies.clear();
    model.createMemory(channel(), &model, [&](const RadioControlReply& result, int index) {
        check(result.kind == RadioControlReply::Kind::Failed && index == 44, "failed population reported after rollback");
    });
    const RadioControlCompletion first = backend->replies.at(0);
    first({RadioControlReply::Kind::Accepted, 0, "44"});
    const RadioControlCompletion rejected = backend->replies.at(1);
    rejected({RadioControlReply::Kind::Failed, 17, "field refused"});
    check(backend->commands.last() == "memory remove 44", "positive refusal rolls back original created slot");
    const RadioControlCompletion cleanup = backend->replies.at(2);
    cleanup({RadioControlReply::Kind::Accepted, 0, {}});
    check(!model.memories().contains(44), "rollback reconciles the cache");

    backend->commands.clear(); backend->replies.clear();
    MemoryPatch name; name.name = "Older request";
    model.requestMemory({MemoryRequest::Action::Update, 42, name}, &model);
    const RadioControlCompletion oldEdit = backend->replies.at(0);
    MemoryDelta newer; newer.index = 42; newer.name = "Radio status wins";
    StoredControlTestAccess::memory(model, newer);
    oldEdit({RadioControlReply::Kind::Accepted, 0, {}});
    check(model.memories().value(42).name == "Radio status wins", "late accepted edit cannot overwrite newer status");

    backend->commands.clear(); backend->replies.clear();
    model.requestMemory({MemoryRequest::Action::Update, 42, name}, &model);
    const RadioControlCompletion repeatedObservation = backend->replies.at(0);
    StoredControlTestAccess::memory(model, newer);
    repeatedObservation({RadioControlReply::Kind::Accepted, 0, {}});
    check(model.memories().value(42).name == "Radio status wins", "same-value new observation still fences older optimistic edit");

    backend->commands.clear(); backend->replies.clear();
    model.requestMemory({MemoryRequest::Action::Update, 42, name}, &model);
    MemoryPatch newest; newest.name = "Newest intent";
    model.requestMemory({MemoryRequest::Action::Update, 42, newest}, &model);
    const RadioControlCompletion earlier = backend->replies.at(0);
    const RadioControlCompletion later = backend->replies.at(1);
    earlier({RadioControlReply::Kind::Accepted, 0, {}});
    later({RadioControlReply::Kind::Accepted, 0, {}});
    check(model.memories().value(42).name == "Newest intent", "two pending edits retain newest accepted intent");
    StoredControlTestAccess::memory(model, newer);

    backend->commands.clear(); backend->replies.clear();
    model.createMemory(channel(), &model, [](const RadioControlReply&, int) {});
    const RadioControlCompletion reusedCreate = backend->replies.at(0);
    reusedCreate({RadioControlReply::Kind::Accepted, 0, "46"});
    const RadioControlCompletion refusedPopulate = backend->replies.at(1);
    MemoryDelta retired; retired.index = 46; retired.removed = true;
    StoredControlTestAccess::memory(model, retired);
    MemoryDelta replacement; replacement.index = 46; replacement.name = "Another client's slot";
    StoredControlTestAccess::memory(model, replacement);
    refusedPopulate({RadioControlReply::Kind::Failed, 17, "field refused"});
    check(backend->commands.size() == 2 && model.memories().value(46).name == "Another client's slot",
          "rollback never deletes a retired/reused slot in the same session");

    backend->commands.clear(); backend->replies.clear();
    auto owner = std::make_unique<QObject>();
    model.createMemory(channel(), owner.get(), [](const RadioControlReply&, int) {});
    const RadioControlCompletion abandoned = backend->replies.at(0);
    owner.reset();
    abandoned({RadioControlReply::Kind::Accepted, 0, "45"});
    check(backend->commands == QStringList{"memory create"}, "destroyed reply owner stops continuation");

    backend->commands.clear(); backend->replies.clear();
    int timedOut = 0;
    model.requestMemory({MemoryRequest::Action::Update, 42, name}, &model,
        [&](const RadioControlReply& result) {
        ++timedOut; check(result.kind == RadioControlReply::Kind::Failed, "silent transport has bounded failure");
    });
    const RadioControlCompletion late = backend->replies.at(0);
    QEventLoop loop;
    QTimer::singleShot(31000, &loop, &QEventLoop::quit);
    loop.exec();
    late({RadioControlReply::Kind::Accepted, 0, {}});
    check(timedOut == 1 && model.memories().value(42).name == "Radio status wins",
          "timeout completes once and late response has no cache effects");
}

void readOnlyDatabase()
{
    auto& settings = AppSettings::instance();
    MemoryEntry original = channel();
    original.index = 7;
    const auto doc = QJsonDocument::fromJson(LocalMemoryStore::serialize({{7, original}})).object();
    check(settings.setRadioFeature("local", "", "MemoryBank", 1, doc), "ordinary bank seeded");
    const QString path = settings.filePath();
    settings.reset();
    // SQLite stores PRAGMA user_version as a big-endian word at byte 60.
    QFile db(path);
    if (!db.open(QIODevice::ReadWrite) || !db.seek(60) || db.write("\0\0\0\x63", 4) != 4) {
        check(false, "isolated database accepts a future version stamp");
        return;
    }
    db.close();
    settings.load();
    RadioModel model;
    MemoryAutomation service(model);
    QJsonObject result;
    const auto receive = [&](const QJsonObject& r) { result = r; };
    service.execute("list", {}, receive);
    const auto store = result["store"].toObject();
    check(!settings.storeWritable() && !store["writable"].toBool()
          && store["writableFields"].toArray().isEmpty() && result["entries"].toArray().size() == 1,
          "a readable bank on a read-only database advertises no writes");
    const auto before = model.memories();
    const auto revision = model.memorySlotRevision(7);
    const auto row = result["entries"].toArray().at(0).toObject();
    service.execute("delete", {{"id", row["id"]}, {"revision", row["revision"]}}, receive);
    QCoreApplication::processEvents();
    check(result["reason"] == "read_only_store" && model.memories() == before
          && model.localMemoryBank().entries() == before && model.memorySlotRevision(7) == revision
          && settings.radioFeatureExact("local", "", "MemoryBank") == doc,
          "read-only rejection precedes publication and persistence");
}

void unreadableBank()
{
    QJsonObject future = QJsonDocument::fromJson(LocalMemoryStore::serialize({})).object();
    future.insert(QStringLiteral("version"), 99);
    check(AppSettings::instance().setRadioFeature("local", "", "MemoryBank", 99, future), "future bank seeded");
    {
        RadioModel model;
        int replies = 0;
        model.createMemory(channel(), &model, [&](const RadioControlReply& result, int index) {
            ++replies;
            check(result.kind == RadioControlReply::Kind::Failed && index < 0, "typed create refuses newer schema");
        });
        QCoreApplication::processEvents();
        check(replies == 1 && model.memories().isEmpty(), "refused bank cannot publish a phantom memory");
        check(AppSettings::instance().radioFeatureExact("local", "", "MemoryBank") == future,
              "typed refusal leaves future database document intact");
    }
    check(AppSettings::instance().setRadioFeature("local", "", "MemoryBank", 99, {}), "empty future row seeded");
    LocalMemoryBank bank;
    bank.load();
    check(!bank.isWritable() && bank.createEntry(channel()).code != 0, "future empty row cannot seed a new bank");
    seed();
}

class HostAndSquelchTestBackend final : public SimBackend {
public:
    bool live{true};
    QStringList connectHosts;
    QList<bool> reconnectFlags;
    int squelchCalls{0};
    bool lastSquelchOn{false};
    int lastSquelchLevel{-1};

    bool isConnected() const override { return live; }
    void connectRadio(const RadioConnectRequest& req) override
    {
        connectHosts.append(req.host);
        reconnectFlags.append(req.automaticReconnect);
    }
    void disconnectRadio() override { live = false; }
    void setSliceSquelch(int, bool on, int level) override
    {
        ++squelchCalls;
        lastSquelchOn = on;
        lastSquelchLevel = level;
    }
    bool applyMemoryRecallDetails(const MemoryRecallDetails&) override { return true; }
};

void memoryRecallSquelchPolicy()
{
    seed();
    RadioModel model;
    auto owned = std::make_unique<HostAndSquelchTestBackend>();
    HostAndSquelchTestBackend* backend = owned.get();
    model.setBackendForTest(std::move(owned), QStringLiteral("sim"));
    SliceModel* slice = RadioSetupControlTestAccess::addSlice(model, 0);
    slice->setActive(true);
    slice->setSquelch(true, 42);
    backend->squelchCalls = 0;

    // 1. Imported radio memory without squelch fields (e.g. Icom 1A 00 channel)
    // must NOT slam live FM squelch open on recall.
    MemoryDelta importedNoSql;
    importedNoSql.index = 1;
    importedNoSql.importSource = QStringLiteral("icom:ic7300.example.local");
    importedNoSql.importKey = QStringLiteral("-1:1");
    importedNoSql.name = QStringLiteral("Local 2m Repeater");
    importedNoSql.mode = QStringLiteral("FM");
    importedNoSql.freq = 146.94;
    importedNoSql.offsetDir = QStringLiteral("down");
    importedNoSql.repeaterOffset = 0.6;
    importedNoSql.toneMode = QStringLiteral("ctcss_tx");
    importedNoSql.toneValue = 103.5;
    importedNoSql.nativeFilter = 1;
    StoredControlTestAccess::memory(model, importedNoSql);
    const int importedSlot = model.memories().lastKey();
    check(!model.memories().value(importedSlot).hasSquelch,
          "imported memory without squelch delta leaves hasSquelch false");
    check(model.recallCachedMemory(importedSlot),
          "imported memory without squelch recalls cleanly");
    check(slice->squelchOn() && slice->squelchLevel() == 42 && backend->squelchCalls == 0,
          "recalling imported memory without squelch preserves live slice squelch");

    // 2. After durable LocalMemoryStore round-trip (next session reload),
    // recalling the same imported memory still preserves live squelch.
    check(StoredControlTestAccess::flush(model), "imported memory flushes durably");
    {
        RadioModel reloaded;
        auto reloadedOwned = std::make_unique<HostAndSquelchTestBackend>();
        HostAndSquelchTestBackend* reloadedBackend = reloadedOwned.get();
        reloaded.setBackendForTest(std::move(reloadedOwned), QStringLiteral("sim"));
        reloaded.publishLocalMemories();
        SliceModel* reloadedSlice = RadioSetupControlTestAccess::addSlice(reloaded, 0);
        reloadedSlice->setActive(true);
        reloadedSlice->setSquelch(true, 37);
        reloadedBackend->squelchCalls = 0;
        check(reloaded.recallCachedMemory(importedSlot),
              "reloaded imported memory recalls cleanly");
        check(reloadedSlice->squelchOn() && reloadedSlice->squelchLevel() == 37
                  && reloadedBackend->squelchCalls == 0,
              "reloaded imported memory without squelch still preserves live slice squelch");
    }

    // 3. Imported memory that DOES carry squelch in MemoryDelta sets hasSquelch
    // and applies squelch on recall.
    MemoryDelta importedWithSql;
    importedWithSql.index = 2;
    importedWithSql.importSource = QStringLiteral("other:radio");
    importedWithSql.importKey = QStringLiteral("2");
    importedWithSql.mode = QStringLiteral("USB");
    importedWithSql.freq = 14.25;
    importedWithSql.squelch = false;
    importedWithSql.squelchLevel = 0;
    StoredControlTestAccess::memory(model, importedWithSql);
    const int withSqlSlot = model.memories().lastKey();
    check(model.memories().value(withSqlSlot).hasSquelch,
          "memory delta with squelch marks hasSquelch true");
    check(model.recallCachedMemory(withSqlSlot),
          "imported memory with explicit squelch recalls cleanly");
    check(!slice->squelchOn() && slice->squelchLevel() == 0,
          "imported memory with explicit squelch applies stored squelch state");

    const auto edit = [&](const MemoryPatch& patch) {
        return model.requestMemory({MemoryRequest::Action::Update, importedSlot, patch}, &model)
            == ReceiveDispatch::LocalOnly;
    };
    MemoryPatch rename;
    rename.name = QStringLiteral("Home repeater");
    check(edit(rename) && !model.memories().value(importedSlot).hasSquelch,
          "an unrelated local edit keeps imported squelch absent");
    const MemoryEntry unedited = model.memories().value(importedSlot);
    check(!MemoryPatch::fromEntry(unedited).appliedTo(unedited).hasSquelch,
          "copying an untouched imported entry preserves absence");
    MemoryPatch onlyOff;
    onlyOff.squelch = false;
    MemoryPatch onlyZero;
    onlyZero.squelchLevel = 0;
    check(onlyOff.appliedTo(unedited).hasSquelch && onlyZero.appliedTo(unedited).hasSquelch,
          "either explicit field alone establishes presence, even at its default");
    MemoryPatch enable;
    enable.squelch = true;
    enable.squelchLevel = 35;
    check(edit(enable) && model.recallCachedMemory(importedSlot)
              && slice->squelchOn() && slice->squelchLevel() == 35,
          "local squelch on overrides missing imported state");
    MemoryPatch disable;
    disable.squelch = false;
    disable.squelchLevel = 0;
    check(edit(disable), "explicit local Off/0 is accepted");
    slice->setSquelch(true, 57);
    check(model.recallCachedMemory(importedSlot) && !slice->squelchOn() && slice->squelchLevel() == 0,
          "explicit local Off/0 overrides live squelch");
    check(StoredControlTestAccess::flush(model), "explicit squelch flushes durably");
    {
        RadioModel reloaded;
        reloaded.setBackendForTest(std::make_unique<HostAndSquelchTestBackend>(), QStringLiteral("sim"));
        reloaded.publishLocalMemories();
        SliceModel* target = RadioSetupControlTestAccess::addSlice(reloaded, 0);
        target->setActive(true);
        for (const int slot : {importedSlot, withSqlSlot}) {
            target->setSquelch(true, 37);
            check(reloaded.memories().value(slot).hasSquelch && reloaded.recallCachedMemory(slot)
                      && !target->squelchOn() && target->squelchLevel() == 0,
                  "both local and backend Off/0 survive a bank reload");
        }
    }

    // 4. Ordinary local/manual memories (no importSource) retain full squelch
    // recall for both OFF/0 and ON/level.
    slice->setSquelch(true, 55);
    MemoryEntry localOff = channel();
    localOff.squelch = false;
    localOff.squelchLevel = 0;
    int localOffSlot = -1;
    model.createMemory(localOff, &model, [&](const RadioControlReply&, int slot) { localOffSlot = slot; });
    QCoreApplication::processEvents();
    check(localOffSlot >= 0 && model.recallCachedMemory(localOffSlot),
          "local memory with squelch off recalls cleanly");
    check(!slice->squelchOn() && slice->squelchLevel() == 0,
          "local memory with squelch off applies squelch off");

    MemoryEntry localOn = channel();
    localOn.squelch = true;
    localOn.squelchLevel = 28;
    int localOnSlot = -1;
    model.createMemory(localOn, &model, [&](const RadioControlReply&, int slot) { localOnSlot = slot; });
    QCoreApplication::processEvents();
    check(localOnSlot >= 0 && model.recallCachedMemory(localOnSlot),
          "local memory with squelch on recalls cleanly");
    check(slice->squelchOn() && slice->squelchLevel() == 28,
          "local memory with squelch on applies stored squelch level");
    seed();
}

class RttyRecallTestBackend final : public SimBackend {
public:
    int rttyToneMarginHz{0};
    QStringList log;
    bool isConnected() const override { return true; }
    RadioCapabilities capabilities() const override
    {
        RadioCapabilities caps = SimBackend::capabilities();
        ReceiveFilterControl filter = caps.receiveFilterControl.value_or(ReceiveFilterControl{});
        filter.rttyToneMarginHz = rttyToneMarginHz;
        caps.receiveFilterControl = filter;
        return caps;
    }
    void setSliceMode(int id, const QString& mode) override
    {
        log.append(QStringLiteral("mode ") + mode);
        SimBackend::setSliceMode(id, mode);
    }
    void setSliceFilter(int id, int lo, int hi) override
    {
        log.append(QStringLiteral("filter %1 %2").arg(lo).arg(hi));
        SimBackend::setSliceFilter(id, lo, hi);
    }
    ReceiveDispatch requestSliceControl(int id, const SliceControlRequest& request) override
    {
        using Field = SliceControlRequest::Field;
        if (request.field == Field::RttyShift || request.field == Field::RttyMark) {
            if (rttyToneMarginHz <= 0) {
                log.append(QStringLiteral("refused"));
                return ReceiveDispatch::Unsupported;
            }
            log.append(QStringLiteral("%1 %2")
                .arg(request.field == Field::RttyShift ? "shift" : "mark")
                .arg(std::get<int>(request.value)));
            return ReceiveDispatch::LocalOnly;
        }
        return SimBackend::requestSliceControl(id, request);
    }
};

// A recalled RTTY channel brings its own Mark and Shift, before the filter
// that is measured from them (#8172 review). A backend without RTTY tones is
// not asked, so it raises no unsupported-control notice.
void memoryRecallRttyTones()
{
    for (const bool supported : {true, false}) {
        seed();
        RadioModel model;
        auto owned = std::make_unique<RttyRecallTestBackend>();
        RttyRecallTestBackend* backend = owned.get();
        backend->rttyToneMarginHz = supported ? 50 : 0;
        model.setBackendForTest(std::move(owned), QStringLiteral("sim"));
        // Materialised through the backend seam, so the slice's intents reach it.
        const QString pan = QStringLiteral("rtty-recall/pan0");
        emit backend->panCenterBandwidthChanged(pan, 7.646, 0.1);
        SliceDelta delta;
        delta.panId = pan;
        delta.frequency = 7.646;
        delta.mode = QStringLiteral("USB");
        delta.modeList = QStringList{"LSB", "USB", "DIGL", "RTTY"};
        delta.inUse = true;
        emit backend->sliceChanged(0, delta);
        SliceModel* slice = model.slice(0);
        if (!slice) { check(false, "RTTY recall fixture materialises a slice"); return; }
        slice->setActive(true);
        int dropped = 0;
        QObject::connect(&model, &RadioModel::commandDropped, &model, [&](const QString& what) {
            if (what.startsWith(QLatin1String("rtty"))) { ++dropped; }
        });

        MemoryEntry rtty;
        rtty.name = QStringLiteral("850 Hz weather");
        rtty.mode = QStringLiteral("RTTY"); rtty.freq = 7.646;
        rtty.rttyShift = 850; rtty.rttyMark = 1275;
        rtty.rxFilterLow = -965; rtty.rxFilterHigh = 115;
        int slot = -1;
        model.createMemory(rtty, &model, [&](const RadioControlReply&, int s) { slot = s; });
        QCoreApplication::processEvents();
        backend->log.clear();
        check(slot >= 0 && model.recallCachedMemory(slot), "RTTY memory recalls");
        if (supported) {
            check(backend->log == QStringList{"mode RTTY", "shift 850", "mark 1275", "filter -965 115"},
                  "RTTY recall applies Shift and Mark between mode and filter");
            check(slice->rttyShift() == 850 && slice->rttyMark() == 1275,
                  "RTTY recall leaves the slice on the stored Shift and Mark");
        } else {
            check(backend->log.contains(QStringLiteral("mode RTTY"))
                      && !backend->log.contains(QStringLiteral("refused")) && dropped == 0,
                  "a backend without RTTY tones is not asked and raises no notice");
        }

        MemoryEntry usb;
        usb.name = QStringLiteral("20 m SSB");
        usb.mode = QStringLiteral("USB"); usb.freq = 14.25;
        usb.rttyShift = 425; usb.rttyMark = 2000;
        int usbSlot = -1;
        model.createMemory(usb, &model, [&](const RadioControlReply&, int s) { usbSlot = s; });
        QCoreApplication::processEvents();
        backend->log.clear();
        check(usbSlot >= 0 && model.recallCachedMemory(usbSlot)
                  && !backend->log.contains(QStringLiteral("shift 425")),
              "a non-RTTY memory leaves Shift and Mark alone");
    }
    seed();
}

void hostnameConnectAndReconnect()
{
    RadioInfo probeInfo;
    check(!probeInfo.hasConnectTarget() && probeInfo.connectHost().isEmpty(),
          "empty RadioInfo reports no connect target");
    probeInfo.address = QHostAddress(QStringLiteral("192.0.2.50"));
    check(probeInfo.hasConnectTarget() && probeInfo.connectHost() == QStringLiteral("192.0.2.50"),
          "IP-only RadioInfo connects using address string");
    probeInfo.hostname = QStringLiteral("ic7300.example.local");
    check(probeInfo.hasConnectTarget() && probeInfo.connectHost() == QStringLiteral("ic7300.example.local"),
          "hostname takes precedence over cached IP address");
    probeInfo.address = QHostAddress();
    check(probeInfo.hasConnectTarget() && probeInfo.connectHost() == QStringLiteral("ic7300.example.local"),
          "hostname-only RadioInfo remains a valid connect target");

    RadioModel model;
    auto owned = std::make_unique<HostAndSquelchTestBackend>();
    HostAndSquelchTestBackend* backend = owned.get();
    backend->live = false;
    model.setBackendForTest(std::move(owned), QStringLiteral("sim"));

    // Hostname-bearing RadioInfo passes hostname (not cached IP) on both initial
    // connect and automatic reconnect, even if address is null.
    RadioInfo byName;
    byName.family = QStringLiteral("sim");
    byName.hostname = QStringLiteral("ic7300.example.local");
    byName.address = QHostAddress(QStringLiteral("192.0.2.50"));
    byName.port = 50001;
    byName.serial = QStringLiteral("icom:ic7300.example.local");
    model.connectToRadio(byName);
    model.triggerAutoReconnectForTest();
    check(backend->connectHosts == QStringList({QStringLiteral("ic7300.example.local"),
                                                QStringLiteral("ic7300.example.local")})
              && backend->reconnectFlags == QList<bool>({false, true}),
          "connectToRadio and auto-reconnect preserve hostname over cached IP");

    const QHostAddress connectedPeer(QStringLiteral("192.0.2.99"));
    RadioDelta peer;
    peer.peerAddress = connectedPeer.toString();
    backend->radioChanged(peer);
    check(model.radioAddress() == connectedPeer && model.ip() == connectedPeer.toString()
              && model.lastRadioInfo().connectHost() == byName.hostname,
          "a new peer updates the transport address while retaining the hostname");
    peer.peerAddress = QStringLiteral("not-an-address");
    backend->radioChanged(peer);
    check(model.radioAddress() == connectedPeer && model.ip() == connectedPeer.toString(),
          "invalid peer text cannot replace the last valid address");
    RadioDelta network;
    network.ip = QStringLiteral("10.0.0.5");
    backend->radioChanged(network);
    check(model.radioAddress() == connectedPeer && model.ip() == *network.ip,
          "a radio-reported LAN address does not replace a routed transport peer");

    // Empty hostname preserves exact IP-only behavior for Flex and other radios.
    backend->connectHosts.clear();
    backend->reconnectFlags.clear();
    RadioInfo byIp;
    byIp.family = QStringLiteral("sim");
    byIp.address = QHostAddress(QStringLiteral("198.51.100.42"));
    byIp.port = 4992;
    byIp.serial = QStringLiteral("1234-5678");
    model.connectToRadio(byIp);
    model.triggerAutoReconnectForTest();
    check(backend->connectHosts == QStringList({QStringLiteral("198.51.100.42"),
                                                QStringLiteral("198.51.100.42")})
              && backend->reconnectFlags == QList<bool>({false, true}),
          "empty hostname falls back identically to IP address on connect and reconnect");

    // Hostname-only RadioInfo (null address) still arms and fires auto-reconnect.
    backend->connectHosts.clear();
    backend->reconnectFlags.clear();
    RadioInfo hostOnly;
    hostOnly.family = QStringLiteral("sim");
    hostOnly.hostname = QStringLiteral("radio.example.local");
    hostOnly.port = 50001;
    hostOnly.serial = QStringLiteral("icom:radio.example.local");
    model.connectToRadio(hostOnly);
    model.triggerAutoReconnectForTest();
    check(backend->connectHosts == QStringList({QStringLiteral("radio.example.local"),
                                                QStringLiteral("radio.example.local")}),
          "hostname-only RadioInfo connects and auto-reconnects without a pre-resolved IP");
}
}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("stored-control-routing-test"));
    QCoreApplication app(argc, argv);
    if (!profile.isValid()) { return 2; }
    AppSettings::instance().load();
    bridgeMemorySessionSwitch();
    bridgeLostCreate();
    bridgeRadioReadback();
    bridgeMissingEcho();
    bridgeBankProof();
    profilePolicyUsesBackendDispatch();
    memoryRecallSquelchPolicy();
    memoryRecallRttyTones();
    hostnameConnectAndReconnect();
    encoders(); cwProfileState(); cwProfileRawStatus(); cwProfileLateCapability(); localBank(); unreadableBank(); earlySlotReuse(); reentrantPublication(); asynchronous();
    readOnlyDatabase();
    return failures == 0 ? 0 : 1;
}

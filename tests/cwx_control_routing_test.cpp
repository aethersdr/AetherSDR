// Socket-free typed keyer, real Flex encoder and callback-lifetime regressions.
#include "core/backends/flex/FlexCwxStatus.h"
#include "core/CwxMacroTemplateSettings.h"
#include "TestSettingsProfile.h"
#include "TxTestAuthority.h"
#include "models/CwxModel.h"
#include "core/backends/flex/FlexBackend.h"
#include "core/backends/flex/FlexCwxControls.h"

#include <QCoreApplication>
#include <QMap>
#include <QPointer>
#include <QStringList>
#include <cstdio>
#include <limits>
#include <memory>
#include <vector>

using namespace AetherSDR;

namespace {
int failures = 0;
void check(bool condition, const char* message)
{
    std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
    if (!condition) { ++failures; }
}

void encodingAndValidation()
{
    using Field = CwTextRequest::Field;
    const std::vector<std::pair<CwTextRequest, QByteArray>> cases{
        {{Field::Send, 0, QStringLiteral("CQ \"DX\" = + ( & $"), 17},
         QByteArray("cwx send \"") + QByteArray::fromHex("43517f1e44581e7f3d7f2b7f287f267f24") + "\" 17"},
        {{Field::Send, 0, QStringLiteral("CQ%1%2%99"), 7}, "cwx send \"CQ%1%2%99\" 7"},
        {{Field::SendMacro, 12}, "cwx macro send 12"},
        {{Field::SaveMacro, 0, QStringLiteral("CQ TEST")}, QByteArray("cwx macro save 1 \"CQ\x7f" "TEST\"")},
        {{Field::SaveMacro, 11, {}}, "cwx macro save 12 \"\""},
        {{Field::Speed, 5}, "cwx wpm 5"}, {{Field::Speed, 100}, "cwx wpm 100"},
        {{Field::Delay, 0}, "cwx delay 0"}, {{Field::Delay, 2000}, "cwx delay 2000"},
        {{Field::Qsk, 1}, "cwx qsk_enabled 1"}, {{Field::Qsk, 0}, "cwx qsk_enabled 0"},
        {{Field::Erase, 1}, "cwx erase 1"}, {{Field::Clear}, "cwx clear"}};
    for (const auto& [request, wire] : cases) {
        check(request.valid() && FlexCwxControls::encode(request).toUtf8() == wire,
              "published Flex command bytes and macro-slot boundaries are preserved");
    }
    const std::vector<CwTextRequest> invalid{
        {Field::Send, 0, "CQ", 0}, {Field::Send, 0, "CQ\nCW", 1},
        {Field::Send, 0, QString(QChar(0x1e)), 1}, {Field::Send, 0, QString(QChar(0x7f)), 1},
        {Field::SendMacro, 0}, {Field::SendMacro, 13}, {Field::SaveMacro, -1, "CQ"},
        {Field::SaveMacro, 12, "CQ"}, {Field::Speed, 4}, {Field::Speed, 101},
        {Field::Delay, -1}, {Field::Delay, 2001}, {Field::Qsk, 2}, {Field::Erase, -1},
        {Field::Clear, 1}, {static_cast<Field>(999)}};
    for (const CwTextRequest& request : invalid) {
        check(!request.valid() && FlexCwxControls::encode(request).isEmpty(),
              "invalid register, slot, framing character or logical block is refused");
    }
    check(FlexCwxControls::decodeReply(0, "100,17", 17).startIndex == 100,
          "reply index is normalized independently of submitted character count");
    for (const QString& reply : {QString(), QStringLiteral("1"), QStringLiteral("-1,17"),
             QStringLiteral("1,18"), QStringLiteral("1,17,4"), QStringLiteral("2147483648,17"),
             QString(1000, QLatin1Char('1'))}) {
        check(FlexCwxControls::decodeReply(0, reply, 17).kind == CwTextReply::Kind::Invalid,
              "malformed, mismatched and oversized replies never report a queued block");
    }
}

void backendAdmissionAndReplies()
{
    TxTestAuthority authority;
    FlexBackend backend;
    check(backend.capabilities().cwTextControl
              && backend.capabilities().cwTextControl->supports(CwTextRequest::Field::Clear)
              && !RadioCapabilities{}.cwTextControl,
          "buffered keyer support is explicit and omission defaults to absent");
    const CwTextRequest send{CwTextRequest::Field::Send, 0, "CQ", 1};
    const TxCoordinator::Command key{authority.operation, true};
    check(backend.requestCwTextControl(send, key, [] { return true; }) == ReceiveDispatch::Unsupported,
          "a missing production sink cannot report successful dispatch");
    int writes = 0;
    std::vector<FlexBackend::CommandReply> replies;
    backend.setCwxCommandSinkForTest([&](const QString&, const TxCoordinator::Command& command,
                                  const RadioControlFence&, FlexBackend::CommandReply reply) {
        ++writes;
        command.completion.finish();
        replies.push_back(std::move(reply));
        return true;
    });
    check(backend.requestCwTextControl(send, {}, [] { return true; }) == ReceiveDispatch::Unsupported
              && backend.requestCwTextControl(send, {authority.operation, false}, [] { return true; })
                  == ReceiveDispatch::Unsupported && writes == 0,
          "default authority or a cleanup label cannot authorize a text send");
    check(backend.requestCwTextControl(send, key, [] { return false; }) == ReceiveDispatch::Unsupported
              && writes == 0, "a cancelled batch never enters the backend writer");
    int queued = 0;
    bool current = true;
    check(backend.requestCwTextControl(send, key, [&] { return current; }, [&](const CwTextReply& result) {
        if (result.kind == CwTextReply::Kind::Queued) { ++queued; }
    }) == ReceiveDispatch::Dispatched && writes == 1 && queued == 0,
          "positive control reaches one writer but does not invent a radio reply");
    replies.back()(0, "40,1");
    replies.back()(0, "40,1");
    check(queued == 1, "duplicate radio callbacks settle a submitted block at most once");
    backend.requestCwTextControl(send, key, [&] { return current; }, [&](const CwTextReply&) { ++queued; });
    current = false;
    replies.back()(0, "50,1");
    check(queued == 1, "a late reply cannot observe a retired original session or batch");

    for (const bool accept : {false, true}) {
        int delivered = 0;
        backend.setCwxCommandSinkForTest([&](const QString&, const TxCoordinator::Command&,
                                      const RadioControlFence&, FlexBackend::CommandReply reply) {
            reply(0, "4,1");
            reply(0, "5,1");
            return accept;
        });
        const ReceiveDispatch result = backend.requestCwTextControl(send, key, [] { return true; },
            [&](const CwTextReply&) { ++delivered; });
        check(delivered == (accept ? 1 : 0)
                  && result == (accept ? ReceiveDispatch::Dispatched : ReceiveDispatch::Unsupported),
              "synchronous refusal wins over early callbacks; accepted early replies settle once");
    }
    TxCoordinator idle([](const auto&, auto) {});
    writes = 0;
    backend.setCwxCommandSinkForTest([&](const QString&, const TxCoordinator::Command&,
                                  const RadioControlFence&, FlexBackend::CommandReply) { ++writes; return true; });
    const TxCoordinator::Command setting{idle.cleanupFence(), false};
    check(backend.requestCwTextControl({CwTextRequest::Field::Speed, 30}, setting, [] { return true; })
              == ReceiveDispatch::Unsupported,
          "configuration cannot fall back to an operation-fenced TX writer");
    backend.setCwxConfigurationSinkForTest([&](const QString&, const RadioControlFence& current) {
        if (current && !current()) { return false; }
        ++writes;
        return true;
    });
    check(backend.requestCwTextControl({CwTextRequest::Field::Speed, 30}, setting, [] { return true; })
              == ReceiveDispatch::Dispatched && writes == 1 && !idle.hasOwnership(),
          "ordinary speed configuration never acquires transmit ownership");
    check(backend.requestCwTextControl({CwTextRequest::Field::Clear}, setting, [] { return true; })
              == ReceiveDispatch::Dispatched && !idle.hasOwnership(),
          "cleanup remains available without permission to start a transmission");
    const auto owner = idle.registerActor({true, 0});
    check(idle.acquire(owner, TxCoordinator::monotonicMs()).accepted(),
          "cleanup-generation test admits its replacement owner");
    const int before = writes;
    check(backend.requestCwTextControl({CwTextRequest::Field::Clear}, setting, [] { return true; })
              == ReceiveDispatch::Unsupported && writes == before,
          "old idle cleanup cannot clear a newly admitted operation");
}

void modelIntentAndEchoFences()
{
    CwxModel model;
    int textRequests = 0;
    int notifications = 0;
    model.setRequestSender([&](const CwTextRequest& request, int, int, CwxModel::TransmissionPermit) {
        if (request.keys()) { ++textRequests; }
        return ReceiveDispatch::Dispatched;
    });
    QObject::connect(&model, &CwxModel::transmissionRequested, &model,
        [&](const QString& text, int) { ++notifications; check(text == "CQ \"DX\"", "sidetone receives plain text, not encoded wire bytes"); });
    model.send(QStringLiteral("CQ \"DX\""));
    check(textRequests == 1 && notifications == 1, "one logical text block is dispatched and announced once");
    model.setRequestSender([](const CwTextRequest&, int, int, CwxModel::TransmissionPermit) {
        return ReceiveDispatch::Unsupported;
    });
    model.send(QStringLiteral("REJECTED"));
    check(notifications == 1, "a refused send cannot announce a successful sidetone dispatch");

    CwxModel echo;
    int refusedBatches = 0;
    int falseDispatches = 0;
    QObject::connect(&echo, &CwxModel::transmissionCancelled, &echo, [&] { ++refusedBatches; });
    QObject::connect(&echo, &CwxModel::transmissionDispatched, &echo,
        [&](int, bool) { ++falseDispatches; });
    echo.setRequestSender([](const CwTextRequest&, int, int, CwxModel::TransmissionPermit) {
        return ReceiveDispatch::Unsupported;
    });
    echo.send("+CQ");
    check(refusedBatches == 1 && falseDispatches == 0,
          "a refused transient cancels the admitted batch without claiming text handoff");
    echo.applyStatusDelta(flexCwxStatus({{"wpm", "23"}}));
    check(echo.speed() == 23, "a refused transient speed request cannot swallow later radio state");

    CwxModel edits;
    QStringList changes;
    CwxModel::TransmissionPermit oldSpeed;
    edits.setRequestSender([&](const CwTextRequest& request, int, int, CwxModel::TransmissionPermit current) {
        if (request.origin == CwTextRequest::Origin::Transient) { oldSpeed = std::move(current); }
        return ReceiveDispatch::Dispatched;
    });
    QObject::connect(&edits, &CwxModel::controlRequested, &edits, [&](const CwTextRequest& request) {
        if (request.field == CwTextRequest::Field::Speed) {
            changes << QString::number(request.value);
            if (request.origin == CwTextRequest::Origin::Transient) { edits.setSpeed(31); }
        }
    });
    edits.send("+CQ");
    check(edits.speed() == 31 && changes == QStringList({"23", "31", "31"}),
          "reentrant edit cancels the superseded batch and cleanup restores only the newest speed");
    check(oldSpeed && !oldSpeed(), "a superseded transient cannot survive its queued delivery fence");

    CwxModel delayed;
    std::vector<CwxModel::TransmissionPermit> speedWrites;
    delayed.setRequestSender([&](const CwTextRequest& request, int, int, CwxModel::TransmissionPermit current) {
        if (request.field == CwTextRequest::Field::Speed) { speedWrites.push_back(std::move(current)); }
        return ReceiveDispatch::Dispatched;
    });
    delayed.send("+CQ");
    check(speedWrites.size() == 2 && speedWrites[0]() && speedWrites[1](),
          "positive control retains valid queued transient and restoration fences");
    delayed.setSpeed(37);
    check(!speedWrites[0]() && !speedWrites[1](), "a newer speed edit revokes both old queued speed writes");

    CwxModel session;
    session.send("+CQ");
    session.resetDrainWatch();
    session.applyStatusDelta(flexCwxStatus({{"wpm", "23"}}));
    check(session.speed() == 23, "old-session speed echoes cannot suppress replacement-session readback");

    CwxModel refused;
    refused.setRequestSender([](const CwTextRequest&, int, int, CwxModel::TransmissionPermit) {
        return ReceiveDispatch::Unsupported;
    });
    const int previousSpeed = refused.speed();
    const int previousDelay = refused.delay();
    refused.setSpeed(35);
    refused.setDelay(300);
    refused.setQsk(true);
    check(refused.speed() == previousSpeed && refused.delay() == previousDelay && !refused.qskOn(),
          "refused configuration requests cannot display unsupported values as accepted");

    CwxModel duplicate;
    CwxModel::TransmissionPermit configured;
    int configurationWrites = 0;
    duplicate.setRequestSender([&](const CwTextRequest&, int, int, CwxModel::TransmissionPermit current) {
        ++configurationWrites;
        configured = std::move(current);
        return ReceiveDispatch::Dispatched;
    });
    duplicate.setSpeed(35);
    duplicate.setSpeed(35);
    check(configurationWrites == 1 && configured(),
          "repeating the current speed does not cancel its still-queued original write");

    for (const CwTextRequest::Field field : {CwTextRequest::Field::Clear, CwTextRequest::Field::Erase}) {
        CwxModel cleanup;
        CwxModel::TransmissionPermit queuedCleanup;
        cleanup.setRequestSender([&](const CwTextRequest& request, int, int, CwxModel::TransmissionPermit current) {
            if (request.field == field) { queuedCleanup = std::move(current); }
            return ReceiveDispatch::Dispatched;
        });
        if (field == CwTextRequest::Field::Clear) { cleanup.clearBuffer(); }
        else { cleanup.erase(1); }
        check(queuedCleanup && queuedCleanup(), "original-batch cleanup has a positive delivery fence");
        cleanup.resetDrainWatch();
        check(queuedCleanup && !queuedCleanup(), "queued cleanup retires with its original batch");
    }

    int idle = 0;
    QObject::connect(&delayed, &CwxModel::queueEmpty, &delayed, [&] { ++idle; });
    const int epoch = delayed.drainEpoch();
    delayed.handleSendReply({CwTextReply::Kind::Queued, std::numeric_limits<int>::max(), 1, 0}, epoch, 2);
    check(delayed.cwxEndIndex() == -1 && delayed.drainEpoch() != epoch && idle == 0,
          "index overflow cancels only the original batch and never invents radio-idle evidence");
}

void operatorSpeedEchoOrdering()
{
    for (const bool editInSender : {true, false}) {
        CwxModel model;
        std::vector<CwxModel::TransmissionPermit> writes;
        model.setRequestSender([&](const CwTextRequest& request, int, int, CwxModel::TransmissionPermit current) {
            writes.push_back(std::move(current));
            if (editInSender && request.value == 31) { model.setSpeed(35); }
            return ReceiveDispatch::Dispatched;
        });
        QObject::connect(&model, &CwxModel::controlRequested, &model, [&](const CwTextRequest& request) {
            if (!editInSender && request.value == 31) { model.setSpeed(35); }
        });
        model.setSpeed(31);
        model.applyStatusDelta(flexCwxStatus({{"wpm", "31"}}));
        check(writes.size() == 2 && !writes.front()() && writes.back()() && model.speed() == 35,
              "reentrant replacement preserves an accepted older echo without retiring the new write");
        model.applyStatusDelta(flexCwxStatus({{"wpm", "35"}}));
        model.applyStatusDelta(flexCwxStatus({{"wpm", "31"}}));
        check(model.speed() == 31 && !writes.back()(),
              "settled operator tickets cannot suppress a later independent radio change");
    }
    {
        CwxModel model;
        CwxModel::TransmissionPermit latest;
        model.setRequestSender([&](const CwTextRequest& request, int, int, CwxModel::TransmissionPermit current) {
            latest = std::move(current);
            model.applyStatusDelta(flexCwxStatus({{"wpm", QString::number(request.value)}}));
            return ReceiveDispatch::Dispatched;
        });
        model.setSpeed(31);
        model.setSpeed(35);
        check(model.speed() == 35 && latest(), "synchronous WPM echoes cannot revoke their own write");
        model.applyStatusDelta(flexCwxStatus({{"wpm", "31"}}));
        check(model.speed() == 31 && !latest(), "synchronous receipts leave no phantom operator echo");
    }
    {
        CwxModel model;
        CwxModel::TransmissionPermit latest;
        model.setRequestSender([&](const CwTextRequest& request, int, int, CwxModel::TransmissionPermit current) {
            if (request.field == CwTextRequest::Field::Speed) { latest = std::move(current); }
            return ReceiveDispatch::Dispatched;
        });
        model.send("+CQ");
        model.setSpeed(35);
        model.applyStatusDelta(flexCwxStatus({{"wpm", "23"}}));
        model.applyStatusDelta(flexCwxStatus({{"wpm", "20"}}));
        check(model.speed() == 35 && latest(), "old transient and restore echoes preserve a newer operator edit");
        model.applyStatusDelta(flexCwxStatus({{"wpm", "35"}}));
        model.applyStatusDelta(flexCwxStatus({{"wpm", "37"}}));
        check(model.speed() == 37 && !latest(), "uncorrelated radio state still retires queued speed writes");
    }
    {
        CwxModel model;
        model.setRequestSender([](const CwTextRequest&, int, int, CwxModel::TransmissionPermit) {
            return ReceiveDispatch::Dispatched;
        });
        model.setSpeed(31);
        model.setSpeed(35);
        model.applyStatusDelta(flexCwxStatus({{"wpm", "35"}}));
        model.applyStatusDelta(flexCwxStatus({{"wpm", "31"}}));
        check(model.speed() == 31, "a newer echo retires skipped superseded tickets before later readback");
        model.setSpeed(35);
        model.setSpeed(31);
        model.setSpeed(35);
        for (const int echo : {35, 31, 35}) {
            model.applyStatusDelta(flexCwxStatus({{"wpm", QString::number(echo)}}));
            check(model.speed() == 35, "repeated WPM values preserve the latest selection at every echo");
        }
        model.setSpeed(31);
        model.resetDrainWatch();
        model.setSpeed(35);
        model.applyStatusDelta(flexCwxStatus({{"wpm", "31"}}));
        check(model.speed() == 31, "session reset discards operator as well as transient echo history");
    }
    for (const ReceiveDispatch refused : {ReceiveDispatch::Unsupported, ReceiveDispatch::LocalOnly}) {
        CwxModel model;
        CwxModel::TransmissionPermit latest;
        model.setRequestSender([&](const CwTextRequest& request, int, int, CwxModel::TransmissionPermit current) {
            if (request.value == 31) { return refused; }
            latest = std::move(current);
            return ReceiveDispatch::Dispatched;
        });
        model.setSpeed(31);
        model.setSpeed(35);
        model.applyStatusDelta(flexCwxStatus({{"wpm", "31"}}));
        check(model.speed() == 31 && !latest(), "refused or local-only speed edits leave no phantom radio echo");
    }
    {
        CwxModel model;
        int writes = 0;
        int warnings = 0;
        int cancelled = 0;
        CwxModel::TransmissionPermit latest;
        model.setRequestSender([&](const CwTextRequest&, int, int, CwxModel::TransmissionPermit current) {
            ++writes;
            latest = std::move(current);
            return ReceiveDispatch::Dispatched;
        });
        QObject::connect(&model, &CwxModel::requestRejected, &model, [&](const QString&) { ++warnings; });
        QObject::connect(&model, &CwxModel::transmissionCancelled, &model, [&] { ++cancelled; });
        for (int i = 0; i < 256; ++i) { model.setSpeed(i % 2 == 0 ? 31 : 35); }
        model.setSpeed(31);
        check(writes == 256 && warnings == 1 && cancelled == 0 && model.speed() == 35 && latest(),
              "operator echo bound refuses new edits without discarding history or cancelling existing work");
        model.applyStatusDelta(flexCwxStatus({{"wpm", "35"}}));
        model.setSpeed(31);
        check(writes == 257 && warnings == 1 && model.speed() == 31 && latest(),
              "speed editing resumes after radio echoes free correlation capacity");
    }
}

void receiverDestruction()
{
    TxTestAuthority authority;
    auto backend = std::make_unique<FlexBackend>();
    int replies = 0;
    backend->setCwxCommandSinkForTest([&](const QString&, const TxCoordinator::Command&,
                                   const RadioControlFence&, FlexBackend::CommandReply reply) {
        backend.reset();
        reply(0, "1,1");
        return true;
    });
    const ReceiveDispatch result = backend->requestCwTextControl(
        {CwTextRequest::Field::Send, 0, "CQ", 1}, {authority.operation, true}, [] { return true; },
        [&](const CwTextReply&) { ++replies; });
    check(result == ReceiveDispatch::Dispatched && !backend && replies == 0,
          "synchronous backend destruction cannot deliver into a retired receiver");
}

void boundedEchoTrackingAndInvalidText()
{
    CwxModel model;
    CwxModel::TransmissionPermit firstSpeed;
    CwxModel::TransmissionPermit firstText;
    int cancelled = 0;
    int dispatched = 0;
    int warnings = 0;
    model.setRequestSender([&](const CwTextRequest& request, int, int, CwxModel::TransmissionPermit current) {
        if (!firstSpeed && request.origin == CwTextRequest::Origin::Transient) { firstSpeed = current; }
        if (!firstText && request.keys()) { firstText = current; }
        return ReceiveDispatch::Dispatched;
    });
    QObject::connect(&model, &CwxModel::transmissionCancelled, &model, [&] { ++cancelled; });
    QObject::connect(&model, &CwxModel::transmissionDispatched, &model, [&](int, bool) { ++dispatched; });
    QObject::connect(&model, &CwxModel::requestRejected, &model, [&](const QString&) { ++warnings; });
    model.send(QStringLiteral("+E ").repeated(131));
    check(cancelled == 1 && warnings == 1 && dispatched == 0 && model.speed() == 20
              && firstSpeed && !firstSpeed() && firstText && !firstText(),
          "echo-bound overflow cancels every queued speed/text write instead of dropping correlation");
    model.send("+CQ");
    model.applyStatusDelta(flexCwxStatus({{"wpm", "23"}}));
    model.applyStatusDelta(flexCwxStatus({{"wpm", "20"}}));
    check(dispatched == 1 && model.speed() == 20,
          "a fresh batch after overflow retains its speed echo correlation");

    CwxModel invalid;
    int invalidWarnings = 0;
    int textWrites = 0;
    QObject::connect(&invalid, &CwxModel::requestRejected, &invalid, [&](const QString&) { ++invalidWarnings; });
    invalid.setRequestSender([&](const CwTextRequest& request, int, int, CwxModel::TransmissionPermit) {
        if (request.keys()) { ++textWrites; }
        return ReceiveDispatch::Dispatched;
    });
    invalid.send(QStringLiteral("CQ") + QChar(0x1b));
    check(invalidWarnings == 1 && textWrites == 0,
          "invalid pasted control text reports a refusal without reaching a keying writer");
}

void dxCallPlaceholder()
{
    // CONSTRUCTED callsigns and macro text: they exercise the substitution
    // and the refusal only.
    CwxModel model;
    QStringList keyed;
    QStringList saved;
    QStringList refusals;
    int radioSideMacros = 0;
    int admissions = 0;
    int changes = 0;
    model.setTransmissionAdmission([&] {
        ++admissions;
        return CwxModel::TransmissionPermit([] { return true; });
    });
    model.setRequestSender([&](const CwTextRequest& request, int, int, CwxModel::TransmissionPermit) {
        if (request.field == CwTextRequest::Field::Send) { keyed.append(request.text); }
        if (request.field == CwTextRequest::Field::SaveMacro) { saved.append(request.text); }
        if (request.field == CwTextRequest::Field::SendMacro) { ++radioSideMacros; }
        return ReceiveDispatch::Dispatched;
    });
    QObject::connect(&model, &CwxModel::requestRejected, &model, [&](const QString& reason) { refusals.append(reason); });
    QObject::connect(&model, &CwxModel::dxCallChanged, &model, [&](const QString&) { ++changes; });

    model.saveMacro(0, QStringLiteral("{CALL} 5NN"));
    check(saved == QStringList{QStringLiteral("5NN")} && model.macro(0) == QLatin1String("{CALL} 5NN"),
          "the radio's slot gets a {CALL} macro without the placeholder; the app keeps it as typed");

    model.sendMacro(1);
    check(keyed.isEmpty() && radioSideMacros == 0 && admissions == 0 && refusals.size() == 1,
          "a {CALL} macro with no DX call is refused before admission and keys nothing");

    model.setDxCall(QStringLiteral(" k1abc/p\n"));
    check(model.dxCall() == QLatin1String("K1ABC/P") && changes == 1,
          "the DX call is kept as capitals, digits and '/'");
    model.setDxCall(QStringLiteral("K1ABC/P"));
    check(changes == 1, "setting the same DX call again is not a change");

    model.sendMacro(1);
    check(keyed == QStringList{QStringLiteral("K1ABC/P 5NN")} && admissions == 1 && refusals.size() == 1,
          "a {CALL} macro is keyed with the DX call in place of the placeholder");

    keyed.clear();
    model.saveMacro(1, QStringLiteral("+{call} TU"));
    model.sendMacro(2);
    check(keyed == QStringList{QStringLiteral("K1ABC/P"), QStringLiteral(" TU")},
          "the placeholder is filled before speed prefixes are read, in any letter case");

    QString reason;
    check(model.resolvePlaceholders(QStringLiteral("{CALL} DE {Call}"))
              == QStringLiteral("K1ABC/P DE K1ABC/P"),
          "every occurrence is filled");
    check(model.resolvePlaceholders(QStringLiteral("{MYCALL} TU {CALL}"), &reason)
              == QStringLiteral("{MYCALL} TU K1ABC/P") && reason.isEmpty(),
          "any other name in braces is text, returned as typed");
    check(model.resolvePlaceholders(QStringLiteral("CQ TEST")) == QStringLiteral("CQ TEST")
              && model.resolvePlaceholders(QStringLiteral("CQ {")) == QStringLiteral("CQ {"),
          "text without a placeholder pair is unchanged");

    keyed.clear();
    model.saveMacro(2, QStringLiteral("{MYCALL} TU"));
    model.sendMacro(3);
    check(keyed == QStringList{QStringLiteral("{MYCALL} TU")} && refusals.size() == 1,
          "a macro with another name in braces is keyed as typed");
    keyed.clear();

    model.send(QStringLiteral("{CALL} TEST"));
    check(keyed == QStringList{QStringLiteral("{CALL} TEST")},
          "send() keys text as received: another program's text is not interpreted");

    model.setDxCall(QString());
    check(model.dxCall().isEmpty() && changes == 2, "the DX call can be cleared");
}

void callMacrosAreKeptByTheApp()
{
    // CONSTRUCTED macro text, callsign and radio identity: they exercise the
    // portable form, the saved copy and the match against a reported slot only.
    check(CwxModel::withoutCallPlaceholder(QStringLiteral("{CALL} DE W1AW K")) == QLatin1String("DE W1AW K")
              && CwxModel::withoutCallPlaceholder(QStringLiteral("TU {call} 73")) == QLatin1String("TU 73")
              && CwxModel::withoutCallPlaceholder(QStringLiteral("TU {CALL}")) == QLatin1String("TU")
              && CwxModel::withoutCallPlaceholder(QStringLiteral("R{CALL}K")) == QLatin1String("RK")
              && CwxModel::withoutCallPlaceholder(QStringLiteral("{CALL}")).isEmpty(),
          "removing {CALL} takes one adjoining space where two would meet or one would lead or trail");
    check(CwxModel::withoutCallPlaceholder(QStringLiteral("CQ  TEST {NAME}")) == QLatin1String("CQ  TEST {NAME}"),
          "text without {CALL} is unchanged, doubled spaces and other braces included");

    CwxModel model;
    QMap<int, QString> store;
    int removals = 0;
    QStringList saved;
    QStringList shown;
    model.setMacroTemplateStore({
        [&](int idx) { return store.value(idx); },
        [&](int idx, const QString& typed) {
            if (typed.isEmpty()) { removals += store.remove(idx); }
            else { store.insert(idx, typed); }
        },
    });
    model.setRequestSender([&](const CwTextRequest& request, int, int, CwxModel::TransmissionPermit) {
        if (request.field == CwTextRequest::Field::SaveMacro) { saved.append(request.text); }
        return ReceiveDispatch::Dispatched;
    });
    QObject::connect(&model, &CwxModel::macroChanged, &model,
                     [&](int idx, const QString& text) { shown.append(QString::number(idx) + QLatin1Char('=') + text); });

    model.saveMacro(0, QStringLiteral("+{CALL} DE W1AW K"));
    check(saved == QStringList{QStringLiteral("DE W1AW K")}
              && store.value(0) == QLatin1String("+{CALL} DE W1AW K"),
          "saving a {CALL} macro sends the portable text and stores the typed text");

    model.saveMacro(1, QStringLiteral("+CQ TEST"));
    check(saved.last() == QLatin1String("CQ TEST") && !store.contains(1),
          "a macro without {CALL} is not stored");

    model.applyStatusDelta(flexCwxStatus({{"macro1", QStringLiteral("\"DE") + QChar(0x7f) + QStringLiteral("W1AW") + QChar(0x7f) + QStringLiteral("K\"")}}));
    check(model.macro(0) == QLatin1String("+{CALL} DE W1AW K")
              && shown == QStringList{QStringLiteral("0=+{CALL} DE W1AW K")} && removals == 0,
          "a reported slot that equals the portable form keeps the stored typed text");

    shown.clear();
    model.applyStatusDelta(flexCwxStatus({{"macro1", QStringLiteral("\"CQ") + QChar(0x7f) + QStringLiteral("TEST\"")}}));
    check(model.macro(0) == QLatin1String("CQ TEST") && shown == QStringList{QStringLiteral("0=CQ TEST")}
              && store.value(0) == QLatin1String("+{CALL} DE W1AW K") && removals == 0,
          "a slot that differs shows the radio's text and the stored copy stays");
    model.applyStatusDelta(flexCwxStatus({{"macro1", QStringLiteral("\"DE") + QChar(0x7f) + QStringLiteral("W1AW") + QChar(0x7f) + QStringLiteral("K\"")}}));
    check(model.macro(0) == QLatin1String("+{CALL} DE W1AW K") && removals == 0,
          "the stored typed text is shown again once the slot equals its portable form");

    model.saveMacro(0, QStringLiteral("CQ") + QChar(0x7f) + QStringLiteral("TEST"));
    check(store.value(0) == QLatin1String("+{CALL} DE W1AW K") && removals == 0,
          "a rejected macro edit leaves the stored template intact");

    model.saveMacro(0, QStringLiteral("{CALL} 5NN"));
    model.saveMacro(0, QStringLiteral("5NN TU"));
    check(!store.contains(0) && removals == 1, "editing {CALL} out of a macro removes its stored copy");

    // MEASURED (FLEX-8400 fw 4.3.16, 2026-11-15, PR #7213 round): the radio returned these slots
    // byte for byte as saved; the status decoder then reads '*' as '='.
    model.saveMacro(2, QStringLiteral("{CALL} tu \"5nn\" = * k"));
    model.applyStatusDelta(flexCwxStatus({{"macro3", QStringLiteral("\"tu") + QChar(0x7f) + QChar(0x1e) + QStringLiteral("5nn")
                                                         + QChar(0x1e) + QChar(0x7f) + QStringLiteral("=") + QChar(0x7f)
                                                         + QStringLiteral("*") + QChar(0x7f) + QStringLiteral("k\"")}}));
    check(model.macro(2) == QLatin1String("{CALL} tu \"5nn\" = * k"),
          "a {CALL} macro holding '*' keeps its typed text when the slot is reported");
    model.saveMacro(3, QStringLiteral("{CALL} DE KM6LFY {X}"));
    model.applyStatusDelta(flexCwxStatus({{"macro4", QStringLiteral("\"DE") + QChar(0x7f) + QStringLiteral("KM6LFY") + QChar(0x7f)
                                                         + QStringLiteral("{X}\"")}}));
    check(saved.last() == QLatin1String("DE KM6LFY {X}") && model.macro(3) == QLatin1String("{CALL} DE KM6LFY {X}"),
          "a {CALL} macro holding other braces keeps its typed text when the slot is reported");

    AppSettings::instance().load();
    const RadioSettingsScope radio(QStringLiteral("flex"), QStringLiteral("0000-0000-0000-0001"));
    const RadioSettingsScope otherRadio(QStringLiteral("flex"), QStringLiteral("0000-0000-0000-0002"));
    check(CwxMacroTemplateSettings::load(radio, 11).isEmpty()
              && CwxMacroTemplateSettings::save(radio, 11, QStringLiteral("{CALL} TU"))
              && CwxMacroTemplateSettings::load(radio, 11) == QLatin1String("{CALL} TU")
              && CwxMacroTemplateSettings::load(radio, 10).isEmpty()
              && CwxMacroTemplateSettings::load(otherRadio, 11).isEmpty(),
          "the settings document keeps a macro per radio and per slot");
    check(CwxMacroTemplateSettings::save(radio, 11, QString())
              && CwxMacroTemplateSettings::load(radio, 11).isEmpty()
              && radio.featureExact(CwxMacroTemplateSettings::featureName()).isEmpty(),
          "removing the last stored macro removes the document");
    check(!CwxMacroTemplateSettings::save(RadioSettingsScope(QStringLiteral("flex"), QString()), 0,
                                          QStringLiteral("{CALL}")),
          "nothing is written while the radio's identity is unknown");
}
}

void practiceModeStaysLocal()
{
    CwxModel model;
    int commands = 0, admissions = 0, texts = 0;
    QStringList played;
    model.setRequestSender([&](const CwTextRequest&, int, int, CwxModel::TransmissionPermit) {
        ++commands;
        return ReceiveDispatch::Dispatched;
    });
    model.setTextSender([&](const QString&, int) { ++texts; return true; });
    model.setTransmissionAdmission([&]() -> CwxModel::TransmissionPermit {
        ++admissions;
        return [] { return true; };
    });
    QObject::connect(&model, &CwxModel::transmissionRequested,
                     [&](const QString& text, int) { played << text; });
    int changes = 0;
    QObject::connect(&model, &CwxModel::practiceModeChanged, [&](bool) { ++changes; });

    check(!model.practiceMode(), "practice mode is off by default");
    model.setPracticeMode(true);
    model.setPracticeMode(true);
    check(model.practiceMode() && changes == 1, "practice toggles once and reports the change");

    model.send(QStringLiteral("CQ TEST"));
    model.sendChar(QStringLiteral("K"));
    model.saveMacro(0, QStringLiteral("DE W9LJ"));
    commands = 0;   // saving a macro is storage, not transmission
    model.sendMacro(1);
    check(played == QStringList({QStringLiteral("CQ TEST"), QStringLiteral("K"),
                                 QStringLiteral("DE W9LJ")}),
          "practice plays text, live characters and macros as local sidetone");
    check(commands == 0 && admissions == 0 && texts == 0,
          "practice sends no radio command, takes no TX admission and uses no text sender");

    played.clear();
    model.send(QStringLiteral("+FAST slow"));
    check(played.size() == 2, "practice still expands +/- speed modifiers into segments");

    int cancels = 0;
    QObject::connect(&model, &CwxModel::practiceSidetoneCancelled, [&] { ++cancels; });
    commands = 0;
    model.erase(1);
    check(commands == 0 && cancels == 1,
          "a practice erase sends no radio command and only cancels the local sidetone");

    model.setPracticeMode(false);
    model.send(QStringLiteral("QRZ"));
    check(commands > 0 && admissions > 0, "leaving practice restores normal radio dispatch");
}

int main(int argc, char** argv)
{
    TestSettingsProfile profile("cwx-control-routing");
    QCoreApplication app(argc, argv);
    encodingAndValidation();
    backendAdmissionAndReplies();
    boundedEchoTrackingAndInvalidText();
    modelIntentAndEchoFences();
    operatorSpeedEchoOrdering();
    receiverDestruction();
    dxCallPlaceholder();
    callMacrosAreKeptByTheApp();
    practiceModeStaysLocal();
    return failures == 0 ? 0 : 1;
}

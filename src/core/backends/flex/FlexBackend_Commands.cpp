#include "core/LogManager.h"
#include "core/DigitalVoiceWaveformSettings.h"
#include <variant>
#include "FlexBackend.h"
#include "FlexLanSession.h"
#include "FlexWanSession.h"
#include "FlexProfileWritePolicy.h"
#include "core/PerfTelemetry.h"

#include <QDateTime>
#include <QThread>
#include <memory>
#include <optional>
#include <utility>

namespace AetherSDR {
namespace {
constexpr int kNotDispatchedCode = 0x50000063;
FlexCommandSession::Completion commandReply(FlexBackend::CommandReply reply)
{
    if (!reply) { return {}; }
    return [reply = std::move(reply)](const FlexCommandSession::Reply& result) {
        reply(result.kind == FlexCommandSession::ReplyKind::NotDispatched && result.code == -1
                  ? kNotDispatchedCode : result.code, result.body);
    };
}
FlexCommandSession::Options guardedOptions(const RadioControlFence& current)
{
    FlexCommandSession::Options options;
    if (current.writeGuard()) {
        options.guard = *current.writeGuard();
        options.guarded = true;
    }
    return options;
}
}

ReceiveDispatch FlexBackend::requestDigitalVoice(const DigitalVoiceRequest& request,
                                                const RadioControlFence& current,
                                                const RadioControlCompletion& completion)
{
    if (QThread::currentThread() != thread() || m_wanMode || request.controlledSlice < 0
        || !current || !current.writeGuard() || !current.writeGuard()->current() || !current()) {
        return ReceiveDispatch::Unsupported;
    }

    const auto session = connectionSession();
    if (!session || request.owner != session->clientHandle) {
        return ReceiveDispatch::Unsupported;
    }

    QString body;
    if (const auto* header = std::get_if<DStarHeader>(&request.payload)) {
        using Settings = DigitalVoiceWaveformSettings;
        const auto valid = [](const QString& value, auto check) {
            return value == value.trimmed().toUpper() && check(value);
        };
        if (!valid(header->myCall, Settings::isValidMyCall)
            || !valid(header->suffix, Settings::isValidSuffix)
            || !valid(header->urCall, Settings::isValidUrCall)
            || !valid(header->rpt1, Settings::isValidRoutingField)
            || !valid(header->rpt2, Settings::isValidRoutingField)
            || !Settings::isValidMessage(header->message)) {
            return ReceiveDispatch::Unsupported;
        }
        const auto encode = [](QString value) {
            return value.replace(QLatin1Char(' '), QChar(0x7f));
        };
        body = QStringLiteral("set destination_rptr=%1 departure_rptr=%2 companion_call=%3 "
                              "own_call1=%4 own_call2=%5 message=%6")
                   .arg(encode(header->rpt2), encode(header->rpt1), encode(header->urCall),
                        encode(header->myCall), encode(header->suffix), encode(header->message));
    } else {
        const auto& selection = std::get<DigitalVoiceSelection>(request.payload);
        if ((selection.selectedSlice && *selection.selectedSlice < 0)
            || (selection.active != (selection.selectedSlice == request.controlledSlice))) {
            return ReceiveDispatch::Unsupported;
        }
        body = QStringLiteral("tx_select %1 %2")
                   .arg(selection.selectedSlice ? QString::number(*selection.selectedSlice)
                                                : QStringLiteral("none"))
                   .arg(int(selection.active));
    }
    const QString owner = request.owner == 0 ? QString()
        : QStringLiteral(" owner=0x%1").arg(request.owner, 8, 16, QLatin1Char('0'));
    const QString command = QStringLiteral("slice waveform_cmd %1 ").arg(request.controlledSlice)
        + body + owner;
    FlexCommandSession::Options options = guardedOptions(current);
    options.cancelGuardOnFailure = true;
    return dispatchControl(command, completion, options, RadioControlReply::Kind::Refused)
        ? ReceiveDispatch::Dispatched : ReceiveDispatch::Unsupported;
}

FlexCommandSession& FlexBackend::commandSession()
{
    if (m_commandsForTest) { return *m_commandsForTest; }
    return m_wanMode ? m_wanSession->commands() : m_lanSession->commands();
}

bool FlexBackend::dispatchWire(const QString& command, CommandReply reply,
                              const FlexCommandSession::Options& options)
{
    return dispatchCommand(command, options, commandReply(std::move(reply)));
}

bool FlexBackend::dispatchControl(const QString& command, const RadioControlCompletion& completion,
                                 const FlexCommandSession::Options& options, RadioControlReply::Kind refusal)
{
    FlexCommandSession::Completion reply;
    if (completion) {
        reply = [completion, refusal](const FlexCommandSession::Reply& result) {
            using Kind = RadioControlReply::Kind;
            const Kind kind = result.kind == FlexCommandSession::ReplyKind::NotDispatched ? Kind::Cancelled
                : result.kind == FlexCommandSession::ReplyKind::Unknown ? Kind::Failed
                : result.code == 0 ? Kind::Accepted : refusal;
            completion({kind, result.code, result.body});
        };
    }
    return dispatchCommand(command, options, std::move(reply));
}

bool FlexBackend::dispatchCommand(const QString& command, const FlexCommandSession::Options& options,
                                  FlexCommandSession::Completion reply)
{
    if (QThread::currentThread() != thread()
        || !(m_commandsForTest ? m_commandsForTest->active() : isConnected())) { return false; }
    if (QDateTime::currentMSecsSinceEpoch() < m_profileWriteHoldUtcMs
        && isProfileOwnedRadioStateWrite(command)) {
        if (command.startsWith(QStringLiteral("display pan set "))
            && (command.contains(QStringLiteral("center=")) || command.contains(QStringLiteral("bandwidth="))
                || command.contains(QStringLiteral(" band=")))) {
            qCWarning(lcProtocol).noquote()
                << "RadioModel: DROPPED a routed pan field write during profile load —"
                << "this should have been deferred via requestPan*()" << command;
        } else {
            qCDebug(lcProtocol).noquote() << "RadioModel: suppressing profile-load radio-state write" << command;
        }
        if (reply) {
            reply({FlexCommandSession::ReplyKind::NotDispatched, kProfileLoadSuppressedCommandCode,
                   QStringLiteral("Suppressed during profile load.")});
        }
        return false;
    }
    if (PerfTelemetry::instance().enabled() && command.startsWith(QStringLiteral("display pan set "))
        && command.contains(QStringLiteral(" center="))) {
        PerfTelemetry::instance().recordPanCenterCommand();
    }
    return commandSession().submit(command, options, std::move(reply)) != 0;
}

void FlexBackend::initializeCommands()
{
    ++m_commandSinkGeneration;
    m_dspCommandSink = [this](const QString& command, const RadioControlFence& current, CommandReply reply,
                              const std::optional<SessionCommandGuard>& editGuard) {
        // A newer value invalidates an unwritten edit. The reply ledger must
        // still accept acknowledgements after an early status echo.
        FlexCommandSession::Options options = guardedOptions(current);
        if (editGuard) {
            options.permitsWrite = [guard = *editGuard] { return guard.current(); };
        }
        // Keep the owner-side observations alive through readback. Only a
        // radio reply carries a refusal code. A local write failure or timeout
        // leaves the outcome unconfirmed.
        return dispatchCommand(command, options,
            [current, reply = std::move(reply)](const FlexCommandSession::Reply& result) {
                if (reply) {
                    reply(result.kind == FlexCommandSession::ReplyKind::RadioReply ? result.code : -1,
                          result.body);
                }
            });
    };
    m_sink = [this](const QString& command, CommandReply reply) {
        return dispatchWire(command, std::move(reply));
    };
    m_answeredSink = [this](const QString& command, const std::function<void(bool)>& answer) {
        const auto answered = std::make_shared<bool>(false);
        const auto reply = [answered, answer](int code, const QString&) {
            if (!std::exchange(*answered, true) && answer) { answer(code == 0); }
        };
        if (!dispatchWire(command, reply)) { reply(kNotDispatchedCode, {}); }
    };
    m_setupSink = [this](const QString& command, const RadioSetupCompletion& completion) {
        return dispatchControl(command, completion);
    };
    m_ntpListSink = [this](const QString& command, const RadioSetupCompletion& completion) {
        FlexCommandSession::Options options;
        options.timeoutMs = NtpSourceRequest::kListTimeoutMs;
        return dispatchControl(command, completion, options);
    };
    m_setupEntitySink = [this](const QString& command, const RadioSetupCompletion& completion,
                              const std::shared_ptr<SetupStatusLifetime>& identity) {
        FlexCommandSession::Options options;
        options.permitsWrite = [identity] { return !identity || identity->current(); };
        return dispatchControl(command, completion, options);
    };
    m_audioSink = [this](const QString& command, CommandReply reply, const AudioControlGuard& guard) {
        FlexCommandSession::Options options;
        options.permitsWrite = [guard] { return guard.permits(); };
        return dispatchWire(command, std::move(reply), options);
    };
    m_daxTxSink = [this](const QString& command, CommandReply reply, const DaxTxRequestGuard& guard) {
        FlexCommandSession::Options options;
        options.permitsWrite = [guard] { return guard.permits(); };
        return dispatchWire(command, std::move(reply), options);
    };
    m_daxTxClientHandleProvider = [this] {
        const auto session = connectionSession();
        return session ? session->clientHandle : 0;
    };
    m_sessionSink = [this](const QString& command, const SessionCommandGuard& guard,
                          const RadioControlCompletion& completion) {
        FlexCommandSession::Options options;
        options.guard = guard;
        options.guarded = true;
        return dispatchControl(command, completion, options, RadioControlReply::Kind::Refused);
    };
    m_cwControls->setControlSink(m_sessionSink);
    m_transferSink = [this](const QString& command, const FileTransferGuard& guard,
                           const RadioControlCompletion& completion) {
        FlexCommandSession::Options options;
        options.permitsWrite = [guard] { return guard.current(); };
        return dispatchControl(command, completion, options);
    };
    m_serviceCommandSink = [this](const QString& command, const RadioControlFence& current, CommandReply reply) {
        if (!current || !current()) { return false; }
        FlexCommandSession::Options options = guardedOptions(current);
        // Service fences are immutable atomic lifetimes, including the owned
        // TUNE restore whose normal session-command guard is already retired.
        if (current) { options.permitsWrite = [current] { return current(); }; }
        options.cleanup = current.cleanup();
        return dispatchWire(command, std::move(reply), options);
    };
    m_administrationSink = [this](const QString& command, const RadioControlCompletion& completion,
        const RadioControlFence& current, const std::function<void()>& written) {
        if (!current || !current()) { return false; }
        FlexCommandSession::Options options = guardedOptions(current);
        options.written = [current, written](FlexCommandSession::WriteResult result) {
            if (result == FlexCommandSession::WriteResult::Written && current() && written) { written(); }
        };
        return dispatchControl(command, completion, options);
    };
    m_cwxSink = [this](const QString& command, const TxCoordinator::Command& fence,
                      const RadioControlFence& current, CommandReply reply) {
        if (current && !current()) { return false; }
        FlexCommandSession::Options options;
        options.operation = fence.operation;
        options.tx = true;
        options.keying = fence.keying;
        options.cleanup = !fence.keying;
        if (current) { options.permitsWrite = [current] { return current(); }; }
        options.consumed = [completion = fence.completion] { completion.finish(); };
        const bool accepted = dispatchWire(command, std::move(reply), options);
        if (!accepted) { fence.completion.finish(); }
        return accepted;
    };
    m_txSink = [this](const QString& command, const TxCoordinator::Command& fence) {
        return m_cwxSink(command, fence, {}, {});
    };
    m_cwControls->setTxSink(m_txSink);
    m_repliedTxSink = [this](const QString& command, const TxCoordinator::Command& fence, CommandReply reply) {
        return m_cwxSink(command, fence, {}, std::move(reply));
    };
    m_cwxConfigurationSink = [this](const QString& command, const RadioControlFence& current) {
        if (current && !current()) { return false; }
        FlexCommandSession::Options options;
        if (current) { options.permitsWrite = [current] { return current(); }; }
        return dispatchWire(command, {}, options);
    };
    m_sliceSink = {}; // Slice verbs share the default command route.
    m_sequenceProvider = [this] { return commandSession().allocateSequence(); };
}

} // namespace AetherSDR

#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

namespace AetherSDR {

// The DAX TX chain's own verdict (#4640): which stage between "a program plays
// transmit audio" and "the radio has it" is the first one missing.
//
// It measures nothing new. `state` is RadioModel::daxTxChainState(): the
// stream, its radio-reported owner and selection, the radio's `transmit dax`
// flag and the interlock's transmit state. `feed` is
// AudioEngine::daxTxFeedDiagnostics(): the drop counters of both audio layers.
// Pure, so every stage can be tested without a radio or a socket.
//
// The stream and key stages describe the moment of the snapshot. The counters
// run from app start, so the audio stage is judged on the most recent outcome
// since the last key-up: neither a good over earlier in the session nor a
// block dropped in receive says anything about the over in progress.
// The radio's `transmit dax` flag is judged only while the radio transmits.
// TCI and AetherSDR's own sources set it at key-up and hand it back; a CAT,
// footswitch or MOX over uses it as it stands. At rest it does not predict
// the next over.
namespace DaxTxChain {

inline QJsonObject stage(const QString& name, bool ok, const QString& detail, bool judged = true)
{
    return {{QStringLiteral("stage"), name}, {QStringLiteral("ok"), ok},
            {QStringLiteral("judged"), judged}, {QStringLiteral("detail"), detail}};
}

inline QJsonObject build(const QJsonObject& state, const QJsonObject& feed)
{
    QJsonObject chain;
    chain[QStringLiteral("feed")] = feed;
    if (state.isEmpty() || !state.value(QStringLiteral("connected")).toBool()) {
        chain[QStringLiteral("applicable")] = false;
        chain[QStringLiteral("verdict")] = QStringLiteral("not applicable: no radio is connected");
        return chain;
    }
    if (!state.value(QStringLiteral("applicable")).toBool()) {
        chain[QStringLiteral("applicable")] = false;
        chain[QStringLiteral("verdict")] = state.value(QStringLiteral("can_transmit")).toBool(true)
            ? QStringLiteral("not applicable: this radio takes transmit audio without a DAX TX stream")
            : QStringLiteral("not applicable: this radio cannot transmit");
        return chain;
    }
    chain[QStringLiteral("applicable")] = true;

    const QString streamId = state.value(QStringLiteral("stream_id")).toString();
    const QString foreignOwner = state.value(QStringLiteral("foreign_owner")).toString();
    const bool created = state.value(QStringLiteral("stream_created")).toBool();
    const bool selected = created && state.value(QStringLiteral("stream_selected")).toBool();
    const bool radioRoute = state.value(QStringLiteral("radio_dax_route")).toBool(true);
    const bool daxOn = state.value(QStringLiteral("dax_on")).toBool();
    const bool keyed = state.value(QStringLiteral("radio_transmitting")).toBool();

    const QJsonObject tci = feed.value(QStringLiteral("tci")).toObject();
    const qint64 blocksIn = feed.value(QStringLiteral("blocks_in")).toInteger();
    const qint64 sent = feed.value(QStringLiteral("packets_sent")).toInteger();
    const QString lastDrop = feed.value(QStringLiteral("last_drop")).toString();
    const QString lastOutcome = feed.value(QStringLiteral("last_outcome")).toString();
    const bool tciLastDropped = tci.value(QStringLiteral("last_outcome")).toString() == QLatin1String("dropped");
    const qint64 tciIn = tci.value(QStringLiteral("frames_in")).toInteger();
    const qint64 tciForwarded = tci.value(QStringLiteral("frames_forwarded")).toInteger();
    const QString tciLastDrop = tci.value(QStringLiteral("last_drop")).toString();

    QString createdDetail = streamId;
    if (!created) {
        createdDetail = state.value(QStringLiteral("create_pending")).toBool()
            ? QStringLiteral("the stream is being created")
            : QStringLiteral("no DAX TX stream yet; a DAX-audio key-up or the TX stream toggle creates it");
    }

    QString selectedDetail = QStringLiteral("selected, confirmed by the radio");
    if (!selected) {
        if (!foreignOwner.isEmpty()) {
            selectedDetail = QStringLiteral("client %1 holds the selected DAX TX stream").arg(foreignOwner);
        } else if (state.value(QStringLiteral("selection_pending")).toBool()) {
            selectedDetail = QStringLiteral("a selection request is waiting for the radio");
        } else if (state.value(QStringLiteral("uncertain")).toBool()
                   || !state.value(QStringLiteral("selection_known")).toBool()) {
            selectedDetail = QStringLiteral("the radio has not confirmed this stream's owner and selection");
        } else {
            selectedDetail = QStringLiteral("TX stream is not selected; select it in DAX Audio");
        }
    }

    // In receive the flag is not judged: see the note at the top.
    const bool sourceJudged = keyed;
    const bool sourceOk = !sourceJudged || daxOn || !radioRoute;
    const QString sourceFlag = daxOn ? QStringLiteral("transmit dax=1") : QStringLiteral("transmit dax=0");
    const QString sourceDetail = !sourceJudged
        ? QStringLiteral("%1, not judged in receive: TCI and AetherSDR's own sources set it at key-up; "
                         "a CAT, footswitch or MOX over uses it as it stands").arg(sourceFlag)
        : daxOn
            ? sourceFlag
            : radioRoute
                ? QStringLiteral("transmit dax=0: the radio takes the microphone, not this stream")
                : QStringLiteral("transmit dax=0, low-latency route: audio goes as microphone packets");

    // Outcomes are judged only when they are newer than the last key-up
    // (`keyed_seq`): an over that has sent AetherSDR no audio must not inherit
    // the last block of an earlier over, or a block dropped in receive.
    const qint64 keyedSeq = feed.value(QStringLiteral("keyed_seq")).toInteger();
    const qint64 engineSeq = feed.value(QStringLiteral("last_outcome_seq")).toInteger();
    const qint64 tciSeq = tci.value(QStringLiteral("last_outcome_seq")).toInteger();
    const bool engineFresh = engineSeq > keyedSeq
        && (lastOutcome == QLatin1String("sent") || lastOutcome == QLatin1String("dropped"));
    const bool engineSent = engineFresh && lastOutcome == QLatin1String("sent");
    const bool tciDroppedFresh = tciLastDropped && tciSeq > keyedSeq;
    // The TCI layer sits in front of the engine. When its last frame was
    // dropped after the engine's last block, the engine's "sent" is stale. A
    // client streaming without holding transmit (not_tx_client) is not a
    // fault of the over in progress, so it does not count here.
    const bool tciStoppedSince = tciDroppedFresh && tciLastDrop != QLatin1String("not_tx_client")
        && (!engineFresh || tciSeq > engineSeq);
    const bool audioOk = engineSent && !tciStoppedSince;
    const QString since = keyedSeq > 0 ? QStringLiteral("since the key-up") : QStringLiteral("since start");
    QString audioDetail;
    if (audioOk) {
        audioDetail = QStringLiteral("the last block went out; %1 packets sent since start").arg(sent);
        if (tciDroppedFresh) {
            audioDetail += QStringLiteral("; the TCI layer's last frame was dropped as %1").arg(tciLastDrop);
        }
    } else if (tciStoppedSince) {
        audioDetail = engineSent
            ? QStringLiteral("the TCI layer dropped its last frame as %1, after the last block that went out")
                  .arg(tciLastDrop)
            : QStringLiteral("the TCI layer dropped its last frame as %1; nothing has gone out %2")
                  .arg(tciLastDrop, since);
    } else if (engineFresh) {
        audioDetail = QStringLiteral("the last block was dropped as %1; %2 of %3 blocks dropped, %4 packets sent since start")
            .arg(lastDrop.isEmpty() ? QStringLiteral("unknown") : lastDrop)
            .arg(feed.value(QStringLiteral("blocks_dropped")).toInteger()).arg(blocksIn).arg(sent);
    } else if (tciDroppedFresh) {
        audioDetail = tciForwarded == 0
            ? QStringLiteral("%1 TCI frames arrived, none passed on; last drop: %2").arg(tciIn).arg(tciLastDrop)
            : QStringLiteral("the TCI layer dropped its last frame as %1; no block has reached the audio engine %2")
                  .arg(tciLastDrop, since);
    } else {
        audioDetail = keyedSeq > 0
            ? QStringLiteral("no transmit audio has reached AetherSDR since the key-up")
            : QStringLiteral("no transmit audio has arrived since start");
    }

    const QJsonArray stages{
        stage(QStringLiteral("stream_created"), created, createdDetail),
        stage(QStringLiteral("stream_selected"), selected, selectedDetail),
        stage(QStringLiteral("dax_source_on"), sourceOk, sourceDetail, sourceJudged),
        stage(QStringLiteral("radio_transmitting"), keyed,
              keyed ? QStringLiteral("interlock reports transmit") : QStringLiteral("the radio is in receive")),
        stage(QStringLiteral("audio_reaching_radio"), audioOk, audioDetail),
    };
    chain[QStringLiteral("stages")] = stages;
    chain[QStringLiteral("foreign_owner")] = foreignOwner;

    QString firstMissing;
    QString verdict = QStringLiteral("all stages present");
    for (const QJsonValue& value : stages) {
        const QJsonObject s = value.toObject();
        if (!s.value(QStringLiteral("ok")).toBool()) {
            firstMissing = s.value(QStringLiteral("stage")).toString();
            verdict = QStringLiteral("first missing stage: %1 (%2)")
                .arg(firstMissing, s.value(QStringLiteral("detail")).toString());
            break;
        }
    }
    chain[QStringLiteral("first_missing")] = firstMissing;
    chain[QStringLiteral("verdict")] = verdict;
    return chain;
}

} // namespace DaxTxChain
} // namespace AetherSDR

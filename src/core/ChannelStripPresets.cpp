#include "ChannelStripPresets.h"

#include "AudioEngine.h"
#include "ClientCfc.h"
#include "ClientCfcJson.h"
#include "ClientMultiband.h"
#include "ClientMultibandJson.h"
#include "ClientComp.h"
#include "ClientCompOffState.h"
#include "ClientEq.h"
#include "ClientClarity.h"
#include "ClientClarityJson.h"
#include "ClientFinalLimiter.h"
#include "ClientGate.h"
#include "ClientPudu.h"
#include "ClientReverb.h"
#include "ClientTube.h"
#include "LogManager.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <algorithm>

namespace AetherSDR {

namespace {

constexpr int kSchemaVersion = 1;

// ── Stage enum/string mapping ─────────────────────────────────────
// Local copy (the AudioEngine.cpp helpers are file-static); kept
// trivial enough to maintain alongside the canonical map there.

QString stageEnumToName(AudioEngine::TxChainStage s)
{
    switch (s) {
        case AudioEngine::TxChainStage::Gate:   return "Gate";
        case AudioEngine::TxChainStage::Eq:     return "Eq";
        case AudioEngine::TxChainStage::DeEss:  return "DeEss";
        case AudioEngine::TxChainStage::Comp:   return "Comp";
        case AudioEngine::TxChainStage::Tube:   return "Tube";
        case AudioEngine::TxChainStage::Enh:    return "Enh";
        case AudioEngine::TxChainStage::Reverb: return "Reverb";
        case AudioEngine::TxChainStage::Cfc:    return "Cfc";
        case AudioEngine::TxChainStage::Multiband: return "Multiband";
        case AudioEngine::TxChainStage::None:   return "";
    }
    return "";
}

// RX-side enum↔name mapping (#2425).  Only stages that exist in
// RxChainStage; the pre-existing TX-only stages (Enh / Reverb) have no
// RX equivalent and aren't in the enum.
QString rxStageEnumToName(AudioEngine::RxChainStage s)
{
    switch (s) {
        case AudioEngine::RxChainStage::Gate:  return "Gate";
        case AudioEngine::RxChainStage::Eq:    return "Eq";
        case AudioEngine::RxChainStage::Comp:  return "Comp";
        case AudioEngine::RxChainStage::Tube:  return "Tube";
        case AudioEngine::RxChainStage::Pudu:  return "Pudu";
        case AudioEngine::RxChainStage::None:  return "";
    }
    return "";
}

AudioEngine::RxChainStage rxStageNameToEnum(const QString& n)
{
    if (n == "Gate")  return AudioEngine::RxChainStage::Gate;
    if (n == "Eq")    return AudioEngine::RxChainStage::Eq;
    if (n == "Comp")  return AudioEngine::RxChainStage::Comp;
    if (n == "Tube")  return AudioEngine::RxChainStage::Tube;
    if (n == "Pudu")  return AudioEngine::RxChainStage::Pudu;
    return AudioEngine::RxChainStage::None;
}

// ── Per-module enum string maps ───────────────────────────────────

QString eqFilterTypeName(ClientEq::FilterType t)
{
    switch (t) {
        case ClientEq::FilterType::Peak:      return "Peak";
        case ClientEq::FilterType::LowShelf:  return "LowShelf";
        case ClientEq::FilterType::HighShelf: return "HighShelf";
        case ClientEq::FilterType::LowPass:   return "LowPass";
        case ClientEq::FilterType::HighPass:  return "HighPass";
    }
    return "Peak";
}

ClientEq::FilterType eqFilterTypeFromName(const QString& n)
{
    if (n == "LowShelf")  return ClientEq::FilterType::LowShelf;
    if (n == "HighShelf") return ClientEq::FilterType::HighShelf;
    if (n == "LowPass")   return ClientEq::FilterType::LowPass;
    if (n == "HighPass")  return ClientEq::FilterType::HighPass;
    return ClientEq::FilterType::Peak;
}

QString eqFilterFamilyName(ClientEq::FilterFamily f)
{
    switch (f) {
        case ClientEq::FilterFamily::Butterworth: return "Butterworth";
        case ClientEq::FilterFamily::Chebyshev:   return "Chebyshev";
        case ClientEq::FilterFamily::Bessel:      return "Bessel";
        case ClientEq::FilterFamily::Elliptic:    return "Elliptic";
    }
    return "Butterworth";
}

ClientEq::FilterFamily eqFilterFamilyFromName(const QString& n)
{
    if (n == "Chebyshev") return ClientEq::FilterFamily::Chebyshev;
    if (n == "Bessel")    return ClientEq::FilterFamily::Bessel;
    if (n == "Elliptic")  return ClientEq::FilterFamily::Elliptic;
    return ClientEq::FilterFamily::Butterworth;
}

QString gateModeName(ClientGate::Mode m)
{
    switch (m) {
        case ClientGate::Mode::Expander:  return "Expander";
        case ClientGate::Mode::Gate:      return "Gate";
    }
    return "Expander";
}

ClientGate::Mode gateModeFromName(const QString& n)
{
    if (n == "Gate") return ClientGate::Mode::Gate;
    return ClientGate::Mode::Expander;
}

QString tubeModelName(ClientTube::Model m)
{
    switch (m) {
        case ClientTube::Model::A: return "A";
        case ClientTube::Model::B: return "B";
        case ClientTube::Model::C: return "C";
    }
    return "A";
}

ClientTube::Model tubeModelFromName(const QString& n)
{
    if (n == "B") return ClientTube::Model::B;
    if (n == "C") return ClientTube::Model::C;
    return ClientTube::Model::A;
}

QString puduModeName(ClientPudu::Mode m)
{
    switch (m) {
        case ClientPudu::Mode::Aphex:     return "Aphex";
        case ClientPudu::Mode::Behringer: return "Behringer";
    }
    return "Aphex";
}

ClientPudu::Mode puduModeFromName(const QString& n)
{
    if (n == "Behringer") return ClientPudu::Mode::Behringer;
    return ClientPudu::Mode::Aphex;
}

// ── Helpers for safe JSON reads ───────────────────────────────────

double jnum(const QJsonObject& o, const QString& k, double fallback)
{
    const auto v = o.value(k);
    return v.isDouble() ? v.toDouble() : fallback;
}

bool jbool(const QJsonObject& o, const QString& k, bool fallback)
{
    const auto v = o.value(k);
    return v.isBool() ? v.toBool() : fallback;
}

QString jstr(const QJsonObject& o, const QString& k,
             const QString& fallback = QString())
{
    const auto v = o.value(k);
    return v.isString() ? v.toString() : fallback;
}

// AetherTX's Compressor object. 2: off covers its Drive, Phase and limiter.
constexpr int kCompVersion = 2;

// An object from before that, changed so that it sounds as it did
// (ClientCompOffState.h). Decided from what the object itself says.
QJsonObject compWithItsSound(QJsonObject o)
{
    if (jnum(o, "version", 1) >= kCompVersion) return o;
    ClientCompOffState c;
    c.enabled = jbool(o, "enabled", true);
    c.ratio = static_cast<float>(jnum(o, "ratio", static_cast<double>(c.ratio)));
    c.makeupDb = static_cast<float>(jnum(o, "makeupDb", static_cast<double>(c.makeupDb)));
    c.driveDb = static_cast<float>(jnum(o, "driveDb", 0.0));
    c.phaseRotatorStages = static_cast<int>(std::clamp(jnum(o, "phaseRotatorStages", 0.0), 0.0, 6.0));
    c.limiterEnabled = jbool(o, "limiterEnabled", c.limiterEnabled);
    c.limiterCeilingDb = static_cast<float>(
        jnum(o, "limiterCeilingDb", static_cast<double>(c.limiterCeilingDb)));
    if (!c.usedWhileOff()) return o;
    qCInfo(lcAudioSummary) << "AetherTX profile from an older version: its Compressor was off with Drive,"
                    << "Phase or its limiter in use, so it is on at 1:1 to sound the same."
                    << "Before: ratio" << c.ratio << "makeup" << c.makeupDb << "dB, drive"
                    << c.driveDb << "dB (now the makeup)";
    c.keepSound();
    o["enabled"] = c.enabled;
    o["ratio"] = c.ratio;
    o["makeupDb"] = c.makeupDb;
    o["driveDb"] = c.driveDb;
    return o;
}

} // namespace

// ──────────────────────────────────────────────────────────────────
// Construction
// ──────────────────────────────────────────────────────────────────

ChannelStripPresets::ChannelStripPresets(AudioEngine* engine,
                                         QObject*     parent)
    : QObject(parent)
    , m_engine(engine)
{
    if (!loadFromDisk()) {
        m_root = QJsonObject{
            {"version", kSchemaVersion},
            {"presets", QJsonObject{}},
        };
    }
}

QString ChannelStripPresets::legacyLibraryPath()
{
    // Sibling of AetherSDR.settings under XDG_CONFIG_HOME.  GenericConfigLocation
    // + "/AetherSDR" matches the AppSettings convention and avoids the
    // double-nested ~/.config/AetherSDR/AetherSDR/ path that AppConfigLocation
    // produces when both org and app names are "AetherSDR".
    const QString dir = QStandardPaths::writableLocation(
        QStandardPaths::GenericConfigLocation) + "/AetherSDR";
    QDir().mkpath(dir);
    return dir + "/ChannelStrip.settings";
}

QString ChannelStripPresets::filePath() const
{
    return legacyLibraryPath();
}

bool ChannelStripPresets::loadFromDisk()
{
    QFile f(filePath());
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) return false;
    const auto doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) return false;
    m_root = doc.object();
    if (!m_root.contains("presets") || !m_root["presets"].isObject())
        m_root["presets"] = QJsonObject{};
    if (!m_root.contains("version"))
        m_root["version"] = kSchemaVersion;
    return true;
}

bool ChannelStripPresets::saveToDisk() const
{
    QFile f(filePath());
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    f.write(QJsonDocument(m_root).toJson(QJsonDocument::Indented));
    return true;
}

// ──────────────────────────────────────────────────────────────────
// Public preset library API
// ──────────────────────────────────────────────────────────────────

QStringList ChannelStripPresets::presetNames() const
{
    QStringList names = m_root.value("presets").toObject().keys();
    names.sort(Qt::CaseInsensitive);
    return names;
}

bool ChannelStripPresets::hasPreset(const QString& name) const
{
    return m_root.value("presets").toObject().contains(name);
}

bool ChannelStripPresets::loadPreset(const QString& name)
{
    const auto presets = m_root.value("presets").toObject();
    if (!presets.contains(name)) return false;
    applyPresetJson(presets.value(name).toObject());
    return true;
}

bool ChannelStripPresets::savePresetFromCurrent(const QString& name)
{
    if (name.trimmed().isEmpty()) return false;
    auto presets = m_root.value("presets").toObject();
    presets[name] = capturePresetJson();
    m_root["presets"] = presets;
    if (!saveToDisk()) return false;
    emit presetsChanged();
    return true;
}

bool ChannelStripPresets::deletePreset(const QString& name)
{
    auto presets = m_root.value("presets").toObject();
    if (!presets.contains(name)) return false;
    presets.remove(name);
    m_root["presets"] = presets;
    if (!saveToDisk()) return false;
    emit presetsChanged();
    return true;
}

bool ChannelStripPresets::exportPresetToFile(const QString& name,
                                             const QString& path) const
{
    const auto presets = m_root.value("presets").toObject();
    if (!presets.contains(name)) return false;

    // Single-preset shareable format: top-level object IS the preset
    // body, plus a `name` field so importers can recover the name
    // even if the file was renamed on disk.
    QJsonObject out = presets.value(name).toObject();
    out["name"] = name;
    out["schema"] = "AetherSDR ChannelStripPreset v1";

    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    f.write(QJsonDocument(out).toJson(QJsonDocument::Indented));
    return true;
}

bool ChannelStripPresets::exportLibraryToFile(const QString& path) const
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    f.write(QJsonDocument(m_root).toJson(QJsonDocument::Indented));
    return true;
}

bool ChannelStripPresets::exportCurrentToFile(const QString& presetName,
                                              const QString& path) const
{
    QJsonObject out = capturePresetJson();
    out["name"] = presetName;
    out["schema"] = "AetherSDR ChannelStripPreset v1";

    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    f.write(QJsonDocument(out).toJson(QJsonDocument::Indented));
    return true;
}

QString ChannelStripPresets::importPresetFromFile(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return QString();
    const auto doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) return QString();

    const QJsonObject root = doc.object();
    auto presets = m_root.value("presets").toObject();

    QString firstImported;

    // Full library form (has "presets" wrapper).
    if (root.contains("presets") && root.value("presets").isObject()) {
        const auto incoming = root.value("presets").toObject();
        for (auto it = incoming.begin(); it != incoming.end(); ++it) {
            if (!it.value().isObject()) continue;
            QString name = it.key();
            // De-collide on import: append " (imported)" if a same-name
            // preset already exists in the local library, then suffix
            // with numbers if needed.
            if (presets.contains(name)) {
                QString base = name + " (imported)";
                QString candidate = base;
                int n = 2;
                while (presets.contains(candidate))
                    candidate = base + QString(" %1").arg(n++);
                name = candidate;
            }
            presets[name] = it.value().toObject();
            if (firstImported.isEmpty()) firstImported = name;
        }
    } else {
        // Single-preset form (top-level object IS the preset body).
        QString name = root.value("name").toString();
        if (name.trimmed().isEmpty()) {
            // Fall back to filename without extension.
            name = QFileInfo(path).completeBaseName();
        }
        if (name.trimmed().isEmpty()) return QString();
        if (presets.contains(name)) {
            QString base = name + " (imported)";
            QString candidate = base;
            int n = 2;
            while (presets.contains(candidate))
                candidate = base + QString(" %1").arg(n++);
            name = candidate;
        }
        QJsonObject body = root;
        body.remove("name");
        body.remove("schema");
        presets[name] = body;
        firstImported = name;
    }

    if (firstImported.isEmpty()) return QString();
    m_root["presets"] = presets;
    if (!saveToDisk()) return QString();
    emit presetsChanged();
    return firstImported;
}

// ──────────────────────────────────────────────────────────────────
// Capture: engine → JSON
// ──────────────────────────────────────────────────────────────────

QJsonObject ChannelStripPresets::capturePresetJson() const
{
    QJsonObject preset;
    preset["createdBy"] = "AetherSDR";
    preset["createdAt"] = QDateTime::currentDateTimeUtc()
        .toString(Qt::ISODate);

    if (!m_engine) return preset;

    // The TX half, shared with the AetherTX profile library — same reason the
    // RX half is a function: two stores keeping one schema between them.
    const QJsonObject tx = ChannelStripPresets::captureTxJson(m_engine);
    for (auto it = tx.begin(); it != tx.end(); ++it) preset[it.key()] = it.value();

    // ── RX-side mirror (#2425) ────────────────────────────────────
    // One serialiser, two callers: the AetherRX profile library stores
    // exactly this block on its own, so the shape lives in captureRxJson()
    // rather than being written out twice and drifting.
    preset["rx"] = ChannelStripPresets::captureRxJson(m_engine);

    return preset;
}

// ──────────────────────────────────────────────────────────────────
// Apply: JSON → engine
// ──────────────────────────────────────────────────────────────────

void ChannelStripPresets::applyPresetJson(const QJsonObject& preset)
{
    if (!m_engine) return;

    ChannelStripPresets::applyTxJson(m_engine, preset);

    // ── RX-side apply (#2425) ─────────────────────────────────────
    // Reads the optional top-level "rx" block.  Old preset files
    // without one leave RX untouched.
    if (preset.contains("rx") && preset.value("rx").isObject()) {
        ChannelStripPresets::applyRxJson(m_engine, preset.value("rx").toObject());
    }

    // No save calls here: applyTxJson() and applyRxJson() each persist their
    // own half at their tail, so repeating all thirteen wrote every module to
    // the SQLite store twice for one preset recall. That duplication came in
    // with the extraction of the two halves into shared functions.
}

// Capture and apply for the RX half of a preset, shared with the AetherRX
// profile library (AetherRxProfiles) — that store keeps this exact object as
// a profile in its own right, so writing the shape out twice would have meant
// two schemas to keep in step.
QJsonObject ChannelStripPresets::captureRxJson(AudioEngine* engine)
{
    QJsonObject rx;
    if (!engine) return rx;

    // RX chain order.
    QJsonArray rxChain;
    for (auto s : engine->rxChainStages()) {
        const QString n = rxStageEnumToName(s);
        if (!n.isEmpty()) rxChain.append(n);
    }
    rx["chain"] = rxChain;

    if (auto* g = engine->clientGateRx()) {
        QJsonObject o;
        o["enabled"]      = g->isEnabled();
        o["mode"]         = gateModeName(g->mode());
        o["thresholdDb"]  = g->thresholdDb();
        o["ratio"]        = g->ratio();
        o["releaseMs"]    = g->releaseMs();
        o["holdMs"]       = g->holdMs();
        o["floorDb"]      = g->floorDb();
        o["returnDb"]     = g->returnDb();
        o["lookaheadMs"]  = g->lookaheadMs();
        rx["gate"] = o;
    }
    if (auto* e = engine->clientEqRx()) {
        QJsonObject o;
        o["enabled"]         = e->isEnabled();
        o["masterGain"]      = e->masterGain();
        o["filterFamily"]    = eqFilterFamilyName(e->filterFamily());
        o["activeBandCount"] = e->activeBandCount();
        QJsonArray bands;
        for (int i = 0; i < ClientEq::kMaxBands; ++i) {
            const auto b = e->band(i);
            QJsonObject bo;
            bo["freqHz"]        = b.freqHz;
            bo["gainDb"]        = b.gainDb;
            bo["q"]             = b.q;
            bo["type"]          = eqFilterTypeName(b.type);
            bo["enabled"]       = b.enabled;
            bo["slopeDbPerOct"] = b.slopeDbPerOct;
            bands.append(bo);
        }
        o["bands"] = bands;
        rx["eq"] = o;
    }
    if (auto* c = engine->clientCompRx()) {
        QJsonObject o;
        o["enabled"]          = c->isEnabled();
        o["thresholdDb"]      = c->thresholdDb();
        o["ratio"]            = c->ratio();
        o["attackMs"]         = c->attackMs();
        o["releaseMs"]        = c->releaseMs();
        o["kneeDb"]           = c->kneeDb();
        o["makeupDb"]         = c->makeupDb();
        o["limiterEnabled"]   = c->limiterEnabled();
        o["limiterCeilingDb"] = c->limiterCeilingDb();
        rx["comp"] = o;
    }
    if (auto* t = engine->clientTubeRx()) {
        QJsonObject o;
        o["enabled"]        = t->isEnabled();
        o["model"]          = tubeModelName(t->model());
        o["driveDb"]        = t->driveDb();
        o["biasAmount"]     = t->biasAmount();
        o["tone"]           = t->tone();
        o["outputGainDb"]   = t->outputGainDb();
        o["dryWet"]         = t->dryWet();
        o["envelopeAmount"] = t->envelopeAmount();
        o["releaseMs"]      = t->releaseMs();
        rx["tube"] = o;
    }
    if (auto* p = engine->clientPuduRx()) {
        QJsonObject o;
        o["enabled"]        = p->isEnabled();
        o["mode"]           = puduModeName(p->mode());
        o["pooDriveDb"]     = p->pooDriveDb();
        o["pooTuneHz"]      = p->pooTuneHz();
        o["pooMix"]         = p->pooMix();
        o["dooTuneHz"]      = p->dooTuneHz();
        o["dooHarmonicsDb"] = p->dooHarmonicsDb();
        o["dooMix"]         = p->dooMix();
        rx["pudu"] = o;
    }
    // RX RN2 — same per-profile semantics as the TX `rn2` field
    // above (#3054).  Lives inside the `rx` block because the RX
    // RN2 toggle is bound to m_rn2Enabled, separate from the
    // TX RN2 flag that TxVoiceProcessor holds.
    rx["rn2"] = engine->rn2Enabled();
    return rx;
}

void ChannelStripPresets::applyRxJson(AudioEngine* engine, const QJsonObject& rx)
{
    if (!engine) return;
    
    if (rx.contains("chain") && rx.value("chain").isArray()) {
        QVector<AudioEngine::RxChainStage> stages;
        for (const auto& v : rx.value("chain").toArray()) {
            const auto s = rxStageNameToEnum(v.toString());
            if (s != AudioEngine::RxChainStage::None) stages.append(s);
        }
        if (!stages.isEmpty()) engine->setRxChainStages(stages);
    }

    if (auto* g = engine->clientGateRx();
        g && rx.contains("gate") && rx.value("gate").isObject()) {
        const auto o = rx.value("gate").toObject();
        g->setEnabled(jbool(o, "enabled", g->isEnabled()));
        g->setMode(gateModeFromName(jstr(o, "mode", gateModeName(g->mode()))));
        g->setThresholdDb(jnum(o, "thresholdDb", g->thresholdDb()));
        g->setRatio(jnum(o, "ratio", g->ratio()));
        g->setReleaseMs(jnum(o, "releaseMs", g->releaseMs()));
        g->setHoldMs(jnum(o, "holdMs", g->holdMs()));
        g->setFloorDb(jnum(o, "floorDb", g->floorDb()));
        g->setReturnDb(jnum(o, "returnDb", g->returnDb()));
        g->setLookaheadMs(jnum(o, "lookaheadMs", g->lookaheadMs()));
    }

    if (auto* e = engine->clientEqRx();
        e && rx.contains("eq") && rx.value("eq").isObject()) {
        const auto o = rx.value("eq").toObject();
        e->setEnabled(jbool(o, "enabled", e->isEnabled()));
        e->setMasterGain(static_cast<float>(jnum(o, "masterGain", e->masterGain())));
        e->setFilterFamily(eqFilterFamilyFromName(
            jstr(o, "filterFamily", eqFilterFamilyName(e->filterFamily()))));
        const int activeCount = static_cast<int>(jnum(o, "activeBandCount",
                                                       e->activeBandCount()));
        if (o.contains("bands") && o.value("bands").isArray()) {
            const auto bands = o.value("bands").toArray();
            const int n = std::min<int>(bands.size(), ClientEq::kMaxBands);
            for (int i = 0; i < n; ++i) {
                const auto bo = bands.at(i).toObject();
                ClientEq::BandParams p = e->band(i);
                p.freqHz = static_cast<float>(jnum(bo, "freqHz", p.freqHz));
                p.gainDb = static_cast<float>(jnum(bo, "gainDb", p.gainDb));
                p.q      = static_cast<float>(jnum(bo, "q", p.q));
                p.type   = eqFilterTypeFromName(
                    jstr(bo, "type", eqFilterTypeName(p.type)));
                p.enabled = jbool(bo, "enabled", p.enabled);
                p.slopeDbPerOct = static_cast<int>(
                    jnum(bo, "slopeDbPerOct", p.slopeDbPerOct));
                e->setBand(i, p);
            }
        }
        e->setActiveBandCount(activeCount);
    }

    if (auto* c = engine->clientCompRx();
        c && rx.contains("comp") && rx.value("comp").isObject()) {
        const auto o = rx.value("comp").toObject();
        c->setEnabled(jbool(o, "enabled", c->isEnabled()));
        c->setThresholdDb(jnum(o, "thresholdDb", c->thresholdDb()));
        c->setRatio(jnum(o, "ratio", c->ratio()));
        c->setAttackMs(jnum(o, "attackMs", c->attackMs()));
        c->setReleaseMs(jnum(o, "releaseMs", c->releaseMs()));
        c->setKneeDb(jnum(o, "kneeDb", c->kneeDb()));
        c->setMakeupDb(jnum(o, "makeupDb", c->makeupDb()));
        c->setLimiterEnabled(jbool(o, "limiterEnabled", c->limiterEnabled()));
        c->setLimiterCeilingDb(jnum(o, "limiterCeilingDb",
                                    c->limiterCeilingDb()));
    }


    if (auto* t = engine->clientTubeRx();
        t && rx.contains("tube") && rx.value("tube").isObject()) {
        const auto o = rx.value("tube").toObject();
        t->setEnabled(jbool(o, "enabled", t->isEnabled()));
        t->setModel(tubeModelFromName(jstr(o, "model", tubeModelName(t->model()))));
        t->setDriveDb(jnum(o, "driveDb", t->driveDb()));
        t->setBiasAmount(jnum(o, "biasAmount", t->biasAmount()));
        t->setTone(jnum(o, "tone", t->tone()));
        t->setOutputGainDb(jnum(o, "outputGainDb", t->outputGainDb()));
        t->setDryWet(jnum(o, "dryWet", t->dryWet()));
        t->setEnvelopeAmount(jnum(o, "envelopeAmount", t->envelopeAmount()));
        t->setReleaseMs(jnum(o, "releaseMs", t->releaseMs()));
    }

    if (auto* p = engine->clientPuduRx();
        p && rx.contains("pudu") && rx.value("pudu").isObject()) {
        const auto o = rx.value("pudu").toObject();
        p->setEnabled(jbool(o, "enabled", p->isEnabled()));
        p->setMode(puduModeFromName(jstr(o, "mode", puduModeName(p->mode()))));
        p->setPooDriveDb(jnum(o, "pooDriveDb", p->pooDriveDb()));
        p->setPooTuneHz(jnum(o, "pooTuneHz", p->pooTuneHz()));
        p->setPooMix(jnum(o, "pooMix", p->pooMix()));
        p->setDooTuneHz(jnum(o, "dooTuneHz", p->dooTuneHz()));
        p->setDooHarmonicsDb(jnum(o, "dooHarmonicsDb", p->dooHarmonicsDb()));
        p->setDooMix(jnum(o, "dooMix", p->dooMix()));
    }

    // RX RN2 (#3054).  Only applies when the key is present — old
    // preset files leave RN2 untouched.  setRn2Enabled() handles
    // the NR cluster's mutual exclusion (turning RN2 on disables
    // NR2/NR4/BNR/DFNR/MNR) and the lazy RNNoise allocation.
    if (rx.contains("rn2")) {
        engine->setRn2Enabled(jbool(rx, "rn2",
                                    engine->rn2Enabled()));
    }

    // Persist what the setters above only put in memory, so the values
    // survive a restart. Only the RX modules are touched — with one honest
    // exception: saveClientEqSettings() writes both the Rx and Tx key
    // prefixes, so the TX EQ's current in-memory values are rewritten as they
    // already stand. Nothing changes, but it is not the clean RX-only write
    // the rest of this list is.
    engine->saveClientEqSettings();
    engine->saveClientGateRxSettings();
    engine->saveClientCompRxSettings();
    engine->saveClientTubeRxSettings();
    engine->saveClientPuduRxSettings();
    engine->saveClientRxChainOrder();
}

// Capture and apply for the TX half of a preset, shared with the AetherTX
// profile library (AetherTxProfiles). The TX modules sit at the top level of a
// channel-strip preset rather than under a key, so this returns them loose and
// capturePresetJson() merges them in.
QJsonObject ChannelStripPresets::captureTxJson(AudioEngine* engine)
{
    QJsonObject preset;
    if (!engine) return preset;
    // Chain order.
    {
        QJsonArray chain;
        for (auto s : engine->txChainStages()) {
            const QString n = stageEnumToName(s);
            if (!n.isEmpty()) chain.append(n);
        }
        preset["chain"] = chain;
    }

    // No "gate": AetherTX's gate is retired (RN2, "rn2" below, replaces it).

    // EQ.
    if (auto* e = engine->clientEqTx()) {
        QJsonObject o;
        o["enabled"]         = e->isEnabled();
        o["masterGain"]      = e->masterGain();
        o["filterFamily"]    = eqFilterFamilyName(e->filterFamily());
        o["activeBandCount"] = e->activeBandCount();
        QJsonArray bands;
        for (int i = 0; i < ClientEq::kMaxBands; ++i) {
            const auto b = e->band(i);
            QJsonObject bo;
            bo["freqHz"]        = b.freqHz;
            bo["gainDb"]        = b.gainDb;
            bo["q"]             = b.q;
            bo["type"]          = eqFilterTypeName(b.type);
            bo["enabled"]       = b.enabled;
            bo["slopeDbPerOct"] = b.slopeDbPerOct;
            bands.append(bo);
        }
        o["bands"] = bands;
        preset["eq"] = o;
    }

    // Comp.
    if (auto* c = engine->clientCompTx()) {
        QJsonObject o;
        o["version"]          = kCompVersion;
        o["enabled"]          = c->isEnabled();
        o["thresholdDb"]      = c->thresholdDb();
        o["ratio"]            = c->ratio();
        o["attackMs"]         = c->attackMs();
        o["releaseMs"]        = c->releaseMs();
        o["kneeDb"]           = c->kneeDb();
        o["makeupDb"]         = c->makeupDb();
        o["limiterEnabled"]   = c->limiterEnabled();
        o["limiterCeilingDb"] = c->limiterCeilingDb();
        o["driveDb"]            = c->driveDb();
        o["phaseRotatorStages"] = c->phaseRotatorStages();
        preset["comp"] = o;
    }

    // No "deess": AetherTX's de-esser is retired; an old profile's is ignored.

    // Tube.
    if (auto* t = engine->clientTubeTx()) {
        QJsonObject o;
        o["enabled"]        = t->isEnabled();
        o["model"]          = tubeModelName(t->model());
        o["driveDb"]        = t->driveDb();
        o["biasAmount"]     = t->biasAmount();
        o["tone"]           = t->tone();
        o["outputGainDb"]   = t->outputGainDb();
        o["dryWet"]         = t->dryWet();
        o["envelopeAmount"] = t->envelopeAmount();
        o["releaseMs"]      = t->releaseMs();
        preset["tube"] = o;
    }

    // Pudu.
    if (auto* p = engine->clientPuduTx()) {
        QJsonObject o;
        o["enabled"]        = p->isEnabled();
        o["mode"]           = puduModeName(p->mode());
        o["pooDriveDb"]     = p->pooDriveDb();
        o["pooTuneHz"]      = p->pooTuneHz();
        o["pooMix"]         = p->pooMix();
        o["dooTuneHz"]      = p->dooTuneHz();
        o["dooHarmonicsDb"] = p->dooHarmonicsDb();
        o["dooMix"]         = p->dooMix();
        preset["pudu"] = o;
    }

    // Reverb.
    if (auto* r = engine->clientReverbTx()) {
        QJsonObject o;
        o["enabled"]    = r->isEnabled();
        o["size"]       = r->size();
        o["decayS"]     = r->decayS();
        o["damping"]    = r->damping();
        o["preDelayMs"] = r->preDelayMs();
        o["mix"]        = r->mix();
        preset["reverb"] = o;
    }

    // AetherVoice: the same object as its settings key.
    if (auto* c = engine->clientClarityTx()) {
        preset["clarity"] = clientClarityToJson(*c);
    }

    // CFC: the same object as its settings key.
    if (auto* c = engine->clientCfcTx()) {
        preset["cfc"] = clientCfcToJson(*c);
    }

    // Multiband, likewise. Its solo is not in it.
    if (auto* m = engine->clientMultibandTx()) {
        preset["multiband"] = clientMultibandToJson(*m);
    }

    // RN2 mic pre-amp (#3054).  Sibling of the per-stage objects so a
    // future NR-cluster addition can extend `rn2` into an object —
    // today we only persist the enable bit because that is the entire
    // user-tunable surface for RN2 TX.  Old preset files without the
    // key leave RN2 state untouched on apply, matching the precedent
    // of the v0.9.8 `rx` block.
    preset["rn2"] = engine->rn2TxEnabled();

    // Final brickwall limiter (always present, not in user chain).
    // Test-tone state is intentionally NOT in presets — it's a
    // session-time setup tool, not a "voice mix" parameter.
    // Quindar tones (#2262) are likewise excluded: they're a PTT-time
    // stylistic choice, not voice-shaping, and preset recall shouldn't
    // silently start signing off everyone's transmissions.
    if (auto* lim = engine->clientFinalLimiterTx()) {
        QJsonObject o;
        o["enabled"]      = lim->isEnabled();
        o["ceilingDb"]    = lim->ceilingDb();
        o["lookaheadMs"]  = lim->lookaheadMs();
        o["outputTrimDb"] = lim->outputTrimDb();
        o["dcBlock"]      = lim->dcBlockEnabled();
        preset["finalLimiter"] = o;
    }


    return preset;
}

void ChannelStripPresets::applyTxJson(AudioEngine* engine, const QJsonObject& preset)
{
    if (!engine) return;
    // Chain order.
    if (preset.contains("chain") && preset.value("chain").isArray()) {
        QStringList names;
        for (const auto& v : preset.value("chain").toArray()) {
            names.append(v.toString());
        }
        const auto stages = AudioEngine::txChainFromNames(names);
        if (!stages.isEmpty()) engine->setTxChainStages(stages);
    }

    // A profile saved before the TX gate was retired may carry "gate". Its
    // settings have nowhere to go; when the profile does not say what RN2
    // should be, RN2 takes the gate's place, on or off, so loading the profile
    // still reproduces it.
    if (!preset.contains("rn2") && preset.value("gate").isObject()) {
        engine->setRn2TxEnabled(jbool(preset.value("gate").toObject(), "enabled", false));
    }

    // EQ.
    if (auto* e = engine->clientEqTx();
        e && preset.contains("eq") && preset.value("eq").isObject()) {
        const auto o = preset.value("eq").toObject();
        e->setEnabled(jbool(o, "enabled", e->isEnabled()));
        e->setMasterGain(static_cast<float>(jnum(o, "masterGain", e->masterGain())));
        e->setFilterFamily(eqFilterFamilyFromName(
            jstr(o, "filterFamily", eqFilterFamilyName(e->filterFamily()))));
        const int activeCount = static_cast<int>(jnum(o, "activeBandCount",
                                                       e->activeBandCount()));
        if (o.contains("bands") && o.value("bands").isArray()) {
            const auto bands = o.value("bands").toArray();
            const int n = std::min<int>(bands.size(), ClientEq::kMaxBands);
            for (int i = 0; i < n; ++i) {
                const auto bo = bands.at(i).toObject();
                ClientEq::BandParams p = e->band(i);
                p.freqHz = static_cast<float>(jnum(bo, "freqHz", p.freqHz));
                p.gainDb = static_cast<float>(jnum(bo, "gainDb", p.gainDb));
                p.q      = static_cast<float>(jnum(bo, "q", p.q));
                p.type   = eqFilterTypeFromName(
                    jstr(bo, "type", eqFilterTypeName(p.type)));
                p.enabled = jbool(bo, "enabled", p.enabled);
                p.slopeDbPerOct = static_cast<int>(
                    jnum(bo, "slopeDbPerOct", p.slopeDbPerOct));
                e->setBand(i, p);
            }
        }
        e->setActiveBandCount(activeCount);
    }

    // Comp.
    if (auto* c = engine->clientCompTx();
        c && preset.contains("comp") && preset.value("comp").isObject()) {
        const auto o = compWithItsSound(preset.value("comp").toObject());
        c->setEnabled(jbool(o, "enabled", c->isEnabled()));
        c->setThresholdDb(jnum(o, "thresholdDb", c->thresholdDb()));
        c->setRatio(jnum(o, "ratio", c->ratio()));
        c->setAttackMs(jnum(o, "attackMs", c->attackMs()));
        c->setReleaseMs(jnum(o, "releaseMs", c->releaseMs()));
        c->setKneeDb(jnum(o, "kneeDb", c->kneeDb()));
        c->setMakeupDb(jnum(o, "makeupDb", c->makeupDb()));
        c->setLimiterEnabled(jbool(o, "limiterEnabled", c->limiterEnabled()));
        c->setLimiterCeilingDb(jnum(o, "limiterCeilingDb",
                                    c->limiterCeilingDb()));
        c->setDriveDb(static_cast<float>(
            std::clamp(jnum(o, "driveDb", c->driveDb()), 0.0, 18.0)));
        c->setPhaseRotatorStages(static_cast<int>(std::clamp(
            jnum(o, "phaseRotatorStages", c->phaseRotatorStages()),
            0.0, 6.0)));
    }

    // Tube.
    if (auto* t = engine->clientTubeTx();
        t && preset.contains("tube") && preset.value("tube").isObject()) {
        const auto o = preset.value("tube").toObject();
        t->setEnabled(jbool(o, "enabled", t->isEnabled()));
        t->setModel(tubeModelFromName(jstr(o, "model", tubeModelName(t->model()))));
        t->setDriveDb(jnum(o, "driveDb", t->driveDb()));
        t->setBiasAmount(jnum(o, "biasAmount", t->biasAmount()));
        t->setTone(jnum(o, "tone", t->tone()));
        t->setOutputGainDb(jnum(o, "outputGainDb", t->outputGainDb()));
        t->setDryWet(jnum(o, "dryWet", t->dryWet()));
        t->setEnvelopeAmount(jnum(o, "envelopeAmount", t->envelopeAmount()));
        t->setReleaseMs(jnum(o, "releaseMs", t->releaseMs()));
    }

    // Pudu.
    if (auto* p = engine->clientPuduTx();
        p && preset.contains("pudu") && preset.value("pudu").isObject()) {
        const auto o = preset.value("pudu").toObject();
        p->setEnabled(jbool(o, "enabled", p->isEnabled()));
        p->setMode(puduModeFromName(jstr(o, "mode", puduModeName(p->mode()))));
        p->setPooDriveDb(jnum(o, "pooDriveDb", p->pooDriveDb()));
        p->setPooTuneHz(jnum(o, "pooTuneHz", p->pooTuneHz()));
        p->setPooMix(jnum(o, "pooMix", p->pooMix()));
        p->setDooTuneHz(jnum(o, "dooTuneHz", p->dooTuneHz()));
        p->setDooHarmonicsDb(jnum(o, "dooHarmonicsDb", p->dooHarmonicsDb()));
        p->setDooMix(jnum(o, "dooMix", p->dooMix()));
    }

    // Reverb.
    if (auto* r = engine->clientReverbTx();
        r && preset.contains("reverb") && preset.value("reverb").isObject()) {
        const auto o = preset.value("reverb").toObject();
        r->setEnabled(jbool(o, "enabled", r->isEnabled()));
        r->setSize(jnum(o, "size", r->size()));
        r->setDecayS(jnum(o, "decayS", r->decayS()));
        r->setDamping(jnum(o, "damping", r->damping()));
        r->setPreDelayMs(jnum(o, "preDelayMs", r->preDelayMs()));
        r->setMix(jnum(o, "mix", r->mix()));
    }

    // CFC.
    if (auto* c = engine->clientCfcTx();
        c && preset.contains("cfc") && preset.value("cfc").isObject()) {
        applyClientCfcJson(*c, preset.value("cfc").toObject());
    }

    // Multiband. Any profile ends a solo.
    if (auto* m = engine->clientMultibandTx()) {
        applyClientMultibandJson(*m, preset.value("multiband").toObject());
    }

    // Final brickwall limiter.
    if (auto* lim = engine->clientFinalLimiterTx();
        lim && preset.contains("finalLimiter")
            && preset.value("finalLimiter").isObject()) {
        const auto o = preset.value("finalLimiter").toObject();
        lim->setEnabled(jbool(o, "enabled", lim->isEnabled()));
        lim->setCeilingDb(jnum(o, "ceilingDb", lim->ceilingDb()));
        lim->setLookaheadMs(jnum(o, "lookaheadMs", lim->lookaheadMs()));
        lim->setOutputTrimDb(jnum(o, "outputTrimDb", lim->outputTrimDb()));
        lim->setDcBlockEnabled(jbool(o, "dcBlock", lim->dcBlockEnabled()));
    }

    // AetherVoice. A profile saved without it leaves it as it is, as with rn2.
    if (auto* c = engine->clientClarityTx()) {
        applyClientClarityJson(*c, preset.value("clarity").toObject());
    }

    // RN2 mic pre-amp (#3054).  Only applies the key when present —
    // old preset files without `rn2` leave the engine's current RN2
    // state untouched (the v0.9.8 `rx` block uses the same convention).
    // setRn2TxEnabled() routes through the lazy-alloc + persistence
    // path so AppSettings stays in sync with the preset.
    if (preset.contains("rn2")) {
        engine->setRn2TxEnabled(jbool(preset, "rn2",
                                        engine->rn2TxEnabled()));
    }


    // Persist what the setters above only put in memory. TX only: a caller
    // applying just this half must not write the RX modules back out.
    engine->saveClientEqSettings();
    engine->saveClientCompSettings();
    engine->saveClientTubeSettings();
    engine->saveClientPuduSettings();
    engine->saveClientReverbSettings();
    engine->saveClientClaritySettings();
    engine->saveClientCfcSettings();
    engine->saveClientMultibandSettings();
    engine->saveClientFinalLimiterSettings();
}

} // namespace AetherSDR

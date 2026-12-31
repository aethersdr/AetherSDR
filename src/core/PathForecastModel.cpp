#include "PathForecastModel.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <span>

namespace AetherSDR {

namespace {

constexpr char kMagic[] = "PFT1";
constexpr qint64 kPreambleBytes = 8;
constexpr qint64 kMaxFileBytes = 64 * 1024 * 1024;
constexpr qint64 kMaxHeaderBytes = 1024 * 1024;
// Trained leaves are far smaller. The limit keeps every sum inside float range,
// so no infinity and no NaN can come out of a model.
constexpr float kMaxLeaf = 1.0e6f;

constexpr std::array<const char*, PathForecastInput::Count> kInputNames{
    "freq", "dist", "hops", "el_tx", "el_rx", "el_mid", "el_a", "el_b", "el_min",
    "el_max", "el_mean", "dayfrac", "el_mid3", "el_mid1", "el_tx3", "el_rx3",
    "ml_max", "ml_mid", "ml_tx", "ml_rx", "midlat", "ssin", "scos", "hemi",
    "az_e", "az_n", "f107", "ap24", "ap3", "pwr",
    "p0", "s0", "lead", "n_air", "span",
    "lr_path_f", "lr_pband_f", "lr_slot_f", "a1_f", "r1_f", "eb_f", "avg_f",
    "r0", "o_path", "o_pband", "pbrate", "lr_band_f", "lr_all_f",
    "lr_path_r", "lr_pband_r", "lr_slot_r", "a1_r", "r1_r", "eb_r", "avg_r",
    "lr_band_r", "lr_all_r",
    "now_band24", "now_all24", "now_path24", "now_pany24",
    "now_band6", "now_all6", "now_path6", "now_pany6",
    "now_band3", "now_all3", "now_path3", "now_pany3",
    "near_lr1", "near_lr3", "near_lr24", "age_air", "age_heard", "heard_last",
    "age_any", "up_ub", "upn_ub", "up_ua", "upn_ua", "up_uh", "upn_uh", "ubfr",
    "h1", "daysh", "dayfr", "g_st", "g_band", "g_path", "g_pband", "g_slot",
    "g_n", "g_nb", "sexp", "k_st", "k_band", "k_day"};

constexpr std::array<const char*, PathForecastInput::ReachCount> kReachNames{
    "sun_sine", "sun_sine_minus3h", "sun_sine_plus3h", "lat", "lon", "freq",
    "pwr", "f107", "ap24", "ssin", "scos"};

struct PartSpec {
    const char* name;
    std::span<const char* const> inputs;  // names the part may use
};

constexpr std::span<const char* const> kAllInputs{kInputNames};
constexpr std::span<const char* const> kPathInputs =
    kAllInputs.first(PathForecastInput::PathInputCount);

// In PathForecastModel::Part order.
constexpr std::array<PartSpec, PathForecastModel::PartCount> kParts{{
    {"ch", kPathInputs},
    {"sg", kPathInputs},
    {"re", std::span<const char* const>{kReachNames}},
    {"one_open", kAllInputs},
    {"one_snr", kAllInputs},
}};

struct ArraySpec {
    const char* name;
    const char* type;
    int bytes;
};
enum ArrayIndex { Root, Leaf0, Feature, Threshold, Left, Right, Leaf, ArrayCount };
constexpr std::array<ArraySpec, ArrayCount> kArrays{{
    {"root", "<i4", 4}, {"leaf0", "<i4", 4}, {"feat", "|u1", 1}, {"thr", "<f4", 4},
    {"left", "<i2", 2}, {"right", "<i2", 2}, {"leaf", "<f4", 4},
}};

template <typename T>
T valueAt(const char* data, qint64 index)
{
    return qFromLittleEndian<T>(data + index * qint64{sizeof(T)});
}

float floatAt(const char* data, qint64 index)
{
    const quint32 bits = valueAt<quint32>(data, index);
    float value = 0.0f;
    static_assert(sizeof(value) == sizeof(bits));
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

// Position of each of the file's inputs in `known`; empty if one is unknown,
// repeated or not text.
std::vector<quint16> mapInputs(const QJsonValue& names, std::span<const char* const> known)
{
    std::vector<quint16> positions;
    const QJsonArray list = names.toArray();
    for (const QJsonValue& name : list) {
        const QString text = name.toString();
        const auto it = std::ranges::find_if(known, [&text](const char* candidate) {
            return text == QLatin1String(candidate);
        });
        const quint16 slot = static_cast<quint16>(std::distance(known.begin(), it));
        if (it == known.end() || std::ranges::find(positions, slot) != positions.end()) {
            return {};
        }
        positions.push_back(slot);
    }
    return positions;
}

} // namespace

const char* PathForecastModel::inputName(int index)
{
    return index >= 0 && index < PathForecastInput::Count ? kInputNames[index] : "";
}

std::shared_ptr<const PathForecastModel> PathForecastModel::fromFile(const QString& path,
                                                                     QString* error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) {
            *error = file.errorString();
        }
        return nullptr;
    }
    return fromBytes(file.read(kMaxFileBytes + 1), error);
}

std::shared_ptr<const PathForecastModel> PathForecastModel::fromBytes(
    const QByteArray& bytes, QString* error)
{
    const auto fail = [error](const QString& reason) {
        if (error) {
            *error = reason;
        }
        return std::shared_ptr<const PathForecastModel>();
    };

    if (bytes.size() < kPreambleBytes || bytes.size() > kMaxFileBytes
        || !bytes.startsWith(kMagic)) {
        return fail(QStringLiteral("not a path forecast weights file"));
    }
    const qint64 headerBytes = valueAt<quint32>(bytes.constData(), 1);
    if (headerBytes > kMaxHeaderBytes || headerBytes > bytes.size() - kPreambleBytes) {
        return fail(QStringLiteral("invalid weights header size"));
    }
    const QJsonDocument document =
        QJsonDocument::fromJson(bytes.sliced(kPreambleBytes, headerBytes));
    const QJsonObject models = document.object().value(QLatin1String("models")).toObject();
    const QJsonObject inputs = document.object().value(QLatin1String("inputs")).toObject();
    if (models.isEmpty() || models.keys() != inputs.keys()) {
        return fail(QStringLiteral("invalid weights header"));
    }
    if (models.size() != PartCount) {
        return fail(QStringLiteral("wrong set of models in the weights file"));
    }

    const std::shared_ptr<PathForecastModel> model(new PathForecastModel);
    qint64 offset = kPreambleBytes + headerBytes;
    // The body holds the models sorted by name, which is QJsonObject's order.
    for (auto entry = models.begin(); entry != models.end(); ++entry) {
        const QString name = entry.key();
        const auto failModel = [&](const char* reason) {
            return fail(QStringLiteral("model %1: %2").arg(name, QLatin1String(reason)));
        };
        const auto part = std::ranges::find_if(kParts, [&name](const PartSpec& spec) {
            return name == QLatin1String(spec.name);
        });
        if (part == kParts.end()) {
            return failModel("unexpected model");
        }
        const std::vector<quint16> positions = mapInputs(inputs.value(name), part->inputs);
        if (positions.empty()) {
            return failModel("unexpected input names");
        }

        const QJsonArray arrays = entry.value().toArray();
        if (arrays.size() != ArrayCount) {
            return failModel("wrong set of arrays");
        }
        std::array<const char*, ArrayCount> data{};
        std::array<qint64, ArrayCount> count{};
        for (int i = 0; i < ArrayCount; ++i) {
            const QJsonArray declared = arrays.at(i).toArray();
            const qint64 items = declared.at(2).toInteger(-1);
            if (declared.size() != 3 || declared.at(0).toString() != QLatin1String(kArrays[i].name)
                || declared.at(1).toString() != QLatin1String(kArrays[i].type)) {
                return failModel("wrong array name or type");
            }
            if (items < 1 || items > (bytes.size() - offset) / kArrays[i].bytes) {
                return failModel("array does not fit in the file");
            }
            data[i] = bytes.constData() + offset;
            count[i] = items;
            offset += items * kArrays[i].bytes;
        }
        const qint64 treeCount = count[Root];
        const qint64 nodeCount = count[Feature];
        const qint64 leafCount = count[Leaf];
        if (count[Leaf0] != treeCount || count[Threshold] != nodeCount
            || count[Left] != nodeCount || count[Right] != nodeCount) {
            return failModel("array sizes do not agree");
        }

        Ensemble& ensemble = model->m_parts[std::distance(kParts.begin(), part)];
        ensemble.leaves.resize(leafCount);
        for (qint64 i = 0; i < leafCount; ++i) {
            const float value = floatAt(data[Leaf], i);
            if (!(std::abs(value) <= kMaxLeaf)) {  // also NaN
                return failModel("invalid leaf value");
            }
            ensemble.leaves[i] = value;
        }
        ensemble.trees.resize(treeCount);
        ensemble.nodes.resize(nodeCount);
        for (qint64 t = 0; t < treeCount; ++t) {
            // Trees follow one another without gaps.
            const bool last = t + 1 == treeCount;
            const qint64 firstNode = valueAt<qint32>(data[Root], t);
            const qint64 firstLeaf = valueAt<qint32>(data[Leaf0], t);
            const qint64 endNode = last ? nodeCount : valueAt<qint32>(data[Root], t + 1);
            const qint64 endLeaf = last ? leafCount : valueAt<qint32>(data[Leaf0], t + 1);
            if ((t == 0 && (firstNode != 0 || firstLeaf != 0)) || endNode <= firstNode
                || endNode > nodeCount || endLeaf <= firstLeaf || endLeaf > leafCount) {
                return failModel("invalid tree start");
            }
            ensemble.trees[t] = {static_cast<qint32>(firstNode),
                                 static_cast<qint32>(firstLeaf)};
            for (qint64 i = firstNode; i < endNode; ++i) {
                const int input = valueAt<quint8>(data[Feature], i);
                Node& node = ensemble.nodes[i];
                node.threshold = floatAt(data[Threshold], i);
                node.left = valueAt<qint16>(data[Left], i);
                node.right = valueAt<qint16>(data[Right], i);
                // Children always follow their parent, so every walk ends.
                const auto linkOk = [&](qint64 link) {
                    return link < 0 ? ~link < endLeaf - firstLeaf
                                    : link > i - firstNode && link < endNode - firstNode;
                };
                if (input >= static_cast<int>(positions.size())
                    || !std::isfinite(node.threshold) || !linkOk(node.left)
                    || !linkOk(node.right)) {
                    return failModel("invalid tree node");
                }
                node.input = positions[input];
            }
        }
    }
    if (offset != bytes.size()) {
        return fail(QStringLiteral("the weights file has trailing data"));
    }
    return model;
}

double PathForecastModel::score(Part part, const float* inputs) const
{
    const Ensemble& ensemble = m_parts[part];
    double sum = 0.0;
    for (const Tree& tree : ensemble.trees) {
        const Node* nodes = ensemble.nodes.data() + tree.firstNode;
        int index = 0;
        do {
            const Node& node = nodes[index];
            index = inputs[node.input] <= node.threshold ? node.left : node.right;
        } while (index >= 0);
        sum += ensemble.leaves[tree.firstLeaf + ~index];
    }
    return sum;
}

} // namespace AetherSDR

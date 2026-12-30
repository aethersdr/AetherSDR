#pragma once

#include <QByteArray>
#include <QString>

#include <array>
#include <memory>
#include <vector>

namespace AetherSDR {

// Inputs of the path forecast's trees, in the order of kPathForecastInputNames.
// Definitions: tools/path_forecast/feats.py.
namespace PathForecastInput {
enum Index {
    // Path, sun, season and field. The climatology models see only these.
    Freq, Dist, Hops, ElTx, ElRx, ElMid, ElA, ElB, ElMin, ElMax, ElMean, DayFrac,
    ElMid3, ElMid1, ElTx3, ElRx3, MlMax, MlMid, MlTx, MlRx, MidLat, SSin, SCos,
    Hemi, AzE, AzN, F107, Ap24, Ap3, Power,
    PathInputCount,
    // The operator's own history.
    P0 = PathInputCount, S0, Lead, NAir, Span,
    LrPathF, LrPbandF, LrSlotF, A1F, R1F, EbF, AvgF, R0, OPath, OPband, PbRate,
    LrBandF, LrAllF,
    LrPathR, LrPbandR, LrSlotR, A1R, R1R, EbR, AvgR, LrBandR, LrAllR,
    NowBand24, NowAll24, NowPath24, NowPany24,
    NowBand6, NowAll6, NowPath6, NowPany6,
    NowBand3, NowAll3, NowPath3, NowPany3,
    NearLr1, NearLr3, NearLr24, AgeAir, AgeHeard, HeardLast, AgeAny,
    UpUb, UpnUb, UpUa, UpnUa, UpUh, UpnUh, UbFr, H1, DaysH, DayFr,
    GSt, GBand, GPath, GPband, GSlot, GN, GNb, SExp, KSt, KBand, KDay,
    Count
};

// Inputs of the expected number of listeners. Its frequency is a band key
// (3, 5, 7, ... 28), not MHz.
enum ReachIndex {
    SunSine, SunSineMinus3h, SunSinePlus3h, ReachLat, ReachLon, ReachFreqKey,
    ReachPower, ReachF107, ReachAp24, ReachSSin, ReachSCos,
    ReachCount
};
} // namespace PathForecastInput

// The gradient-boosted trees of the path forecast. PathForecast computes their
// inputs. Immutable once loaded, so const methods may run on any thread.
class PathForecastModel {
public:
    enum Part {
        Chance,       // logit of the chance without any history
        Signal,       // best SNR of an open hour without any history, dB
        Reach,        // log(1 + stations reporting the operator)
        OwnChance,    // logit of the chance, given the operator's own reports
        OwnSignal,    // median SNR of the hour in dB, given the same
        PartCount
    };

    // File layout: tools/path_forecast/export_weights.py. The layout has no
    // checksum: a resource should be pinned by its hash.
    static std::shared_ptr<const PathForecastModel> fromBytes(const QByteArray& bytes,
                                                              QString* error = nullptr);
    static std::shared_ptr<const PathForecastModel> fromFile(const QString& path,
                                                             QString* error = nullptr);

    // Name of a PathForecastInput::Index in the weights file.
    static const char* inputName(int index);

    // Raw score. `inputs` holds PathForecastInput::ReachCount values for Reach,
    // PathInputCount for Chance and Signal, and Count for the others. No NaN.
    double score(Part part, const float* inputs) const;

private:
    struct Node {
        float threshold{0.0f};  // left when input <= threshold
        quint16 input{0};
        qint16 left{0};  // offset in the tree; negative: leaf ~n
        qint16 right{0};
    };
    struct Tree {
        qint32 firstNode{0};
        qint32 firstLeaf{0};
    };
    struct Ensemble {
        std::vector<Tree> trees;
        std::vector<Node> nodes;
        std::vector<float> leaves;
    };

    PathForecastModel() = default;

    std::array<Ensemble, PartCount> m_parts;
};

} // namespace AetherSDR

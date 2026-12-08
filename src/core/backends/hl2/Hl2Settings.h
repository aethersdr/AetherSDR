#pragma once

class QJsonObject;

namespace AetherSDR {

class Hl2Settings {
public:
    static double spanMhz();
    static void setSpanMhz(double mhz);

    static bool lowBandwidth();

    static constexpr int kCwEdgeLeadMinMs = 0;
    static constexpr int kCwEdgeLeadMaxMs = 100;
    static constexpr int kCwEdgeLeadDefaultMs = 40;
    static constexpr int clampCwEdgeLeadMs(int ms) noexcept
    {
        return ms < kCwEdgeLeadMinMs ? kCwEdgeLeadMinMs
                                     : (ms > kCwEdgeLeadMaxMs ? kCwEdgeLeadMaxMs : ms);
    }
    static int cwEdgeLeadMs();
    static int setCwEdgeLeadMs(int ms);

private:
    static QJsonObject readObj();
};

}

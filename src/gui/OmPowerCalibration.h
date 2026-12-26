#pragma once

#include <array>
#include <cmath>
#include <optional>
#include <utility>
#include <vector>
#include <charconv>
#include <string>
#include <string_view>
#include <system_error>

namespace AetherSDR::OmPowerCalibration {
// Empirical ON8AJ PowerMaster reference, not a manufacturer calibration.
inline constexpr std::array<std::pair<int, int>, 27> reference3500{{
    {0,0},{7,24},{8,29},{12,59},{16,87},{19,119},{24,187},{28,250},
    {32,322},{36,396},{40,478},{44,572},{45,610},{49,711},{51,775},
    {53,834},{57,981},{60,1107},{64,1270},{68,1425},{70,1550},
    {75,1755},{76,1941},{80,2100},{85,2267},{89,2456},{92,2700}
}};
using Points = std::vector<std::pair<int,int>>;
inline Points defaults(int model) {
    if (model == 3500) return Points(reference3500.begin(), reference3500.end());
    return {};
}
inline bool valid(const Points& p) {
    if (p.empty()) return true; // explicitly uncalibrated
    if (p.size() < 2 || p.size() > 128 || p.front() != std::make_pair(0,0)) return false;
    for (std::size_t i=0; i<p.size(); ++i) {
        if (p[i].first < 0 || p[i].first > 127 || p[i].second < 0 || p[i].second > 10000) return false;
        if (i && (p[i].first <= p[i-1].first || p[i].second < p[i-1].second)) return false;
    }
    return true;
}
struct Reading { int watts; bool extrapolated; };
inline std::optional<Reading> convert(int raw, const Points& p) {
    if (raw < 0 || raw > 127 || p.empty() || !valid(p)) return std::nullopt;
    std::size_t i=1;
    while (i < p.size()-1 && raw > p[i].first) ++i;
    const auto [x0,y0]=p[i-1]; const auto [x1,y1]=p[i];
    return Reading{int(std::lround(y0+double(raw-x0)*(y1-y0)/(x1-x0))), raw>p.back().first};
}
inline std::optional<Reading> convert(int raw, int model) {
    return convert(raw, defaults(model));
}

// Calibration CSV is model-tagged and locale-independent. Export two columns
// for spreadsheet use; accept the earlier three-field model header as well.
inline std::string csvHeader(int model, char separator, bool legacy) {
    const std::string name = "OM" + std::to_string(model) + "A";
    if (legacy) return name + separator + "RAW" + separator + "W";
    return "RAW (" + name + ")" + separator + "Power (W)";
}
inline std::string_view csvTrim(std::string_view value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    return value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
}
inline bool csvInteger(std::string_view value, int& number) {
    value = csvTrim(value);
    if (value.empty()) return false;
    const auto end = value.data() + value.size();
    const auto result = std::from_chars(value.data(), end, number);
    return result.ec == std::errc{} && result.ptr == end;
}
inline std::optional<Points> parseCsv(std::string_view input, int model) {
    if ((model != 3500 && model != 2500) || input.size() > 32768) return std::nullopt;
    if (input.size() >= 3 && input.substr(0, 3) == "\xef\xbb\xbf") input.remove_prefix(3);
    auto line = [&input]() {
        const auto pos = input.find('\n');
        const auto result = csvTrim(input.substr(0, pos));
        if (pos == std::string_view::npos) input = {};
        else input.remove_prefix(pos + 1);
        return result;
    };
    const auto header = line();
    char separator = 0;
    for (char candidate : {';', ','}) {
        if (header == csvHeader(model, candidate, false) || header == csvHeader(model, candidate, true)) {
            separator = candidate; break;
        }
    }
    if (!separator) return std::nullopt;
    Points points;
    while (!input.empty()) {
        const auto row = line();
        if (row.empty()) continue;
        const auto pos = row.find(separator);
        int raw = 0, watts = 0;
        if (pos == std::string_view::npos || points.size() >= 128 ||
            !csvInteger(row.substr(0, pos), raw) || !csvInteger(row.substr(pos + 1), watts)) return std::nullopt;
        points.emplace_back(raw, watts);
    }
    if (!valid(points)) return std::nullopt;
    return points;
}
inline std::string exportCsv(const Points& points, int model) {
    if ((model != 3500 && model != 2500) || !valid(points)) return {};
    std::string data = "\xef\xbb\xbf" + csvHeader(model, ';', false) + "\r\n";
    for (const auto& [raw, watts] : points)
        data += std::to_string(raw) + ';' + std::to_string(watts) + "\r\n";
    return data;
}

} // namespace AetherSDR::OmPowerCalibration

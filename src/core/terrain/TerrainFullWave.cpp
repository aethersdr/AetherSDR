// The full-wave method is ported from LU5DX Terrain Analyzer (engine.js),
// https://github.com/LU5DX/lu5dx-terrain-analyzer
// Copyright (C) 2026 LU5DX
// SPDX-License-Identifier: GPL-3.0-or-later
// Changed for AetherSDR in 2027: rewritten in C++, one kind of ground only,
// several sources in one march, each with its own complex pattern.

#include "core/terrain/TerrainFullWave.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <complex>
#include <cstddef>
#include <numbers>

namespace AetherSDR {
namespace {

using Complex = std::complex<double>;

constexpr double kPi = std::numbers::pi;
constexpr double kRadPerDeg = kPi / 180.0;
constexpr double kMetersPerFoot = 0.3048;
constexpr double kLightMMhz = 299.792458;
// 4/3 of the Earth's radius, the usual allowance for refraction.
constexpr double kEffectiveEarthRadiusM = 6371000.0 * 4.0 / 3.0;
// The source carries nothing steeper than this, fading out between the two.
constexpr double kSourceFullRad = 42.0 * kRadPerDeg;
constexpr double kSourceNoneRad = 50.0 * kRadPerDeg;
// Share of the height window that absorbs, so nothing returns from its top.
constexpr double kAbsorbingShare = 0.25;

// std::complex's own product checks for NaN, which is slow in the march.
inline Complex mul(const Complex& a, const Complex& b)
{
    return {a.real() * b.real() - a.imag() * b.imag(), a.real() * b.imag() + a.imag() * b.real()};
}

class Fft {
public:
    explicit Fft(std::size_t size)
        : m_reversed(size)
        , m_twiddle(size / 2)
    {
        for (std::size_t i = 1; i < size; ++i) {
            m_reversed[i] = (m_reversed[i / 2] / 2) | ((i & 1) != 0 ? size / 2 : 0);
        }
        for (std::size_t i = 0; i < size / 2; ++i) {
            m_twiddle[i] = std::polar(1.0, -2.0 * kPi * static_cast<double>(i)
                                               / static_cast<double>(size));
        }
    }

    void transform(std::vector<Complex>& data) const
    {
        const std::size_t size = m_reversed.size();
        for (std::size_t i = 0; i < size; ++i) {
            if (m_reversed[i] > i) {
                std::swap(data[i], data[m_reversed[i]]);
            }
        }
        for (std::size_t length = 2; length <= size; length *= 2) {
            const std::size_t half = length / 2;
            const std::size_t stride = size / length;
            for (std::size_t start = 0; start < size; start += length) {
                for (std::size_t j = 0; j < half; ++j) {
                    Complex& low = data[start + j];
                    Complex& high = data[start + j + half];
                    const Complex turned = mul(high, m_twiddle[j * stride]);
                    high = low - turned;
                    low += turned;
                }
            }
        }
    }

private:
    std::vector<std::size_t> m_reversed;
    std::vector<Complex> m_twiddle;
};

class March {
public:
    March(const FullWaveRequest& request, const std::atomic<bool>* cancelled)
        : m_request(request)
        , m_cancelled(cancelled)
        , m_lambda(kLightMMhz / request.frequencyMhz)
        , m_k(2.0 * kPi / m_lambda)
        , m_dz(m_lambda / 8.0)
    {
        layGround();
        planReadings();
    }

    std::optional<std::vector<double>> run()
    {
        const std::size_t m = m_cells;
        const Fft fft(2 * m);
        m_fft = &fft;
        m_work.assign(2 * m, {});
        m_u.assign(m + 1, {});
        m_w.assign(m - 1, {});
        setBoundary();
        setSource();

        const auto absorbing = static_cast<std::size_t>(static_cast<double>(m - 1)
                                                        * kAbsorbingShare);
        std::vector<double> fade(absorbing);
        for (std::size_t j = 0; j < absorbing; ++j) {
            fade[j] = std::pow(
                std::cos(0.5 * kPi * static_cast<double>(j) / static_cast<double>(absorbing)), 2);
        }

        m_field.assign(m_request.anglesDegrees.size(), 0.0);
        int level = 0;
        for (std::size_t step = 1; step < m_ground.size(); ++step) {
            if (m_cancelled != nullptr && m_cancelled->load(std::memory_order_relaxed)) {
                return std::nullopt;
            }
            advance();
            for (std::size_t j = 0; j < absorbing; ++j) {
                m_u[m + 1 - absorbing + j] *= fade[j];
            }
            shiftGround(m_level[step] - level);
            level = m_level[step];
            read(step);
        }
        return m_field;
    }

private:
    // Ground height under each step of half a wavelength. Beyond the last
    // point it runs on level.
    void layGround()
    {
        const std::vector<TerrainPoint>& profile = m_request.profile;
        const auto x = [&](std::size_t i) { return profile[i].distanceFt * kMetersPerFoot; };
        const auto z = [&](std::size_t i) {
            const double drop = m_request.earthCurvature
                ? x(i) * x(i) / (2.0 * kEffectiveEarthRadiusM) : 0.0;
            return profile[i].heightFt * kMetersPerFoot - drop;
        };
        m_length = std::max(x(profile.size() - 1), 20.0 * m_lambda);
        const auto steps = static_cast<std::size_t>(std::ceil(m_length / (0.5 * m_lambda)));
        m_dx = m_length / static_cast<double>(steps);
        m_ground.resize(steps + 1);
        m_level.resize(steps + 1);
        std::size_t segment = 0;
        for (std::size_t i = 0; i <= steps; ++i) {
            const double at = static_cast<double>(i) * m_dx;
            while (segment + 2 < profile.size() && x(segment + 1) < at) {
                ++segment;
            }
            const double share = std::min(1.0, (at - x(segment)) / (x(segment + 1) - x(segment)));
            m_ground[i] = z(segment) + (z(segment + 1) - z(segment)) * share;
            m_level[i] = static_cast<int>(std::lround((m_ground[i] - m_ground[0]) / m_dz));
        }
    }

    // Elevation of the highest ground ahead of each step, in degrees.
    std::vector<double> horizons() const
    {
        std::vector<double> horizon(m_ground.size());
        std::vector<std::size_t> hull;
        for (std::size_t i = m_ground.size(); i-- > 0;) {
            while (hull.size() >= 2) {
                const std::size_t a = hull.back();
                const std::size_t b = hull[hull.size() - 2];
                if ((m_ground[a] - m_ground[i]) * static_cast<double>(b - i)
                    > (m_ground[b] - m_ground[i]) * static_cast<double>(a - i)) {
                    break;
                }
                hull.pop_back();
            }
            if (!hull.empty()) {
                const double angle = std::atan2(m_ground[hull.back()] - m_ground[i],
                                                static_cast<double>(hull.back() - i) * m_dx);
                horizon[i] = std::max(0.0, angle / kRadPerDeg);
            }
            hull.push_back(i);
        }
        return horizon;
    }

    // Chooses the height of the window and the step where each angle is read:
    // the last one where its part of the field is below the absorbing top. A
    // steep angle may be read early only once it is clear of the ground ahead.
    void planReadings()
    {
        constexpr double kFresnelZones = 4.0;
        constexpr double kReferenceM = 100.0;
        constexpr double kClearDegrees = 2.0;
        const std::vector<double>& angles = m_request.anglesDegrees;
        const std::vector<double> horizon = horizons();
        const auto [low, high] = std::ranges::minmax_element(m_ground);
        const double first = m_ground[0];
        const std::size_t last = m_ground.size() - 1;
        const double margin = 4.0 * m_lambda;
        double tallest = 0.0;
        for (const FullWaveSource& source : m_request.sources) {
            tallest = std::max(tallest, source.heightFt * kMetersPerFoot);
        }
        const double reference = std::max(kReferenceM, tallest);
        const double whole = reference
            + m_length * std::tan(*std::ranges::max_element(angles) * kRadPerDeg)
            + 2.0 * kFresnelZones * std::sqrt(m_lambda * m_length) + (first - *low) + margin;
        double window = std::max(reference + margin + (*high - *low), 40.0 * m_lambda);

        m_readStep.assign(angles.size(), last);
        for (;;) {
            bool clear = true;
            for (std::size_t a = 0; a < angles.size() && clear; ++a) {
                const double slope = std::tan(angles[a] * kRadPerDeg);
                const double spread = kFresnelZones * std::pow(1.0 + slope * slope, 0.75);
                std::size_t i = last;
                for (; i > 0; --i) {
                    const double x = static_cast<double>(i) * m_dx;
                    if (reference + x * slope + (first - m_ground[i]) + margin
                            + spread * std::sqrt(m_lambda * x) <= window) {
                        break;
                    }
                }
                m_readStep[a] = i;
                if (i < last && (horizon[i] + kClearDegrees > angles[a]
                                 || static_cast<double>(i) * m_dx < 3.0 * reference / slope)) {
                    clear = false;
                }
            }
            if (clear) {
                break;
            }
            if (window >= whole) {
                std::ranges::fill(m_readStep, last);
                break;
            }
            window = std::min(whole, window * 1.25);
        }
        const double cells = window / m_dz / (1.0 - kAbsorbingShare) + 2.0;
        m_cells = std::bit_ceil(std::max<std::size_t>(256, static_cast<std::size_t>(
                                                              std::ceil(cells))));
    }

    // The ground as du/dz + alpha u = 0. `m_root` solves r^2 + 2 a r - 1 = 0
    // with a = alpha dz; its powers are the waves the sine transform misses.
    void setBoundary()
    {
        const Complex soil(m_request.ground.relativePermittivity,
                           -60.0 * m_lambda * m_request.ground.conductivitySm);
        Complex alpha = Complex(0.0, -m_k) * std::sqrt(soil - 1.0);
        if (m_request.verticalPolarization) {
            alpha /= soil;
        }
        m_a = alpha * m_dz;
        // Over ground with almost no conductivity the wave along the ground of a
        // vertical hardly fades with height, and the window cannot hold it. This
        // is the least fade, e^-5 over the window. The second limit leaves good
        // conductors alone: over the sea the boundary itself is that small.
        const double least = std::min(5.0 / static_cast<double>(m_cells), 0.25 * std::abs(m_a));
        if (m_request.verticalPolarization && std::abs(m_a.real()) < least) {
            m_a.real(least);
        }
        const Complex square = std::sqrt(1.0 + m_a * m_a);
        m_root = std::abs(square - m_a) < 1.0 ? square - m_a : -square - m_a;
        m_powers.resize(m_cells + 1);
        m_powers[0] = 1.0;
        for (std::size_t j = 1; j <= m_cells; ++j) {
            m_powers[j] = mul(m_powers[j - 1], m_root);
        }
        m_norm = {};
        for (std::size_t j = 0; j <= m_cells; ++j) {
            m_norm += endWeight(j) * mul(m_powers[j], m_powers[j]);
        }
        const auto horizontal = [this](const Complex& logRoot) {
            const Complex kappa = logRoot / m_dz;
            return std::sqrt(m_k * m_k + kappa * kappa);
        };
        const auto carry = [this](const Complex& kx) {
            return kx.imag() > 0.0 ? Complex{} : std::exp(Complex(0.0, -m_dx) * (kx - m_k));
        };
        m_logRoot = std::log(m_root);
        m_groundKx = horizontal(m_logRoot);
        m_groundCarry = carry(m_groundKx);
        m_topCarry = carry(horizontal(m_logRoot + Complex(0.0, kPi)));
    }

    double endWeight(std::size_t j) const { return j == 0 || j == m_cells ? 0.5 : 1.0; }

    // Every upgoing wave of the sources, each with the downgoing wave that the
    // ground turns into it.
    void setSource()
    {
        const auto cells = static_cast<double>(m_cells);
        const double full = m_k * std::sin(kSourceFullRad);
        const double none = m_k * std::sin(kSourceNoneRad);
        m_carry.assign(m_cells - 1, {});
        std::ranges::fill(m_work, Complex{});
        for (std::size_t n = 1; n < m_cells; ++n) {
            const double p = static_cast<double>(n) * kPi / (cells * m_dz);
            if (p >= none) {
                break;
            }
            const double kx = std::sqrt(m_k * m_k - p * p);
            const double fade = p < full
                ? 1.0 : std::pow(std::cos(0.5 * kPi * (p - full) / (none - full)), 2);
            m_carry[n - 1] = std::polar(1.0, -(kx - m_k) * m_dx);
            const Complex s(0.0, std::sin(p * m_dz));
            const Complex rho = (m_a + s) / (s - m_a);
            const double elevation = std::asin(p / m_k);
            const double amplitude = fade / kx / cells / 4.0;
            Complex sum{};
            for (const FullWaveSource& source : m_request.sources) {
                const double phase = p * source.heightFt * kMetersPerFoot;
                sum += source.field(elevation) * std::polar(1.0, phase)
                    + rho * source.field(-elevation) * std::polar(1.0, -phase);
            }
            m_work[n] = amplitude * sum;
            m_work[2 * m_cells - n] = m_work[n] / rho;
        }
        m_fft->transform(m_work);
        std::copy_n(m_work.begin(), m_cells + 1, m_u.begin());

        Complex ground{};
        for (const FullWaveSource& source : m_request.sources) {
            ground += source.field(0.0)
                * std::exp(m_logRoot * (source.heightFt * kMetersPerFoot / m_dz));
        }
        ground *= 0.5 / (m_groundKx * m_norm);
        for (std::size_t j = 0; j <= m_cells; ++j) {
            m_u[j] += mul(ground, m_powers[j]);
        }
        m_u[m_cells] = {};
    }

    void sineTransform()
    {
        const std::size_t m = m_cells;
        m_work[0] = m_work[m] = {};
        for (std::size_t j = 1; j < m; ++j) {
            m_work[j] = m_w[j - 1];
            m_work[2 * m - j] = -m_w[j - 1];
        }
        m_fft->transform(m_work);
        for (std::size_t j = 1; j < m; ++j) {
            m_w[j - 1] = {-0.5 * m_work[j].imag(), 0.5 * m_work[j].real()};
        }
    }

    // The two waves outside the sine transform: along the ground, and its
    // mirror at the top.
    std::pair<Complex, Complex> project() const
    {
        Complex ground{};
        Complex top{};
        for (std::size_t j = 0; j <= m_cells; ++j) {
            const Complex weighted = endWeight(j) * m_u[j];
            ground += mul(m_powers[j], weighted);
            const Complex mirrored = mul(m_powers[m_cells - j], weighted);
            top += (j & 1) != 0 ? -mirrored : mirrored;
        }
        return {ground, top};
    }

    // w is zero on the ground for every wave the ground reflects, so it can be
    // carried by a sine transform.
    Complex mixed(std::size_t j) const
    {
        return m_u[j + 1] - m_u[j - 1] + 2.0 * mul(m_a, m_u[j]);
    }

    void advance()
    {
        const std::size_t m = m_cells;
        const auto [groundBefore, topBefore] = project();
        for (std::size_t j = 1; j < m; ++j) {
            m_w[j - 1] = mixed(j);
        }
        sineTransform();
        const double norm = 2.0 / static_cast<double>(m);
        for (std::size_t n = 0; n < m - 1; ++n) {
            m_w[n] = mul(m_w[n], m_carry[n]) * norm;
        }
        sineTransform();

        Complex running{};
        for (Complex& w : m_w) {
            running = mul(m_root, running) + w;
            w = running;
        }
        m_u[m] = {};
        for (std::size_t j = m; j-- > 0;) {
            m_u[j] = mul(m_root, (j > 0 ? m_w[j - 1] : Complex{}) - m_u[j + 1]);
        }

        const auto [groundNow, topNow] = project();
        const Complex ground = (mul(groundBefore, m_groundCarry) - groundNow) / m_norm;
        const Complex top = (mul(topBefore, m_topCarry) - topNow) / m_norm;
        for (std::size_t j = 0; j <= m; ++j) {
            const Complex mirrored = mul(top, m_powers[m - j]);
            m_u[j] += mul(ground, m_powers[j]) + ((j & 1) != 0 ? -mirrored : mirrored);
        }
    }

    // Where the ground rises the lowest cells are buried; where it falls the
    // new ones start empty.
    void shiftGround(int cells)
    {
        const auto size = static_cast<std::ptrdiff_t>(m_u.size());
        const std::ptrdiff_t shift = std::min<std::ptrdiff_t>(std::abs(cells), size);
        if (cells > 0) {
            std::move(m_u.begin() + shift, m_u.end(), m_u.begin());
            std::fill(m_u.end() - shift, m_u.end(), Complex{});
        } else if (cells < 0) {
            std::move_backward(m_u.begin(), m_u.end() - shift, m_u.end());
            std::fill(m_u.begin(), m_u.begin() + shift, Complex{});
        }
    }

    void read(std::size_t step)
    {
        for (std::size_t a = 0; a < m_readStep.size(); ++a) {
            if (m_readStep[a] != step) {
                continue;
            }
            const double angle = m_request.anglesDegrees[a] * kRadPerDeg;
            const double phase = m_k * std::sin(angle) * m_dz;
            const Complex turn = std::polar(1.0, phase);
            Complex wave = turn;
            Complex sum{};
            for (std::size_t j = 1; j < m_cells; ++j) {
                sum += mixed(j) * wave.imag();
                wave = mul(wave, turn);
            }
            sum /= 2.0 * (m_a - Complex(0.0, std::sin(phase)));
            m_field[a] = 4.0 * m_k * std::cos(angle) * std::abs(sum);
        }
    }

    const FullWaveRequest& m_request;
    const std::atomic<bool>* m_cancelled;
    double m_lambda;
    double m_k;
    double m_dz;
    double m_dx{0.0};
    double m_length{0.0};
    std::size_t m_cells{0};
    std::vector<double> m_ground;
    std::vector<int> m_level;
    std::vector<std::size_t> m_readStep;
    const Fft* m_fft{nullptr};
    Complex m_a;
    Complex m_root;
    Complex m_logRoot;
    Complex m_norm;
    Complex m_groundKx;
    Complex m_groundCarry;
    Complex m_topCarry;
    std::vector<Complex> m_powers;
    std::vector<Complex> m_carry;
    std::vector<Complex> m_u;
    std::vector<Complex> m_w;
    std::vector<Complex> m_work;
    std::vector<double> m_field;
};

} // namespace

std::optional<std::vector<double>> fullWaveField(const FullWaveRequest& request,
                                                 const std::atomic<bool>* cancelled)
{
    if (request.profile.size() < 2 || request.sources.empty() || request.anglesDegrees.empty()) {
        return std::nullopt;
    }
    return March(request, cancelled).run();
}

} // namespace AetherSDR

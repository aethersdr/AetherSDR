// DeepRttyEngine (#7680): the parts of the DeepRTTY port that need no model — greedy CTC, the
// overlap merger, the ITA2 decoder, the stream config check and the spectrogram. Socket-free, no
// ONNX Runtime. Every input below is CONSTRUCTED (transformation logic only); every expected value
// is what e04/DeepRTTY's examples/python/rtty_stream.py (9cc243b7) returns
// for the same input.

#include "core/DeepRttyEngine.h"

#include <cmath>
#include <cstdio>
#include <numbers>
#include <vector>

using namespace AetherSDR;

namespace {

int failures = 0;

void check(bool ok, const char* what)
{
    std::printf("[%s] %s\n", ok ? " OK " : "FAIL", what);
    if (!ok) { ++failures; }
}

bool same(const std::vector<DeepRttyToken>& got, const std::vector<DeepRttyToken>& want)
{
    if (got.size() != want.size()) return false;
    for (size_t i = 0; i < got.size(); ++i) {
        if (got[i].sample != want[i].sample || got[i].code != want[i].code
            || std::fabs(got[i].score - want[i].score) > 1e-9) return false;
    }
    return true;
}

} // namespace

int main()
{
    constexpr int kBlank = DeepRttyEngine::kBlankIndex;

    // Greedy CTC: runs of A (3), a blank, a lone A, a run of E (1), a blank, a run of Y (21).
    {
        const std::vector<std::pair<int, double>> path = {{kBlank, 0.99}, {3, 0.7}, {3, 0.9}, {kBlank, 0.99}, {3, 0.6},
            {1, 0.5}, {1, 0.95}, {1, 0.8}, {kBlank, 0.98}, {21, 0.99}, {21, 0.97}};
        std::vector<float> lp(path.size() * DeepRttyEngine::kNumClasses, -10.0f);
        for (size_t t = 0; t < path.size(); ++t) {
            lp[t * DeepRttyEngine::kNumClasses + path[t].first] = static_cast<float>(std::log(path[t].second));
        }
        const auto tokens = DeepRttyEngine::greedyTokens(lp.data(), static_cast<int>(path.size()), 1000);
        check(same(tokens, {{1072, 3, 0.900000000217942}, {1192, 3, 0.5999999938579831},
                            {1288, 1, 0.9499999995351998}, {1456, 21, 0.989999999954961}}),
              "CTC: one token per run, at the run's centre frame x 48, scored by the run's peak; a blank splits a repeat");
        std::vector<float> tie(DeepRttyEngine::kNumClasses, -10.0f);
        tie[5] = tie[7] = static_cast<float>(std::log(0.4));
        const auto t2 = DeepRttyEngine::greedyTokens(tie.data(), 1, 0);
        check(t2.size() == 1 && t2[0].code == 5, "CTC: an equal maximum goes to the first class, as numpy argmax");
    }

    // OverlapMerger: two 6 s windows 1 s apart (edge guard 1600, tolerance 0.45 character).
    {
        DeepRttyMerger m(1600, 0.45 * 7.5 / 45.45 * 3200);
        const auto first = m.push(0, 19200, {{500, 3, 0.9}, {5000, 2, 0.7}, {10000, 4, 0.6}, {15000, 9, 0.9},
                                              {16500, 8, 0.7}, {18000, 1, 0.8}});
        check(first.empty(), "merger: the first window commits nothing");
        const auto second = m.push(3216, 19200, {{3000, 11, 0.9}, {4000, 6, 0.7}, {10100, 4, 0.8}, {15050, 10, 0.5},
                                                  {16000, 7, 0.6}, {20500, 12, 0.9}, {21500, 13, 0.9}});
        check(same(second, {{500, 3, 0.9}, {5000, 2, 0.7}, {10100, 4, 0.8}, {15000, 9, 0.9}, {16000, 7, 0.6}}),
              "merger: a pair keeps the more confident token; an unpaired one is kept only in its window's half");
        check(same(m.finish(21000), {{20500, 12, 0.9}}), "merger: finish returns what is pending, cut at the stream end");

        DeepRttyMerger gap(1600, 237.6);
        gap.push(0, 19200, {{5000, 3, 0.9}, {18000, 5, 0.9}});
        check(same(gap.push(20000, 19200, {{21000, 3, 0.8}, {23000, 6, 0.8}}), {{5000, 3, 0.9}, {18000, 5, 0.9}})
                  && same(gap.finish(-1), {{23000, 6, 0.8}}),
              "merger: with no reliable overlap each window is trusted up to the middle of the gap");
    }

    // ITA2: LTRS R Y space FIGS 3 space E NUL CR LF.
    {
        DeepRttyIta2 usos(true);
        check(usos.decode({31, 10, 21, 4, 27, 1, 4, 1, 0, 8, 2}) == "RY 3 E\r\n",
              "ITA2: a space returns to letters with unshift on space; NUL prints nothing");
        DeepRttyIta2 plain(false);
        check(plain.decode({31, 10, 21, 4, 27, 1, 4, 1}) == "RY 3 3", "ITA2: without unshift on space figures persist");
        DeepRttyIta2 split(true);
        check(split.decode({27}).empty() && split.decode({1}) == "3", "ITA2: the shift carries across calls");
    }

    // Character scores (AetherSDR's own rule, not the script's): FIGS 3 space E, then FIGS 3 space.
    {
        const auto scores = [](bool usos, const std::vector<DeepRttyToken>& tokens) {
            DeepRttyIta2 ita2(usos);
            std::vector<double> out;
            for (const DeepRttyToken& token : tokens) {
                double score = 0.0;
                if (ita2.decodeToken(token, &score)) { out.push_back(score); }
            }
            return out;
        };
        check(scores(true, {{0, 3, 0.99}, {1, 27, 0.3}, {2, 1, 0.99}, {3, 4, 0.95}, {4, 1, 0.99}, {5, 3, 0.6}})
                  == std::vector<double>({0.99, 0.3, 0.95, 0.95, 0.6}),
              "score: a doubtful FIGS lowers the characters after it until a space returns to letters");
        check(scores(false, {{0, 27, 0.3}, {1, 1, 0.99}, {2, 4, 0.95}, {3, 1, 0.99}, {4, 31, 0.9}, {5, 1, 0.99}})
                  == std::vector<double>({0.3, 0.3, 0.3, 0.9}),
              "score: without unshift on space it lasts until the next LTRS");
    }

    // Stream config: the overlap left by the hop and both edge guards must hold two characters.
    {
        DeepRttyEngine e;
        bool ok = true;
        for (double hop : {1.0, 2.0, 4.0, 4.5}) {
            DeepRttyEngine::Config c;
            c.hopSeconds = hop;
            ok = ok && e.start(c);
        }
        DeepRttyEngine::Config c5;
        c5.hopSeconds = 5.0;
        check(ok && !e.start(c5), "config: intervals up to 4.5 s are accepted, 5 s is refused");
    }

    // Spectrogram: 6 s of 800 Hz (0.5) + 715 Hz (0.1), frame 400 against the reference.
    {
        std::vector<float> x(DeepRttyEngine::kWindowSamples);
        for (size_t n = 0; n < x.size(); ++n) {
            x[n] = static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * 800.0 * n / 3200.0)
                                      + 0.1 * std::sin(2.0 * std::numbers::pi * 715.0 * n / 3200.0));
        }
        int frames = 0;
        const auto s = DeepRttyEngine::spectrogram(x.data(), static_cast<int>(x.size()), &frames);
        const double want[25] = {0.0719122365117073, 0.6898965835571289, 1.395110845565796, 1.858668565750122,
            2.0853443145751953, 2.1102564334869385, 2.0278611183166504, 2.076997756958008, 2.446713447570801,
            2.949235439300537, 3.3660571575164795, 3.6253983974456787, 3.7146010398864746, 3.629063367843628,
            3.3553028106689453, 2.8589658737182617, 2.0569372177124023, 0.6973761916160583, 0.6954887509346008,
            0.5624541640281677, 0.015172419138252735, 0.2928948998451233, 0.1624249815940857, 0.0785243883728981,
            0.13688528537750244};
        bool close = frames == 801 && s.size() == static_cast<size_t>(frames) * 25;
        for (int k = 0; close && k < 25; ++k) {
            close = std::fabs(s[static_cast<size_t>(400) * 25 + k] - want[k]) <= 1e-4 * (1.0 + want[k]);
        }
        check(close, "spectrogram: 801 frames of 25 bins; frame 400 matches the reference within 1e-4");
    }

    // Finite samples whose magnitudes overflow a float give no spectrogram, not NaN or infinity:
    // 1e18 overflows in the magnitude, 3e38 already in the FFT.
    for (const float level : {1e18f, 3e38f}) {
        std::vector<float> x(DeepRttyEngine::kWindowSamples);
        for (size_t n = 0; n < x.size(); ++n) {
            x[n] = level * static_cast<float>(std::sin(2.0 * std::numbers::pi * 800.0 * n / 3200.0));
        }
        int frames = -1;
        const auto s = DeepRttyEngine::spectrogram(x.data(), static_cast<int>(x.size()), &frames);
        check(frames == 0 && s.empty(), level < 1e30f ? "spectrogram: samples of 1e18 give no frames"
                                                      : "spectrogram: samples of 3e38 give no frames");
    }

    std::printf("%s (%d failures)\n", failures ? "FAIL" : "OK", failures);
    return failures ? 1 : 0;
}

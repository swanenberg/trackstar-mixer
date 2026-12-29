#include "trackstar/finallimiter.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <random>
#include <vector>

namespace {

constexpr double kRate = 44100;
const double kCeiling = std::pow(10.0, -0.5 / 20);

std::vector<CSAMPLE> run(std::vector<CSAMPLE> samples, trackstar::FinalLimiter* pLimiter) {
    // Uneven buffer sizes: the result may not depend on them
    std::size_t pos = 0;
    std::size_t frames = 64;
    while (pos < samples.size()) {
        const std::size_t size = std::min(frames * 2, samples.size() - pos);
        pLimiter->process(samples.data() + pos, size, kRate, kCeiling);
        pos += size;
        frames = frames == 64 ? 1024 : (frames == 1024 ? 1 : 64);
    }
    return samples;
}

TEST(FinalLimiterTest, QuietAudioIsBitExact) {
    std::mt19937 random(1);
    std::uniform_real_distribution<float> level(-0.94f, 0.94f);
    std::vector<CSAMPLE> in(88200);
    std::generate(in.begin(), in.end(), [&] { return level(random); });
    trackstar::FinalLimiter limiter;
    const auto out = run(in, &limiter);
    const std::size_t delay = limiter.delayFrames() * 2;
    for (std::size_t i = delay; i < in.size(); ++i) {
        ASSERT_EQ(in[i - delay], out[i]) << i;
    }
}

TEST(FinalLimiterTest, NothingExceedsTheCeiling) {
    std::mt19937 random(2);
    std::normal_distribution<float> level(0.0f, 0.5f);
    std::vector<CSAMPLE> in(441000);
    std::generate(in.begin(), in.end(), [&] { return level(random); });
    in[20001] = 9.0f; // single extreme peak in one channel
    trackstar::FinalLimiter limiter;
    const auto out = run(in, &limiter);
    for (const CSAMPLE sample : out) {
        ASSERT_LE(std::fabs(sample), kCeiling + 1e-6);
    }
}

TEST(FinalLimiterTest, OvershootIsLimitedCleanly) {
    // A 60 Hz + 1 kHz mix 2 dB over full scale, like the overlaps in a real set:
    // compare the distortion with that of plain clipping.
    std::vector<CSAMPLE> in(static_cast<std::size_t>(kRate) * 4);
    for (std::size_t i = 0; i < in.size() / 2; ++i) {
        const double t = i / kRate;
        in[i * 2] = in[i * 2 + 1] = static_cast<float>(1.26 *
                (0.6 * std::sin(2 * M_PI * 60 * t) + 0.4 * std::sin(2 * M_PI * 1000 * t)));
    }
    trackstar::FinalLimiter limiter;
    const auto out = run(in, &limiter);
    auto clipped = in;
    for (auto& sample : clipped) {
        sample = std::clamp(sample, -1.0f, 1.0f);
    }
    const auto distortion = [](const std::vector<CSAMPLE>& x) { // dB below the signal
        const std::size_t n = static_cast<std::size_t>(kRate);
        const std::size_t first = x.size() / 2 - n; // whole periods, settled
        double total = 0;
        double wanted = 0;
        for (std::size_t i = 0; i < n; ++i) {
            total += x[(first + i) * 2] * x[(first + i) * 2] / static_cast<double>(n);
        }
        for (const double f : {60.0, 1000.0}) {
            double re = 0;
            double im = 0;
            for (std::size_t i = 0; i < n; ++i) {
                re += x[(first + i) * 2] * std::cos(2 * M_PI * f * i / kRate);
                im += x[(first + i) * 2] * std::sin(2 * M_PI * f * i / kRate);
            }
            wanted += 2 * (re * re + im * im) / (static_cast<double>(n) * n);
        }
        return 10 * std::log10(std::max(total - wanted, 1e-15) / wanted);
    };
    RecordProperty("limiter_db", std::to_string(distortion(out)));
    std::cout << "distortion limiter " << distortion(out) << " dB, clipping "
              << distortion(clipped) << " dB\n";
    EXPECT_LT(distortion(out), distortion(clipped) - 6);
}

TEST(FinalLimiterTest, RecoversToUnityAndSurvivesInvalidSamples) {
    std::vector<CSAMPLE> in(static_cast<std::size_t>(kRate) * 6, 0.25f);
    in[1000] = 4.0f;
    in[2000] = std::numeric_limits<float>::quiet_NaN();
    in[3001] = std::numeric_limits<float>::infinity();
    trackstar::FinalLimiter limiter;
    const auto out = run(in, &limiter);
    EXPECT_LT(out[1000 + limiter.delayFrames() * 2 + 2], 0.1f);
    EXPECT_EQ(0.25f, out.back());
}

} // namespace

#include "trackstar/mainfilter.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <vector>

namespace {

constexpr double kRate = 44100;

std::vector<CSAMPLE> sine(double hz, double seconds) {
    std::vector<CSAMPLE> samples(static_cast<std::size_t>(kRate * seconds) * 2);
    for (std::size_t i = 0; i < samples.size() / 2; ++i) {
        samples[i * 2] = samples[i * 2 + 1] =
                static_cast<CSAMPLE>(0.5 * std::sin(2 * M_PI * hz * i / kRate));
    }
    return samples;
}

/// Uneven buffer sizes: the result may not depend on them
void run(std::vector<CSAMPLE>* pSamples, trackstar::MainFilter* pFilter, double hz) {
    std::size_t frames = 64;
    for (std::size_t pos = 0; pos < pSamples->size();) {
        const std::size_t size = std::min(frames * 2, pSamples->size() - pos);
        pFilter->process(pSamples->data() + pos, size, hz > 0, trackstar::lowCut(hz, kRate));
        pos += size;
        frames = frames == 64 ? 1024 : (frames == 1024 ? 1 : 64);
    }
}

double response(double hz, double cut) {
    const auto in = sine(hz, 3);
    auto out = in;
    trackstar::MainFilter filter;
    run(&out, &filter, cut);
    double inPower = 0;
    double outPower = 0;
    for (std::size_t i = in.size() / 3; i < in.size(); ++i) { // whole periods, settled
        inPower += in[i] * in[i];
        outPower += out[i] * out[i];
    }
    return 10 * std::log10(outPower / inPower);
}

TEST(MainFilterTest, Response) {
    for (const double hz : {20, 30, 40, 50, 60, 80, 100, 120, 200, 1000, 10000}) {
        std::cout << "lowcut 50: " << hz << " Hz = "
                  << std::round(response(hz, 50) * 100) / 100 << " dB\n";
    }
    EXPECT_NEAR(-3.0, response(50, 50), 0.1);
    EXPECT_LT(response(30, 50), -8.5);
    EXPECT_GT(response(60, 50), -2.0); // the kick stays
    EXPECT_GT(response(100, 50), -0.4);
    EXPECT_NEAR(0.0, response(1000, 50), 0.01);
}

TEST(MainFilterTest, AirOnlyLiftsTheTop) {
    const auto air = [](double hz) {
        const auto in = sine(hz, 1);
        auto out = in;
        trackstar::MainFilter filter;
        filter.process(out.data(), out.size() / 2, true, trackstar::airShelf(10000, 2, kRate));
        filter.process(out.data() + out.size() / 2,
                out.size() / 2,
                true,
                trackstar::airShelf(10000, 2, kRate));
        double inPower = 0;
        double outPower = 0;
        for (std::size_t i = in.size() / 2; i < in.size(); ++i) {
            inPower += in[i] * in[i];
            outPower += out[i] * out[i];
        }
        return 10 * std::log10(outPower / inPower);
    };
    for (const double hz : {100, 1000, 3150, 5000, 8000, 10000, 12000, 16000}) {
        std::cout << "centre air: " << hz << " Hz = " << std::round(air(hz) * 100) / 100 << " dB\n";
    }
    EXPECT_NEAR(0.0, air(1000), 0.02);
    EXPECT_LT(air(5000), 0.15); // not the harsh range
    EXPECT_NEAR(1.0, air(10000), 0.05);
    EXPECT_NEAR(1.9, air(16000), 0.15);
}

TEST(MainFilterTest, OffIsBitExact) {
    const auto in = sine(40, 1);
    auto out = in;
    trackstar::MainFilter filter;
    run(&out, &filter, 0);
    EXPECT_EQ(in, out);
    // and again after it has been on
    run(&out, &filter, 50);
    filter.process(out.data(), 2048, false, {});
    out = in;
    run(&out, &filter, 0);
    EXPECT_EQ(in, out);
}

TEST(MainFilterTest, SwitchingDoesNotClick) {
    auto samples = sine(60, 2);
    trackstar::MainFilter filter;
    int block = 0;
    for (std::size_t pos = 0; pos + 2048 <= samples.size(); pos += 2048, ++block) {
        filter.process(samples.data() + pos, 2048, block / 10 % 2, trackstar::lowCut(50, kRate));
    }
    // Largest second difference; a click is a jump far above that of the sine
    double bend = 0;
    for (std::size_t i = 4; i < samples.size() / 2048 * 2048; i += 2) {
        bend = std::max(bend,
                std::fabs(static_cast<double>(samples[i]) - 2.0 * samples[i - 2] + samples[i - 4]));
    }
    EXPECT_LT(bend, 0.001);
}

TEST(MainFilterTest, SurvivesInvalidSamples) {
    auto samples = sine(1000, 1);
    samples[1000] = std::numeric_limits<float>::quiet_NaN();
    samples[2001] = std::numeric_limits<float>::infinity();
    trackstar::MainFilter filter;
    run(&samples, &filter, 50);
    double peak = 0;
    for (std::size_t i = samples.size() / 2; i < samples.size(); ++i) {
        ASSERT_TRUE(util_isfinite(static_cast<double>(samples[i])));
        peak = std::max(peak, std::fabs(static_cast<double>(samples[i])));
    }
    EXPECT_NEAR(0.5, peak, 0.01);
}

} // namespace

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <memory>
#include <vector>

#include "control/controlobject.h"
#include "effects/backends/builtin/biquadfullkilleqeffect.h"
#include "effects/backends/effectmanifest.h"
#include "engine/effects/engineeffectparameter.h"
#include "engine/engine.h"
#include "test/mixxxtest.h"

namespace {

/// The mid knob of the default EQ: [TrackStar],eq_mid_hz moves its centre.
class EqMidFrequencyTest : public MixxxTest {
  protected:
    EqMidFrequencyTest()
            : m_lo(ConfigKey("[Mixer Profile]", "LoEQFrequency")),
              m_hi(ConfigKey("[Mixer Profile]", "HiEQFrequency")) {
        m_lo.set(250);
        m_hi.set(2500);
    }

    /// Gain in dB for a sine of `hz` with `knob` at `value` (1 = neutral)
    double response(double hz, double value, const QString& knob = "mid", bool killHigh = false) {
        constexpr SINT kFrames = 1024;
        const mixxx::EngineParameters engine(mixxx::audio::SampleRate(44100), kFrames);
        BiquadFullKillEQEffect effect;
        QMap<QString, EngineEffectParameterPointer> parameters;
        const auto pManifest = BiquadFullKillEQEffect::getManifest();
        for (const auto& pParameter : pManifest->parameters()) {
            parameters.insert(pParameter->id(),
                    EngineEffectParameterPointer(new EngineEffectParameter(pParameter)));
        }
        parameters.value(knob)->setValue(value);
        parameters.value("killHigh")->setValue(killHigh ? 1 : 0);
        effect.loadEngineEffectParameters(parameters);
        BiquadFullKillEQEffectGroupState state(engine);
        std::vector<CSAMPLE> in(kFrames * 2);
        std::vector<CSAMPLE> out(kFrames * 2);
        double inPower = 0;
        double outPower = 0;
        std::size_t n = 0;
        for (int block = 0; block < 60; ++block) {
            for (SINT i = 0; i < kFrames; ++i, ++n) {
                in[i * 2] = in[i * 2 + 1] =
                        static_cast<CSAMPLE>(0.25 * std::sin(2 * M_PI * hz * n / 44100));
            }
            effect.processChannel(&state,
                    in.data(),
                    out.data(),
                    engine,
                    EffectEnableState::Enabled,
                    GroupFeatureState());
            if (block >= 20) {
                for (SINT i = 0; i < kFrames; ++i) {
                    inPower += in[i * 2] * in[i * 2];
                    outPower += out[i * 2] * out[i * 2];
                }
            }
        }
        return 10 * std::log10(std::max(outPower, 1e-12) / inPower);
    }

    void setMidHz(double hz) {
        ControlObject::set(ConfigKey("[TrackStar]", "eq_mid_hz"), hz);
    }

    void print(const QString& tuningKnob, double knobHz, QString knob = QString()) {
        if (knob.isEmpty()) {
            knob = tuningKnob;
        }
        ControlObject::set(ConfigKey("[TrackStar]", "eq_" + tuningKnob + "_hz"), knobHz);
        for (const double value : {2.0, 0.5, 0.0}) {
            std::cout << "centre " << tuningKnob.toStdString() << " " << knobHz << " knob "
                      << value << ":";
            for (const double hz : {40, 60, 80, 120, 200, 400, 1000, 2000, 3150, 5000, 8000, 12000}) {
                std::cout << "  " << hz << "="
                          << std::round(response(hz, value, knob) * 10) / 10;
            }
            std::cout << std::endl;
        }
    }

    ControlObject m_lo;
    ControlObject m_hi;
};

TEST_F(EqMidFrequencyTest, MidKnobIsCenteredAtTheSetFrequency) {
    response(1000, 1); // creates the knob
    const double kHz[] = {100, 250, 400, 800, 1250, 2000, 3150, 5000, 8000, 12000};
    for (const double center : {0.0, 1500.0}) {
        setMidHz(center);
        for (const double knob : {0.63, 0.5, 0.0}) {
            std::cout << "centre " << center << " knob " << knob << ":";
            for (const double hz : kHz) {
                std::cout << "  " << hz << "=" << std::round(response(hz, knob) * 10) / 10;
            }
            std::cout << std::endl;
        }
    }
    setMidHz(1500);
    EXPECT_NEAR(-6.0, response(1500, 0.5), 0.2);
    EXPECT_GT(response(400, 0.5), -1.0); // the warmth stays
    EXPECT_NEAR(0.0, response(1500, 1.0), 0.01);
    setMidHz(0); // as in Mixxx
    EXPECT_NEAR(-6.0, response(790, 0.5), 0.2);
    EXPECT_GT(response(3150, 0.5), -2.5);
}

TEST_F(EqMidFrequencyTest, HighAndLowKnobsMoveToo) {
    response(1000, 1); // creates the knobs
    ControlObject::set(ConfigKey("[TrackStar]", "eq_high_bell_hz"), 0);
    for (const double hz : {0.0, 120.0}) {
        print("low", hz);
    }
    EXPECT_LT(response(120, 0.5, "low"), -2.8);
    EXPECT_GT(response(400, 0.5, "low"), -1.2);
    EXPECT_LT(response(80, 0.0, "low"), -30.0);
    print("high", 0);
    const double oldAt2k = response(2000, 0.5, "high");
    const double oldKill = response(8000, 0.0, "high");
    print("high", 7500);
    EXPECT_GT(response(2000, 0.5, "high"), oldAt2k + 0.5); // out of the mid knob's way
    EXPECT_LT(response(12000, 0.5, "high"), -4.0);         // still a real high knob
    EXPECT_LT(oldKill, -30.0);
    EXPECT_LT(response(8000, 0.0, "high"), -30.0); // the kill still kills
    EXPECT_NEAR(0.0, response(8000, 1.0, "high"), 0.01);
}

TEST_F(EqMidFrequencyTest, HighKnobLeavesTheAir) {
    response(1000, 1); // creates the knobs
    print("high_bell", 4000, "high");
    EXPECT_NEAR(-6.0, response(4000, 0.5, "high"), 0.2);
    EXPECT_GT(response(12000, 0.5, "high"), -1.2);
    EXPECT_LT(response(4000, 0.0, "high"), -20.0);
    EXPECT_GT(response(12000, 0.0, "high"), -6.5);     // also when fully down
    EXPECT_LT(response(12000, 1.0, "high", true), -30); // the kill button kills
    EXPECT_NEAR(0.0, response(12000, 1.0, "high"), 0.01);
}

} // namespace

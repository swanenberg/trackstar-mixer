#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

#include "util/fpclassify.h"
#include "util/types.h"

namespace trackstar {

/// Second order filter section, normalized (a0 = 1)
struct Biquad {
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
};

/// Gentle low cut (12 dB/octave Butterworth): takes away the rumble below the
/// kick, which costs headroom and puts pressure on the ears.
inline Biquad lowCut(double hz, double sampleRate) {
    const double w = 2.0 * M_PI * std::clamp(hz, 10.0, 200.0) / sampleRate;
    const double alpha = std::sin(w) / std::sqrt(2.0); // Q = 0.707
    const double a0 = 1.0 + alpha;
    const double b0 = (1.0 + std::cos(w)) / 2.0 / a0;
    return {b0, -2.0 * b0, b0, -2.0 * std::cos(w) / a0, (1.0 - alpha) / a0};
}

/// High shelf (RBJ, Q = 0.7): a little extra air. `hz` is where half of `db`
/// is reached; an octave below it is as good as flat.
inline Biquad airShelf(double hz, double db, double sampleRate) {
    const double a = std::pow(10.0, std::clamp(db, -6.0, 6.0) / 40.0);
    const double w = 2.0 * M_PI * std::clamp(hz, 4000.0, 16000.0) / sampleRate;
    const double c = std::cos(w);
    const double r = 2.0 * std::sqrt(a) * std::sin(w) / 1.4;
    const double a0 = (a + 1) - (a - 1) * c + r;
    return {a * ((a + 1) + (a - 1) * c + r) / a0,
            -2.0 * a * ((a - 1) + (a + 1) * c) / a0,
            a * ((a + 1) + (a - 1) * c - r) / a0,
            2.0 * ((a - 1) - (a + 1) * c) / a0,
            ((a + 1) - (a - 1) * c - r) / a0};
}

/// One such section on the main output. While it is off the samples are passed
/// on bit-exactly; switching on and off fades over one buffer.
/// Real-time safe: no allocations, no locks.
class MainFilter {
  public:
    /// Interleaved stereo, in place. `filter` is only used while `on`.
    void process(CSAMPLE* pBuffer, std::size_t bufferSize, bool on, const Biquad& filter) {
        const std::size_t frames = bufferSize / 2;
        const double target = on ? 1.0 : 0.0;
        if (frames == 0 || (!on && m_wet == 0.0)) {
            return;
        }
        if (m_wet == 0.0) {
            m_state = {}; // no stale audio from the last time it was on
        }
        if (on) {
            m_filter = filter; // while fading out the last one stays in use
        }
        const Biquad f = m_filter;
        const double step = (target - m_wet) / static_cast<double>(frames);
        double wet = m_wet;
        for (std::size_t i = 0; i < frames; ++i) {
            wet += step;
            for (std::size_t ch = 0; ch < 2; ++ch) {
                CSAMPLE& sample = pBuffer[i * 2 + ch];
                // NaN/inf would stay in the filter for ever: treat as silence
                const double in = util_isfinite(static_cast<double>(sample)) ? sample : 0.0;
                auto& z = m_state[ch];
                const double out = f.b0 * in + z[0];
                z[0] = f.b1 * in - f.a1 * out + z[1];
                z[1] = f.b2 * in - f.a2 * out;
                sample = static_cast<CSAMPLE>(in + (out - in) * wet);
            }
        }
        m_wet = target;
    }

  private:
    std::array<std::array<double, 2>, 2> m_state{};
    Biquad m_filter;
    double m_wet = 0.0;
};

} // namespace trackstar

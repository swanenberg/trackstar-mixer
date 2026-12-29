#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

#include "util/fpclassify.h"
#include "util/types.h"

namespace trackstar {

/// Gentle low cut (12 dB/octave Butterworth) for the main output. It takes away
/// the rumble below the kick, which costs headroom and puts pressure on the ears.
///
/// While it is off the samples are passed on bit-exactly; switching on and off
/// fades over one buffer. Real-time safe: no allocations, no locks.
class LowCut {
  public:
    /// Interleaved stereo, in place. hz <= 0 = off.
    void process(CSAMPLE* pBuffer, std::size_t bufferSize, double sampleRate, double hz) {
        const std::size_t frames = bufferSize / 2;
        const double target = hz > 0.0 ? 1.0 : 0.0;
        if (frames == 0 || (target == 0.0 && m_wet == 0.0)) {
            return;
        }
        if (m_wet == 0.0) {
            m_state = {}; // no stale audio from the last time it was on
        }
        // While fading out the last frequency stays in use
        if (hz > 0.0 && (hz != m_hz || sampleRate != m_sampleRate)) {
            m_hz = hz;
            m_sampleRate = sampleRate;
            const double w = 2.0 * M_PI * std::clamp(hz, 10.0, 200.0) / sampleRate;
            const double alpha = std::sin(w) / std::sqrt(2.0); // Q = 0.707
            const double a0 = 1.0 + alpha;
            m_b0 = (1.0 + std::cos(w)) / 2.0 / a0;
            m_a1 = -2.0 * std::cos(w) / a0;
            m_a2 = (1.0 - alpha) / a0;
        }
        const double step = (target - m_wet) / static_cast<double>(frames);
        double wet = m_wet;
        for (std::size_t i = 0; i < frames; ++i) {
            wet += step;
            for (std::size_t ch = 0; ch < 2; ++ch) {
                CSAMPLE& sample = pBuffer[i * 2 + ch];
                // NaN/inf would stay in the filter for ever: treat as silence
                const double in = util_isfinite(static_cast<double>(sample)) ? sample : 0.0;
                auto& z = m_state[ch];
                const double out = m_b0 * in + z[0];
                z[0] = -2.0 * m_b0 * in - m_a1 * out + z[1];
                z[1] = m_b0 * in - m_a2 * out;
                sample = static_cast<CSAMPLE>(in + (out - in) * wet);
            }
        }
        m_wet = target;
    }

  private:
    std::array<std::array<double, 2>, 2> m_state{};
    double m_hz = 0.0;
    double m_sampleRate = 0.0;
    double m_b0 = 1.0;
    double m_a1 = 0.0;
    double m_a2 = 0.0;
    double m_wet = 0.0;
};

} // namespace trackstar

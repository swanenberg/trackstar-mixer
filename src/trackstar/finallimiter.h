#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

#include "util/fpclassify.h"
#include "util/types.h"

namespace trackstar {

/// Look-ahead peak limiter for the very end of the main output, after the main
/// gain, so that nothing can clip in the sound card or the recording.
///
/// - No sample ever exceeds the ceiling: the gain is already down when the peak
///   leaves the 2 ms delay line, along a smooth ramp instead of a cut-off.
/// - Below the ceiling the samples are passed on bit-exactly (2 ms later).
/// - Left and right get the same gain, so the stereo image does not move.
///
/// Real-time safe: no allocations, no locks.
class FinalLimiter {
  public:
    /// Interleaved stereo, in place. ceiling is linear (1.0 = 0 dBFS).
    void process(CSAMPLE* pBuffer, std::size_t bufferSize, double sampleRate, double ceiling) {
        if (sampleRate != m_sampleRate) {
            m_sampleRate = sampleRate;
            m_window = std::clamp<std::size_t>(
                    static_cast<std::size_t>(sampleRate * kLookaheadSeconds), 16, kMaxWindow);
            m_release = 1.0 - std::exp(-1.0 / (sampleRate * kReleaseSeconds));
            reset();
        }
        for (std::size_t i = 0; i + 1 < bufferSize; i += 2) {
            const double peak = std::max(std::fabs(pBuffer[i]), std::fabs(pBuffer[i + 1]));
            // NaN/inf from a broken effect: treat as silence. (util_isfinite, because
            // -ffast-math optimizes ordinary comparisons with NaN away.)
            const bool valid = util_isfinite(static_cast<double>(pBuffer[i])) &&
                    util_isfinite(static_cast<double>(pBuffer[i + 1]));
            const double needed = valid && peak > ceiling ? ceiling / peak : 1.0;

            // Hold the lowest needed gain of the last window (monotonic queue)
            while (m_queueSize > 0 && m_queue[wrap(m_queueHead + m_queueSize - 1)].gain >= needed) {
                --m_queueSize;
            }
            m_queue[wrap(m_queueHead + m_queueSize)] = {needed, m_count};
            ++m_queueSize;
            if (m_count - m_queue[m_queueHead].at >= m_window) {
                m_queueHead = wrap(m_queueHead + 1);
                --m_queueSize;
            }
            const double held = m_queue[m_queueHead].gain;

            // Down at once, up slowly
            m_envelope += (1.0 - m_envelope) * m_release;
            if (m_envelope > 0.99999) {
                m_envelope = 1.0;
            }
            m_envelope = std::min(m_envelope, held);

            // The average over the window turns the step down into a ramp that
            // is complete exactly when the peak comes out of the delay line.
            const double reduction = 1.0 - m_envelope;
            m_sum += reduction - m_reductions[m_pos];
            m_activeCount += (reduction > 0.0) - (m_reductions[m_pos] > 0.0);
            m_reductions[m_pos] = reduction;

            const std::size_t out = m_pos + 1 < m_window ? m_pos + 1 : 0;
            m_delay[m_pos] = {valid ? pBuffer[i] : 0.0f, valid ? pBuffer[i + 1] : 0.0f};
            if (m_activeCount == 0) {
                m_sum = 0.0; // no rounding residue: exactly unity gain
                pBuffer[i] = m_delay[out][0];
                pBuffer[i + 1] = m_delay[out][1];
            } else {
                const double gain = 1.0 - m_sum / static_cast<double>(m_window);
                for (int ch = 0; ch < 2; ++ch) {
                    // The clamp only catches rounding in the last bit
                    pBuffer[i + ch] = static_cast<CSAMPLE>(
                            std::clamp(m_delay[out][ch] * gain, -ceiling, ceiling));
                }
            }
            m_pos = out;
            ++m_count;
        }
    }

    void reset() {
        m_reductions.fill(0.0);
        m_delay.fill({0.0f, 0.0f});
        m_queueHead = m_queueSize = m_pos = m_count = m_activeCount = 0;
        m_sum = 0.0;
        m_envelope = 1.0;
    }

    std::size_t delayFrames() const {
        return m_window - 1;
    }

  private:
    static constexpr double kLookaheadSeconds = 0.002;
    static constexpr double kReleaseSeconds = 0.1;
    static constexpr std::size_t kMaxWindow = 512; // 2 ms at 192 kHz = 384
    // One more than the window: the queue briefly holds window + 1 entries
    static constexpr std::size_t kQueueSize = kMaxWindow + 1;

    static std::size_t wrap(std::size_t i) {
        return i % kQueueSize;
    }

    struct Entry {
        double gain;
        std::size_t at;
    };
    std::array<Entry, kQueueSize> m_queue{};
    std::array<double, kMaxWindow> m_reductions{};
    std::array<std::array<CSAMPLE, 2>, kMaxWindow> m_delay{};
    std::size_t m_queueHead = 0;
    std::size_t m_queueSize = 0;
    std::size_t m_pos = 0;
    std::size_t m_count = 0;
    std::size_t m_activeCount = 0;
    std::size_t m_window = 16;
    double m_sum = 0.0;
    double m_envelope = 1.0;
    double m_release = 0.0;
    double m_sampleRate = 0.0;
};

} // namespace trackstar

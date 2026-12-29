#include "effects/backends/builtin/biquadfullkilleqeffect.h"

#include "effects/backends/builtin/equalizer_util.h"
#include "effects/backends/effectmanifest.h"
#include "effects/defs.h"
#include "engine/effects/engineeffectparameter.h"
#include "trackstar/tuning.h"
#include "util/math.h"

namespace {
constexpr mixxx::audio::SampleRate kStartupSamplerate(44100);
constexpr double kMinimumFrequency = 10.0;
constexpr double kMaximumFrequency = static_cast<double>(kStartupSamplerate) / 2.0;
constexpr double kStartupMidFreq = 1100.0;
constexpr double kStartupHighBellFreq = 5000.0;
constexpr double kQBoost = 0.3;
constexpr double kQKill = 0.9;
constexpr double kQLowKillShelve = 0.4;
constexpr double kQHighKillShelve = 0.4;
constexpr double kKillGain = -23;
constexpr double kBesselStartRatio = 0.25;

double getCenterFrequency(double low, double high) {
    double scaleLow = log10(low);
    double scaleHigh = log10(high);

    double scaleCenter = (scaleHigh - scaleLow) / 2 + scaleLow;
    return pow(10, scaleCenter);
}

double knobValueToBiquadGainDb(double value, bool kill) {
    if (kill) {
        return kKillGain;
    }
    if (value > kBesselStartRatio) {
        return ratio2db(value);
    }
    double startDB = ratio2db(kBesselStartRatio);
    value = 1 - (value / kBesselStartRatio);
    return (kKillGain - startDB) * value + startDB;
}

double knobValueToBesselRatio(double value, bool kill) {
    if (kill) {
        return 0.0;
    }
    return math_min(value / kBesselStartRatio, 1.0);
}

/// Creates the [TrackStar] knob (main thread) and returns a proxy for the engine
PollingControlProxy tuningProxy(const QString& key, double defaultValue) {
    trackstar::tuning(key, defaultValue);
    return PollingControlProxy(ConfigKey(QStringLiteral("[TrackStar]"), key));
}

} // anonymous namespace

// static
QString BiquadFullKillEQEffect::getId() {
    return "org.mixxx.effects.biquadfullkilleq";
}

// static
EffectManifestPointer BiquadFullKillEQEffect::getManifest() {
    EffectManifestPointer pManifest(new EffectManifest());
    pManifest->setId(getId());
    pManifest->setName(QObject::tr("Biquad Full Kill Equalizer"));
    pManifest->setShortName(QObject::tr("BQ EQ/ISO"));
    pManifest->setAuthor("The Mixxx Team");
    pManifest->setVersion("1.0");
    pManifest->setDescription(
            QObject::tr(
                    "A 3-band Equalizer that combines an Equalizer and an "
                    "Isolator circuit to offer gentle slopes and full kill.") +
            " " + EqualizerUtil::adjustFrequencyShelvesTip());
    pManifest->setEffectRampsFromDry(true);
    pManifest->setIsMixingEQ(true);

    EqualizerUtil::createCommonParameters(pManifest.data(), false);
    return pManifest;
}

BiquadFullKillEQEffectGroupState::BiquadFullKillEQEffectGroupState(
        const mixxx::EngineParameters& engineParameters)
        : EffectState(engineParameters),
          m_pLowBuf(engineParameters.samplesPerBuffer()),
          m_pBandBuf(engineParameters.samplesPerBuffer()),
          m_pHighBuf(engineParameters.samplesPerBuffer()),
          m_tempBuf(engineParameters.samplesPerBuffer()),
          m_oldLowBoost(0),
          m_oldMidBoost(0),
          m_oldHighBoost(0),
          m_oldLowKill(0),
          m_oldMidKill(0),
          m_oldHighKill(0),
          m_oldLow(1.0),
          m_oldMid(1.0),
          m_oldHigh(1.0),
          m_loFreqCorner(0),
          m_highFreqCorner(0),
          m_lowCenter(0),
          m_midCenter(0),
          m_highCenter(0),
          m_highBellHz(0),
          m_rampHoldOff(LVMixEQEffectGroupStateConstants::kRampDone),
          m_groupDelay(0),
          m_oldSampleRate(kStartupSamplerate) {
    // Initialize the filters with default parameters

    m_lowBoost = std::make_unique<EngineFilterBiquad1Peaking>(
            kStartupSamplerate, LVMixEQEffectGroupStateConstants::kStartupLoFreq, kQBoost);
    m_midBoost = std::make_unique<EngineFilterBiquad1Peaking>(
            kStartupSamplerate, kStartupMidFreq, kQBoost);
    m_highBoost = std::make_unique<EngineFilterBiquad1Peaking>(
            kStartupSamplerate, LVMixEQEffectGroupStateConstants::kStartupHiFreq, kQBoost);
    m_lowKill =
            std::make_unique<EngineFilterBiquad1LowShelving>(kStartupSamplerate,
                    LVMixEQEffectGroupStateConstants::kStartupLoFreq * 2,
                    kQLowKillShelve);
    m_midKill = std::make_unique<EngineFilterBiquad1Peaking>(
            kStartupSamplerate, kStartupMidFreq, kQKill);
    m_highKill = std::make_unique<EngineFilterBiquad1HighShelving>(
            kStartupSamplerate,
            LVMixEQEffectGroupStateConstants::kStartupHiFreq / 2,
            kQHighKillShelve);
    m_highBell = std::make_unique<EngineFilterBiquad1Peaking>(
            kStartupSamplerate, kStartupHighBellFreq, kQKill);
    m_lvMixIso = std::make_unique<
            LVMixEQEffectGroupState<EngineFilterBessel4Low>>(engineParameters);

    setFilters(
            mixxx::audio::SampleRate(
                    static_cast<mixxx::audio::SampleRate::value_t>(kStartupSamplerate)),
            LVMixEQEffectGroupStateConstants::kStartupLoFreq,
            LVMixEQEffectGroupStateConstants::kStartupHiFreq,
            getCenterFrequency(kMinimumFrequency,
                    LVMixEQEffectGroupStateConstants::kStartupLoFreq),
            kStartupMidFreq,
            getCenterFrequency(LVMixEQEffectGroupStateConstants::kStartupHiFreq,
                    kMaximumFrequency),
            0);
}

void BiquadFullKillEQEffectGroupState::setFilters(
        mixxx::audio::SampleRate sampleRate,
        double lowFreqCorner,
        double highFreqCorner,
        double lowCenter,
        double midCenter,
        double highCenter,
        double highBellHz) {
    m_lowBoost->setFrequencyCorners(
            sampleRate, lowCenter, kQBoost, m_oldLowBoost);
    m_midBoost->setFrequencyCorners(
            sampleRate, midCenter, kQBoost, m_oldMidBoost);
    m_highBoost->setFrequencyCorners(
            sampleRate, highCenter, kQBoost, m_oldHighBoost);
    m_lowKill->setFrequencyCorners(
            sampleRate, lowCenter * 2, kQLowKillShelve, m_oldLowKill);
    m_midKill->setFrequencyCorners(
            sampleRate, midCenter, kQKill, m_oldMidKill);
    m_highKill->setFrequencyCorners(
            sampleRate, highCenter / 2, kQHighKillShelve, m_oldHighKill);

    if (highBellHz > 0) {
        m_highBell->setFrequencyCorners(
                sampleRate, highBellHz, kQKill, m_oldHighKill);
    }

    m_lvMixIso->setFilters(sampleRate, lowFreqCorner, highFreqCorner);
}

BiquadFullKillEQEffect::BiquadFullKillEQEffect()
        : m_pLoFreqCorner(kMixerProfile, kLowEqFrequency),
          m_pHiFreqCorner(kMixerProfile, kHighEqFrequency),
          m_lowHz(tuningProxy(QStringLiteral("eq_low_hz"), 120.0)),
          m_midHz(tuningProxy(QStringLiteral("eq_mid_hz"), 1500.0)),
          m_highHz(tuningProxy(QStringLiteral("eq_high_hz"), 7500.0)),
          m_highBell(tuningProxy(QStringLiteral("eq_high_bell_hz"), 4000.0)) {
    // TrackStar: upstream puts the mid knob at 790 Hz (between the corners),
    // which takes the warmth out of a track but leaves the harshness in. The
    // high shelf (3.7 kHz upstream) moves up along with it, so that the two
    // knobs do not work on the same range.
}

void BiquadFullKillEQEffect::loadEngineEffectParameters(
        const QMap<QString, EngineEffectParameterPointer>& parameters) {
    m_pPotLow = parameters.value("low");
    m_pPotMid = parameters.value("mid");
    m_pPotHigh = parameters.value("high");
    m_pKillLow = parameters.value("killLow");
    m_pKillMid = parameters.value("killMid");
    m_pKillHigh = parameters.value("killHigh");
}

// BiquadFullKillEQEffect::~BiquadFullKillEQEffect() {
// }

void BiquadFullKillEQEffect::processChannel(
        BiquadFullKillEQEffectGroupState* pState,
        const CSAMPLE* pInput,
        CSAMPLE* pOutput,
        const mixxx::EngineParameters& engineParameters,
        const EffectEnableState enableState,
        const GroupFeatureState& groupFeatures) {
    Q_UNUSED(groupFeatures);

    const double lowHz = m_lowHz.get();
    const double midHz = m_midHz.get();
    const double highHz = m_highHz.get();
    const double bellHz = m_highBell.get();
    const double highBellHz = bellHz > 0 ? math_clamp(bellHz, 1000.0, 16000.0) : 0;
    const double loCorner = m_pLoFreqCorner.get();
    const double hiCorner = m_pHiFreqCorner.get();
    // The shelves that cut sit at twice (low) and half (high) the centre
    // frequency, the bells that boost at the centre itself.
    const double lowCenter = lowHz > 0
            ? math_clamp(lowHz, 30.0, 500.0) / 2
            : getCenterFrequency(kMinimumFrequency, loCorner);
    const double midCenter = midHz > 0
            ? math_clamp(midHz, 200.0, 8000.0)
            : getCenterFrequency(loCorner, hiCorner);
    const double highCenter = highHz > 0
            ? math_clamp(highHz, 1000.0, 9000.0) * 2
            : getCenterFrequency(hiCorner, kMaximumFrequency);

    if (pState->m_oldSampleRate != engineParameters.sampleRate() ||
            pState->m_lowCenter != lowCenter ||
            pState->m_midCenter != midCenter ||
            pState->m_highCenter != highCenter ||
            pState->m_highBellHz != highBellHz ||
            pState->m_loFreqCorner != loCorner ||
            pState->m_highFreqCorner != hiCorner) {
        pState->m_loFreqCorner = loCorner;
        pState->m_highFreqCorner = hiCorner;
        pState->m_lowCenter = lowCenter;
        pState->m_midCenter = midCenter;
        pState->m_highCenter = highCenter;
        pState->m_highBellHz = highBellHz;
        pState->m_oldSampleRate = engineParameters.sampleRate();
        pState->setFilters(engineParameters.sampleRate(),
                loCorner,
                hiCorner,
                lowCenter,
                midCenter,
                highCenter,
                highBellHz);
    }

    // Ramp to dry, when disabling, this will ramp from dry when enabling as well
    double bqGainLow = 0;
    double bqGainMid = 0;
    double bqGainHigh = 0;
    if (enableState != EffectEnableState::Disabling) {
        bqGainLow = knobValueToBiquadGainDb(
                m_pPotLow->value(), m_pKillLow->toBool());
        bqGainMid = knobValueToBiquadGainDb(
                m_pPotMid->value(), m_pKillMid->toBool());
        bqGainHigh = knobValueToBiquadGainDb(
                m_pPotHigh->value(), m_pKillHigh->toBool());
    }

    int activeFilters = 0;

    if (bqGainLow > 0.0 || pState->m_oldLowBoost > 0.0) {
        ++activeFilters;
    }
    if (bqGainLow < 0.0 || pState->m_oldLowKill < 0.0) {
        ++activeFilters;
    }
    if (bqGainMid > 0.0 || pState->m_oldMidBoost > 0.0) {
        ++activeFilters;
    }
    if (bqGainMid < 0.0 || pState->m_oldMidKill < 0.0) {
        ++activeFilters;
    }
    if (bqGainHigh > 0.0 || pState->m_oldHighBoost > 0.0) {
        ++activeFilters;
    }
    if (bqGainHigh < 0.0 || pState->m_oldHighKill < 0.0) {
        ++activeFilters;
    }

    QVarLengthArray<const CSAMPLE*, 6> inBuffer;
    QVarLengthArray<CSAMPLE*, 6> outBuffer;

    if (activeFilters % 2 == 0) {
        inBuffer.append(pInput);
        outBuffer.append(pState->m_tempBuf.data());

        inBuffer.append(pState->m_tempBuf.data());
        outBuffer.append(pOutput);

        inBuffer.append(pOutput);
        outBuffer.append(pState->m_tempBuf.data());

        inBuffer.append(pState->m_tempBuf.data());
        outBuffer.append(pOutput);

        inBuffer.append(pOutput);
        outBuffer.append(pState->m_tempBuf.data());

        inBuffer.append(pState->m_tempBuf.data());
        outBuffer.append(pOutput);
    } else {
        inBuffer.append(pInput);
        outBuffer.append(pOutput);

        inBuffer.append(pOutput);
        outBuffer.append(pState->m_tempBuf.data());

        inBuffer.append(pState->m_tempBuf.data());
        outBuffer.append(pOutput);

        inBuffer.append(pOutput);
        outBuffer.append(pState->m_tempBuf.data());

        inBuffer.append(pState->m_tempBuf.data());
        outBuffer.append(pOutput);

        inBuffer.append(pOutput);
        outBuffer.append(pState->m_tempBuf.data());
    }

    int bufIndex = 0;

    if (bqGainLow > 0.0 || pState->m_oldLowBoost > 0.0) {
        if (bqGainLow != pState->m_oldLowBoost) {
            pState->m_lowBoost->setFrequencyCorners(
                    engineParameters.sampleRate(), lowCenter, kQBoost, bqGainLow);
            pState->m_oldLowBoost = bqGainLow;
        }
        if (bqGainLow > 0.0) {
            pState->m_lowBoost->process(
                    inBuffer[bufIndex], outBuffer[bufIndex], engineParameters.samplesPerBuffer());
        } else {
            pState->m_lowBoost->processAndPauseFilter(
                    inBuffer[bufIndex], outBuffer[bufIndex], engineParameters.samplesPerBuffer());
        }
        ++bufIndex;
    } else {
        pState->m_lowBoost->pauseFilter();
    }

    if (bqGainLow < 0.0 || pState->m_oldLowKill < 0.0) {
        if (bqGainLow != pState->m_oldLowKill) {
            pState->m_lowKill->setFrequencyCorners(
                    engineParameters.sampleRate(), lowCenter * 2, kQLowKillShelve, bqGainLow);
            pState->m_oldLowKill = bqGainLow;
        }
        if (bqGainLow < 0.0) {
            pState->m_lowKill->process(
                    inBuffer[bufIndex], outBuffer[bufIndex], engineParameters.samplesPerBuffer());
        } else {
            pState->m_lowKill->processAndPauseFilter(
                    inBuffer[bufIndex], outBuffer[bufIndex], engineParameters.samplesPerBuffer());
        }
        ++bufIndex;
    } else {
        pState->m_lowKill->pauseFilter();
    }

    if (bqGainMid > 0.0 || pState->m_oldMidBoost > 0.0) {
        if (bqGainMid != pState->m_oldMidBoost) {
            pState->m_midBoost->setFrequencyCorners(
                    engineParameters.sampleRate(), midCenter, kQBoost, bqGainMid);
            pState->m_oldMidBoost = bqGainMid;
        }
        if (bqGainMid > 0.0) {
            pState->m_midBoost->process(
                    inBuffer[bufIndex], outBuffer[bufIndex], engineParameters.samplesPerBuffer());
        } else {
            pState->m_midBoost->processAndPauseFilter(
                    inBuffer[bufIndex], outBuffer[bufIndex], engineParameters.samplesPerBuffer());
        }
        ++bufIndex;
    } else {
        pState->m_midBoost->pauseFilter();
    }

    if (bqGainMid < 0.0 || pState->m_oldMidKill < 0.0) {
        if (bqGainMid != pState->m_oldMidKill) {
            pState->m_midKill->setFrequencyCorners(
                    engineParameters.sampleRate(), midCenter, kQKill, bqGainMid);
            pState->m_oldMidKill = bqGainMid;
        }
        if (bqGainMid < 0.0) {
            pState->m_midKill->process(
                    inBuffer[bufIndex], outBuffer[bufIndex], engineParameters.samplesPerBuffer());
        } else {
            pState->m_midKill->processAndPauseFilter(
                    inBuffer[bufIndex], outBuffer[bufIndex], engineParameters.samplesPerBuffer());
        }
        ++bufIndex;
    } else {
        pState->m_midKill->pauseFilter();
    }

    if (bqGainHigh > 0.0 || pState->m_oldHighBoost > 0.0) {
        if (bqGainHigh != pState->m_oldHighBoost) {
            pState->m_highBoost->setFrequencyCorners(
                    engineParameters.sampleRate(), highCenter, kQBoost, bqGainHigh);
            pState->m_oldHighBoost = bqGainHigh;
        }
        if (bqGainHigh > 0.0) {
            pState->m_highBoost->process(
                    inBuffer[bufIndex], outBuffer[bufIndex], engineParameters.samplesPerBuffer());
        } else {
            pState->m_highBoost->processAndPauseFilter(
                    inBuffer[bufIndex], outBuffer[bufIndex], engineParameters.samplesPerBuffer());
        }
        ++bufIndex;
    } else {
        pState->m_highBoost->pauseFilter();
    }

    if (bqGainHigh < 0.0 || pState->m_oldHighKill < 0.0) {
        if (bqGainHigh != pState->m_oldHighKill) {
            if (highBellHz > 0) {
                pState->m_highBell->setFrequencyCorners(
                        engineParameters.sampleRate(), highBellHz, kQKill, bqGainHigh);
            } else {
                pState->m_highKill->setFrequencyCorners(
                        engineParameters.sampleRate(),
                        highCenter / 2,
                        kQHighKillShelve,
                        bqGainHigh);
            }
            pState->m_oldHighKill = bqGainHigh;
        }
        const auto cutHigh = [&](auto* pFilter, auto* pUnused) {
            if (bqGainHigh < 0.0) {
                pFilter->process(inBuffer[bufIndex],
                        outBuffer[bufIndex],
                        engineParameters.samplesPerBuffer());
            } else {
                pFilter->processAndPauseFilter(inBuffer[bufIndex],
                        outBuffer[bufIndex],
                        engineParameters.samplesPerBuffer());
            }
            pUnused->pauseFilter();
        };
        if (highBellHz > 0) {
            cutHigh(pState->m_highBell.get(), pState->m_highKill.get());
        } else {
            cutHigh(pState->m_highKill.get(), pState->m_highBell.get());
        }
        ++bufIndex;
    } else {
        pState->m_highKill->pauseFilter();
        pState->m_highBell->pauseFilter();
    }

    if (activeFilters == 0 && pOutput != pInput) {
        SampleUtil::copy(pOutput, pInput, engineParameters.samplesPerBuffer());
    }

    if (enableState == EffectEnableState::Disabling) {
        pState->m_lowBoost->pauseFilter();
        pState->m_midBoost->pauseFilter();
        pState->m_highBoost->pauseFilter();
        pState->m_lowKill->pauseFilter();
        pState->m_midKill->pauseFilter();
        pState->m_highKill->pauseFilter();
        pState->m_highBell->pauseFilter();
    }

    if (enableState == EffectEnableState::Disabling) {
        pState->m_lvMixIso->processChannelAndPause(
                pOutput, pOutput, engineParameters.samplesPerBuffer());
    } else {
        double fLow = knobValueToBesselRatio(
                m_pPotLow->value(), m_pKillLow->toBool());
        double fMid = knobValueToBesselRatio(
                m_pPotMid->value(), m_pKillMid->toBool());
        // With the bell only the kill button takes away the highs completely
        double fHigh = knobValueToBesselRatio(
                highBellHz > 0 ? 1.0 : m_pPotHigh->value(), m_pKillHigh->toBool());
        pState->m_lvMixIso->processChannel(pOutput,
                pOutput,
                engineParameters.samplesPerBuffer(),
                engineParameters.sampleRate(),
                fLow,
                fMid,
                fHigh,
                m_pLoFreqCorner.get(),
                m_pHiFreqCorner.get());
    }
}

#include "Voice.hpp"

#include <algorithm>
#include <cmath>

namespace cellular48 {

float Voice::computeVelocityGain(float velocity,
                                 float velToGain,
                                 float velCurve,
                                 bool allowAccentBoost) noexcept {
    const float v = std::max(0.0f, std::min(1.0f, velocity));
    const float depth = std::max(0.0f, std::min(1.0f, velToGain));
    const float curve = std::max(-1.0f, std::min(1.0f, velCurve));

    if (depth <= 0.0f) {
        return 1.0f;
    }

    // MIDI 100 (kReferenceVelocity) is the 0 dB unity reference for the original sample.
    if (v >= kReferenceVelocity) {
        if (!allowAccentBoost || v <= kReferenceVelocity + 1e-6f) {
            return 1.0f;
        }
        // Above MIDI 100 (101..127): smooth accent boost up to +2.5 dB
        const float over = (v - kReferenceVelocity) / (1.0f - kReferenceVelocity);
        const float boostDb = 2.5f * over * depth;
        return std::pow(10.0f, boostDb / 20.0f);
    }

    if (v <= 0.0f && depth >= 0.9999f) {
        return 0.0f;
    }

    // Normalize 0..100 to 0.0..1.0
    const float u = v / kReferenceVelocity;
    float shaped = u;
    if (u > 0.0f && curve != 0.0f) {
        const float exponent = std::pow(2.0f, curve * 2.0f);
        shaped = std::pow(u, exponent);
    }

    // Perceptual logarithmic (dB) attenuation below MIDI 100: up to -42 dB dynamic range
    const float rangeDb = 42.0f * depth;
    const float db = (shaped - 1.0f) * rangeDb;
    return std::pow(10.0f, db / 20.0f);
}

float Voice::computeVelocityFilterCutoff(float velocity, float velToFilter) noexcept {
    const float v = std::max(0.0f, std::min(1.0f, velocity));
    const float amount = std::max(0.0f, std::min(1.0f, velToFilter));
    // At or above MIDI 100 (original sample reference): filter completely bypassed!
    if (amount <= 0.001f || v >= kReferenceVelocity - 1e-5f) {
        return 20000.0f;
    }
    const float u = v / kReferenceVelocity;
    const float closeness = (1.0f - u) * amount;
    return 20000.0f * std::pow(1200.0f / 20000.0f, closeness);
}

void Voice::prepare(double sampleRate) noexcept {
    m_sampleRate = sampleRate > 1.0 ? sampleRate : 44100.0;
    m_augment.prepare(m_sampleRate);
    m_velLpfL.prepare(m_sampleRate);
    m_velLpfR.prepare(m_sampleRate);
    m_gainSmoother.prepare(m_sampleRate, 6.0f);
    m_panSmoother.prepare(m_sampleRate, 6.0f);
    m_depthSmoother.prepare(m_sampleRate, 7.0f);
    m_cc4Smoother.prepare(m_sampleRate, 6.0f);
    reset();
}

void Voice::reset() noexcept {
    m_state = State::Idle;
    m_cellIndex = -1;
    m_outputBus = 0;
    m_chokeGroup = 0;
    m_buffer = nullptr;
    m_readPos = 0.0;
    m_envStage = EnvStage::Done;
    m_envValue = 0.0f;
    m_fadeGain = 1.0f;
    m_fadeStep = 0.0f;
    m_cc4DampGain = 1.0f;
    m_lastCc4Open = -1.0f;
    m_cachedCc4DampCoeff = 1.0f;
    m_velFilterActive = false;
    m_velLpfL.reset();
    m_velLpfR.reset();
    m_augment.reset();
}

void Voice::start(int cellIndex,
                  const SampleBuffer* buffer,
                  const CellParams& params,
                  float velocity,
                  float deltaTimeMs,
                  uint32_t seed,
                  float hiHatOpenness,
                  uint64_t ageCounter) noexcept {
    if (!buffer || buffer->empty()) {
        reset();
        return;
    }

    m_cellIndex = cellIndex;
    m_buffer = buffer;
    m_outputBus = std::max(0, std::min(7, params.outputBus));
    m_chokeGroup = std::max(0, std::min(8, params.chokeGroup));
    m_mode = params.mode;
    m_profile = params.augmentProfile;
    m_oneShot = params.oneShot;
    m_velocity = std::max(0.0f, std::min(1.0f, velocity));
    const bool allowAccentBoost = (m_mode == CellMode::Hybrid);
    m_velGain = computeVelocityGain(m_velocity, params.velToGain, params.velCurve, allowAccentBoost);
    m_age = ageCounter;

    // Velocity-to-LPF filter: bypassed at or above MIDI 100 (original sample reference) or velToFilter == 0
    m_velLpfL.reset();
    m_velLpfR.reset();
    if (params.velToFilter > 0.001f && m_velocity < kReferenceVelocity - 1e-5f) {
        const float cutoff = computeVelocityFilterCutoff(m_velocity, params.velToFilter);
        m_velLpfL.setParams(cutoff, 0.707f, TptSvf::Mode::LowPass);
        m_velLpfR.setParams(cutoff, 0.707f, TptSvf::Mode::LowPass);
        m_velFilterActive = true;
    } else {
        m_velFilterActive = false;
    }

    const size_t totalFrames = buffer->numFrames();
    const float sNorm = std::max(0.0f, std::min(1.0f, params.startNorm));
    const float eNorm = std::max(sNorm, std::min(1.0f, params.endNorm));
    m_startFrame = static_cast<size_t>(std::floor(sNorm * static_cast<float>(totalFrames)));
    m_endFrame = static_cast<size_t>(std::ceil(eNorm * static_cast<float>(totalFrames)));
    if (m_endFrame > totalFrames) m_endFrame = totalFrames;
    if (m_startFrame >= m_endFrame) {
        reset();
        return;
    }

    m_readPos = static_cast<double>(m_startFrame);
    const double srRatio = static_cast<double>(buffer->sampleRate) / m_sampleRate;
    const double tuneRatio = (params.tuneSemitones == 0.0f)
                                 ? 1.0
                                 : std::pow(2.0, static_cast<double>(params.tuneSemitones) / 12.0);
    m_baseIncrement = srRatio * tuneRatio;

    // AHDSR setup (bypassed cleanly at unity 1.0 when ampEnvEnabled == false)
    if (!params.ampEnvEnabled) {
        m_sustainLevel = 1.0f;
        m_envValue = 1.0f;
        m_attackStep = 1.0f;
        m_holdSamplesRemaining = 0;
        m_decayCoeff = 0.0f;
        m_envStage = EnvStage::Sustain;
    } else {
        m_sustainLevel = std::max(0.0f, std::min(1.0f, params.sustain));
        if (params.attackMs <= 0.001f) {
            m_envValue = 1.0f;
            m_attackStep = 1.0f;
            m_holdSamplesRemaining = static_cast<uint32_t>((params.holdMs * 0.001) * m_sampleRate);
            if (m_holdSamplesRemaining > 0) {
                m_envStage = EnvStage::Hold;
            } else if (params.decayMs > 0.001f && m_sustainLevel < 1.0f) {
                m_envStage = EnvStage::Decay;
            } else {
                m_envStage = EnvStage::Sustain;
                m_envValue = m_sustainLevel;
            }
        } else {
            m_envValue = 0.0f;
            m_attackStep = static_cast<float>(1.0 / ((params.attackMs * 0.001) * m_sampleRate));
            m_holdSamplesRemaining = static_cast<uint32_t>((params.holdMs * 0.001) * m_sampleRate);
            m_envStage = EnvStage::Attack;
        }

        if (params.decayMs > 0.001f) {
            m_decayCoeff = static_cast<float>(std::exp(-4.6 / ((params.decayMs * 0.001) * m_sampleRate)));
        } else {
            m_decayCoeff = 0.0f;
        }
    }

    const double relSamples = std::max(1.0, (params.releaseMs * 0.001) * m_sampleRate);
    m_releaseStep = static_cast<float>(1.0 / relSamples);

    m_fadeGain = 1.0f;
    m_fadeStep = 0.0f;
    m_cc4DampGain = 1.0f;
    m_lastCc4Open = -1.0f;
    m_cachedCc4DampCoeff = 1.0f;

    m_gainSmoother.reset(params.gain);
    m_panSmoother.reset(params.pan);
    m_depthSmoother.reset(params.dynamicDepth);
    m_cc4Smoother.reset(hiHatOpenness);

    if (m_mode == CellMode::Hybrid) {
        m_augment.trigger(m_profile, m_velocity, params.dynamicDepth, deltaTimeMs, seed);
    }

    m_state = State::Playing;
}

void Voice::noteOff() noexcept {
    if (m_state == State::Playing && !m_oneShot && m_envStage != EnvStage::Release && m_envStage != EnvStage::Done) {
        m_envStage = EnvStage::Release;
    }
}

void Voice::triggerFadeOut(float fadeMs) noexcept {
    if (m_state == State::Idle) return;
    const float samples = std::max(1.0f, static_cast<float>((fadeMs * 0.001) * m_sampleRate));
    if (m_state != State::Choking) {
        m_state = State::Choking;
        m_fadeStep = m_fadeGain / samples;
    } else {
        // Keep faster fade if already choking
        const float newStep = m_fadeGain / samples;
        if (newStep > m_fadeStep) {
            m_fadeStep = newStep;
        }
    }
}

float Voice::nextEnvelopeSample() noexcept {
    switch (m_envStage) {
        case EnvStage::Attack: {
            m_envValue += m_attackStep;
            if (m_envValue >= 1.0f) {
                m_envValue = 1.0f;
                if (m_holdSamplesRemaining > 0) {
                    m_envStage = EnvStage::Hold;
                } else if (m_decayCoeff > 0.0f && m_sustainLevel < 1.0f) {
                    m_envStage = EnvStage::Decay;
                } else {
                    m_envStage = EnvStage::Sustain;
                    m_envValue = m_sustainLevel;
                }
            }
            return m_envValue;
        }
        case EnvStage::Hold: {
            if (m_holdSamplesRemaining > 0) {
                --m_holdSamplesRemaining;
            }
            if (m_holdSamplesRemaining == 0) {
                if (m_decayCoeff > 0.0f && m_sustainLevel < 1.0f) {
                    m_envStage = EnvStage::Decay;
                } else {
                    m_envStage = EnvStage::Sustain;
                    m_envValue = m_sustainLevel;
                }
            }
            return 1.0f;
        }
        case EnvStage::Decay: {
            m_envValue = m_sustainLevel + (m_envValue - m_sustainLevel) * m_decayCoeff;
            if (std::fabs(m_envValue - m_sustainLevel) < 1e-5f) {
                m_envValue = m_sustainLevel;
                m_envStage = EnvStage::Sustain;
            }
            return m_envValue;
        }
        case EnvStage::Sustain: {
            return m_envValue;
        }
        case EnvStage::Release: {
            m_envValue -= m_releaseStep;
            if (m_envValue <= 0.0f) {
                m_envValue = 0.0f;
                m_envStage = EnvStage::Done;
            }
            return m_envValue;
        }
        case EnvStage::Done:
        default:
            return 0.0f;
    }
}

void Voice::renderAdd(float* outL,
                      float* outR,
                      uint32_t numFrames,
                      const CellParams& liveParams,
                      float hiHatOpenness,
                      float masterGain) noexcept {
    if (m_state == State::Idle || !m_buffer || numFrames == 0) return;

    m_gainSmoother.setTarget(liveParams.gain);
    m_panSmoother.setTarget(liveParams.pan);
    m_depthSmoother.setTarget(liveParams.dynamicDepth);
    m_cc4Smoother.setTarget(hiHatOpenness);

    const float* srcL = m_buffer->left.data();
    const float* srcR = m_buffer->right.data();
    const size_t totalFrames = m_buffer->numFrames();

    // Fast SIMD-friendly path for Standard Mode with settled gain/pan and unity pitch
    const bool isFastStandard =
        (m_mode == CellMode::Standard) &&
        (!m_velFilterActive) &&
        (m_state == State::Playing) &&
        (m_baseIncrement == 1.0) &&
        (m_envStage == EnvStage::Sustain) &&
        (m_gainSmoother.current() == m_gainSmoother.target()) &&
        (m_panSmoother.current() == m_panSmoother.target());

    if (isFastStandard) {
        const size_t idx = static_cast<size_t>(m_readPos);
        if (idx >= m_endFrame) {
            reset();
            return;
        }
        const size_t avail = m_endFrame - idx;
        const uint32_t count = static_cast<uint32_t>(std::min<size_t>(numFrames, avail));
        const float gain = m_gainSmoother.current() * m_velGain * m_envValue * masterGain;
        const float pan = std::max(-1.0f, std::min(1.0f, m_panSmoother.current()));
        const float gainL = gain * ((pan > 0.0f) ? (1.0f - pan) : 1.0f);
        const float gainR = gain * ((pan < 0.0f) ? (1.0f + pan) : 1.0f);

        if (!liveParams.forceMono) {
            if (gainL == 1.0f && gainR == 1.0f) {
                for (uint32_t i = 0; i < count; ++i) {
                    outL[i] += srcL[idx + i];
                    outR[i] += srcR[idx + i];
                }
            } else {
                for (uint32_t i = 0; i < count; ++i) {
                    outL[i] += srcL[idx + i] * gainL;
                    outR[i] += srcR[idx + i] * gainR;
                }
            }
        } else {
            const float halfGainL = 0.5f * gainL;
            const float halfGainR = 0.5f * gainR;
            for (uint32_t i = 0; i < count; ++i) {
                const float mono = srcL[idx + i] + srcR[idx + i];
                outL[i] += mono * halfGainL;
                outR[i] += mono * halfGainR;
            }
        }

        const size_t newIdx = idx + count;
        m_readPos = static_cast<double>(newIdx);
        if (newIdx >= m_endFrame) {
            reset();
        }
        return;
    }

    for (uint32_t i = 0; i < numFrames; ++i) {
        if (m_readPos >= static_cast<double>(m_endFrame)) {
            reset();
            return;
        }

        const float env = nextEnvelopeSample();
        if (m_envStage == EnvStage::Done) {
            reset();
            return;
        }

        const float pitchRatio = (m_mode == CellMode::Hybrid) ? m_augment.nextPitchRatio() : 1.0f;
        const double inc = m_baseIncrement * static_cast<double>(pitchRatio);

        float sampleL = 0.0f;
        float sampleR = 0.0f;

        const size_t idx1 = static_cast<size_t>(m_readPos);
        const float frac = static_cast<float>(m_readPos - static_cast<double>(idx1));

        if (frac == 0.0f && inc == 1.0) {
            sampleL = srcL[idx1];
            sampleR = srcR[idx1];
        } else {
            const size_t idx0 = (idx1 > 0) ? (idx1 - 1) : 0;
            const size_t idx2 = std::min(idx1 + 1, totalFrames - 1);
            const size_t idx3 = std::min(idx1 + 2, totalFrames - 1);
            sampleL = cubicInterpolate(srcL[idx0], srcL[idx1], srcL[idx2], srcL[idx3], frac);
            sampleR = cubicInterpolate(srcR[idx0], srcR[idx1], srcR[idx2], srcR[idx3], frac);
        }

        m_readPos += inc;

        if (m_velFilterActive) {
            sampleL = m_velLpfL.process(sampleL);
            sampleR = m_velLpfR.process(sampleR);
        }

        if (m_mode == CellMode::Hybrid) {
            const float depth = m_depthSmoother.process();
            const float open = m_cc4Smoother.process();
            m_augment.processSample(sampleL, sampleR, depth, open);

            // Metallic profile CC4 continuous choke damping (cached exp coeff)
            if (m_profile == AugmentProfile::Metallic && open < 0.98f) {
                if (std::fabs(open - m_lastCc4Open) > 1e-3f) {
                    m_lastCc4Open = open;
                    const double dampTauSec = 0.015 + static_cast<double>(open) * 0.35;
                    m_cachedCc4DampCoeff = static_cast<float>(std::exp(-1.0 / (dampTauSec * m_sampleRate)));
                }
                m_cc4DampGain = flushDenormal(m_cc4DampGain * m_cachedCc4DampCoeff);
                sampleL *= m_cc4DampGain;
                sampleR *= m_cc4DampGain;
            }
        }

        if (liveParams.forceMono) {
            const float mono = 0.5f * (sampleL + sampleR);
            sampleL = mono;
            sampleR = mono;
        }

        const float gain = m_gainSmoother.process() * m_velGain * env * masterGain;
        const float pan = std::max(-1.0f, std::min(1.0f, m_panSmoother.process()));
        // Linear center-unity pan: pan=0 -> L=1.0, R=1.0
        const float panL = (pan > 0.0f) ? (1.0f - pan) : 1.0f;
        const float panR = (pan < 0.0f) ? (1.0f + pan) : 1.0f;

        float fade = 1.0f;
        if (m_state == State::Choking) {
            fade = m_fadeGain;
            m_fadeGain -= m_fadeStep;
            if (m_fadeGain <= 0.0f) {
                outL[i] += sampleL * gain * panL * fade;
                outR[i] += sampleR * gain * panR * fade;
                reset();
                return;
            }
        }

        outL[i] += sampleL * gain * panL * fade;
        outR[i] += sampleR * gain * panR * fade;
    }
}

} // namespace cellular48

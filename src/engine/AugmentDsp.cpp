#include "AugmentDsp.hpp"

#include <algorithm>
#include <cmath>

namespace cellular48 {

void AugmentDsp::prepare(double sampleRate) noexcept {
    m_sampleRate = sampleRate > 1.0 ? sampleRate : 44100.0;
    m_wireBandpass.prepare(m_sampleRate);
    m_wireBandpass.setParams(4800.0f, 1.4f, TptSvf::Mode::BandPass);

    m_metallicLpfL.prepare(m_sampleRate);
    m_metallicLpfR.prepare(m_sampleRate);
    m_metallicLpfL.setParams(16000.0f, 0.707f, TptSvf::Mode::LowPass);
    m_metallicLpfR.setParams(16000.0f, 0.707f, TptSvf::Mode::LowPass);

    m_bodyPeakL.prepare(m_sampleRate);
    m_bodyPeakR.prepare(m_sampleRate);

    m_tiltL.prepare(m_sampleRate, 1100.0f);
    m_tiltR.prepare(m_sampleRate, 1100.0f);

    const float shimmerInc = 2.0f * kPi * 6850.0f / static_cast<float>(m_sampleRate);
    m_shimmerStepSin = std::sin(shimmerInc);
    m_shimmerStepCos = std::cos(shimmerInc);
    reset();
}

void AugmentDsp::reset() noexcept {
    m_pitchEnv = 0.0f;
    m_wireEnv = 0.0f;
    m_wireGain = 0.0f;
    m_shimmerSin = 0.0f;
    m_shimmerCos = 1.0f;
    m_lastMetallicOpen = -1.0f;
    m_transientEnv = 0.0f;
    m_antiMgActive = false;
    m_antiMgTiltOffset = 0.0f;

    m_allPassL.reset();
    m_allPassR.reset();
    m_wireBandpass.reset();
    m_metallicLpfL.reset();
    m_metallicLpfR.reset();
    m_bodyPeakL.reset();
    m_bodyPeakR.reset();
    m_tiltL.reset();
    m_tiltR.reset();
}

void AugmentDsp::trigger(AugmentProfile profile,
                         float velocity,
                         float dynamicDepth,
                         float deltaTimeMs,
                         uint32_t seed) noexcept {
    reset();
    m_profile = profile;
    m_velocity = std::max(0.0f, std::min(1.0f, velocity));
    const float depth = std::max(0.0f, std::min(1.0f, dynamicDepth));

    // MIDI 110 (kVelocityReference) is the neutral reference point for the original sample.
    // Below 110: original character preserved with only subtle natural softening.
    // Above 110 (111..127): over-110 accent processing engages progressively!
    const float over = (m_velocity > kVelocityReference)
                           ? std::min(1.0f, (m_velocity - kVelocityReference) / (1.0f - kVelocityReference))
                           : 0.0f;

    m_prng.seed(seed ^ 0xA5A55A5Au);

    // Fast transient attack punch envelope (~15 ms decay) ONLY engages above MIDI 100
    m_transientEnv = depth * over;
    m_transientDecayCoeff = static_cast<float>(std::exp(-1.0 / (0.015 * m_sampleRate)));

    // 1. Pitch Glide envelope (strictly 1.0 at <= MIDI 100 so original sample pitch stays intact!)
    if (m_profile == AugmentProfile::Membrane && over > 0.0f) {
        m_pitchEnv = depth * over * 0.35f;
        const double tauSec = 0.032;
        m_pitchDecayCoeff = static_cast<float>(std::exp(-1.0 / (tauSec * m_sampleRate)));
    } else if (m_profile == AugmentProfile::SnareRattler && over > 0.0f) {
        m_pitchEnv = depth * over * 0.08f;
        const double tauSec = 0.020;
        m_pitchDecayCoeff = static_cast<float>(std::exp(-1.0 / (tauSec * m_sampleRate)));
    } else {
        // Metallic & Rigid (and <= 100 on all profiles): strictly 1.0f
        m_pitchEnv = 0.0f;
        m_pitchDecayCoeff = 0.0f;
    }

    // 2. Snare Wire Exciter (engages above MIDI 100 for extra rim/wire sizzle)
    if (m_profile == AugmentProfile::SnareRattler && over > 0.0f) {
        m_wireEnv = 1.0f;
        m_wireGain = depth * (0.25f * over + 0.50f * over * over);
        const double wireTauSec = 0.055 + 0.085 * static_cast<double>(over);
        m_wireDecayCoeff = static_cast<float>(std::exp(-1.0 / (wireTauSec * m_sampleRate)));
    }

    // 3. Profile body & presence resonance (0 dB neutral at <= MIDI 100, boosts above 100)
    if (m_profile == AugmentProfile::Membrane) {
        const float boostDb = depth * over * 6.5f;
        m_bodyPeakL.setParams(110.0f, 1.15f, TptSvf::Mode::Peak, boostDb);
        m_bodyPeakR.setParams(110.0f, 1.15f, TptSvf::Mode::Peak, boostDb);
    } else if (m_profile == AugmentProfile::SnareRattler) {
        const float boostDb = depth * over * 6.0f;
        m_bodyPeakL.setParams(220.0f, 1.3f, TptSvf::Mode::Peak, boostDb);
        m_bodyPeakR.setParams(220.0f, 1.3f, TptSvf::Mode::Peak, boostDb);
    } else if (m_profile == AugmentProfile::Metallic) {
        const float boostDb = depth * over * 6.5f;
        m_bodyPeakL.setParams(7500.0f, 1.2f, TptSvf::Mode::Peak, boostDb);
        m_bodyPeakR.setParams(7500.0f, 1.2f, TptSvf::Mode::Peak, boostDb);
    } else if (m_profile == AugmentProfile::Rigid) {
        const float boostDb = depth * over * 7.5f;
        m_bodyPeakL.setParams(2600.0f, 1.7f, TptSvf::Mode::Peak, boostDb);
        m_bodyPeakR.setParams(2600.0f, 1.7f, TptSvf::Mode::Peak, boostDb);
    }

    // 4. Anti-Machine-Gun detection (rapid hits < 150ms)
    if (deltaTimeMs > 0.0f && deltaTimeMs < 150.0f) {
        m_antiMgActive = true;
        const float intensity = (1.0f - deltaTimeMs / 150.0f) * (0.35f + 0.65f * depth);
        const float apCoeffL = m_prng.nextBipolar() * 0.72f * intensity;
        const float apCoeffR = m_prng.nextBipolar() * 0.72f * intensity;
        m_allPassL.setCoeff(apCoeffL);
        m_allPassR.setCoeff(apCoeffR);
        m_antiMgTiltOffset = m_prng.nextBipolar() * 0.25f * intensity;
    } else {
        m_antiMgActive = false;
        m_antiMgTiltOffset = 0.0f;
    }
}

float AugmentDsp::nextPitchRatio() noexcept {
    if (m_profile == AugmentProfile::Metallic || m_profile == AugmentProfile::Rigid) {
        return 1.0f;
    }
    const float ratio = 1.0f + m_pitchEnv;
    m_pitchEnv = flushDenormal(m_pitchEnv * m_pitchDecayCoeff);
    return ratio;
}

void AugmentDsp::processSample(float& left,
                               float& right,
                               float dynamicDepth,
                               float hiHatOpenness) noexcept {
    const float depth = std::max(0.0f, std::min(1.0f, dynamicDepth));
    const float open = std::max(0.0f, std::min(1.0f, hiHatOpenness));

    const float over = (m_velocity > kVelocityReference)
                           ? std::min(1.0f, (m_velocity - kVelocityReference) / (1.0f - kVelocityReference))
                           : 0.0f;

    // Neutral tilt (0.0) at MIDI 110; subtle warmth below 110, crisp brightness above 110
    float baseTilt = 0.0f;
    if (m_velocity < kVelocityReference) {
        const float softness = 1.0f - (m_velocity / kVelocityReference);
        baseTilt = -0.35f * softness * depth;
    } else if (over > 0.0f) {
        baseTilt = 0.65f * over * depth;
    }
    const float velTilt = std::max(-1.0f, std::min(1.0f, baseTilt + m_antiMgTiltOffset));
    if (std::fabs(velTilt) > 1e-5f) {
        left = m_tiltL.process(left, velTilt);
        right = m_tiltR.process(right, velTilt);
    }

    // Transient attack punch boost only above MIDI 100
    const float attackBoost = 1.0f + m_transientEnv * 0.45f;
    m_transientEnv = flushDenormal(m_transientEnv * m_transientDecayCoeff);

    switch (m_profile) {
        case AugmentProfile::Membrane: {
            if (over > 0.0f) {
                left = m_bodyPeakL.process(left) * attackBoost;
                right = m_bodyPeakR.process(right) * attackBoost;
                const float drive = 1.0f + depth * over * 2.4f;
                left = asymmetricTanh(left, drive, 0.10f);
                right = asymmetricTanh(right, drive, 0.10f);
            }
            break;
        }

        case AugmentProfile::SnareRattler: {
            if (over > 0.0f) {
                left = m_bodyPeakL.process(left) * attackBoost;
                right = m_bodyPeakR.process(right) * attackBoost;
                if (m_wireEnv > 1e-5f && m_wireGain > 0.0f) {
                    const float noise = m_prng.nextBipolar();
                    const float wire = m_wireBandpass.process(noise) * m_wireEnv * m_wireGain;
                    left += wire;
                    right += wire;
                    m_wireEnv = flushDenormal(m_wireEnv * m_wireDecayCoeff);
                }
                const float drive = 1.0f + depth * over * 2.0f;
                left = asymmetricTanh(left, drive, 0.08f);
                right = asymmetricTanh(right, drive, 0.08f);
            }
            break;
        }

        case AugmentProfile::Metallic: {
            // CC4 hi-hat openness always active; recompute filter coeffs only when openness changes
            if (open < 0.99f) {
                if (std::fabs(open - m_lastMetallicOpen) > 1e-3f) {
                    m_lastMetallicOpen = open;
                    const float cutoff = 1800.0f + open * 16200.0f;
                    m_metallicLpfL.setParams(cutoff, 0.8f, TptSvf::Mode::LowPass);
                    m_metallicLpfR.copyCoeffsFrom(m_metallicLpfL);
                }
                left = m_metallicLpfL.process(left);
                right = m_metallicLpfR.process(right);
            }
            if (over > 0.0f) {
                left = m_bodyPeakL.process(left);
                right = m_bodyPeakR.process(right);
                const float shimmerDepth = depth * open * over * 0.28f;
                if (shimmerDepth > 1e-5f) {
                    const float mod = 1.0f + shimmerDepth * m_shimmerSin;
                    left *= mod;
                    right *= mod;
                    const float nextSin = m_shimmerSin * m_shimmerStepCos + m_shimmerCos * m_shimmerStepSin;
                    const float nextCos = m_shimmerCos * m_shimmerStepCos - m_shimmerSin * m_shimmerStepSin;
                    m_shimmerSin = nextSin;
                    m_shimmerCos = nextCos;
                }
            }
            break;
        }

        case AugmentProfile::Rigid: {
            if (over > 0.0f) {
                left = m_bodyPeakL.process(left) * attackBoost;
                right = m_bodyPeakR.process(right) * attackBoost;
                const float drive = 1.0f + depth * over * 2.2f;
                left = asymmetricTanh(left, drive, 0.06f);
                right = asymmetricTanh(right, drive, 0.06f);
            }
            break;
        }
    }

    // Anti-Machine-Gun all-pass phase dispersion
    if (m_antiMgActive) {
        left = m_allPassL.process(left);
        right = m_allPassR.process(right);
    }
}

} // namespace cellular48

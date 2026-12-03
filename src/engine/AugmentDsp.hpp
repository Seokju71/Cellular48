#pragma once

#include "DspUtils.hpp"

#include <cstdint>

namespace cellular48 {

enum class AugmentProfile : uint8_t {
    Membrane = 0,
    SnareRattler = 1,
    Metallic = 2,
    Rigid = 3
};

inline const char* augmentProfileName(AugmentProfile p) noexcept {
    switch (p) {
        case AugmentProfile::Membrane:     return "Membrane";
        case AugmentProfile::SnareRattler: return "SnareRattler";
        case AugmentProfile::Metallic:     return "Metallic";
        case AugmentProfile::Rigid:        return "Rigid";
    }
    return "Membrane";
}

class AugmentDsp {
public:
    void prepare(double sampleRate) noexcept;
    void reset() noexcept;

    void trigger(AugmentProfile profile,
                 float velocity,
                 float dynamicDepth,
                 float deltaTimeMs,
                 uint32_t seed) noexcept;

    // Returns per-sample playback pitch multiplier (>1.0f on Membrane hard hits,
    // strictly 1.0f on Metallic and Rigid at all velocities).
    float nextPitchRatio() noexcept;

    // Processes stereo sample in-place with smoothed dynamicDepth [0..1]
    // and hiHatOpenness [0..1] (derived from MIDI CC4).
    void processSample(float& left,
                       float& right,
                       float dynamicDepth,
                       float hiHatOpenness) noexcept;

private:
    double m_sampleRate = 44100.0;
    AugmentProfile m_profile = AugmentProfile::Membrane;

    float m_velocity = 1.0f;
    float m_pitchEnv = 0.0f;
    float m_pitchDecayCoeff = 0.999f;

    float m_wireEnv = 0.0f;
    float m_wireDecayCoeff = 0.999f;
    float m_wireGain = 0.0f;

    float m_shimmerSin = 0.0f;
    float m_shimmerCos = 1.0f;
    float m_shimmerStepSin = 0.0f;
    float m_shimmerStepCos = 1.0f;
    float m_lastMetallicOpen = -1.0f;
    float m_transientEnv = 0.0f;
    float m_transientDecayCoeff = 0.995f;

    // Anti-Machine-Gun state
    bool m_antiMgActive = false;
    float m_antiMgTiltOffset = 0.0f;
    AllPass1 m_allPassL;
    AllPass1 m_allPassR;

    // Profile filters
    TptSvf m_wireBandpass;
    TptSvf m_metallicLpfL;
    TptSvf m_metallicLpfR;
    TptSvf m_bodyPeakL;
    TptSvf m_bodyPeakR;
    TiltEq m_tiltL;
    TiltEq m_tiltR;
    FastPrng m_prng;
};

} // namespace cellular48

#pragma once

#include "AugmentDsp.hpp"
#include "DspUtils.hpp"
#include "SampleBuffer.hpp"

#include <cstdint>

namespace cellular48 {

enum class CellMode : uint8_t {
    Standard = 0,
    Hybrid = 1
};

struct CellParams {
    int triggerNote = 36;
    int outputBus = 0;         // 0..7
    int chokeGroup = 0;        // 0 = Off, 1..8
    float gain = 1.0f;         // Linear gain (1.0f = 0 dB)
    float pan = 0.0f;          // -1.0 (L) .. 0.0 (Center: 1.0/1.0) .. +1.0 (R)
    float tuneSemitones = 0.0f;
    float startNorm = 0.0f;    // 0.0 .. 1.0
    float endNorm = 1.0f;      // 0.0 .. 1.0

    // AHDSR envelope (ms / linear sustain; OFF by default)
    bool ampEnvEnabled = false;
    float attackMs = 0.0f;
    float holdMs = 0.0f;
    float decayMs = 0.0f;
    float sustain = 1.0f;
    float releaseMs = 20.0f;
    bool oneShot = true;

    // Velocity-to-Gain curve & Velocity-to-LPF filter
    float velToGain = 1.0f;    // 0.0 (fixed full gain) .. 1.0 (full 42 dB log dynamics)
    float velCurve = 0.0f;     // -1.0 (convex/soft boost) .. 0.0 (natural dB) .. +1.0 (concave/hard accent)
    float velToFilter = 0.35f; // 0.0 (off) .. 1.0 (gentle-to-deep high roll-off on soft hits)

    bool mute = false;
    bool solo = false;

    // Dual-Mode & 4-Layer Augmentation
    CellMode mode = CellMode::Standard;
    AugmentProfile augmentProfile = AugmentProfile::Membrane;
    float dynamicDepth = 0.5f;

    bool isReversed = false;
    bool forceMono = false;    // Sums stereo L/R to center mono (0.5*(L+R)) before Pan
};

class Voice {
public:
    enum class State : uint8_t {
        Idle = 0,
        Playing,
        Choking
    };

    void prepare(double sampleRate) noexcept;
    void reset() noexcept;

    static constexpr float kReferenceVelocity = kVelocityReference; // MIDI 110 = 0 dB original sample reference

    static float computeVelocityGain(float velocity,
                                     float velToGain,
                                     float velCurve,
                                     bool allowAccentBoost = false) noexcept;
    static float computeVelocityFilterCutoff(float velocity, float velToFilter) noexcept;

    void start(int cellIndex,
               const SampleBuffer* buffer,
               const CellParams& params,
               float velocity,
               float deltaTimeMs,
               uint32_t seed,
               float hiHatOpenness,
               uint64_t ageCounter) noexcept;

    void noteOff() noexcept;
    void triggerFadeOut(float fadeMs = 2.0f) noexcept;

    // Renders stereo samples additively into outL/outR for numFrames
    void renderAdd(float* outL,
                   float* outR,
                   uint32_t numFrames,
                   const CellParams& liveParams,
                   float hiHatOpenness,
                   float masterGain) noexcept;

    bool isActive() const noexcept { return m_state != State::Idle; }
    State state() const noexcept { return m_state; }
    int cellIndex() const noexcept { return m_cellIndex; }
    int outputBus() const noexcept { return m_outputBus; }
    int chokeGroup() const noexcept { return m_chokeGroup; }
    const SampleBuffer* buffer() const noexcept { return m_buffer; }
    uint64_t age() const noexcept { return m_age; }

private:
    enum class EnvStage : uint8_t {
        Attack = 0,
        Hold,
        Decay,
        Sustain,
        Release,
        Done
    };

    float nextEnvelopeSample() noexcept;

    double m_sampleRate = 44100.0;
    State m_state = State::Idle;

    int m_cellIndex = -1;
    int m_outputBus = 0;
    int m_chokeGroup = 0;
    const SampleBuffer* m_buffer = nullptr;
    uint64_t m_age = 0;

    CellMode m_mode = CellMode::Standard;
    AugmentProfile m_profile = AugmentProfile::Membrane;
    bool m_oneShot = true;

    double m_readPos = 0.0;
    double m_baseIncrement = 1.0;
    size_t m_startFrame = 0;
    size_t m_endFrame = 0;

    float m_velocity = 1.0f;
    float m_velGain = 1.0f;
    bool m_velFilterActive = false;
    TptSvf m_velLpfL;
    TptSvf m_velLpfR;

    // AHDSR state
    EnvStage m_envStage = EnvStage::Done;
    float m_envValue = 0.0f;
    float m_attackStep = 1.0f;
    uint32_t m_holdSamplesRemaining = 0;
    float m_decayCoeff = 0.0f;
    float m_sustainLevel = 1.0f;
    float m_releaseStep = 0.01f;

    // 2ms anti-click fadeout state
    float m_fadeGain = 1.0f;
    float m_fadeStep = 0.0f;

    // Continuous parameter smoothers
    OnePoleSmoother m_gainSmoother;
    OnePoleSmoother m_panSmoother;
    OnePoleSmoother m_depthSmoother;
    OnePoleSmoother m_cc4Smoother;

    // Metallic CC4 damping envelope (cached coefficient to avoid per-sample std::exp)
    float m_cc4DampGain = 1.0f;
    float m_lastCc4Open = -1.0f;
    float m_cachedCc4DampCoeff = 1.0f;

    AugmentDsp m_augment;
};

} // namespace cellular48

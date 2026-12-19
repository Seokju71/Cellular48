#pragma once

#include "DspUtils.hpp"

#include <array>
#include <cstdint>

namespace cellular48 {

struct MasterSectionParams {
    bool clipperEnabled = true;
    float clipperDriveDb = 0.0f;      // -12.0 .. +12.0 dB
    float clipperThresholdDb = -1.0f; // -6.0 .. 0.0 dBFS
    bool limiterEnabled = true;       // Fixed threshold -0.3 dBFS, Auto release 100~200ms, 1ms lookahead
};

// Audio -> UI lock-free meter block snapshot (all linear values; no log/sqrt on audio thread!)
struct MeterSnapshot {
    uint64_t samplePosition = 0;
    uint32_t numFrames = 0;
    uint32_t sampleRate = 44100;

    // Master (post-master-section meter tap)
    float masterSamplePeak = 0.0f;
    float masterSamplePeakL = 0.0f;
    float masterSamplePeakR = 0.0f;
    float masterSumSquares = 0.0f;
    float masterKWeightedSumSquares = 0.0f;

    // Bus 1..8 sample peaks (pre-master)
    float busSamplePeak[8] = {};

    // Selected cell tap (0 if none)
    int32_t selectedCellIndex = -1;
    float selectedCellPeak = 0.0f;
    float selectedCellKWeightedSumSquares = 0.0f;

    // Clipper & Limiter status
    float clipMinGainRatio = 1.0f; // Linear out/in ratio (<= 1.0); UI converts to dB
    bool limiterActive = false;
};

// BS.1770 K-Weighting stereo filter pair (High Shelf 1681Hz +3.999dB Q=0.707 -> RLB HPF 38Hz Q=0.5)
class KWeightingFilter {
public:
    void prepare(double sampleRate) noexcept;
    void reset() noexcept;
    void processStereo(float inL, float inR, float& outL, float& outR) noexcept;

private:
    TptSvf m_shelfL;
    TptSvf m_shelfR;
    TptSvf m_hpfL;
    TptSvf m_hpfR;
};

// Master Output Section: Soft Clipper (Stage 1, 0-latency) + Safety Limiter (Stage 2, 1ms lookahead)
// + BS.1770 K-Weighting Meter Tap (Master + Selected Cell).
class MasterSection {
public:
    static constexpr uint32_t kMaxLookaheadSamples = 256;
    static constexpr float kLimiterThresholdDb = -0.3f;

    MasterSection();

    void prepare(double sampleRate) noexcept;
    void reset() noexcept;
    void resetSelectedCellMeter() noexcept;

    uint32_t latencySamples(bool limiterEnabled) const noexcept;
    bool isIdleSilent() const noexcept {
        return m_silenceSamples >= m_silenceBypassThreshold && m_limiterGain >= 0.9999f;
    }

    // Processes stereo master buffer in-place and fills clipper/limiter fields (and optionally master meter fields) of snapshot.
    // Audio-thread safe: zero allocations, zero locks, zero log/sqrt per sample.
    void process(float* left,
                 float* right,
                 uint32_t numFrames,
                 const MasterSectionParams& params,
                 MeterSnapshot& snapshot,
                 bool runMeterTap = true) noexcept;

    // Accumulates stereo master meter tap (Peak L/R, RMS sum-of-squares, BS.1770 K-weighted sum-of-squares)
    // into snapshot. Can be called in chunks for multi-bus combined metering without modifying audio buffers.
    void tapMasterMeter(const float* left,
                        const float* right,
                        uint32_t numFrames,
                        MeterSnapshot& snapshot) noexcept;

    // Accumulates selected cell stereo buffer into snapshot (separate K-weighting filter state).
    void tapSelectedCell(const float* left,
                         const float* right,
                         uint32_t numFrames,
                         MeterSnapshot& snapshot) noexcept;

private:
    double m_sampleRate = 44100.0;
    uint32_t m_lookaheadSamples = 44; // ~1 ms

    // Smoothed clipper parameters (7ms exponential smoothing)
    OnePoleSmoother m_driveGainSmoother;
    OnePoleSmoother m_threshLinSmoother;

    // Safety Limiter state (1ms lookahead ring buffer + O(1) monotonic peak deque)
    static constexpr uint32_t kLookaheadMask = kMaxLookaheadSamples - 1u;
    std::array<float, kMaxLookaheadSamples> m_delayL{};
    std::array<float, kMaxLookaheadSamples> m_delayR{};
    std::array<uint64_t, kMaxLookaheadSamples> m_peakDequeIdx{};
    std::array<float, kMaxLookaheadSamples> m_peakDequeVal{};
    uint32_t m_peakDequeHead = 0;
    uint32_t m_peakDequeTail = 0;
    uint64_t m_limiterSampleClock = 0;
    uint32_t m_delayWriteIdx = 0;
    float m_limiterGain = 1.0f;
    float m_limiterThresholdLin = 0.96605088f; // 10^(-0.3/20)
    float m_limiterFastReleaseCoeff = 0.999f;
    float m_limiterSlowReleaseCoeff = 0.9995f;
    float m_limiterEnvHold = 0.0f;

    // Cached dB->linear clipper targets & silence-bypass tracking
    float m_lastDriveDb = 0.0f;
    float m_lastThreshDb = -1.0f;
    float m_cachedDriveTarget = 1.0f;
    float m_cachedThreshTarget = 0.89125094f; // 10^(-1/20)
    uint32_t m_silenceSamples = 0;
    uint32_t m_silenceBypassThreshold = 2560;

    // Independent K-Weighting filter states (never shared with main signal path)
    KWeightingFilter m_masterKFilter;
    KWeightingFilter m_cellKFilter;
};

} // namespace cellular48

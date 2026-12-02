#include "MasterSection.hpp"

#include <algorithm>
#include <cmath>

namespace cellular48 {

// =============================================================================
// BS.1770 K-Weighting Filter (Pre-filter High Shelf + RLB High-Pass)
// =============================================================================
void KWeightingFilter::prepare(double sampleRate) noexcept {
    m_shelfL.prepare(sampleRate);
    m_shelfR.prepare(sampleRate);
    m_hpfL.prepare(sampleRate);
    m_hpfR.prepare(sampleRate);

    // Stage 1: High Shelf, f0 = 1681 Hz, Gain = +3.999 dB, Q = 0.707
    m_shelfL.setParams(1681.0f, 0.707f, TptSvf::Mode::HighShelf, 3.999f);
    m_shelfR.setParams(1681.0f, 0.707f, TptSvf::Mode::HighShelf, 3.999f);

    // Stage 2: RLB High-Pass, f0 = 38 Hz, Q = 0.5
    m_hpfL.setParams(38.0f, 0.5f, TptSvf::Mode::HighPass);
    m_hpfR.setParams(38.0f, 0.5f, TptSvf::Mode::HighPass);
}

void KWeightingFilter::reset() noexcept {
    m_shelfL.reset();
    m_shelfR.reset();
    m_hpfL.reset();
    m_hpfR.reset();
}

void KWeightingFilter::processStereo(float inL, float inR, float& outL, float& outR) noexcept {
    outL = m_hpfL.process(m_shelfL.process(inL));
    outR = m_hpfR.process(m_shelfR.process(inR));
}

// =============================================================================
// MasterSection (Soft Clipper + 1ms Lookahead Safety Limiter + Meter Tap)
// =============================================================================
MasterSection::MasterSection() {
    prepare(44100.0);
}

void MasterSection::prepare(double sampleRate) noexcept {
    m_sampleRate = sampleRate > 1.0 ? sampleRate : 44100.0;

    // 1 ms lookahead buffer length, clamped to [1, kMaxLookaheadSamples - 1]
    const uint32_t la = static_cast<uint32_t>(std::round(m_sampleRate * 0.001));
    m_lookaheadSamples = std::max<uint32_t>(1u, std::min<uint32_t>(kMaxLookaheadSamples - 1u, la));

    m_limiterThresholdLin = std::pow(10.0f, kLimiterThresholdDb / 20.0f);
    // Auto release range: 100 ms (fast transient) .. 200 ms (sustained limiting)
    m_limiterFastReleaseCoeff = static_cast<float>(std::exp(-1.0 / (0.100 * m_sampleRate)));
    m_limiterSlowReleaseCoeff = static_cast<float>(std::exp(-1.0 / (0.200 * m_sampleRate)));

    m_driveGainSmoother.prepare(m_sampleRate, 7.0f);
    m_threshLinSmoother.prepare(m_sampleRate, 7.0f);
    m_driveGainSmoother.reset(1.0f);
    m_threshLinSmoother.reset(std::pow(10.0f, -1.0f / 20.0f));

    m_masterKFilter.prepare(m_sampleRate);
    m_cellKFilter.prepare(m_sampleRate);
    reset();
}

void MasterSection::reset() noexcept {
    m_delayL.fill(0.0f);
    m_delayR.fill(0.0f);
    m_delayPeak.fill(0.0f);
    m_delayWriteIdx = 0;
    m_limiterGain = 1.0f;
    m_limiterEnvHold = 0.0f;
    m_masterKFilter.reset();
    m_cellKFilter.reset();
}

void MasterSection::resetSelectedCellMeter() noexcept {
    m_cellKFilter.reset();
}

uint32_t MasterSection::latencySamples(bool limiterEnabled) const noexcept {
    return limiterEnabled ? m_lookaheadSamples : 0u;
}

void MasterSection::process(float* left,
                            float* right,
                            uint32_t numFrames,
                            const MasterSectionParams& params,
                            MeterSnapshot& snapshot) noexcept {
    if (!left || !right || numFrames == 0) return;

    // Update smoothed clipper targets (computed once per block, smoothed per sample)
    const float clampedDriveDb = std::max(-12.0f, std::min(12.0f, params.clipperDriveDb));
    const float clampedThreshDb = std::max(-6.0f, std::min(0.0f, params.clipperThresholdDb));
    const float driveTarget = std::pow(10.0f, clampedDriveDb / 20.0f);
    const float threshTarget = std::pow(10.0f, clampedThreshDb / 20.0f);
    m_driveGainSmoother.setTarget(driveTarget);
    m_threshLinSmoother.setTarget(threshTarget);

    float minClipRatio = 1.0f;
    bool limiterTriggered = false;
    float masterPeak = 0.0f;
    float sumSq = 0.0f;
    float kSumSq = 0.0f;

    // Stage 1: Soft Clipper (0-latency, stereo-linked, tanh-based)
    if (params.clipperEnabled) {
        for (uint32_t i = 0; i < numFrames; ++i) {
            const float drive = m_driveGainSmoother.process();
            const float thresh = std::max(0.05f, m_threshLinSmoother.process());

            const float inL = left[i] * drive;
            const float inR = right[i] * drive;
            const float absPeak = std::max(std::fabs(inL), std::fabs(inR));

            if (absPeak > 1e-7f) {
                // Soft knee starting smoothly below threshold, asymptotically bounded by thresh
                // For x <= 0.5*thresh: linear; above: smooth tanh saturation capped strictly at thresh
                const float kneeStart = thresh * 0.5f;
                float outPeak = absPeak;
                if (absPeak > kneeStart) {
                    const float headroom = thresh - kneeStart;
                    const float excess = (absPeak - kneeStart) / headroom;
                    // Asymmetric subtle warmth + strict upper bound <= thresh
                    const float shaped = std::tanh(excess);
                    outPeak = kneeStart + headroom * shaped;
                }
                const float ratio = outPeak / absPeak;
                left[i] = inL * ratio;
                right[i] = inR * ratio;
                if (ratio < minClipRatio) {
                    minClipRatio = ratio;
                }
            } else {
                left[i] = inL;
                right[i] = inR;
            }
        }
    } else {
        // Keep smoothers converged while bypassed so enabling has no jump
        m_driveGainSmoother.reset(driveTarget);
        m_threshLinSmoother.reset(threshTarget);
    }

    // Stage 2: Safety Limiter (Fixed -0.3 dBFS, 1ms lookahead, stereo-linked, Auto Release 100~200ms)
    if (params.limiterEnabled) {
        const uint32_t la = m_lookaheadSamples;
        const float thresh = m_limiterThresholdLin;

        for (uint32_t i = 0; i < numFrames; ++i) {
            const float inL = left[i];
            const float inR = right[i];
            const float inPeak = std::max(std::fabs(inL), std::fabs(inR));

            // Write incoming sample into lookahead delay ring
            m_delayL[m_delayWriteIdx] = inL;
            m_delayR[m_delayWriteIdx] = inR;
            m_delayPeak[m_delayWriteIdx] = inPeak;

            // Read delayed sample (la samples behind write pointer)
            const uint32_t readIdx = (m_delayWriteIdx + kMaxLookaheadSamples - la) % kMaxLookaheadSamples;
            const float delL = m_delayL[readIdx];
            const float delR = m_delayR[readIdx];

            // Advance write pointer
            m_delayWriteIdx = (m_delayWriteIdx + 1u) % kMaxLookaheadSamples;

            // Find maximum peak in the 1ms lookahead window
            float windowPeak = 0.0f;
            for (uint32_t k = 0; k <= la; ++k) {
                const uint32_t idx = (readIdx + k) % kMaxLookaheadSamples;
                if (m_delayPeak[idx] > windowPeak) {
                    windowPeak = m_delayPeak[idx];
                }
            }

            float targetGain = 1.0f;
            if (windowPeak > thresh) {
                targetGain = thresh / windowPeak;
                limiterTriggered = true;
            }

            // Instant attack for peak safety; adaptive Auto Release (100ms..200ms)
            if (targetGain < m_limiterGain) {
                m_limiterGain = targetGain;
                m_limiterEnvHold = std::min(1.0f, m_limiterEnvHold + 0.05f);
            } else {
                // Sustained limiting uses slower 200ms release; brief transients use 100ms
                const float relCoeff = m_limiterFastReleaseCoeff +
                                       (m_limiterSlowReleaseCoeff - m_limiterFastReleaseCoeff) * m_limiterEnvHold;
                m_limiterGain = targetGain - (targetGain - m_limiterGain) * relCoeff;
                m_limiterEnvHold = flushDenormal(m_limiterEnvHold * 0.9995f);
                if (m_limiterGain > 0.9999f) m_limiterGain = 1.0f;
            }

            // Final hard ceiling guard guarantees zero samples ever exceed -0.3 dBFS
            float outL = delL * m_limiterGain;
            float outR = delR * m_limiterGain;
            const float outPeak = std::max(std::fabs(outL), std::fabs(outR));
            if (outPeak > thresh) {
                const float clampGain = thresh / outPeak;
                outL *= clampGain;
                outR *= clampGain;
                limiterTriggered = true;
            }

            left[i] = outL;
            right[i] = outR;
        }
    }

    // Meter Tap (read-only copy of post-master signal — zero modification to main audio)
    float masterPeakL = 0.0f;
    float masterPeakR = 0.0f;
    for (uint32_t i = 0; i < numFrames; ++i) {
        const float l = left[i];
        const float r = right[i];
        const float absL = std::fabs(l);
        const float absR = std::fabs(r);
        if (absL > masterPeakL) masterPeakL = absL;
        if (absR > masterPeakR) masterPeakR = absR;
        const float p = std::max(absL, absR);
        if (p > masterPeak) masterPeak = p;
        sumSq += 0.5f * (l * l + r * r);

        float kL = 0.0f, kR = 0.0f;
        m_masterKFilter.processStereo(l, r, kL, kR);
        // BS.1770 stereo channel sum (L weight 1.0 + R weight 1.0)
        kSumSq += (kL * kL + kR * kR);
    }

    snapshot.masterSamplePeak = masterPeak;
    snapshot.masterSamplePeakL = masterPeakL;
    snapshot.masterSamplePeakR = masterPeakR;
    snapshot.masterSumSquares = sumSq;
    snapshot.masterKWeightedSumSquares = kSumSq;
    snapshot.clipMinGainRatio = minClipRatio;
    snapshot.limiterActive = limiterTriggered;
}

void MasterSection::tapSelectedCell(const float* left,
                                    const float* right,
                                    uint32_t numFrames,
                                    MeterSnapshot& snapshot) noexcept {
    if (!left || !right || numFrames == 0) return;

    float peak = 0.0f;
    float kSumSq = 0.0f;
    for (uint32_t i = 0; i < numFrames; ++i) {
        const float l = left[i];
        const float r = right[i];
        const float p = std::max(std::fabs(l), std::fabs(r));
        if (p > peak) peak = p;

        float kL = 0.0f, kR = 0.0f;
        m_cellKFilter.processStereo(l, r, kL, kR);
        kSumSq += (kL * kL + kR * kR);
    }

    snapshot.selectedCellPeak = peak;
    snapshot.selectedCellKWeightedSumSquares = kSumSq;
}

} // namespace cellular48

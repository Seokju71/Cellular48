#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#if defined(__SSE__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 1)
#include <xmmintrin.h>
#define CELLULAR48_HAS_SSE 1
#endif

namespace cellular48 {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDenormalThreshold = 1e-20f;
constexpr float kVelocityReference = 110.0f / 127.0f; // MIDI 110 = 0 dB original sample reference

inline float flushDenormal(float x) noexcept {
    return (std::fabs(x) < kDenormalThreshold) ? 0.0f : x;
}

// =============================================================================
// RAII Denormal Guard (x86_64 SSE FTZ/DAZ, arm64 FPCR FZ)
// =============================================================================
class ScopedNoDenormals {
public:
    ScopedNoDenormals() noexcept {
#if defined(CELLULAR48_HAS_SSE)
        m_prevState = _mm_getcsr();
        // FTZ (bit 15: 0x8000) | DAZ (bit 6: 0x0040)
        _mm_setcsr(m_prevState | 0x8040u);
#elif defined(__aarch64__)
        uint64_t fpcr = 0;
        asm volatile("mrs %0, fpcr" : "=r"(fpcr));
        m_prevState = fpcr;
        // FZ (bit 24)
        fpcr |= (1ULL << 24);
        asm volatile("msr fpcr, %0" : : "r"(fpcr));
#endif
    }

    ~ScopedNoDenormals() noexcept {
#if defined(CELLULAR48_HAS_SSE)
        _mm_setcsr(m_prevState);
#elif defined(__aarch64__)
        uint64_t fpcr = m_prevState;
        asm volatile("msr fpcr, %0" : : "r"(fpcr));
#endif
    }

    ScopedNoDenormals(const ScopedNoDenormals&) = delete;
    ScopedNoDenormals& operator=(const ScopedNoDenormals&) = delete;

    static bool isActive() noexcept {
#if defined(CELLULAR48_HAS_SSE)
        return (_mm_getcsr() & 0x8040u) == 0x8040u;
#elif defined(__aarch64__)
        uint64_t fpcr = 0;
        asm volatile("mrs %0, fpcr" : "=r"(fpcr));
        return (fpcr & (1ULL << 24)) != 0;
#else
        return true;
#endif
    }

private:
#if defined(CELLULAR48_HAS_SSE)
    unsigned int m_prevState = 0;
#elif defined(__aarch64__)
    uint64_t m_prevState = 0;
#endif
};

// =============================================================================
// 1st-Order Exponential Parameter Smoother (Zipper Noise Prevention)
// =============================================================================
class OnePoleSmoother {
public:
    void prepare(double sampleRate, float timeMs = 7.0f) noexcept {
        m_sampleRate = sampleRate > 1.0 ? sampleRate : 44100.0;
        setTimeMs(timeMs);
    }

    void setTimeMs(float timeMs) noexcept {
        const float clampedMs = std::max(0.1f, timeMs);
        const double tauSamples = (static_cast<double>(clampedMs) * 0.001) * m_sampleRate;
        m_coeff = static_cast<float>(1.0 - std::exp(-1.0 / tauSamples));
    }

    void reset(float value) noexcept {
        m_current = value;
        m_target = value;
    }

    void setTarget(float target) noexcept {
        m_target = target;
    }

    float current() const noexcept { return m_current; }
    float target() const noexcept { return m_target; }

    float process() noexcept {
        m_current += m_coeff * (m_target - m_current);
        if (std::fabs(m_target - m_current) < 1e-7f) {
            m_current = m_target;
        }
        return m_current;
    }

private:
    double m_sampleRate = 44100.0;
    float m_coeff = 0.003f;
    float m_current = 0.0f;
    float m_target = 0.0f;
};

// =============================================================================
// 4-Point Cubic Interpolation (Catmull-Rom / Hermite)
// =============================================================================
inline float cubicInterpolate(float y0, float y1, float y2, float y3, float t) noexcept {
    const float c0 = y1;
    const float c1 = 0.5f * (y2 - y0);
    const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
    const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
    return ((c3 * t + c2) * t + c1) * t + c0;
}

// =============================================================================
// TPT State Variable Filter (LPF / HPF / BPF / Peak) — Numerically Stable
// =============================================================================
class TptSvf {
public:
    enum class Mode : uint8_t {
        LowPass = 0,
        HighPass,
        BandPass,
        Peak,
        HighShelf
    };

    void prepare(double sampleRate) noexcept {
        m_sampleRate = sampleRate > 1.0 ? sampleRate : 44100.0;
        reset();
        setParams(m_cutoffHz, m_q, m_mode, m_peakGainDb);
    }

    void reset() noexcept {
        m_ic1eq = 0.0f;
        m_ic2eq = 0.0f;
    }

    void setParams(float cutoffHz, float q, Mode mode, float peakGainDb = 0.0f) noexcept {
        m_mode = mode;
        const float maxCutoff = static_cast<float>(m_sampleRate * 0.485);
        m_cutoffHz = std::max(15.0f, std::min(maxCutoff, std::isfinite(cutoffHz) ? cutoffHz : 1000.0f));
        m_q = std::max(0.5f, std::min(20.0f, std::isfinite(q) ? q : 0.707f));
        m_peakGainDb = std::max(-24.0f, std::min(24.0f, std::isfinite(peakGainDb) ? peakGainDb : 0.0f));

        float g = std::tan(kPi * m_cutoffHz / static_cast<float>(m_sampleRate));
        const float k = 1.0f / m_q;

        if (m_mode == Mode::HighShelf) {
            const float A = std::pow(10.0f, m_peakGainDb / 40.0f);
            g = g / std::sqrt(A);
            m_a1 = 1.0f / (1.0f + g * (g + k));
            m_a2 = g * m_a1;
            m_a3 = g * m_a2;
            m_k = k;
            m_m0 = A * A;
            m_m1 = k * (1.0f - A) * A;
            m_m2 = 1.0f - A * A;
            return;
        }

        m_a1 = 1.0f / (1.0f + g * (g + k));
        m_a2 = g * m_a1;
        m_a3 = g * m_a2;
        m_k = k;

        if (m_mode == Mode::Peak) {
            const float A = std::pow(10.0f, m_peakGainDb / 40.0f);
            m_m0 = 1.0f;
            m_m1 = k * (A * A - 1.0f);
            m_m2 = 0.0f;
        }
    }

    void copyCoeffsFrom(const TptSvf& other) noexcept {
        m_cutoffHz = other.m_cutoffHz;
        m_q = other.m_q;
        m_peakGainDb = other.m_peakGainDb;
        m_mode = other.m_mode;
        m_a1 = other.m_a1;
        m_a2 = other.m_a2;
        m_a3 = other.m_a3;
        m_k = other.m_k;
        m_m0 = other.m_m0;
        m_m1 = other.m_m1;
        m_m2 = other.m_m2;
    }

    float process(float v0) noexcept {
        if (!std::isfinite(v0)) v0 = 0.0f;
        const float v3 = v0 - m_ic2eq;
        const float v1 = m_a1 * m_ic1eq + m_a2 * v3;
        const float v2 = m_ic2eq + m_a2 * m_ic1eq + m_a3 * v3;

        m_ic1eq = flushDenormal(2.0f * v1 - m_ic1eq);
        m_ic2eq = flushDenormal(2.0f * v2 - m_ic2eq);

        switch (m_mode) {
            case Mode::LowPass:   return v2;
            case Mode::HighPass:  return v0 - m_k * v1 - v2;
            case Mode::BandPass:  return v1;
            case Mode::Peak:      return m_m0 * v0 + m_m1 * v1 + m_m2 * v2;
            case Mode::HighShelf: return m_m0 * v0 + m_m1 * v1 + m_m2 * v2;
        }
        return v0;
    }

private:
    double m_sampleRate = 44100.0;
    float m_cutoffHz = 1000.0f;
    float m_q = 0.707f;
    float m_peakGainDb = 0.0f;
    Mode m_mode = Mode::LowPass;

    float m_a1 = 0.0f, m_a2 = 0.0f, m_a3 = 0.0f, m_k = 1.414f;
    float m_m0 = 1.0f, m_m1 = 0.0f, m_m2 = 0.0f;
    float m_ic1eq = 0.0f, m_ic2eq = 0.0f;
};

// =============================================================================
// 1st-Order Tilt EQ (Pivot around ~1 kHz)
// =============================================================================
class TiltEq {
public:
    void prepare(double sampleRate, float pivotHz = 1000.0f) noexcept {
        m_sampleRate = sampleRate > 1.0 ? sampleRate : 44100.0;
        const float w = 2.0f * kPi * pivotHz / static_cast<float>(m_sampleRate);
        m_alpha = std::max(0.001f, std::min(0.99f, w / (1.0f + w)));
        reset();
    }

    void reset() noexcept {
        m_lpState = 0.0f;
    }

    // tilt in [-1.0, +1.0]: positive boosts highs / cuts lows; negative boosts lows / cuts highs
    float process(float x, float tilt) noexcept {
        m_lpState = flushDenormal(m_lpState + m_alpha * (x - m_lpState));
        const float hp = x - m_lpState;
        const float clamped = std::max(-1.0f, std::min(1.0f, tilt));
        const float lowGain = 1.0f - 0.35f * clamped;
        const float highGain = 1.0f + 0.45f * clamped;
        return m_lpState * lowGain + hp * highGain;
    }

private:
    double m_sampleRate = 44100.0;
    float m_alpha = 0.12f;
    float m_lpState = 0.0f;
};

// =============================================================================
// 1st-Order All-Pass Filter (Phase Dispersion for Anti-Machine-Gun)
// =============================================================================
class AllPass1 {
public:
    void reset() noexcept {
        m_x1 = 0.0f;
        m_y1 = 0.0f;
    }

    void setCoeff(float a) noexcept {
        m_a = std::max(-0.95f, std::min(0.95f, a));
    }

    float process(float x) noexcept {
        const float y = flushDenormal(m_a * (x - m_y1) + m_x1);
        m_x1 = flushDenormal(x);
        m_y1 = y;
        return y;
    }

private:
    float m_a = 0.0f;
    float m_x1 = 0.0f;
    float m_y1 = 0.0f;
};

// =============================================================================
// Fast Rational Padé Tanh Approximation (C1 continuous, strictly in [-1, 1])
// =============================================================================
inline float fastTanh(float x) noexcept {
    if (x < -3.0f) return -1.0f;
    if (x > 3.0f) return 1.0f;
    const float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}

// =============================================================================
// Asymmetric Tanh Soft Saturation
// =============================================================================
inline float asymmetricTanh(float x, float drive, float bias = 0.08f) noexcept {
    if (drive <= 1.001f) return x;
    const float shaped = fastTanh(x * drive + bias) - fastTanh(bias);
    const float norm = 1.0f / fastTanh(drive);
    return shaped * norm;
}

// =============================================================================
// Fast Lock-Free PRNG (Xorshift32)
// =============================================================================
class FastPrng {
public:
    void seed(uint32_t s) noexcept {
        m_state = (s == 0u) ? 0x9E3779B9u : s;
    }

    uint32_t nextUint() noexcept {
        uint32_t x = m_state;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        m_state = x;
        return x;
    }

    // Returns float in [-1.0f, 1.0f]
    float nextBipolar() noexcept {
        return static_cast<float>(static_cast<int32_t>(nextUint())) * (1.0f / 2147483648.0f);
    }

    // Returns float in [0.0f, 1.0f]
    float nextUnipolar() noexcept {
        return static_cast<float>(nextUint() & 0x00FFFFFFu) * (1.0f / 16777216.0f);
    }

private:
    uint32_t m_state = 0x12345678u;
};

} // namespace cellular48

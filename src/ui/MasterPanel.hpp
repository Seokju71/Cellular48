#pragma once

#include "engine/DrumEngine.hpp"
#include "engine/MasterSection.hpp"
#include "platform/PlatformWindow.hpp"

#include <imgui.h>

#include <cstdint>
#include <deque>
#include <functional>
#include <string>

namespace cellular48 {

class MasterPanel {
public:
    static constexpr float kPanelWidth = 160.0f;

    MasterPanel();

    void setLatencyChangedCallback(std::function<void()> cb) { m_onLatencyChanged = std::move(cb); }

    // Drains MeterSnapshot queue and renders the complete right-side Master Section UI
    void render(DrumEngine& engine, int selectedCellIndex, const std::string& selectedCellLabel, float height);

    // Compact 1/3 bottom-bay Master Section module (Battery-style beveled metal card)
    void renderCompact(DrumEngine& engine,
                       int selectedCellIndex,
                       const std::string& selectedCellLabel,
                       float width,
                       float height,
                       ImTextureID noiseTex,
                       const SkinTextures* skin = nullptr);

    // Horizontal bottom-row MASTER module (knobs + CLIP/LIMIT + numeric readouts + Bus 1..8)
    void renderMasterModule(DrumEngine& engine,
                            int selectedCellIndex,
                            const std::string& selectedCellLabel,
                            float width,
                            float height,
                            ImTextureID noiseTex,
                            const SkinTextures* skin = nullptr);

    // Far-right full-height vertical Stereo L/R Peak Meter strip ([SAFE] + tall segmented meter)
    void renderMeterStrip(float width,
                          float height,
                          ImTextureID noiseTex,
                          const SkinTextures* skin = nullptr);

    // Pure / Headless meter ingestion & getters (for §10 automated tests)
    void ingestSnapshot(const MeterSnapshot& snap);
    void advanceUiTime(float dtSeconds);
    void resetPeakHold();
    void resetLufs();

    float masterPeakDb() const noexcept { return m_displayPeakDb; }
    float masterPeakHoldDb() const noexcept { return m_peakHoldDb; }
    float masterRmsDb() const noexcept { return m_rmsDb; }
    float drumLufsMomentary() const noexcept { return m_lufsMomentary; }
    float drumLufsShort() const noexcept { return m_lufsShort; }
    float crestFactorDb() const noexcept { return m_crestDb; }
    float clipGrDb() const noexcept { return m_clipGrDb; }
    bool limiterIndicatorActive() const noexcept { return m_limiterHoldTimer > 0.0f; }
    float busPeakDb(int bus) const noexcept;
    float selectedCellPeakDb() const noexcept { return m_selCellPeakDb; }
    float selectedCellLufsMomentary() const noexcept { return m_selCellLufsMomentary; }
    uint64_t lastSamplePosition() const noexcept { return m_lastSamplePosition; }

    static float linearToDb(float lin) noexcept;
    static float dbToLinear(float db) noexcept;

private:
    struct BlockEnergy {
        uint32_t frames = 0;
        float sumSq = 0.0f;
        float kSumSq = 0.0f;
    };

    void drawVerticalMeterBar(const char* id, float dbValue, float minDb, float maxDb, float width, float height);
    void drawStereoSegmentedMeter(float dbL, float dbR, float holdDbL, float holdDbR, float width, float height);
    void recomputeWindowedMeters();

    uint32_t m_sampleRate = 44100;
    uint64_t m_lastSamplePosition = 0;

    // Master Peak / Hold / Ballistics (Mono max + Stereo L/R)
    float m_displayPeakDb = -60.0f;
    float m_peakHoldDb = -60.0f;
    float m_peakHoldTimer = 0.0f;
    float m_displayPeakDbL = -60.0f;
    float m_displayPeakDbR = -60.0f;
    float m_peakHoldDbL = -60.0f;
    float m_peakHoldDbR = -60.0f;
    float m_peakHoldTimerL = 0.0f;
    float m_peakHoldTimerR = 0.0f;

    // Windowed energy queues (RMS 300ms, LUFS Momentary 400ms, LUFS Short 1000ms)
    std::deque<BlockEnergy> m_masterBlocks;
    uint32_t m_masterBlocksTotalFrames = 0;
    float m_rmsDb = -60.0f;
    float m_lufsMomentary = -70.0f;
    float m_lufsShort = -70.0f;
    float m_crestDb = 0.0f;
    float m_silenceTimer = 0.0f;
    bool m_lufsAutoHeld = false;

    // Clipper GR & Limiter Indicator
    float m_clipGrDb = 0.0f;
    float m_limiterHoldTimer = 0.0f;
    int m_limiterTriggerCount = 0;

    // Bus 1..8 peaks (dB)
    float m_busPeakDb[kNumBuses]{};

    // Selected Cell meter
    int m_lastSelectedCell = -1;
    std::deque<BlockEnergy> m_cellBlocks;
    uint32_t m_cellBlocksTotalFrames = 0;
    float m_selCellPeakDb = -60.0f;
    float m_selCellLufsMomentary = -70.0f;

    std::function<void()> m_onLatencyChanged;
};

} // namespace cellular48

#pragma once

#include "engine/DrumEngine.hpp"

#include <imgui.h>

#include <cstddef>

namespace cellular48 {

class WaveformView {
public:
    void render(DrumEngine& engine, int cellIndex);

    // Hardware Dark-Amber Dot-Matrix Glass LCD display (Sample Edit: Wave + in-LCD Edit overlay)
    void renderLcd(DrumEngine& engine,
                   int cellIndex,
                   float width,
                   float height,
                   bool* editModeActive = nullptr,
                   ImTextureID lcdBgTex = static_cast<ImTextureID>(0));

    // Pure coordinate & trim helpers (unit-tested in tests/test_engine.cpp)
    static float pixelToNorm(float pixelX, float rectMinX, float rectWidth) noexcept;
    static float normToPixel(float norm, float rectMinX, float rectWidth) noexcept;
    static size_t normToSampleIndex(float norm, size_t totalFrames) noexcept;
    static void clampTrimRange(float& startNorm, float& endNorm, float minGap = 0.001f) noexcept;

    // Destructive Crop: calls SampleLoader::cropBuffer, swaps into engine, resets trim to [0, 1]
    static bool applyCropToCell(DrumEngine& engine, int cellIndex);

private:
    enum class DragHandle : uint8_t {
        None = 0,
        Start,
        End
    };

    DragHandle m_dragging = DragHandle::None;
    uint32_t m_draggingCanvasId = 0;
};

} // namespace cellular48

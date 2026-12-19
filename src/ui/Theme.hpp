#pragma once

#include "engine/AugmentDsp.hpp"

#include <imgui.h>

namespace cellular48 {

// =============================================================================
// Space Gray Aluminum + Soft Apricot Orange (#FFA25E) Palette (UI Spec §2.1)
// =============================================================================
struct ThemeColors {
    // Core Aluminum Surfaces
    ImVec4 bgBase           = ImVec4(0.106f, 0.106f, 0.118f, 1.00f); // #1B1B1E
    ImVec4 bgPanel          = ImVec4(0.137f, 0.137f, 0.153f, 1.00f); // #232327
    ImVec4 surface          = ImVec4(0.169f, 0.169f, 0.188f, 1.00f); // #2B2B30
    ImVec4 surfaceHighlight = ImVec4(0.200f, 0.200f, 0.220f, 1.00f); // #333338
    ImVec4 padGradTop       = ImVec4(0.180f, 0.180f, 0.200f, 1.00f); // #2E2E33
    ImVec4 padGradBot       = ImVec4(0.157f, 0.157f, 0.176f, 1.00f); // #28282D

    // Borders
    ImVec4 borderSubtle     = ImVec4(0.227f, 0.227f, 0.251f, 1.00f); // #3A3A40
    ImVec4 borderStrong     = ImVec4(0.290f, 0.290f, 0.322f, 1.00f); // #4A4A52

    // Typography (high-contrast studio legibility at 100% scale)
    ImVec4 textPrimary      = ImVec4(0.955f, 0.955f, 0.965f, 1.00f); // #F4F4F6
    ImVec4 textSecondary    = ImVec4(0.785f, 0.785f, 0.810f, 1.00f); // #C8C8CF
    ImVec4 textDisabled     = ImVec4(0.450f, 0.450f, 0.475f, 1.00f); // #737379

    // Accent — Soft Apricot Orange (#FFA25E)
    ImVec4 accentOrange       = ImVec4(1.000f, 0.635f, 0.369f, 1.00f); // #FFA25E
    ImVec4 accentOrangeBright = ImVec4(1.000f, 0.722f, 0.478f, 1.00f); // #FFB87A
    ImVec4 accentOrangeDim    = ImVec4(0.851f, 0.541f, 0.290f, 1.00f); // #D98A4A

    // Meters (Low-saturation studio colors per UI Spec §2.1)
    ImVec4 meterSafe        = ImVec4(0.494f, 0.816f, 0.541f, 1.00f); // #7ED08A
    ImVec4 meterCaution     = ImVec4(0.910f, 0.784f, 0.416f, 1.00f); // #E8C86A
    ImVec4 meterClipper     = ImVec4(1.000f, 0.635f, 0.369f, 1.00f); // #FFA25E
    ImVec4 meterDanger      = ImVec4(0.910f, 0.353f, 0.290f, 1.00f); // #E85A4A

    // Semantic aliases for backward compatibility with existing views
    ImVec4 bgDark           = ImVec4(0.106f, 0.106f, 0.118f, 1.00f); // #1B1B1E
    ImVec4 panelBg          = ImVec4(0.137f, 0.137f, 0.153f, 1.00f); // #232327
    ImVec4 padEmpty         = ImVec4(0.137f, 0.137f, 0.153f, 1.00f); // #232327
    ImVec4 padLoadedStd     = ImVec4(0.169f, 0.169f, 0.188f, 1.00f); // #2B2B30
    ImVec4 padLoadedHyb     = ImVec4(0.180f, 0.180f, 0.200f, 1.00f); // #2E2E33
    ImVec4 padSelected      = ImVec4(1.000f, 0.635f, 0.369f, 1.00f); // #FFA25E
    ImVec4 padDropTarget    = ImVec4(1.000f, 0.635f, 0.369f, 0.85f); // #FFA25E
    ImVec4 meterFill        = ImVec4(1.000f, 0.635f, 0.369f, 0.85f); // #FFA25E
    ImVec4 textMuted        = ImVec4(0.659f, 0.659f, 0.682f, 1.00f); // #A8A8AE
};

// Per-ImGuiContext font handles (isolated per plugin instance, never shared globally)
struct ThemeFonts {
    ImFont* body      = nullptr; // 13.0 px — Hardware DIN (default UI controls)
    ImFont* finder    = nullptr; // 12.5 px — Daum_Regular (Sample Finder & Korean filenames)
    ImFont* title     = nullptr; // 16.0 px — DIN Condensed Bold (Logo & main titles)
    ImFont* caption   = nullptr; // 12.5 px — DIN Alternate Bold (Module headers, pad captions)
    ImFont* buttonBold = nullptr; // 12.5 px — Heavy Bold UI font (Hardware & toolbar buttons)
    ImFont* knobLabel = nullptr; // 11.5 px — DIN Alternate Bold (Smaller knob/fader labels)
    ImFont* mono      = nullptr; // 10.5 px — SFNSMono / Menlo (Meter readouts)
    ImFont* knobValue = nullptr; //  9.2 px — SFNSMono / Menlo (Smaller knob/fader values)
    ImFont* lcdTitle  = nullptr; // 18.0 px — Embedded Doto square dot-matrix (LCD header)
    ImFont* lcdButton = nullptr; // 15.0 px — Embedded Doto square dot-matrix (LCD soft-keys)
    ImFont* lcdSmall  = nullptr; // 11.0 px — Embedded Silkscreen pixel font (+ Korean fallback)
};

class Theme {
public:
    static void apply(ImGuiStyle& style, float dpiScale = 1.0f);
    static void loadFonts(ImGuiIO& io, float dpiScale = 1.0f);
    static void unloadFontsForContext(ImGuiContext* ctx);
    static ThemeFonts fonts();

    static const ThemeColors& colors() noexcept;
    static ImVec4 profileAccentColor(AugmentProfile profile) noexcept;

    // Enhanced slider with:
    //  - Option(Alt)+Click or Cmd(Super)+Click -> reset to defaultValue
    //  - Mouse Wheel while hovered -> coarse step (2.5% of range)
    //  - Shift + Mouse Wheel while hovered -> fine step (0.25% of range, 10x finer)
    static bool sliderFloat(const char* label,
                            float* value,
                            float minVal,
                            float maxVal,
                            float defaultVal,
                            const char* format = "%.2f");

    // Pure testable helpers for wheel fine-tuning & modifier-click reset
    static float applyWheelDelta(float current,
                                 float minVal,
                                 float maxVal,
                                 float wheelDelta,
                                 bool shiftHeld) noexcept;

    static bool shouldResetToDefault(bool hovered,
                                     bool leftClicked,
                                     bool altHeld,
                                     bool superHeld) noexcept;
};

} // namespace cellular48

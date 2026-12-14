#pragma once

#include <imgui.h>

#include <cstdint>
#include <string>

namespace cellular48 {

enum class KnobSize : uint8_t {
    Tiny   = 30,
    Small  = 34,
    Medium = 42,
    Large  = 52
};

struct PadVisualInfo {
    std::string label;       // e.g. "Kick_01"
    std::string subLabel;    // e.g. "C1"
    int outputBus = 0;       // 0 = Main (Bus 1), 1..7 = Aux Buses 2..8
    bool isLoaded = false;
    bool isSelected = false;
    bool isSwapSource = false;
    bool isHybrid = false;
    bool isMuted = false;
    bool isSoloed = false;
    float meterLevel = 0.0f; // 0.0..1.0 real-time peak level meter
    float animAlpha = 0.0f;  // 0.0..1.0 Ease-Out trigger animation intensity
    float triggerVel = 0.0f; // 0.0..1.0 velocity of last trigger
    ImTextureID noiseTex = static_cast<ImTextureID>(0);
    ImTextureID padTex = static_cast<ImTextureID>(0);       // Legacy grayscale silicone shading PNG
    ImTextureID padIdleTex = static_cast<ImTextureID>(0);   // 2x pad_idle.png
    ImTextureID padActiveTex = static_cast<ImTextureID>(0); // 2x pad_active.png (amber rim glow)
};

struct PadInteractResult {
    bool padClicked = false;
    bool muteToggled = false;
    bool soloToggled = false;
    bool hybridToggled = false;
};

class HardwareWidgets {
public:
    // Draws gunmetal vertical metallic gradient + tiled 256x256 horizontal brushed aluminum texture
    static void drawAluminumBackground(ImDrawList* dl,
                                       const ImVec2& minPt,
                                       const ImVec2& maxPt,
                                       ImTextureID noiseTex,
                                       float grainAlpha = 0.085f);

    // Draws a Battery-style beveled metallic module card with header strip and brushed grain
    static void drawBeveledModule(ImDrawList* dl,
                                  const ImVec2& minPt,
                                  const ImVec2& maxPt,
                                  const char* title,
                                  ImTextureID noiseTex,
                                  float headerHeight = 20.0f);

    // Draws a 1px aluminum top edge highlight
    static void drawTopHighlight(ImDrawList* dl,
                                 const ImVec2& minPt,
                                 float width,
                                 float rounding = 3.0f,
                                 float alpha = 0.14f);

    // Custom Circular Hardware Knob (Battery-style convex metallic cap + 270 deg #FFA25E glow arc)
    static bool knob(const char* id,
                     const char* upperLabel,
                     float* value,
                     float minVal,
                     float maxVal,
                     float defaultVal,
                     KnobSize size,
                     const char* valueText,
                     bool bipolar = false);

    // Custom Horizontal Hardware Slider (recessed track + #FFA25E fill + metallic cap)
    static bool slider(const char* id,
                       const char* upperLabel,
                       float* value,
                       float minVal,
                       float maxVal,
                       float defaultVal,
                       float width,
                       const char* valueText);

    // Custom Vertical Metallic Fader (Battery-style Level fader with recessed slot & ticks)
    static bool verticalFader(const char* id,
                              const char* label,
                              float* value,
                              float minVal,
                              float maxVal,
                              float defaultVal,
                              float width,
                              float height,
                              const char* valueText);

    // Battery-style Hardware Drum Pad:
    // - Brushed metallic 3D bevel tile + subtle rounding (3px) + 2px #FFA25E selection frame
    // - Real-time peak level meter bar inside pad (no mini waveform)
    // - Interactive bottom-left Mute (M) and Solo (S) indicator pills
    static PadInteractResult drumPad(const char* id,
                                     const ImVec2& size,
                                     const PadVisualInfo& info,
                                     ImVec2* outMin = nullptr,
                                     ImVec2* outMax = nullptr);

    // Hardware Segmented Toggle: [ LeftLabel | RightLabel ]
    static bool segmentedToggle(const char* id,
                                const char* leftLabel,
                                const char* rightLabel,
                                bool* isRightSelected,
                                float width = 140.0f,
                                float height = 22.0f);

    // Draws a 9-slice scaled texture (preserves crisp rounded corners at any width/height)
    static void drawNineSliceImage(ImDrawList* dl,
                                   ImTextureID tex,
                                   const ImVec2& p0,
                                   const ImVec2& p1,
                                   float borderX = 6.0f,
                                   float borderY = 5.0f,
                                   ImU32 tint = IM_COL32(255, 255, 255, 255));

    // Hardware Push-Button skinned with 9-slice btn_normal.png / btn_pressed.png
    static bool skinnedButton(const char* id,
                              const char* label,
                              const ImVec2& size,
                              ImTextureID normalTex,
                              ImTextureID pressedTex,
                              bool isToggled = false,
                              ImU32 activeTextCol = IM_COL32(255, 162, 94, 255));

    // SSL-inspired beveled hardware push-button with adjacent recessed status LED
    static bool hardwareToggleButton(const char* id,
                                     const char* label,
                                     bool* enabled,
                                     float width = 62.0f,
                                     float height = 19.0f,
                                     ImU32 ledOnColor = IM_COL32(255, 162, 94, 255),
                                     ImTextureID btnNormalTex = static_cast<ImTextureID>(0),
                                     ImTextureID btnPressedTex = static_cast<ImTextureID>(0));

    static std::string midiNoteName(int note);
    static std::string formatPan(float pan);
};

} // namespace cellular48

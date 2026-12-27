#pragma once

#include <imgui.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace cellular48 {

// =============================================================================
// Multi-Instance Dear ImGui RAII Context Guard (SPEC Section 4.1)
// =============================================================================
struct ScopedImGuiContext {
    ImGuiContext* prev;
    explicit ScopedImGuiContext(ImGuiContext* target) noexcept
        : prev(ImGui::GetCurrentContext()) {
        ImGui::SetCurrentContext(target);
    }
    ~ScopedImGuiContext() noexcept {
        ImGui::SetCurrentContext(prev);
    }

    ScopedImGuiContext(const ScopedImGuiContext&) = delete;
    ScopedImGuiContext& operator=(const ScopedImGuiContext&) = delete;
};

// =============================================================================
// High-Resolution 2x Hardware Skin Textures (loaded per PlatformWindow instance)
// =============================================================================
struct SkinTextures {
    ImTextureID chassis    = static_cast<ImTextureID>(0); // chassis_2x.png (1744x1240 -> 872x620)
    ImTextureID lcdBg      = static_cast<ImTextureID>(0); // lcd_bg.png (836x234 dark amber glass)
    ImTextureID padIdle    = static_cast<ImTextureID>(0); // pad_idle.png (160x128)
    ImTextureID padActive  = static_cast<ImTextureID>(0); // pad_active.png (160x128 amber rim glow)
    ImTextureID btnNormal  = static_cast<ImTextureID>(0); // btn_normal.png (192x62 9-slice)
    ImTextureID btnPressed = static_cast<ImTextureID>(0); // btn_pressed.png (192x62 9-slice)
};

// =============================================================================
// Cross-Platform Window & OS Integration Abstraction
// =============================================================================
class PlatformWindow {
public:
    using RenderCallback = std::function<void(uint32_t width, uint32_t height, double scale)>;
    using FileDropCallback = std::function<void(const std::vector<std::string>& paths, float x, float y)>;

    virtual ~PlatformWindow() = default;

    virtual bool createEmbedded(void* parentNativeHandle,
                                uint32_t width,
                                uint32_t height,
                                RenderCallback renderCb) = 0;

    virtual bool createFloating(const std::string& title,
                                uint32_t width,
                                uint32_t height,
                                RenderCallback renderCb) = 0;

    virtual void destroy() = 0;

    virtual void setSize(uint32_t width, uint32_t height) = 0;
    virtual void setMinSize(uint32_t minWidth, uint32_t minHeight) = 0;
    virtual void setScale(double scale) = 0;
    virtual void setUiScale(float uiScale) { (void)uiScale; }
    virtual float getUiScale() const noexcept { return 1.0f; }
    virtual void show() = 0;
    virtual void hide() = 0;

    // Standalone event loop
    virtual void runEventLoop() = 0;
    // Host-driven tick for embedded plugin windows on Linux (X11 events + OpenGL frame)
    virtual void tickEmbedded() {}
    virtual void requestClose() = 0;
    virtual bool isOpen() const = 0;

    virtual void setFileDropCallback(FileDropCallback cb) = 0;

    // Optional procedural 256x256 brushed metal texture
    virtual ImTextureID getNoiseTexture() const noexcept { return static_cast<ImTextureID>(0); }

    // Optional silicone pad shading PNG texture (multiplied with pad tint color)
    virtual ImTextureID getPadTexture() const noexcept { return static_cast<ImTextureID>(0); }

    // 2x Retina Hardware Skin PNG Textures (chassis, dark amber LCD glass, pads, 9-slice buttons)
    virtual SkinTextures getSkinTextures() const noexcept { return {}; }

    // OS native file explorer & dialogs (with optional initial directory)
    virtual bool revealFileInExplorer(const std::string& filePath) = 0;
    virtual std::string openFileDialog(const std::string& title,
                                       const std::vector<std::string>& allowedExtensions,
                                       const std::string& initialDir = "") = 0;
    virtual std::string saveFileDialog(const std::string& title,
                                       const std::string& defaultFileName,
                                       const std::string& extension,
                                       const std::string& initialDir = "") = 0;
    virtual std::string selectFolderDialog(const std::string& title,
                                           const std::string& initialDir = "") = 0;

    // Factory implemented per OS (PlatformWindow_Mac.mm / _Linux.cpp / _Win.cpp)
    static std::unique_ptr<PlatformWindow> create();
};

} // namespace cellular48

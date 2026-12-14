#pragma once

#include "engine/DrumEngine.hpp"
#include "platform/PlatformWindow.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace cellular48 {

class WaveformView;
class SampleFinder;
class MasterPanel;

enum class PadDragMode : uint8_t {
    Move = 0,
    Copy = 1,
    Swap = 2
};

enum class DropResult : uint8_t {
    Ignored = 0,
    Applied = 1,
    NeedsConfirmation = 2
};

struct PendingCellReplace {
    bool active = false;
    int srcIdx = -1;
    int dstIdx = -1;
    PadDragMode mode = PadDragMode::Move;
};

struct CellClipboard {
    bool hasData = false;
    CellParams params{};
    std::unique_ptr<SampleBuffer> sampleClone;
};

class MainEditor {
public:
    // 2x Retina Hardware Chassis Layout (872 x 620 logical / 1744 x 1240 2x PNG; 1102 x 620 with Finder)
    static constexpr uint32_t kBaseWidth = 872;
    static constexpr uint32_t kBaseHeight = 620;
    static constexpr uint32_t kFinderWidth = 230;
    static constexpr uint32_t kEditHeight = 0; // Toggled via in-LCD 'Edit' overlay

    // Exact measured pad socket geometry on chassis_2x.png (872 x 620 logical space)
    static constexpr float kRowHeaderWidth = 18.0f;
    static constexpr float kPadWidth = 64.0f;
    static constexpr float kPadHeight = 53.0f;
    static constexpr float kPadSpacing = 5.0f;
    static constexpr float kMatrixFixedWidth = kRowHeaderWidth + 12.0f * kPadWidth + 11.0f * kPadSpacing; // 841 px

    explicit MainEditor(DrumEngine& engine, PlatformWindow* window = nullptr);
    ~MainEditor();

    void setPlatformWindow(PlatformWindow* window) noexcept { m_window = window; }
    void setResizeRequestCallback(std::function<void(uint32_t, uint32_t)> cb) { m_onResizeRequest = std::move(cb); }
    void setLatencyChangedCallback(std::function<void()> cb);
    void setStandaloneToolbarCallback(std::function<void()> cb) { m_onStandaloneToolbar = std::move(cb); }

    // Renders the entire ImGui interface for the current frame
    void render(uint32_t width, uint32_t height);

    // Handle OS files dropped onto the window
    void handleExternalFileDrop(const std::vector<std::string>& paths);

    // -------------------------------------------------------------------------
    // Testable Pure Logic & State Machines (Step 5 & Step 6 Automated Tests)
    // -------------------------------------------------------------------------
    static PadDragMode resolveDragMode(bool shiftDown,
                                       bool altDown,
                                       bool ctrlDown,
                                       bool isApplePlatform) noexcept;

    static void computeWindowSize(bool showFinder,
                                  bool showEdit,
                                  uint32_t& outWidth,
                                  uint32_t& outHeight) noexcept;

    static std::string padLabel(int cellIndex);

    DropResult handlePadDrop(int srcIdx, int dstIdx, PadDragMode mode);
    bool confirmPendingReplace();
    void cancelPendingReplace();
    const PendingCellReplace& pendingReplace() const noexcept { return m_pendingReplace; }

    int selectedCell() const noexcept { return m_selectedCell; }
    void setSelectedCell(int idx) noexcept;

    bool showFinder() const noexcept { return m_showFinder; }
    bool showEdit() const noexcept { return m_showEdit; }
    void setShowFinder(bool show);
    void setShowEdit(bool show);

private:
    void renderTopToolbar();
    void renderPadMatrix(ImTextureID noiseTex, ImTextureID padTex);
    void renderCellContextMenu(int cellIndex);
    void renderMiddleWaveformStrip(float stripHeight, ImTextureID noiseTex);
    void renderBottomModuleBay(float bayHeight, ImTextureID noiseTex);
    void renderConfirmReplaceModal();
    void renderRecentKitsWindow();
    void updatePadAnimations(float dtSeconds);
    bool loadKitFromPath(const std::string& path);
    void handleKeyboardShortcuts();
    void notifyResizeIfNeeded();

    struct PadAnimState {
        float elapsedSec = 1.0f; // >= 0.12s means idle
        float velocity = 0.0f;
        float prevMeter = 0.0f;
    };

    DrumEngine& m_engine;
    PlatformWindow* m_window = nullptr;

    int m_selectedCell = 0;
    int m_swapSourceCell = -1; // For context menu "Swap With..."
    int m_bottomTab = 0;       // 0 = Main (Env/Vel/Engine), 1 = Editor (Sample Trim & Routing)
    bool m_showFinder = false;
    bool m_showEdit = true;
    bool m_showRecentKitsWindow = false;
    std::array<PadAnimState, kNumCells> m_padAnims{};

    PendingCellReplace m_pendingReplace{};
    bool m_openReplaceModalNextFrame = false;

    CellClipboard m_clipboard{};
    std::string m_statusMessage;

    std::unique_ptr<WaveformView> m_waveformView;
    std::unique_ptr<SampleFinder> m_sampleFinder;
    std::unique_ptr<MasterPanel> m_masterPanel;

    std::function<void(uint32_t, uint32_t)> m_onResizeRequest;
    std::function<void()> m_onStandaloneToolbar;
};

} // namespace cellular48

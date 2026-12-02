#include "MainEditor.hpp"

#include "HardwareWidgets.hpp"
#include "MasterPanel.hpp"
#include "SampleFinder.hpp"
#include "Theme.hpp"
#include "UserPrefs.hpp"
#include "WaveformView.hpp"
#include "engine/SampleLoader.hpp"
#include "preset/KitSerializer.hpp"

#include <ghc/filesystem.hpp>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace cellular48 {

MainEditor::MainEditor(DrumEngine& engine, PlatformWindow* window)
    : m_engine(engine),
      m_window(window),
      m_waveformView(std::make_unique<WaveformView>()),
      m_sampleFinder(std::make_unique<SampleFinder>()),
      m_masterPanel(std::make_unique<MasterPanel>()) {}

MainEditor::~MainEditor() = default;

void MainEditor::setLatencyChangedCallback(std::function<void()> cb) {
    if (m_masterPanel) {
        m_masterPanel->setLatencyChangedCallback(std::move(cb));
    }
}

PadDragMode MainEditor::resolveDragMode(bool shiftDown,
                                        bool altDown,
                                        bool ctrlDown,
                                        bool isApplePlatform) noexcept {
    if (shiftDown) return PadDragMode::Swap;
    if (isApplePlatform ? altDown : ctrlDown) return PadDragMode::Copy;
    return PadDragMode::Move;
}

void MainEditor::computeWindowSize(bool showFinder,
                                   bool showEdit,
                                   uint32_t& outWidth,
                                   uint32_t& outHeight) noexcept {
    outWidth = kBaseWidth + (showFinder ? kFinderWidth : 0u);
    outHeight = kBaseHeight + (showEdit ? kEditHeight : 0u);
}

std::string MainEditor::padLabel(int cellIndex) {
    if (cellIndex < 0 || cellIndex >= kNumCells) return "??";
    const int row = cellIndex / 12;
    const int col = (cellIndex % 12) + 1;
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%c%d", static_cast<char>('A' + row), col);
    return std::string(buf);
}

void MainEditor::setSelectedCell(int idx) noexcept {
    if (idx >= 0 && idx < kNumCells) {
        m_selectedCell = idx;
    }
}

void MainEditor::setShowFinder(bool show) {
    if (m_showFinder != show) {
        m_showFinder = show;
        notifyResizeIfNeeded();
    }
}

void MainEditor::setShowEdit(bool show) {
    if (m_showEdit != show) {
        m_showEdit = show;
        notifyResizeIfNeeded();
    }
}

void MainEditor::notifyResizeIfNeeded() {
    uint32_t w = kBaseWidth, h = kBaseHeight;
    computeWindowSize(m_showFinder, m_showEdit, w, h);
    if (m_window) {
        m_window->setMinSize(w, h);
    }
    if (m_onResizeRequest) {
        m_onResizeRequest(w, h);
    } else if (m_window) {
        m_window->setSize(w, h);
    }
}

DropResult MainEditor::handlePadDrop(int srcIdx, int dstIdx, PadDragMode mode) {
    if (srcIdx < 0 || srcIdx >= kNumCells || dstIdx < 0 || dstIdx >= kNumCells) {
        return DropResult::Ignored;
    }
    if (srcIdx == dstIdx) {
        return DropResult::Ignored;
    }

    const bool dstOccupied = (m_engine.getUiCellBuffer(dstIdx) != nullptr);

    if (!dstOccupied) {
        if (mode == PadDragMode::Copy) {
            m_engine.copyCell(srcIdx, dstIdx);
        } else if (mode == PadDragMode::Swap) {
            m_engine.swapCells(srcIdx, dstIdx, true);
        } else {
            m_engine.moveCell(srcIdx, dstIdx);
        }
        m_selectedCell = dstIdx;
        return DropResult::Applied;
    }

    // Destination cell is occupied
    if (mode == PadDragMode::Swap) {
        m_engine.swapCells(srcIdx, dstIdx, true);
        m_selectedCell = dstIdx;
        return DropResult::Applied;
    }

    // Move or Copy onto occupied cell -> ConfirmCellReplace modal (SPEC 6.2.2)
    m_pendingReplace.active = true;
    m_pendingReplace.srcIdx = srcIdx;
    m_pendingReplace.dstIdx = dstIdx;
    m_pendingReplace.mode = mode;
    m_openReplaceModalNextFrame = true;
    return DropResult::NeedsConfirmation;
}

bool MainEditor::confirmPendingReplace() {
    if (!m_pendingReplace.active) return false;
    const int src = m_pendingReplace.srcIdx;
    const int dst = m_pendingReplace.dstIdx;
    const PadDragMode mode = m_pendingReplace.mode;
    m_pendingReplace = {};

    if (mode == PadDragMode::Copy) {
        m_engine.copyCell(src, dst);
    } else {
        m_engine.moveCell(src, dst);
    }
    m_selectedCell = dst;
    return true;
}

void MainEditor::cancelPendingReplace() {
    m_pendingReplace = {};
    m_openReplaceModalNextFrame = false;
}

void MainEditor::handleExternalFileDrop(const std::vector<std::string>& paths) {
    int target = m_selectedCell;
    auto& prefs = UserPrefs::shared();
    for (const auto& p : paths) {
        if (target >= kNumCells) break;
        if (!SampleLoader::isSupportedAudioExtension(p)) continue;
        auto buf = SampleLoader::loadFromFile(p);
        if (buf) {
            m_engine.swapCellSample(target, std::move(buf));
            prefs.pushRecentSample(p);
            const auto parent = ghc::filesystem::u8path(p).parent_path().u8string();
            if (!parent.empty()) prefs.setLastOpenDir(parent);
            ++target;
        }
    }
}

bool MainEditor::loadKitFromPath(const std::string& path) {
    if (path.empty()) return false;
    const auto ext = ghc::filesystem::u8path(path).extension().u8string();
    const bool ok = (ext == ".bkitm")
                        ? KitSerializer::loadKitMonolith(m_engine, path)
                        : KitSerializer::loadKitBkit(m_engine, path);
    if (ok) {
        auto& prefs = UserPrefs::shared();
        prefs.pushRecentKit(path);
        const auto parent = ghc::filesystem::u8path(path).parent_path().u8string();
        if (!parent.empty()) prefs.setLastOpenDir(parent);
        m_statusMessage = "Kit loaded: " + ghc::filesystem::u8path(path).filename().u8string();
    } else {
        m_statusMessage = "Failed to load kit.";
    }
    return ok;
}

void MainEditor::updatePadAnimations(float dtSeconds) {
    // Clamp deltaTime to <= 33ms per UI Spec §7.3 so animations stay smooth
    const float dt = std::max(0.001f, std::min(0.033f, dtSeconds));
    constexpr float kAnimDuration = 0.120f; // 120 ms Ease-Out

    for (int i = 0; i < kNumCells; ++i) {
        auto& anim = m_padAnims[i];
        const float curMeter = m_engine.getCellMeterLevel(i);
        // Detect new trigger edge (meter jumped up)
        if (curMeter > anim.prevMeter + 0.02f || (curMeter > 0.05f && anim.prevMeter < 0.01f)) {
            anim.elapsedSec = 0.0f;
            anim.velocity = std::max(0.15f, std::min(1.0f, curMeter));
        } else if (anim.elapsedSec < kAnimDuration) {
            anim.elapsedSec = std::min(kAnimDuration, anim.elapsedSec + dt);
        }
        anim.prevMeter = curMeter;
    }
}

void MainEditor::render(uint32_t width, uint32_t height) {
    // Reclaim any retired sample buffers returned by the audio thread (SPEC 3.2)
    m_engine.reclaimRetiredBuffers();
    updatePadAnimations(ImGui::GetIO().DeltaTime);

    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(static_cast<float>(width), static_cast<float>(height)), ImGuiCond_Always);

    const ImGuiWindowFlags winFlags =
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse |
        ImGuiWindowFlags_NoBringToFrontOnFocus;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    if (ImGui::Begin("Cellular48Main", nullptr, winFlags)) {
        ImGui::PopStyleVar();

        // Draw Space Gray metallic vertical gradient + 256x256 brushed aluminum texture
        ImDrawList* bgDl = ImGui::GetWindowDrawList();
        const ImTextureID noiseTex = m_window ? m_window->getNoiseTexture() : static_cast<ImTextureID>(0);
        const ImTextureID padTex = m_window ? m_window->getPadTexture() : static_cast<ImTextureID>(0);
        HardwareWidgets::drawAluminumBackground(
            bgDl, ImVec2(0.0f, 0.0f), ImVec2(static_cast<float>(width), static_cast<float>(height)), noiseTex);

        // 1. Compact Top Bar (32px brushed metal header, nicely inset)
        renderTopToolbar();

        // 2. Main Body Area below 32px Top Bar
        const float padX = 12.0f;
        const float topY = 38.0f;
        const float bodyH = std::max(300.0f, static_cast<float>(height) - topY - 8.0f);

        ImGui::SetCursorPos(ImVec2(padX, topY));

        // Optional collapsible SampleFinder on far left (Battery 4 Files sidebar)
        if (m_showFinder && m_sampleFinder) {
            const float finderW = static_cast<float>(kFinderWidth - 10);
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.085f, 0.085f, 0.098f, 1.0f));
            ImGui::BeginChild("FinderPanel", ImVec2(finderW, bodyH), true);
            m_sampleFinder->render(m_engine, m_selectedCell, m_window);
            ImGui::EndChild();
            ImGui::PopStyleColor();
            ImGui::SameLine(0.0f, 10.0f);
        }

        // Main Hardware Column: 12x4 Silicone Pad Matrix -> Middle Waveform & Quick Strip -> Bottom 2/3 (Main/Editor) + 1/3 Master
        ImGui::BeginGroup();
        renderPadMatrix(noiseTex, padTex);
        ImGui::Dummy(ImVec2(0.0f, 5.0f));

        const float midStripH = 94.0f;
        renderMiddleWaveformStrip(midStripH, noiseTex);
        ImGui::Dummy(ImVec2(0.0f, 5.0f));

        const float matrixTotalH = 16.0f + 4.0f * kPadHeight + 3.0f * kPadSpacing + 10.0f;
        const float tabBarH = 22.0f;
        const float bottomBayH = std::max(184.0f, bodyH - matrixTotalH - midStripH - tabBarH - 14.0f);
        renderBottomModuleBay(bottomBayH, noiseTex);
        ImGui::EndGroup();

        // Outer hardware chassis 1px frame border (encloses all 4 sides cleanly)
        bgDl->AddRect(ImVec2(0.5f, 0.5f),
                      ImVec2(static_cast<float>(width) - 0.5f, static_cast<float>(height) - 0.5f),
                      IM_COL32(72, 72, 82, 220), 0.0f, 0, 1.0f);

        renderConfirmReplaceModal();
        renderRecentKitsWindow();
        handleKeyboardShortcuts();
    } else {
        ImGui::PopStyleVar();
    }
    ImGui::End();
}

void MainEditor::handleKeyboardShortcuts() {
    const ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput) return;
    if (ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) return;

    // Trigger selected cell
    if (ImGui::IsKeyPressed(ImGuiKey_Space, false)) {
        if (m_engine.getUiCellBuffer(m_selectedCell) != nullptr) {
            m_engine.triggerCellFromUi(m_selectedCell, 1.0f);
        }
    }

    // Panel toggles
    if (ImGui::IsKeyPressed(ImGuiKey_F, false)) {
        setShowFinder(!m_showFinder);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_E, false)) {
        setShowEdit(!m_showEdit);
    }

    // Selected cell toggles (Mute, Solo, Standard/Hybrid)
    if (ImGui::IsKeyPressed(ImGuiKey_M, false)) {
        CellParams p = m_engine.getUiCellParams(m_selectedCell);
        p.mute = !p.mute;
        m_engine.setCellParams(m_selectedCell, p);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_S, false)) {
        CellParams p = m_engine.getUiCellParams(m_selectedCell);
        p.solo = !p.solo;
        m_engine.setCellParams(m_selectedCell, p);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_H, false)) {
        CellParams p = m_engine.getUiCellParams(m_selectedCell);
        p.mode = (p.mode == CellMode::Hybrid) ? CellMode::Standard : CellMode::Hybrid;
        m_engine.setCellParams(m_selectedCell, p);
    }

    // Unload sample on Backspace / Delete
    if (ImGui::IsKeyPressed(ImGuiKey_Backspace, false) || ImGui::IsKeyPressed(ImGuiKey_Delete, false)) {
        if (m_engine.getUiCellBuffer(m_selectedCell) != nullptr) {
            m_engine.unloadCellSample(m_selectedCell);
        }
    }

    // 12x4 pad grid navigation with Arrow keys (skip if Finder panel is open and focused)
    if (!m_showFinder) {
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
            if (m_selectedCell % 12 > 0) --m_selectedCell;
        } else if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
            if (m_selectedCell % 12 < 11) ++m_selectedCell;
        } else if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) {
            if (m_selectedCell >= 12) m_selectedCell -= 12;
        } else if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) {
            if (m_selectedCell < kNumCells - 12) m_selectedCell += 12;
        }
    }
}

void MainEditor::renderTopToolbar() {
    const auto& c = Theme::colors();
    const auto tf = Theme::fonts();
    const float barW = ImGui::GetWindowWidth();
    const float barH = 32.0f;

    ImGui::SetCursorPos(ImVec2(0.0f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.145f, 0.145f, 0.165f, 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 5.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(7.0f, 3.0f));
    ImGui::BeginChild("TopBar", ImVec2(barW, barH), false,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    ImDrawList* topDl = ImGui::GetWindowDrawList();
    topDl->AddRectFilledMultiColor(ImVec2(0.0f, 1.0f), ImVec2(barW, barH + 1.0f),
                                   IM_COL32(56, 56, 64, 255), IM_COL32(56, 56, 64, 255),
                                   IM_COL32(34, 34, 39, 255), IM_COL32(34, 34, 39, 255));
    topDl->AddLine(ImVec2(0.0f, 1.0f), ImVec2(barW, 1.0f), IM_COL32(255, 255, 255, 38), 1.0f);

    // Pixel-perfect vertically centered TopBar row (all buttons & logo aligned on the same baseline)
    constexpr float kRowY = 6.0f;
    constexpr float kBtnH = 20.0f;
    if (tf.title) ImGui::PushFont(tf.title);
    const ImVec2 logoSz = ImGui::CalcTextSize("CELLULAR48");
    ImGui::SetCursorPos(ImVec2(14.0f, kRowY + (kBtnH - logoSz.y) * 0.5f));
    ImGui::TextColored(c.textPrimary, "CELLULAR48");
    if (tf.title) ImGui::PopFont();

    ImGui::SameLine(0.0f, 14.0f);
    ImGui::SetCursorPosY(kRowY);
    if (ImGui::Button("File", ImVec2(0.0f, kBtnH))) {
        ImGui::OpenPopup("KitMenuPopup");
    }
    if (ImGui::BeginPopup("KitMenuPopup")) {
        auto& prefs = UserPrefs::shared();
        if (ImGui::MenuItem("Load Kit (.bkit / .bkitm)")) {
            if (m_window) {
                const auto path = m_window->openFileDialog("Load Kit", {"bkit", "bkitm"}, prefs.lastOpenDir());
                if (!path.empty()) {
                    loadKitFromPath(path);
                }
            }
        }
        if (ImGui::MenuItem("Recent Kits...")) {
            m_showRecentKitsWindow = true;
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Save Kit (.bkit)")) {
            if (m_window) {
                const auto path = m_window->saveFileDialog("Save Kit", "MyKit.bkit", "bkit", prefs.lastSaveDir());
                if (!path.empty()) {
                    const bool ok = KitSerializer::saveKitBkit(m_engine, path);
                    if (ok) {
                        const auto parent = ghc::filesystem::u8path(path).parent_path().u8string();
                        if (!parent.empty()) prefs.setLastSaveDir(parent);
                        prefs.pushRecentKit(path);
                    }
                    m_statusMessage = ok ? "Saved .bkit" : "Failed to save .bkit";
                }
            }
        }
        if (ImGui::MenuItem("Save Kit + Samples (Collect & Save)")) {
            if (m_window) {
                const auto dir = m_window->selectFolderDialog("Select Folder for Collect & Save", prefs.lastSaveDir());
                if (!dir.empty()) {
                    const std::string kitName = ghc::filesystem::u8path(dir).filename().u8string();
                    const std::string resolvedName = kitName.empty() ? "Cellular48Kit" : kitName;
                    const bool ok = KitSerializer::saveKitCollectAndSave(m_engine, dir, resolvedName);
                    if (ok) {
                        prefs.setLastSaveDir(dir);
                        prefs.pushRecentKit((ghc::filesystem::u8path(dir) / (resolvedName + ".bkit")).u8string());
                    }
                    m_statusMessage = ok ? "Collected kit + samples." : "Collect & Save failed.";
                }
            }
        }
        if (ImGui::MenuItem("Save Monolith (.bkitm)")) {
            if (m_window) {
                const auto path = m_window->saveFileDialog("Save Monolith", "MyKit.bkitm", "bkitm", prefs.lastSaveDir());
                if (!path.empty()) {
                    const bool ok = KitSerializer::saveKitMonolith(m_engine, path);
                    if (ok) {
                        const auto parent = ghc::filesystem::u8path(path).parent_path().u8string();
                        if (!parent.empty()) prefs.setLastSaveDir(parent);
                        prefs.pushRecentKit(path);
                    }
                    m_statusMessage = ok ? "Saved .bkitm" : "Failed to save .bkitm";
                }
            }
        }
        ImGui::EndPopup();
    }

    ImGui::SameLine(0.0f, 6.0f);
    ImGui::SetCursorPosY(kRowY);
    if (ImGui::Button("Recent", ImVec2(0.0f, kBtnH))) {
        m_showRecentKitsWindow = !m_showRecentKitsWindow;
    }

    ImGui::SameLine(0.0f, 6.0f);
    ImGui::SetCursorPosY(kRowY);
    if (ImGui::Button(m_showFinder ? "Finder: ON" : "Finder", ImVec2(0.0f, kBtnH))) {
        setShowFinder(!m_showFinder);
    }

    ImGui::SameLine(0.0f, 14.0f);
    ImGui::SetCursorPosY(kRowY);
    ImGui::SetNextItemWidth(74.0f);
    float hh = m_engine.getUiHiHatOpenness();
    if (Theme::sliderFloat("CC4", &hh, 0.0f, 1.0f, 1.0f, "%.2f")) {
        m_engine.setHiHatOpenness(hh);
    }

    if (m_onStandaloneToolbar) {
        ImGui::SameLine(0.0f, 10.0f);
        ImGui::SetCursorPosY(kRowY);
        m_onStandaloneToolbar();
    }

    if (!m_statusMessage.empty()) {
        ImGui::SameLine(0.0f, 12.0f);
        if (tf.caption) ImGui::PushFont(tf.caption);
        const ImVec2 msgSz = ImGui::CalcTextSize(m_statusMessage.c_str());
        ImGui::SetCursorPosY(kRowY + (kBtnH - msgSz.y) * 0.5f);
        ImGui::TextColored(c.textSecondary, "%s", m_statusMessage.c_str());
        if (tf.caption) ImGui::PopFont();
    }

    // 1px bottom border line
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddLine(ImVec2(0.0f, barH), ImVec2(barW, barH),
                ImGui::ColorConvertFloat4ToU32(c.borderSubtle), 1.0f);

    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

void MainEditor::renderPadMatrix(ImTextureID noiseTex, ImTextureID padTex) {
    const float spacing = kPadSpacing;
    const float padW = kPadWidth;
    const float padH = kPadHeight;

    const auto& c = Theme::colors();
    const auto tf = Theme::fonts();
    const ImGuiIO& io = ImGui::GetIO();
#if defined(__APPLE__)
    constexpr bool kIsApple = true;
#else
    constexpr bool kIsApple = false;
#endif
    constexpr float kAnimDuration = 0.120f;

    // Recessed dark brushed-metal pad well (slightly darker than chassis, cohesive Space Gray metallic)
    const float colHeaderH = 16.0f;
    const float padWellPad = 5.0f;
    const float totalW = kMatrixFixedWidth + padWellPad * 2.0f;
    const float totalH = colHeaderH + 4.0f * padH + 3.0f * spacing + padWellPad * 2.0f;
    const ImVec2 wellMin = ImGui::GetCursorScreenPos();
    const ImVec2 wellMax(wellMin.x + totalW, wellMin.y + totalH);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilledMultiColor(wellMin, wellMax,
                                IM_COL32(30, 30, 35, 255), IM_COL32(30, 30, 35, 255),
                                IM_COL32(21, 21, 25, 255), IM_COL32(21, 21, 25, 255));
    // Subtle brushed metal grain inside the pad well
    if (noiseTex != static_cast<ImTextureID>(0)) {
        const float tile = 256.0f;
        for (float y = wellMin.y; y < wellMax.y; y += tile) {
            const float y1 = std::min(wellMax.y, y + tile);
            const float v1 = (y1 - y) / tile;
            for (float x = wellMin.x; x < wellMax.x; x += tile) {
                const float x1 = std::min(wellMax.x, x + tile);
                const float u1 = (x1 - x) / tile;
                dl->AddImage(noiseTex, ImVec2(x, y), ImVec2(x1, y1), ImVec2(0.0f, 0.0f), ImVec2(u1, v1),
                             IM_COL32(255, 255, 255, 16));
            }
        }
    }
    // Recessed top inner shadow + crisp border groove
    dl->AddRectFilledMultiColor(wellMin, ImVec2(wellMax.x, wellMin.y + 6.0f),
                                IM_COL32(0, 0, 0, 75), IM_COL32(0, 0, 0, 75),
                                IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0));
    dl->AddRect(wellMin, wellMax, IM_COL32(12, 12, 15, 255), 3.0f, 0, 1.0f);
    dl->AddLine(ImVec2(wellMin.x + 1.0f, wellMax.y), ImVec2(wellMax.x - 1.0f, wellMax.y), IM_COL32(255, 255, 255, 26), 1.0f);

    // Column header strip (1..12) centered vertically between well top and row A pads
    if (tf.caption) ImGui::PushFont(tf.caption);
    for (int col = 0; col < 12; ++col) {
        char colLbl[8];
        std::snprintf(colLbl, sizeof(colLbl), "%d", col + 1);
        const ImVec2 sz = ImGui::CalcTextSize(colLbl);
        const float cx = wellMin.x + padWellPad + kRowHeaderWidth + static_cast<float>(col) * (padW + spacing) + (padW - sz.x) * 0.5f;
        const float cy = wellMin.y + (padWellPad + colHeaderH - sz.y) * 0.5f + 0.5f;
        dl->AddText(ImVec2(cx, cy), IM_COL32(158, 158, 170, 225), colLbl);
    }
    if (tf.caption) ImGui::PopFont();

    // 4x12 Tactile Hardware pads with A..D row headers
    for (int row = 0; row < 4; ++row) {
        const float rowY = wellMin.y + padWellPad + colHeaderH + static_cast<float>(row) * (padH + spacing);

        // Row label (A, B, C, D)
        if (tf.caption) ImGui::PushFont(tf.caption);
        char rowLbl[4] = {static_cast<char>('A' + row), '\0', '\0', '\0'};
        const ImVec2 rsz = ImGui::CalcTextSize(rowLbl);
        dl->AddText(ImVec2(wellMin.x + padWellPad + (kRowHeaderWidth - rsz.x) * 0.45f, rowY + (padH - rsz.y) * 0.5f),
                    IM_COL32(158, 158, 170, 225), rowLbl);
        if (tf.caption) ImGui::PopFont();

        for (int col = 0; col < 12; ++col) {
            const int idx = row * 12 + col;
            const float padX = wellMin.x + padWellPad + kRowHeaderWidth + static_cast<float>(col) * (padW + spacing);
            ImGui::SetCursorScreenPos(ImVec2(padX, rowY));

            CellParams params = m_engine.getUiCellParams(idx);
            const auto* buf = m_engine.getUiCellBuffer(idx);
            const bool loaded = (buf != nullptr);

            const auto& anim = m_padAnims[idx];
            float animAlpha = 0.0f;
            if (anim.elapsedSec < kAnimDuration) {
                const float rem = 1.0f - (anim.elapsedSec / kAnimDuration);
                animAlpha = rem * rem;
            }

            PadVisualInfo info{};
            info.outputBus = params.outputBus;
            info.isLoaded = loaded;
            info.isSelected = (idx == m_selectedCell);
            info.isSwapSource = (m_swapSourceCell == idx);
            info.isHybrid = (params.mode == CellMode::Hybrid);
            info.isMuted = params.mute;
            info.isSoloed = params.solo;
            info.meterLevel = m_engine.getCellMeterLevel(idx);
            info.animAlpha = animAlpha;
            info.triggerVel = anim.velocity;
            info.noiseTex = noiseTex;
            info.padTex = padTex;

            if (loaded && !buf->displayName.empty()) {
                info.label = ghc::filesystem::u8path(buf->displayName).stem().u8string();
                if (info.label.empty()) info.label = buf->displayName;
            } else {
                info.label = padLabel(idx);
            }
            info.subLabel = HardwareWidgets::midiNoteName(params.triggerNote);

            ImGui::PushID(idx);
            ImVec2 cursorMin, cursorMax;
            const PadInteractResult padRes = HardwareWidgets::drumPad("##Pad", ImVec2(padW, padH), info, &cursorMin, &cursorMax);
            if (padRes.muteToggled) {
                params.mute = !params.mute;
                m_engine.setCellParams(idx, params);
            } else if (padRes.soloToggled) {
                params.solo = !params.solo;
                m_engine.setCellParams(idx, params);
            } else if (padRes.hybridToggled) {
                params.mode = (params.mode == CellMode::Hybrid) ? CellMode::Standard : CellMode::Hybrid;
                m_engine.setCellParams(idx, params);
            } else if (padRes.padClicked) {
                if (m_swapSourceCell >= 0) {
                    if (m_swapSourceCell != idx) {
                        m_engine.swapCells(m_swapSourceCell, idx, true);
                    }
                    m_swapSourceCell = -1;
                }
                m_selectedCell = idx;
                if (loaded) {
                    m_engine.triggerCellFromUi(idx, 1.0f);
                }
            }

            // Drag Source (SPEC 6.2)
            if (loaded && ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
                ImGui::SetDragDropPayload("CELLULAR48_PAD_INDEX", &idx, sizeof(int));
                const PadDragMode mode = resolveDragMode(io.KeyShift, io.KeyAlt, io.KeyCtrl, kIsApple);
                const char* badge = (mode == PadDragMode::Copy) ? "[+ Copy]" :
                                    (mode == PadDragMode::Swap) ? "[<-> Swap]" : "[Move]";
                ImGui::Text("%s %s (%s)", badge, padLabel(idx).c_str(), buf->displayName.c_str());
                ImGui::EndDragDropSource();
            }

            // Drag Target (SPEC 6.2)
            if (ImGui::BeginDragDropTarget()) {
                dl->AddRect(cursorMin, cursorMax, ImGui::ColorConvertFloat4ToU32(c.padDropTarget), 3.0f, 0, 2.0f);
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CELLULAR48_PAD_INDEX")) {
                    if (payload->DataSize == sizeof(int)) {
                        const int srcIdx = *static_cast<const int*>(payload->Data);
                        const PadDragMode mode = resolveDragMode(io.KeyShift, io.KeyAlt, io.KeyCtrl, kIsApple);
                        handlePadDrop(srcIdx, idx, mode);
                    }
                }
                if (const ImGuiPayload* pathPayload = ImGui::AcceptDragDropPayload("CELLULAR48_SAMPLE_PATH")) {
                    if (pathPayload->Data && pathPayload->DataSize > 1) {
                        const std::string filePath(static_cast<const char*>(pathPayload->Data));
                        auto loadedBuf = SampleLoader::loadFromFile(filePath);
                        if (loadedBuf) {
                            m_engine.swapCellSample(idx, std::move(loadedBuf));
                            m_selectedCell = idx;
                            auto& prefs = UserPrefs::shared();
                            prefs.pushRecentSample(filePath);
                            const auto parent = ghc::filesystem::u8path(filePath).parent_path().u8string();
                            if (!parent.empty()) prefs.setLastOpenDir(parent);
                        }
                    }
                }
                ImGui::EndDragDropTarget();
            }

            renderCellContextMenu(idx);
            ImGui::PopID();
        }
    }

    // Advance ImGui cursor cleanly past the pad well
    ImGui::SetCursorScreenPos(ImVec2(wellMin.x, wellMax.y));
    ImGui::Dummy(ImVec2(totalW, 0.0f));
}

void MainEditor::renderCellContextMenu(int cellIndex) {
    if (!ImGui::BeginPopupContextItem("CellContextMenu")) return;

    const auto* buf = m_engine.getUiCellBuffer(cellIndex);
    CellParams params = m_engine.getUiCellParams(cellIndex);

    auto& prefs = UserPrefs::shared();

    if (ImGui::MenuItem("Load Sample...")) {
        if (m_window) {
            const auto path = m_window->openFileDialog("Load Sample", {"wav", "flac"}, prefs.lastOpenDir());
            if (!path.empty()) {
                auto loaded = SampleLoader::loadFromFile(path);
                if (loaded) {
                    m_engine.swapCellSample(cellIndex, std::move(loaded));
                    prefs.pushRecentSample(path);
                    const auto parent = ghc::filesystem::u8path(path).parent_path().u8string();
                    if (!parent.empty()) prefs.setLastOpenDir(parent);
                }
            }
        }
    }

    // Recent Samples submenu (max 10 LRU items from cellular48_config.json)
    if (ImGui::BeginMenu("Load Recent")) {
        const auto recents = prefs.recentSamples();
        if (recents.empty()) {
            ImGui::MenuItem("(No recent samples)", nullptr, false, false);
        } else {
            for (size_t i = 0; i < recents.size(); ++i) {
                const auto& rPath = recents[i];
                std::error_code ec;
                const bool exists = ghc::filesystem::exists(ghc::filesystem::u8path(rPath), ec);
                const std::string name = ghc::filesystem::u8path(rPath).filename().u8string();
                ImGui::PushID(static_cast<int>(i));
                if (ImGui::MenuItem(name.empty() ? rPath.c_str() : name.c_str(), nullptr, false, exists)) {
                    auto loaded = SampleLoader::loadFromFile(rPath);
                    if (loaded) {
                        m_engine.swapCellSample(cellIndex, std::move(loaded));
                        prefs.pushRecentSample(rPath);
                    }
                }
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                    ImGui::SetTooltip("%s%s", rPath.c_str(), exists ? "" : " (missing)");
                }
                ImGui::PopID();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Clear Recent Samples")) {
                prefs.clearRecentSamples();
            }
        }
        ImGui::EndMenu();
    }

    if (ImGui::MenuItem("Unload Sample", nullptr, false, buf != nullptr)) {
        m_engine.unloadCellSample(cellIndex);
    }

    if (ImGui::MenuItem("Reset Cell")) {
        m_engine.resetCell(cellIndex);
    }

    ImGui::Separator();

    if (ImGui::MenuItem("Copy Cell")) {
        m_clipboard.hasData = true;
        m_clipboard.params = params;
        m_clipboard.sampleClone = buf ? buf->clone() : nullptr;
    }

    if (ImGui::MenuItem("Paste Cell", nullptr, false, m_clipboard.hasData)) {
        CellParams pasted = m_clipboard.params;
        pasted.triggerNote = params.triggerNote; // Preserve target triggerNote
        m_engine.setCellParams(cellIndex, pasted);
        m_engine.swapCellSample(cellIndex, m_clipboard.sampleClone ? m_clipboard.sampleClone->clone() : nullptr);
    }

    if (ImGui::MenuItem("Swap With...")) {
        m_swapSourceCell = cellIndex;
        m_statusMessage = "Click target pad to swap with " + padLabel(cellIndex);
    }

    ImGui::Separator();

    if (ImGui::BeginMenu("Output Bus")) {
        for (int b = 0; b < kNumBuses; ++b) {
            char busName[32];
            std::snprintf(busName, sizeof(busName), b == 0 ? "Bus 1 (Main)" : "Bus %d", b + 1);
            if (ImGui::MenuItem(busName, nullptr, params.outputBus == b)) {
                params.outputBus = b;
                m_engine.setCellParams(cellIndex, params);
            }
        }
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("Choke Group")) {
        if (ImGui::MenuItem("Off", nullptr, params.chokeGroup == 0)) {
            params.chokeGroup = 0;
            m_engine.setCellParams(cellIndex, params);
        }
        for (int g = 1; g <= 8; ++g) {
            char grpName[24];
            std::snprintf(grpName, sizeof(grpName), "Group %d", g);
            if (ImGui::MenuItem(grpName, nullptr, params.chokeGroup == g)) {
                params.chokeGroup = g;
                m_engine.setCellParams(cellIndex, params);
            }
        }
        ImGui::EndMenu();
    }

    ImGui::Separator();

    const bool hasSourcePath = (buf != nullptr && !buf->sourcePath.empty());
    if (ImGui::MenuItem("Reveal in OS Explorer", nullptr, false, hasSourcePath)) {
        if (m_window && hasSourcePath) {
            m_window->revealFileInExplorer(buf->sourcePath);
        }
    }

    ImGui::EndPopup();
}

void MainEditor::renderMiddleWaveformStrip(float stripHeight, ImTextureID noiseTex) {
    CellParams p = m_engine.getUiCellParams(m_selectedCell);
    const auto* buf = m_engine.getUiCellBuffer(m_selectedCell);
    bool changed = false;

    const auto& c = Theme::colors();
    const auto tf = Theme::fonts();
    const float totalW = kMatrixFixedWidth + 10.0f; // 816px matching pad well
    const float quickW = 224.0f;
    const float waveW = totalW - quickW - 6.0f;

    // Left: Recessed Waveform + Live AHDSR Envelope Graph Display
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.08f, 0.08f, 0.095f, 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 4.0f));
    ImGui::BeginChild("MiddleWaveformPanel", ImVec2(waveW, stripHeight), true,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    if (m_waveformView) {
        m_waveformView->render(m_engine, m_selectedCell);
    }
    ImGui::EndChild();

    ImGui::SameLine(0.0f, 6.0f);

    // Right: Battery 4-style Quick Cell Control (Tune, Pan, Reverse, Key, Vertical Level Fader)
    const ImVec2 qMin = ImGui::GetCursorScreenPos();
    const ImVec2 qMax(qMin.x + quickW, qMin.y + stripHeight);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::BeginChild("MiddleQuickCell", ImVec2(quickW, stripHeight), false,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    HardwareWidgets::drawBeveledModule(dl, qMin, qMax, nullptr, noiseTex, 0.0f);

    ImGui::SetCursorPos(ImVec2(6.0f, 8.0f));
    ImGui::BeginGroup();
    {
        char tuneTxt[20];
        std::snprintf(tuneTxt, sizeof(tuneTxt), "%+.1fst", p.tuneSemitones);
        if (HardwareWidgets::knob("##QuickTune", "TUNE", &p.tuneSemitones, -24.0f, 24.0f, 0.0f,
                                  KnobSize::Tiny, tuneTxt, true)) {
            changed = true;
        }
        ImGui::SameLine(0.0f, 4.0f);
        const std::string panTxt = HardwareWidgets::formatPan(p.pan);
        if (HardwareWidgets::knob("##QuickPan", "PAN", &p.pan, -1.0f, 1.0f, 0.0f,
                                  KnobSize::Tiny, panTxt.c_str(), true)) {
            changed = true;
        }
        ImGui::SameLine(0.0f, 6.0f);

        ImGui::BeginGroup();
        if (tf.caption) ImGui::PushFont(tf.caption);
        if (ImGui::SmallButton(p.isReversed ? "Rev*" : "Rev") && buf != nullptr) {
            auto rev = SampleLoader::reverseBuffer(*buf);
            if (rev) {
                p.isReversed = !p.isReversed;
                m_engine.swapCellSample(m_selectedCell, std::move(rev));
                changed = true;
            }
        }
        ImGui::SameLine(0.0f, 3.0f);
        ImGui::PushStyleColor(ImGuiCol_Button, p.forceMono ? c.accentOrange : ImVec4(0.118f, 0.118f, 0.136f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, p.forceMono ? c.accentOrangeBright : ImVec4(0.168f, 0.168f, 0.192f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, p.forceMono ? c.bgBase : c.textPrimary);
        if (ImGui::SmallButton("Mono")) {
            p.forceMono = !p.forceMono;
            changed = true;
        }
        ImGui::PopStyleColor(3);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Sum stereo sample to center mono (0.5 * (L + R)) before Pan");
        }
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.0f, 1.0f));
        if (ImGui::Checkbox("1-Shot", &p.oneShot)) changed = true;
        ImGui::PopStyleVar();
        ImGui::SetNextItemWidth(38.0f);
        if (ImGui::InputInt("##KeyNote", &p.triggerNote, 0, 0)) {
            p.triggerNote = std::max(0, std::min(127, p.triggerNote));
            changed = true;
        }
        ImGui::SameLine(0.0f, 3.0f);
        ImGui::TextColored(c.textSecondary, "%s", HardwareWidgets::midiNoteName(p.triggerNote).c_str());
        if (tf.caption) ImGui::PopFont();
        ImGui::EndGroup();
    }
    ImGui::EndGroup();

    // Far Right: Vertical Metallic Level Fader
    ImGui::SetCursorPos(ImVec2(quickW - 42.0f, 4.0f));
    float gainDb = MasterPanel::linearToDb(p.gain);
    char gainTxt[20];
    std::snprintf(gainTxt, sizeof(gainTxt), "%+.1f", gainDb);
    if (HardwareWidgets::verticalFader("##CellLevelFader", "LEVEL", &gainDb, -60.0f, 6.0f, 0.0f,
                                       36.0f, stripHeight - 8.0f, gainTxt)) {
        p.gain = MasterPanel::dbToLinear(gainDb);
        changed = true;
    }

    if (changed) {
        m_engine.setCellParams(m_selectedCell, p);
    }

    ImGui::EndChild();
}

void MainEditor::renderBottomModuleBay(float bayHeight, ImTextureID noiseTex) {
    CellParams p = m_engine.getUiCellParams(m_selectedCell);
    bool changed = false;

    const auto& c = Theme::colors();
    const auto tf = Theme::fonts();

    const float totalW = kMatrixFixedWidth + 10.0f; // 816px
    const float masterW = 270.0f;                   // ~1/3 dedicated to Master Section
    const float editorW = totalW - masterW - 6.0f;  // ~2/3 (540px) dedicated to Main / Editor modules
    constexpr float kHeaderH = 20.0f;

    if (m_bottomTab == 0) {
        // =====================================================================
        // TAB 0: MAIN (Volume Envelope ON/OFF + Knobs | Velocity | Engine)
        // =====================================================================
        const float modGap = 4.0f;
        const float envW = 210.0f;
        const float velW = 166.0f;
        const float engW = editorW - envW - velW - modGap * 2.0f; // 156px

        // 1. VOLUME ENVELOPE Module (ON/OFF power toggle + 5 small circular knobs)
        {
            const ImVec2 mMin = ImGui::GetCursorScreenPos();
            const ImVec2 mMax(mMin.x + envW, mMin.y + bayHeight);
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
            ImGui::BeginChild("EnvModule", ImVec2(envW, bayHeight), false,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();

            HardwareWidgets::drawBeveledModule(ImGui::GetWindowDrawList(), mMin, mMax, "VOLUME ENVELOPE", noiseTex, kHeaderH);

            // Power ON/OFF toggle right-aligned inside module header
            ImGui::SetCursorPos(ImVec2(envW - 38.0f, 2.0f));
            ImGui::PushStyleColor(ImGuiCol_Button, p.ampEnvEnabled ? c.accentOrange : ImVec4(0.18f, 0.18f, 0.21f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, p.ampEnvEnabled ? c.accentOrangeBright : ImVec4(0.26f, 0.26f, 0.30f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_Text, p.ampEnvEnabled ? c.bgBase : c.textSecondary);
            if (tf.caption) ImGui::PushFont(tf.caption);
            if (ImGui::Button(p.ampEnvEnabled ? "ON##Env" : "OFF##Env", ImVec2(32.0f, 16.0f))) {
                p.ampEnvEnabled = !p.ampEnvEnabled;
                changed = true;
            }
            if (tf.caption) ImGui::PopFont();
            ImGui::PopStyleColor(3);

            char atkTxt[16], hldTxt[16], decTxt[16], susTxt[16], relTxt[16];
            std::snprintf(atkTxt, sizeof(atkTxt), "%.0fms", p.attackMs);
            std::snprintf(hldTxt, sizeof(hldTxt), "%.0fms", p.holdMs);
            std::snprintf(decTxt, sizeof(decTxt), "%.0fms", p.decayMs);
            std::snprintf(susTxt, sizeof(susTxt), "%d%%", static_cast<int>(std::round(p.sustain * 100.0f)));
            std::snprintf(relTxt, sizeof(relTxt), "%.0fms", p.releaseMs);

            ImGui::BeginDisabled(!p.ampEnvEnabled);
            // Row 1: Attack, Hold, Decay (3 Tiny knobs: 17 + 44 + 22 + 44 + 22 + 44 + 17 = 210)
            ImGui::SetCursorPos(ImVec2(17.0f, kHeaderH + 12.0f));
            if (HardwareWidgets::knob("##AtkK", "ATTACK", &p.attackMs, 0.0f, 200.0f, 0.0f, KnobSize::Tiny, atkTxt)) changed = true;
            ImGui::SameLine(0.0f, 22.0f);
            if (HardwareWidgets::knob("##HldK", "HOLD", &p.holdMs, 0.0f, 500.0f, 0.0f, KnobSize::Tiny, hldTxt)) changed = true;
            ImGui::SameLine(0.0f, 22.0f);
            if (HardwareWidgets::knob("##DecK", "DECAY", &p.decayMs, 0.0f, 1000.0f, 0.0f, KnobSize::Tiny, decTxt)) changed = true;

            // Row 2: Sustain, Release (2 Tiny knobs: 46 + 44 + 30 + 44 + 46 = 210)
            ImGui::SetCursorPos(ImVec2(46.0f, kHeaderH + 92.0f));
            if (HardwareWidgets::knob("##SusK", "SUSTAIN", &p.sustain, 0.0f, 1.0f, 1.0f, KnobSize::Tiny, susTxt)) changed = true;
            ImGui::SameLine(0.0f, 30.0f);
            if (HardwareWidgets::knob("##RelK", "RELEASE", &p.releaseMs, 2.0f, 1000.0f, 20.0f, KnobSize::Tiny, relTxt)) changed = true;
            ImGui::EndDisabled();

            ImGui::EndChild();
        }

        ImGui::SameLine(0.0f, modGap);

        // 2. VELOCITY Module
        {
            const ImVec2 mMin = ImGui::GetCursorScreenPos();
            const ImVec2 mMax(mMin.x + velW, mMin.y + bayHeight);
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
            ImGui::BeginChild("VelModule", ImVec2(velW, bayHeight), false,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();

            HardwareWidgets::drawBeveledModule(ImGui::GetWindowDrawList(), mMin, mMax, "VELOCITY", noiseTex, kHeaderH);

            char velGTxt[16], curveTxt[16], velLpfTxt[16];
            std::snprintf(velGTxt, sizeof(velGTxt), "%d%%", static_cast<int>(std::round(p.velToGain * 100.0f)));
            std::snprintf(curveTxt, sizeof(curveTxt), "%+.2f", p.velCurve);
            std::snprintf(velLpfTxt, sizeof(velLpfTxt), "%d%%", static_cast<int>(std::round(p.velToFilter * 100.0f)));

            // 2 Small knobs centered symmetrically: 25 + 44 + 28 + 44 + 25 = 166
            ImGui::SetCursorPos(ImVec2(25.0f, kHeaderH + 12.0f));
            if (HardwareWidgets::knob("##CellVelG", "TO VOL", &p.velToGain, 0.0f, 1.0f, 1.0f, KnobSize::Small, velGTxt, false)) {
                changed = true;
            }
            ImGui::SameLine(0.0f, 28.0f);
            if (HardwareWidgets::knob("##CellVelLpf", "TO LPF", &p.velToFilter, 0.0f, 1.0f, 0.35f, KnobSize::Small, velLpfTxt, false)) {
                changed = true;
            }

            ImGui::SetCursorPos(ImVec2((velW - 44.0f) * 0.5f, kHeaderH + 92.0f));
            if (HardwareWidgets::knob("##CellCurve", "CURVE", &p.velCurve, -1.0f, 1.0f, 0.0f, KnobSize::Tiny, curveTxt, true)) {
                changed = true;
            }

            if (tf.caption) ImGui::PushFont(tf.caption);
            const char* refNote = "Ref Vel 110 = 0 dB";
            const ImVec2 rsz = ImGui::CalcTextSize(refNote);
            ImGui::SetCursorPos(ImVec2((velW - rsz.x) * 0.5f, bayHeight - 16.0f));
            ImGui::TextColored(c.textSecondary, "%s", refNote);
            if (tf.caption) ImGui::PopFont();

            ImGui::EndChild();
        }

        ImGui::SameLine(0.0f, modGap);

        // 3. ENGINE Module
        {
            const ImVec2 mMin = ImGui::GetCursorScreenPos();
            const ImVec2 mMax(mMin.x + engW, mMin.y + bayHeight);
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
            ImGui::BeginChild("EngineModule", ImVec2(engW, bayHeight), false,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();

            HardwareWidgets::drawBeveledModule(ImGui::GetWindowDrawList(), mMin, mMax, "ENGINE", noiseTex, kHeaderH);

            bool isHybrid = (p.mode == CellMode::Hybrid);
            ImGui::SetCursorPos(ImVec2(8.0f, kHeaderH + 10.0f));
            if (HardwareWidgets::segmentedToggle("##EngModeSeg", "Standard", "Hybrid", &isHybrid, engW - 16.0f, 20.0f)) {
                p.mode = isHybrid ? CellMode::Hybrid : CellMode::Standard;
                changed = true;
            }

            ImGui::SetCursorPos(ImVec2(8.0f, kHeaderH + 38.0f));
            ImGui::BeginDisabled(!isHybrid);
            ImGui::SetNextItemWidth(engW - 16.0f);
            const char* profiles[] = {"Membrane", "SnareRattler", "Metallic", "Rigid"};
            int profIdx = static_cast<int>(p.augmentProfile);
            if (ImGui::Combo("##EngProfile", &profIdx, profiles, 4)) {
                p.augmentProfile = static_cast<AugmentProfile>(profIdx);
                changed = true;
            }

            char depthTxt[16];
            std::snprintf(depthTxt, sizeof(depthTxt), "%d%%", static_cast<int>(std::round(p.dynamicDepth * 100.0f)));
            ImGui::SetCursorPos(ImVec2((engW - 44.0f) * 0.5f, kHeaderH + 74.0f));
            if (HardwareWidgets::knob("##CellDepth", "DEPTH", &p.dynamicDepth, 0.0f, 1.0f, 0.5f, KnobSize::Small, depthTxt, false)) {
                changed = true;
            }
            ImGui::EndDisabled();

            if (tf.caption) ImGui::PushFont(tf.caption);
            char routeBuf[48];
            std::snprintf(routeBuf, sizeof(routeBuf), "CELL %s · B%d · CHK %s",
                          padLabel(m_selectedCell).c_str(),
                          p.outputBus + 1,
                          p.chokeGroup == 0 ? "-" : std::to_string(p.chokeGroup).c_str());
            const ImVec2 rsz = ImGui::CalcTextSize(routeBuf);
            ImGui::SetCursorPos(ImVec2((engW - rsz.x) * 0.5f, bayHeight - 16.0f));
            ImGui::TextColored(c.textSecondary, "%s", routeBuf);
            if (tf.caption) ImGui::PopFont();

            ImGui::EndChild();
        }
    } else {
        // =====================================================================
        // TAB 1: EDITOR (Expanded Waveform & Precision Trim / Routing Module)
        // =====================================================================
        const ImVec2 mMin = ImGui::GetCursorScreenPos();
        const ImVec2 mMax(mMin.x + editorW, mMin.y + bayHeight);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::BeginChild("SampleEditorModule", ImVec2(editorW, bayHeight), false,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        HardwareWidgets::drawBeveledModule(ImGui::GetWindowDrawList(), mMin, mMax, "SAMPLE EDITOR & TRIM", noiseTex, kHeaderH);

        // Large detailed Waveform View inside Editor tab
        ImGui::SetCursorPos(ImVec2(8.0f, kHeaderH + 6.0f));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.07f, 0.07f, 0.085f, 1.0f));
        ImGui::BeginChild("EditorExpandedWave", ImVec2(editorW - 16.0f, 108.0f), true,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        if (m_waveformView) {
            m_waveformView->render(m_engine, m_selectedCell);
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();

        // Precision Start & End Trim Sliders + Bus/Choke controls
        ImGui::SetCursorPos(ImVec2(10.0f, kHeaderH + 120.0f));
        char sTxt[16], eTxt[16];
        std::snprintf(sTxt, sizeof(sTxt), "%.1f%%", p.startNorm * 100.0f);
        std::snprintf(eTxt, sizeof(eTxt), "%.1f%%", p.endNorm * 100.0f);
        if (HardwareWidgets::slider("##EdTrimS", "TRIM START", &p.startNorm, 0.0f, 0.995f, 0.0f, 165.0f, sTxt)) {
            WaveformView::clampTrimRange(p.startNorm, p.endNorm);
            changed = true;
        }
        ImGui::SameLine(0.0f, 12.0f);
        if (HardwareWidgets::slider("##EdTrimE", "TRIM END", &p.endNorm, 0.005f, 1.0f, 1.0f, 165.0f, eTxt)) {
            WaveformView::clampTrimRange(p.startNorm, p.endNorm);
            changed = true;
        }
        ImGui::SameLine(0.0f, 14.0f);
        ImGui::BeginGroup();
        if (tf.caption) ImGui::PushFont(tf.caption);
        ImGui::SetNextItemWidth(76.0f);
        const char* busItems[] = {"Bus 1", "Bus 2", "Bus 3", "Bus 4", "Bus 5", "Bus 6", "Bus 7", "Bus 8"};
        if (ImGui::Combo("##EdBus", &p.outputBus, busItems, kNumBuses)) changed = true;
        ImGui::SameLine(0.0f, 6.0f);
        ImGui::SetNextItemWidth(74.0f);
        const char* chokeItems[] = {"Chk Off", "Chk 1", "Chk 2", "Chk 3", "Chk 4", "Chk 5", "Chk 6", "Chk 7", "Chk 8"};
        if (ImGui::Combo("##EdChk", &p.chokeGroup, chokeItems, 9)) changed = true;
        if (tf.caption) ImGui::PopFont();
        ImGui::EndGroup();

        ImGui::EndChild();
    }

    if (changed) {
        m_engine.setCellParams(m_selectedCell, p);
    }

    // Right 1/3: Compact Master Section Module (always visible)
    if (m_masterPanel) {
        ImGui::SameLine(0.0f, 6.0f);
        m_masterPanel->renderCompact(m_engine, m_selectedCell, padLabel(m_selectedCell), masterW, bayHeight, noiseTex);
    }

    // Battery 4-style Bottom Tab Strip (Main | Editor)
    ImGui::Dummy(ImVec2(0.0f, 4.0f));
    const ImVec2 tabMin = ImGui::GetCursorScreenPos();
    const float tabH = 20.0f;
    ImDrawList* tabDl = ImGui::GetWindowDrawList();
    tabDl->AddRectFilled(tabMin, ImVec2(tabMin.x + totalW, tabMin.y + tabH), IM_COL32(22, 22, 26, 255), 2.0f);
    tabDl->AddRect(tabMin, ImVec2(tabMin.x + totalW, tabMin.y + tabH), IM_COL32(10, 10, 12, 255), 2.0f);

    if (tf.caption) ImGui::PushFont(tf.caption);
    auto drawBottomTab = [&](const char* label, int tabIdx, float xOff, float w) {
        ImGui::SetCursorScreenPos(ImVec2(tabMin.x + xOff, tabMin.y));
        const bool sel = (m_bottomTab == tabIdx);
        ImGui::PushStyleColor(ImGuiCol_Button, sel ? ImVec4(0.24f, 0.24f, 0.28f, 1.0f) : ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.28f, 0.28f, 0.33f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, sel ? c.accentOrange : c.textSecondary);
        if (ImGui::Button(label, ImVec2(w, tabH))) {
            m_bottomTab = tabIdx;
        }
        if (sel) {
            tabDl->AddLine(ImVec2(tabMin.x + xOff + 2.0f, tabMin.y + tabH - 1.5f),
                           ImVec2(tabMin.x + xOff + w - 2.0f, tabMin.y + tabH - 1.5f),
                           ImGui::ColorConvertFloat4ToU32(c.accentOrange), 2.0f);
        }
        ImGui::PopStyleColor(3);
    };

    drawBottomTab("Main", 0, 2.0f, 76.0f);
    drawBottomTab("Editor", 1, 80.0f, 76.0f);
    if (tf.caption) ImGui::PopFont();
}

void MainEditor::renderRecentKitsWindow() {
    if (!m_showRecentKitsWindow) return;

    ImGui::SetNextWindowSize(ImVec2(460.0f, 260.0f), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Recent Kits", &m_showRecentKitsWindow, ImGuiWindowFlags_NoCollapse)) {
        auto& prefs = UserPrefs::shared();
        const auto kits = prefs.recentKits();

        if (kits.empty()) {
            ImGui::TextDisabled("No recent kits yet. Load or save a .bkit / .bkitm kit.");
        } else {
            ImGui::TextDisabled("Double-click or press Load to open a recent kit (max %zu):",
                                UserPrefs::kMaxRecentItems);
            ImGui::Separator();

            ImGui::BeginChild("RecentKitsList", ImVec2(0.0f, -32.0f), true);
            for (size_t i = 0; i < kits.size(); ++i) {
                const auto& kPath = kits[i];
                std::error_code ec;
                const bool exists = ghc::filesystem::exists(ghc::filesystem::u8path(kPath), ec);
                const std::string name = ghc::filesystem::u8path(kPath).filename().u8string();
                const std::string folder = ghc::filesystem::u8path(kPath).parent_path().u8string();

                ImGui::PushID(static_cast<int>(i));
                if (ImGui::SmallButton("Load") && exists) {
                    if (loadKitFromPath(kPath)) {
                        m_showRecentKitsWindow = false;
                    }
                }
                ImGui::SameLine();
                const std::string label = (name.empty() ? kPath : name) + (exists ? "" : " (missing)");
                if (ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_AllowDoubleClick)) {
                    if (exists && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                        if (loadKitFromPath(kPath)) {
                            m_showRecentKitsWindow = false;
                        }
                    }
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", folder.empty() ? kPath.c_str() : kPath.c_str());
                }
                ImGui::PopID();
            }
            ImGui::EndChild();
        }

        if (ImGui::Button("Clear History")) {
            prefs.clearRecentKits();
        }
        ImGui::SameLine();
        if (ImGui::Button("Close") || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            m_showRecentKitsWindow = false;
        }
    }
    ImGui::End();
}

void MainEditor::renderConfirmReplaceModal() {
    if (m_openReplaceModalNextFrame) {
        ImGui::OpenPopup("ConfirmCellReplace");
        m_openReplaceModalNextFrame = false;
    }

    if (ImGui::BeginPopupModal("ConfirmCellReplace", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        const auto* dstBuf = m_engine.getUiCellBuffer(m_pendingReplace.dstIdx);
        const char* actionStr = (m_pendingReplace.mode == PadDragMode::Copy) ? "Copy" : "Move";
        ImGui::Text("Cell %s (%s) already contains a sample.",
                    padLabel(m_pendingReplace.dstIdx).c_str(),
                    dstBuf ? dstBuf->displayName.c_str() : "Sample");
        ImGui::Text("Do you want to replace it (%s from %s)?",
                    actionStr, padLabel(m_pendingReplace.srcIdx).c_str());
        ImGui::Separator();

        if (ImGui::Button("Replace", ImVec2(100.0f, 0.0f))) {
            confirmPendingReplace();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(100.0f, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            cancelPendingReplace();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

} // namespace cellular48

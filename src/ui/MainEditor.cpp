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

        // Draw 2x Retina Hardware Chassis PNG (1744x1240 -> 872x620) or procedural aluminum fallback
        ImDrawList* bgDl = ImGui::GetWindowDrawList();
        const ImTextureID noiseTex = m_window ? m_window->getNoiseTexture() : static_cast<ImTextureID>(0);
        const ImTextureID padTex = m_window ? m_window->getPadTexture() : static_cast<ImTextureID>(0);
        const SkinTextures skin = m_window ? m_window->getSkinTextures() : SkinTextures{};
        const float chassisX0 = m_showFinder ? static_cast<float>(kFinderWidth) : 0.0f;

        if (skin.chassis != static_cast<ImTextureID>(0)) {
            if (m_showFinder) {
                bgDl->AddRectFilled(ImVec2(0.0f, 0.0f), ImVec2(chassisX0, static_cast<float>(height)),
                                    IM_COL32(20, 20, 24, 255));
            }
            bgDl->AddImage(skin.chassis,
                           ImVec2(chassisX0, 0.0f),
                           ImVec2(chassisX0 + static_cast<float>(kBaseWidth), static_cast<float>(kBaseHeight)),
                           ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, 255));
        } else {
            HardwareWidgets::drawAluminumBackground(
                bgDl, ImVec2(0.0f, 0.0f), ImVec2(static_cast<float>(width), static_cast<float>(height)), noiseTex);
        }

        // Optional collapsible SampleFinder on far left (230px sidebar)
        if (m_showFinder && m_sampleFinder) {
            ImGui::SetCursorPos(ImVec2(6.0f, 8.0f));
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.085f, 0.085f, 0.098f, 1.0f));
            ImGui::BeginChild("FinderPanel", ImVec2(static_cast<float>(kFinderWidth - 12), static_cast<float>(height) - 16.0f), true);
            m_sampleFinder->render(m_engine, m_selectedCell, m_window);
            ImGui::EndChild();
            ImGui::PopStyleColor();
        }

        // 1. Top Bar (aligned to chassis_2x.png top strip y=0..34)
        renderTopToolbar();

        // 2. 12x4 Skinned Silicone Pad Matrix (exact measured chassis_2x.png sockets)
        ImGui::SetCursorPos(ImVec2(chassisX0, 35.0f));
        renderPadMatrix(noiseTex, padTex);

        // 3. Lower Asymmetric Hardware Rack (exact measured chassis_2x.png panels)
        // Row 1 (y=302.5, h=118): LCD (x=11.5, w=417) + QuickCell (x=435, w=189.5)
        ImGui::SetCursorPos(ImVec2(chassisX0 + 11.5f, 302.5f));
        renderMiddleWaveformStrip(118.0f, noiseTex);

        // Row 2 (y=436, h=172): VOLUME ENVELOPE | VELOCITY | ENGINE
        ImGui::SetCursorPos(ImVec2(chassisX0 + 11.5f, 436.0f));
        renderBottomModuleBay(172.0f, noiseTex);

        // Right Full-Height MASTER (x=630.5, y=302.5, w=229.5, h=305.5)
        if (m_masterPanel) {
            ImGui::SetCursorPos(ImVec2(chassisX0 + 630.5f, 302.5f));
            m_masterPanel->renderCompact(m_engine, m_selectedCell, padLabel(m_selectedCell),
                                         229.5f, 305.5f, noiseTex, &skin);
        }

        // Outer hardware chassis 1px frame border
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
    const SkinTextures skin = m_window ? m_window->getSkinTextures() : SkinTextures{};
    const bool hasChassis = (skin.chassis != static_cast<ImTextureID>(0));
    const float chassisX0 = m_showFinder ? static_cast<float>(kFinderWidth) : 0.0f;
    const float barW = static_cast<float>(kBaseWidth);
    const float barH = 34.0f;

    ImGui::SetCursorPos(ImVec2(chassisX0, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, hasChassis ? ImVec4(0.0f, 0.0f, 0.0f, 0.0f) : ImVec4(0.145f, 0.145f, 0.165f, 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 5.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(7.0f, 3.0f));
    ImGui::BeginChild("TopBar", ImVec2(barW, barH), false,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    if (!hasChassis) {
        ImDrawList* topDl = ImGui::GetWindowDrawList();
        topDl->AddRectFilledMultiColor(ImVec2(chassisX0, 1.0f), ImVec2(chassisX0 + barW, barH),
                                       IM_COL32(56, 56, 64, 255), IM_COL32(56, 56, 64, 255),
                                       IM_COL32(34, 34, 39, 255), IM_COL32(34, 34, 39, 255));
        topDl->AddLine(ImVec2(chassisX0, 1.0f), ImVec2(chassisX0 + barW, 1.0f), IM_COL32(255, 255, 255, 38), 1.0f);
    }

    constexpr float kRowY = 3.5f; // Vertically centered inside chassis top strip (y=0..27.5)
    constexpr float kBtnH = 20.0f;
    if (tf.title) ImGui::PushFont(tf.title);
    const ImVec2 logoSz = ImGui::CalcTextSize("CELLULAR48");
    ImGui::SetCursorPos(ImVec2(14.0f, kRowY + (kBtnH - logoSz.y) * 0.5f));
    ImGui::TextColored(c.textPrimary, "CELLULAR48");
    if (tf.title) ImGui::PopFont();

    ImGui::SameLine(0.0f, 14.0f);
    ImGui::SetCursorPosY(kRowY);
    if (tf.caption) ImGui::PushFont(tf.caption);
    if (HardwareWidgets::skinnedButton("##TopFile", "File", ImVec2(44.0f, kBtnH), skin.btnNormal, skin.btnPressed)) {
        ImGui::OpenPopup("KitMenuPopup");
    }
    if (tf.caption) ImGui::PopFont();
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
    if (tf.caption) ImGui::PushFont(tf.caption);
    if (HardwareWidgets::skinnedButton("##TopRecent", "Recent", ImVec2(54.0f, kBtnH), skin.btnNormal, skin.btnPressed, m_showRecentKitsWindow)) {
        m_showRecentKitsWindow = !m_showRecentKitsWindow;
    }

    ImGui::SameLine(0.0f, 6.0f);
    ImGui::SetCursorPosY(kRowY);
    if (HardwareWidgets::skinnedButton("##TopFinder", m_showFinder ? "Finder ON" : "Finder", ImVec2(62.0f, kBtnH), skin.btnNormal, skin.btnPressed, m_showFinder)) {
        setShowFinder(!m_showFinder);
    }
    if (tf.caption) ImGui::PopFont();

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

    if (!hasChassis) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddLine(ImVec2(chassisX0, barH), ImVec2(chassisX0 + barW, barH),
                    ImGui::ColorConvertFloat4ToU32(c.borderSubtle), 1.0f);
    }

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

    const SkinTextures skin = m_window ? m_window->getSkinTextures() : SkinTextures{};
    const bool hasChassis = (skin.chassis != static_cast<ImTextureID>(0));
    const float chassisX0 = m_showFinder ? static_cast<float>(kFinderWidth) : 0.0f;

    ImDrawList* dl = ImGui::GetWindowDrawList();

    // Exact measured pad socket geometry on chassis_2x.png (872 x 620 logical)
    const float gridX0 = chassisX0 + 31.5f;
    const float gridY0 = 53.5f;
    const float colStride = 69.0f;
    const float rowStride = 58.0f;

    if (!hasChassis) {
        const ImVec2 wellMin(chassisX0 + 11.5f, 38.0f);
        const ImVec2 wellMax(chassisX0 + 860.5f, 290.0f);
        dl->AddRectFilledMultiColor(wellMin, wellMax,
                                    IM_COL32(30, 30, 35, 255), IM_COL32(30, 30, 35, 255),
                                    IM_COL32(21, 21, 25, 255), IM_COL32(21, 21, 25, 255));
        dl->AddRect(wellMin, wellMax, IM_COL32(12, 12, 15, 255), 3.0f, 0, 1.0f);
    }

    // Column header strip (1..12) centered above each pad socket
    if (tf.caption) ImGui::PushFont(tf.caption);
    for (int col = 0; col < 12; ++col) {
        char colLbl[8];
        std::snprintf(colLbl, sizeof(colLbl), "%d", col + 1);
        const ImVec2 sz = ImGui::CalcTextSize(colLbl);
        const float cx = gridX0 + static_cast<float>(col) * colStride + (padW - sz.x) * 0.5f;
        const float cy = 40.0f;
        dl->AddText(ImVec2(cx, cy), IM_COL32(168, 168, 180, 225), colLbl);
    }
    if (tf.caption) ImGui::PopFont();

    // 4x12 Tactile Hardware pads with A..D row headers aligned to chassis_2x.png sockets
    for (int row = 0; row < 4; ++row) {
        const float rowY = gridY0 + static_cast<float>(row) * rowStride;

        if (tf.caption) ImGui::PushFont(tf.caption);
        char rowLbl[4] = {static_cast<char>('A' + row), '\0', '\0', '\0'};
        const ImVec2 rsz = ImGui::CalcTextSize(rowLbl);
        dl->AddText(ImVec2(chassisX0 + 15.0f + (16.0f - rsz.x) * 0.5f, rowY + (padH - rsz.y) * 0.5f),
                    IM_COL32(168, 168, 180, 225), rowLbl);
        if (tf.caption) ImGui::PopFont();

        for (int col = 0; col < 12; ++col) {
            const int idx = row * 12 + col;
            const float padX = gridX0 + static_cast<float>(col) * colStride;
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
            info.padIdleTex = skin.padIdle;
            info.padActiveTex = skin.padActive;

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

    // Advance cursor cleanly below pad well
    ImGui::SetCursorScreenPos(ImVec2(chassisX0, 290.0f));
    ImGui::Dummy(ImVec2(static_cast<float>(kBaseWidth), 0.0f));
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
    // Row 1 on chassis_2x.png (y=302.5, h=118): LCD (x=11.5, w=417) + QuickCell (x=435, w=189.5)
    CellParams p = m_engine.getUiCellParams(m_selectedCell);
    const auto* buf = m_engine.getUiCellBuffer(m_selectedCell);
    bool changed = false;

    const auto& c = Theme::colors();
    const auto tf = Theme::fonts();
    const SkinTextures skin = m_window ? m_window->getSkinTextures() : SkinTextures{};
    const bool hasChassis = (skin.chassis != static_cast<ImTextureID>(0));
    const float chassisX0 = m_showFinder ? static_cast<float>(kFinderWidth) : 0.0f;

    const float lcdW = 417.0f;
    const float quickW = 189.5f;

    // Left: Dark-Amber Dot-Matrix Glass LCD with in-LCD 'Edit' overlay
    if (m_waveformView) {
        bool editActive = (m_bottomTab == 1);
        m_waveformView->renderLcd(m_engine, m_selectedCell, lcdW, stripHeight, &editActive, skin.lcdBg);
        m_bottomTab = editActive ? 1 : 0;
    }

    // Right: Original Quick Cell Panel aligned to chassis_2x.png (x=435, y=302.5, w=189.5, h=118)
    ImGui::SetCursorPos(ImVec2(chassisX0 + 435.0f, 302.5f));
    const ImVec2 qMin = ImGui::GetCursorScreenPos();
    const ImVec2 qMax(qMin.x + quickW, qMin.y + stripHeight);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::BeginChild("MiddleQuickCell", ImVec2(quickW, stripHeight), false,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    if (!hasChassis) {
        HardwareWidgets::drawBeveledModule(ImGui::GetWindowDrawList(), qMin, qMax, nullptr, noiseTex, 0.0f);
    }

    // TUNE & PAN knobs + 9-slice Rev/Mono buttons + 1-Shot + Key
    ImGui::SetCursorPos(ImVec2(6.0f, 20.0f));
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
    }

    // Middle sub-column: 9-slice Rev / Mono + 1-Shot + KeyNote
    ImGui::SetCursorPos(ImVec2(92.0f, 14.0f));
    ImGui::BeginGroup();
    if (tf.caption) ImGui::PushFont(tf.caption);
    if (HardwareWidgets::skinnedButton("##QuickRev", p.isReversed ? "Rev*" : "Rev", ImVec2(28.0f, 19.0f),
                                       skin.btnNormal, skin.btnPressed, p.isReversed) && buf != nullptr) {
        auto rev = SampleLoader::reverseBuffer(*buf);
        if (rev) {
            p.isReversed = !p.isReversed;
            m_engine.swapCellSample(m_selectedCell, std::move(rev));
            changed = true;
        }
    }
    ImGui::SameLine(0.0f, 3.0f);
    if (HardwareWidgets::skinnedButton("##QuickMono", "Mono", ImVec2(32.0f, 19.0f),
                                       skin.btnNormal, skin.btnPressed, p.forceMono)) {
        p.forceMono = !p.forceMono;
        changed = true;
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Sum stereo sample to center mono (0.5 * (L + R)) before Pan");
    }
    ImGui::Dummy(ImVec2(0.0f, 4.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.0f, 1.0f));
    if (ImGui::Checkbox("1-Shot", &p.oneShot)) changed = true;
    ImGui::PopStyleVar();
    ImGui::Dummy(ImVec2(0.0f, 4.0f));
    ImGui::SetNextItemWidth(34.0f);
    if (ImGui::InputInt("##KeyNote", &p.triggerNote, 0, 0)) {
        p.triggerNote = std::max(0, std::min(127, p.triggerNote));
        changed = true;
    }
    ImGui::SameLine(0.0f, 3.0f);
    ImGui::TextColored(c.textSecondary, "%s", HardwareWidgets::midiNoteName(p.triggerNote).c_str());
    if (tf.caption) ImGui::PopFont();
    ImGui::EndGroup();

    // Far Right: Original Vertical Metallic Level Fader
    ImGui::SetCursorPos(ImVec2(quickW - 34.0f, 6.0f));
    float gainDb = MasterPanel::linearToDb(p.gain);
    char gainTxt[20];
    std::snprintf(gainTxt, sizeof(gainTxt), "%+.1f", gainDb);
    if (HardwareWidgets::verticalFader("##CellLevelFader", "LEVEL", &gainDb, -60.0f, 6.0f, 0.0f,
                                       32.0f, stripHeight - 12.0f, gainTxt)) {
        p.gain = MasterPanel::dbToLinear(gainDb);
        changed = true;
    }

    if (changed) {
        m_engine.setCellParams(m_selectedCell, p);
    }

    ImGui::EndChild();
}

void MainEditor::renderBottomModuleBay(float bayHeight, ImTextureID noiseTex) {
    // Row 2 on chassis_2x.png (y=436, h=172): ENV (11.5..235.5) | VEL (240..430.5) | ENGINE (434.5..624.5)
    CellParams p = m_engine.getUiCellParams(m_selectedCell);
    bool changed = false;

    const auto& c = Theme::colors();
    const auto tf = Theme::fonts();
    const SkinTextures skin = m_window ? m_window->getSkinTextures() : SkinTextures{};
    const bool hasChassis = (skin.chassis != static_cast<ImTextureID>(0));
    const float chassisX0 = m_showFinder ? static_cast<float>(kFinderWidth) : 0.0f;

    const float kHeaderH = hasChassis ? 19.0f : 20.0f;
    const float envW = 224.0f;
    const float velW = 190.5f;
    const float engW = 190.0f;

    auto drawHeaderTitle = [&](const ImVec2& mMin, const ImVec2& mMax, const char* title) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        if (!hasChassis) {
            HardwareWidgets::drawBeveledModule(dl, mMin, mMax, title, noiseTex, kHeaderH);
        } else {
            if (tf.caption) ImGui::PushFont(tf.caption);
            const ImVec2 tsz = ImGui::CalcTextSize(title);
            dl->AddText(ImVec2(mMin.x + 8.0f, mMin.y + (kHeaderH - tsz.y) * 0.5f),
                        IM_COL32(215, 215, 222, 235), title);
            if (tf.caption) ImGui::PopFont();
        }
    };

    // 1. VOLUME ENVELOPE Module (x=11.5, w=224, h=172)
    {
        ImGui::SetCursorPos(ImVec2(chassisX0 + 11.5f, 436.0f));
        const ImVec2 mMin = ImGui::GetCursorScreenPos();
        const ImVec2 mMax(mMin.x + envW, mMin.y + bayHeight);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::BeginChild("EnvModule", ImVec2(envW, bayHeight), false,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        drawHeaderTitle(mMin, mMax, "VOLUME ENVELOPE");

        ImGui::SetCursorPos(ImVec2(envW - 36.0f, 2.0f));
        if (tf.caption) ImGui::PushFont(tf.caption);
        if (HardwareWidgets::skinnedButton("##EnvPwr", p.ampEnvEnabled ? "ON" : "OFF", ImVec2(32.0f, 15.0f),
                                           skin.btnNormal, skin.btnPressed, p.ampEnvEnabled)) {
            p.ampEnvEnabled = !p.ampEnvEnabled;
            changed = true;
        }
        if (tf.caption) ImGui::PopFont();

        char atkTxt[16], hldTxt[16], decTxt[16], susTxt[16], relTxt[16];
        std::snprintf(atkTxt, sizeof(atkTxt), "%.0fms", p.attackMs);
        std::snprintf(hldTxt, sizeof(hldTxt), "%.0fms", p.holdMs);
        std::snprintf(decTxt, sizeof(decTxt), "%.0fms", p.decayMs);
        std::snprintf(susTxt, sizeof(susTxt), "%d%%", static_cast<int>(std::round(p.sustain * 100.0f)));
        std::snprintf(relTxt, sizeof(relTxt), "%.0fms", p.releaseMs);

        ImGui::BeginDisabled(!p.ampEnvEnabled);
        // Row 1: Attack, Hold, Decay
        ImGui::SetCursorPos(ImVec2(20.0f, kHeaderH + 8.0f));
        if (HardwareWidgets::knob("##AtkK", "ATTACK", &p.attackMs, 0.0f, 200.0f, 0.0f, KnobSize::Tiny, atkTxt)) changed = true;
        ImGui::SameLine(0.0f, 26.0f);
        if (HardwareWidgets::knob("##HldK", "HOLD", &p.holdMs, 0.0f, 500.0f, 0.0f, KnobSize::Tiny, hldTxt)) changed = true;
        ImGui::SameLine(0.0f, 26.0f);
        if (HardwareWidgets::knob("##DecK", "DECAY", &p.decayMs, 0.0f, 1000.0f, 0.0f, KnobSize::Tiny, decTxt)) changed = true;

        // Row 2: Sustain, Release
        ImGui::SetCursorPos(ImVec2(52.0f, kHeaderH + 80.0f));
        if (HardwareWidgets::knob("##SusK", "SUSTAIN", &p.sustain, 0.0f, 1.0f, 1.0f, KnobSize::Tiny, susTxt)) changed = true;
        ImGui::SameLine(0.0f, 34.0f);
        if (HardwareWidgets::knob("##RelK", "RELEASE", &p.releaseMs, 2.0f, 1000.0f, 20.0f, KnobSize::Tiny, relTxt)) changed = true;
        ImGui::EndDisabled();

        ImGui::EndChild();
    }

    // 2. VELOCITY Module (x=240, w=190.5, h=172)
    {
        ImGui::SetCursorPos(ImVec2(chassisX0 + 240.0f, 436.0f));
        const ImVec2 mMin = ImGui::GetCursorScreenPos();
        const ImVec2 mMax(mMin.x + velW, mMin.y + bayHeight);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::BeginChild("VelModule", ImVec2(velW, bayHeight), false,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        drawHeaderTitle(mMin, mMax, "VELOCITY");

        char velGTxt[16], curveTxt[16], velLpfTxt[16];
        std::snprintf(velGTxt, sizeof(velGTxt), "%d%%", static_cast<int>(std::round(p.velToGain * 100.0f)));
        std::snprintf(curveTxt, sizeof(curveTxt), "%+.2f", p.velCurve);
        std::snprintf(velLpfTxt, sizeof(velLpfTxt), "%d%%", static_cast<int>(std::round(p.velToFilter * 100.0f)));

        ImGui::SetCursorPos(ImVec2(32.0f, kHeaderH + 8.0f));
        if (HardwareWidgets::knob("##CellVelG", "TO VOL", &p.velToGain, 0.0f, 1.0f, 1.0f, KnobSize::Tiny, velGTxt, false)) {
            changed = true;
        }
        ImGui::SameLine(0.0f, 38.0f);
        if (HardwareWidgets::knob("##CellVelLpf", "TO LPF", &p.velToFilter, 0.0f, 1.0f, 0.35f, KnobSize::Tiny, velLpfTxt, false)) {
            changed = true;
        }

        ImGui::SetCursorPos(ImVec2((velW - 44.0f) * 0.5f, kHeaderH + 74.0f));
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

    // 3. ENGINE Module (x=434.5, w=190, h=172)
    {
        ImGui::SetCursorPos(ImVec2(chassisX0 + 434.5f, 436.0f));
        const ImVec2 mMin = ImGui::GetCursorScreenPos();
        const ImVec2 mMax(mMin.x + engW, mMin.y + bayHeight);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::BeginChild("EngineModule", ImVec2(engW, bayHeight), false,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        drawHeaderTitle(mMin, mMax, "ENGINE");

        bool isHybrid = (p.mode == CellMode::Hybrid);
        ImGui::SetCursorPos(ImVec2(10.0f, kHeaderH + 8.0f));
        if (HardwareWidgets::segmentedToggle("##EngModeSeg", "Standard", "Hybrid", &isHybrid, engW - 20.0f, 20.0f)) {
            p.mode = isHybrid ? CellMode::Hybrid : CellMode::Standard;
            changed = true;
        }

        ImGui::SetCursorPos(ImVec2(10.0f, kHeaderH + 34.0f));
        ImGui::BeginDisabled(!isHybrid);
        ImGui::SetNextItemWidth(engW - 20.0f);
        const char* profiles[] = {"Membrane", "SnareRattler", "Metallic", "Rigid"};
        int profIdx = static_cast<int>(p.augmentProfile);
        if (ImGui::Combo("##EngProfile", &profIdx, profiles, 4)) {
            p.augmentProfile = static_cast<AugmentProfile>(profIdx);
            changed = true;
        }

        char depthTxt[16];
        std::snprintf(depthTxt, sizeof(depthTxt), "%d%%", static_cast<int>(std::round(p.dynamicDepth * 100.0f)));
        ImGui::SetCursorPos(ImVec2((engW - 44.0f) * 0.5f, kHeaderH + 70.0f));
        if (HardwareWidgets::knob("##CellDepth", "DEPTH", &p.dynamicDepth, 0.0f, 1.0f, 0.5f, KnobSize::Tiny, depthTxt, false)) {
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

    if (changed) {
        m_engine.setCellParams(m_selectedCell, p);
    }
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

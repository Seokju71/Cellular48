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
      m_uiScale(1.0f),
      m_waveformView(std::make_unique<WaveformView>()),
      m_sampleFinder(std::make_unique<SampleFinder>()),
      m_masterPanel(std::make_unique<MasterPanel>()) {
    if (m_window) {
        m_window->setUiScale(m_uiScale);
    }
}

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
                                   uint32_t& outHeight,
                                   float uiScale) noexcept {
    const float clampedScale = std::max(0.5f, std::min(2.0f, uiScale));
    const uint32_t logicalW = kBaseWidth + (showFinder ? kFinderWidth : 0u);
    const uint32_t logicalH = kBaseHeight + (showEdit ? kEditHeight : 0u);
    outWidth = static_cast<uint32_t>(std::max<long>(1, std::lround(static_cast<double>(logicalW) * clampedScale)));
    outHeight = static_cast<uint32_t>(std::max<long>(1, std::lround(static_cast<double>(logicalH) * clampedScale)));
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

void MainEditor::setUiScale(float scale, bool persist) {
    const float clamped = std::max(0.5f, std::min(2.0f, scale));
    if (std::fabs(clamped - m_uiScale) > 0.001f) {
        m_uiScale = clamped;
        if (persist) {
            UserPrefs::shared().setUiScale(m_uiScale);
        }
        notifyResizeIfNeeded();
    }
}

void MainEditor::notifyResizeIfNeeded() {
    uint32_t w = kBaseWidth, h = kBaseHeight;
    computeWindowSize(m_showFinder, m_showEdit, w, h, m_uiScale);
    if (m_window) {
        m_window->setUiScale(m_uiScale);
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

        // Draw 2x Retina Unified Hardware Chassis PNG (2496x1662 -> 1140x760) or procedural aluminum fallback
        ImDrawList* bgDl = ImGui::GetWindowDrawList();
        const ImTextureID noiseTex = m_window ? m_window->getNoiseTexture() : static_cast<ImTextureID>(0);
        const ImTextureID padTex = m_window ? m_window->getPadTexture() : static_cast<ImTextureID>(0);
        const SkinTextures skin = m_window ? m_window->getSkinTextures() : SkinTextures{};
        const auto tf = Theme::fonts();

        if (skin.chassis != static_cast<ImTextureID>(0)) {
            bgDl->AddImage(skin.chassis,
                           ImVec2(0.0f, 0.0f),
                           ImVec2(static_cast<float>(kBaseWidth), static_cast<float>(kBaseHeight)),
                           ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, 255));
        } else {
            HardwareWidgets::drawAluminumBackground(
                bgDl, ImVec2(0.0f, 0.0f), ImVec2(static_cast<float>(width), static_cast<float>(height)), noiseTex);
        }

        // 1. Top Bar (aligned to chassis top strip y=0..38, full width 1140)
        renderTopToolbar();

        // 2. Permanently Integrated Left FINDER / BROWSER Bay (x=12.5..247.0, y=47.5..746.5)
        {
            if (tf.caption) ImGui::PushFont(tf.caption);
            const char* finderTitle = "FINDER / BROWSER";
            const ImVec2 ftsz = ImGui::CalcTextSize(finderTitle);
            const float ftx = std::floor(12.5f + (234.5f - ftsz.x) * 0.5f);
            const float fty = std::floor(47.5f + (28.0f - ftsz.y) * 0.5f);
            bgDl->AddText(ImVec2(ftx, fty + 1.0f), IM_COL32(0, 0, 0, 190), finderTitle);
            bgDl->AddText(ImVec2(ftx, fty), IM_COL32(242, 242, 246, 255), finderTitle);
            if (tf.caption) ImGui::PopFont();

            if (m_sampleFinder) {
                const ImVec2 wellMin(23.0f, 77.0f);
                const ImVec2 wellMax(237.0f, 707.0f);
                bgDl->AddRectFilled(wellMin, wellMax, IM_COL32(24, 19, 11, 240), 3.0f);
                bgDl->AddRect(wellMin, wellMax, IM_COL32(138, 102, 46, 175), 3.0f);

                ImGui::SetCursorPos(ImVec2(27.0f, 81.0f));
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4.0f, 4.0f));
                ImGui::BeginChild("FinderPanel", ImVec2(206.0f, 622.0f), false,
                                  ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
                m_sampleFinder->render(m_engine, m_selectedCell, m_window);
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();
            }
        }

        // 3. 12x4 Skinned Silicone Pad Matrix (x=258.0..1126.5, y=47.5..352.5)
        ImGui::SetCursorPos(ImVec2(258.0f, 47.5f));
        renderPadMatrix(noiseTex, padTex);

        // 4. Middle Row (y=364.5, h=168): LCD (x=260, w=612.5) + QUICK EDIT (x=886, w=166.5)
        ImGui::SetCursorPos(ImVec2(260.0f, 366.5f));
        renderMiddleWaveformStrip(164.0f, noiseTex);

        // 5. Bottom Row (y=544.5, h=200.5): VOLUME ENVELOPE | VELOCITY | ENGINE | MASTER
        ImGui::SetCursorPos(ImVec2(258.0f, 544.5f));
        renderBottomModuleBay(200.5f, noiseTex);

        if (m_masterPanel) {
            // Horizontal MASTER module (x=788.0, y=544.5, w=264.5, h=200.5)
            ImGui::SetCursorPos(ImVec2(788.0f, 544.5f));
            m_masterPanel->renderMasterModule(m_engine, m_selectedCell, padLabel(m_selectedCell),
                                              264.5f, 200.5f, noiseTex, &skin);

            // Far-Right Full-Height Vertical Stereo Meter Strip (x=1064.0, y=364.5, w=62.5, h=380.5)
            ImGui::SetCursorPos(ImVec2(1064.0f, 364.5f));
            m_masterPanel->renderMeterStrip(62.5f, 380.5f, noiseTex, &skin);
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
    const float barW = static_cast<float>(kBaseWidth);
    const float barH = 38.0f;

    ImGui::SetCursorPos(ImVec2(0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, hasChassis ? ImVec4(0.0f, 0.0f, 0.0f, 0.0f) : ImVec4(0.145f, 0.145f, 0.165f, 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 5.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(7.0f, 3.0f));
    ImGui::BeginChild("TopBar", ImVec2(barW, barH), false,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    if (!hasChassis) {
        ImDrawList* topDl = ImGui::GetWindowDrawList();
        topDl->AddRectFilledMultiColor(ImVec2(0.0f, 1.0f), ImVec2(barW, barH),
                                       IM_COL32(56, 56, 64, 255), IM_COL32(56, 56, 64, 255),
                                       IM_COL32(34, 34, 39, 255), IM_COL32(34, 34, 39, 255));
        topDl->AddLine(ImVec2(0.0f, 1.0f), ImVec2(barW, 1.0f), IM_COL32(255, 255, 255, 38), 1.0f);
    }

    constexpr float kRowY = 9.0f; // Vertically centered inside chassis top strip (y=0..38)
    constexpr float kBtnH = 20.0f;
    if (tf.title) ImGui::PushFont(tf.title);
    const ImVec2 logoSz = ImGui::CalcTextSize("CELLULAR48");
    ImGui::SetCursorPos(ImVec2(46.0f, kRowY + (kBtnH - logoSz.y) * 0.5f));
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

    // Compute right-aligned UI Zoom dropdown bounds first so status text never overlaps
    uint32_t curW = kBaseWidth, curH = kBaseHeight;
    computeWindowSize(m_showFinder, m_showEdit, curW, curH, m_uiScale);
    const int curPct = static_cast<int>(std::lround(m_uiScale * 100.0f));
    char zoomLabel[48];
    std::snprintf(zoomLabel, sizeof(zoomLabel), "%d%% (%ux%u)  ", curPct, curW, curH);

    ImFont* zoomFont = tf.buttonBold ? tf.buttonBold : tf.caption;
    if (zoomFont) ImGui::PushFont(zoomFont);
    const ImVec2 zoomTextSz = ImGui::CalcTextSize(zoomLabel);
    if (zoomFont) ImGui::PopFont();
    const float zoomBtnW = std::max(128.0f, zoomTextSz.x + 22.0f);
    const float zoomBtnX = barW - 46.0f - zoomBtnW;

    if (!m_statusMessage.empty()) {
        ImGui::SameLine(0.0f, 12.0f);
        const float msgLocalX = ImGui::GetCursorPosX();
        if (msgLocalX < zoomBtnX - 10.0f) {
            if (tf.caption) ImGui::PushFont(tf.caption);
            const ImVec2 msgSz = ImGui::CalcTextSize(m_statusMessage.c_str());
            ImGui::SetCursorPosY(kRowY + (kBtnH - msgSz.y) * 0.5f);
            const ImVec2 winPos = ImGui::GetWindowPos();
            ImGui::PushClipRect(ImVec2(winPos.x + msgLocalX, winPos.y),
                                ImVec2(winPos.x + zoomBtnX - 8.0f, winPos.y + barH), true);
            ImGui::TextColored(c.textSecondary, "%s", m_statusMessage.c_str());
            ImGui::PopClipRect();
            if (tf.caption) ImGui::PopFont();
        }
    }

    // Right-aligned UI Scale dropdown button: [100% (872x620) v]
    ImGui::SetCursorPos(ImVec2(zoomBtnX, kRowY));
    const bool zoomPopupOpen = ImGui::IsPopupOpen("UiScaleMenuPopup");
    if (tf.caption) ImGui::PushFont(tf.caption);
    const bool zoomClicked = HardwareWidgets::skinnedButton(
        "##TopZoom", zoomLabel, ImVec2(zoomBtnW, kBtnH), skin.btnNormal, skin.btnPressed, zoomPopupOpen);
    const ImVec2 btnMin = ImGui::GetItemRectMin();
    const ImVec2 btnMax = ImGui::GetItemRectMax();
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float cx = btnMax.x - 9.0f;
        const float cy = (btnMin.y + btnMax.y) * 0.5f + 0.5f;
        const ImU32 arrowCol = ImGui::ColorConvertFloat4ToU32(zoomPopupOpen ? c.accentOrange : c.textSecondary);
        dl->AddTriangleFilled(ImVec2(cx - 3.2f, cy - 1.8f),
                              ImVec2(cx + 3.2f, cy - 1.8f),
                              ImVec2(cx, cy + 2.4f),
                              arrowCol);
    }
    if (zoomClicked) {
        ImGui::OpenPopup("UiScaleMenuPopup");
    }
    if (tf.caption) ImGui::PopFont();

    if (ImGui::BeginPopup("UiScaleMenuPopup")) {
        for (float preset : kUiScalePresets) {
            uint32_t pw = kBaseWidth, ph = kBaseHeight;
            computeWindowSize(m_showFinder, m_showEdit, pw, ph, preset);
            const int pct = static_cast<int>(std::lround(preset * 100.0f));
            char itemLabel[48];
            std::snprintf(itemLabel, sizeof(itemLabel), "%d%% (%ux%u)", pct, pw, ph);
            const bool isCurrent = std::fabs(m_uiScale - preset) < 0.01f;
            if (ImGui::MenuItem(itemLabel, nullptr, isCurrent)) {
                setUiScale(preset);
            }
        }
        ImGui::EndPopup();
    }

    if (!hasChassis) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddLine(ImVec2(0.0f, barH), ImVec2(barW, barH),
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

    ImDrawList* dl = ImGui::GetWindowDrawList();

    // Exact measured pad socket geometry inside Pad Bay (x=258..1126.5, y=47.5..352.5)
    const float gridX0 = 282.0f;
    const float gridY0 = 71.0f;
    const float colStride = 70.0f;
    const float rowStride = 69.5f;

    // Subtle dark recessed pad well backdrop so pads pop cleanly on brushed metal chassis
    {
        const ImVec2 wellMin(260.0f, 49.5f);
        const ImVec2 wellMax(1124.5f, 350.5f);
        dl->AddRectFilled(wellMin, wellMax, IM_COL32(22, 22, 26, hasChassis ? 185 : 245), 4.0f);
        if (!hasChassis) {
            dl->AddRect(wellMin, wellMax, IM_COL32(12, 12, 15, 255), 4.0f, 0, 1.0f);
        }
    }

    // Column header strip (1..12) centered above each pad socket
    if (tf.caption) ImGui::PushFont(tf.caption);
    for (int col = 0; col < 12; ++col) {
        char colLbl[8];
        std::snprintf(colLbl, sizeof(colLbl), "%d", col + 1);
        const ImVec2 sz = ImGui::CalcTextSize(colLbl);
        const float cx = gridX0 + static_cast<float>(col) * colStride + (padW - sz.x) * 0.5f;
        const float cy = 54.0f;
        dl->AddText(ImVec2(cx, cy), IM_COL32(188, 188, 198, 230), colLbl);
    }
    if (tf.caption) ImGui::PopFont();

    // 4x12 Tactile Hardware pads with A..D row headers
    for (int row = 0; row < 4; ++row) {
        const float rowY = gridY0 + static_cast<float>(row) * rowStride;

        if (tf.caption) ImGui::PushFont(tf.caption);
        char rowLbl[4] = {static_cast<char>('A' + row), '\0', '\0', '\0'};
        const ImVec2 rsz = ImGui::CalcTextSize(rowLbl);
        dl->AddText(ImVec2(263.0f + (16.0f - rsz.x) * 0.5f, rowY + (padH - rsz.y) * 0.5f),
                    IM_COL32(188, 188, 198, 230), rowLbl);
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
    ImGui::SetCursorScreenPos(ImVec2(258.0f, 354.0f));
    ImGui::Dummy(ImVec2(870.0f, 0.0f));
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
    // Row 2 on 1140x760 chassis: LCD (x=260, y=366.5, w=612.5, h=164) + QUICK EDIT (x=886, y=364.5, w=166.5, h=168)
    CellParams p = m_engine.getUiCellParams(m_selectedCell);
    const auto* buf = m_engine.getUiCellBuffer(m_selectedCell);
    bool changed = false;

    const auto& c = Theme::colors();
    const auto tf = Theme::fonts();
    const SkinTextures skin = m_window ? m_window->getSkinTextures() : SkinTextures{};
    const bool hasChassis = (skin.chassis != static_cast<ImTextureID>(0));

    const float lcdW = 612.5f;
    const float quickW = 166.5f;
    const float quickH = 168.0f;
    const float kHeaderH = 21.0f;

    // Left: Dark-Amber Dot-Matrix Glass LCD with in-LCD 'Edit' overlay
    if (m_waveformView) {
        bool editActive = (m_bottomTab == 1);
        m_waveformView->renderLcd(m_engine, m_selectedCell, lcdW, stripHeight, &editActive, skin.lcdBg);
        m_bottomTab = editActive ? 1 : 0;
    }

    // Right: QUICK EDIT Panel aligned to chassis (x=886.0, y=364.5, w=166.5, h=168.0)
    ImGui::SetCursorPos(ImVec2(886.0f, 364.5f));
    const ImVec2 qMin = ImGui::GetCursorScreenPos();
    const ImVec2 qMax(qMin.x + quickW, qMin.y + quickH);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::BeginChild("MiddleQuickCell", ImVec2(quickW, quickH), false,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    ImDrawList* qDl = ImGui::GetWindowDrawList();
    if (!hasChassis) {
        HardwareWidgets::drawBeveledModule(qDl, qMin, qMax, "QUICK EDIT", noiseTex, kHeaderH);
    } else {
        if (tf.caption) ImGui::PushFont(tf.caption);
        const ImVec2 tsz = ImGui::CalcTextSize("QUICK EDIT");
        const float tx = std::floor(qMin.x + (quickW - tsz.x) * 0.5f);
        const float ty = std::floor(qMin.y + (kHeaderH - tsz.y) * 0.5f);
        qDl->AddText(ImVec2(tx, ty + 1.0f), IM_COL32(0, 0, 0, 190), "QUICK EDIT");
        qDl->AddText(ImVec2(tx, ty), IM_COL32(242, 242, 246, 255), "QUICK EDIT");
        if (tf.caption) ImGui::PopFont();
    }

    // Row 1 inside QUICK EDIT: Rev / Mono buttons
    ImGui::SetCursorPos(ImVec2(10.0f, kHeaderH + 8.0f));
    if (tf.caption) ImGui::PushFont(tf.caption);
    if (HardwareWidgets::skinnedButton("##QuickRev", p.isReversed ? "Rev*" : "Rev", ImVec2(48.0f, 20.0f),
                                       skin.btnNormal, skin.btnPressed, p.isReversed) && buf != nullptr) {
        auto rev = SampleLoader::reverseBuffer(*buf);
        if (rev) {
            p.isReversed = !p.isReversed;
            m_engine.swapCellSample(m_selectedCell, std::move(rev));
            changed = true;
        }
    }
    ImGui::SameLine(0.0f, 6.0f);
    if (HardwareWidgets::skinnedButton("##QuickMono", "Mono", ImVec2(50.0f, 20.0f),
                                       skin.btnNormal, skin.btnPressed, p.forceMono)) {
        p.forceMono = !p.forceMono;
        changed = true;
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Sum stereo sample to center mono (0.5 * (L + R)) before Pan");
    }
    if (tf.caption) ImGui::PopFont();

    // Row 2 inside QUICK EDIT: TUNE & PAN knobs
    ImGui::SetCursorPos(ImVec2(10.0f, kHeaderH + 34.0f));
    {
        char tuneTxt[20];
        std::snprintf(tuneTxt, sizeof(tuneTxt), "%+.1fst", p.tuneSemitones);
        if (HardwareWidgets::knob("##QuickTune", "TUNE", &p.tuneSemitones, -24.0f, 24.0f, 0.0f,
                                  KnobSize::Tiny, tuneTxt, true)) {
            changed = true;
        }
        ImGui::SameLine(0.0f, 12.0f);
        const std::string panTxt = HardwareWidgets::formatPan(p.pan);
        if (HardwareWidgets::knob("##QuickPan", "PAN", &p.pan, -1.0f, 1.0f, 0.0f,
                                  KnobSize::Tiny, panTxt.c_str(), true)) {
            changed = true;
        }
    }

    // Row 3 inside QUICK EDIT: 1-Shot + KeyNote
    ImGui::SetCursorPos(ImVec2(10.0f, kHeaderH + 104.0f));
    if (tf.caption) ImGui::PushFont(tf.caption);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.0f, 1.0f));
    if (ImGui::Checkbox("1-Shot", &p.oneShot)) changed = true;
    ImGui::PopStyleVar();
    ImGui::SetCursorPos(ImVec2(10.0f, kHeaderH + 124.0f));
    ImGui::SetNextItemWidth(40.0f);
    if (ImGui::InputInt("##KeyNote", &p.triggerNote, 0, 0)) {
        p.triggerNote = std::max(0, std::min(127, p.triggerNote));
        changed = true;
    }
    ImGui::SameLine(0.0f, 5.0f);
    ImGui::TextColored(c.textSecondary, "%s", HardwareWidgets::midiNoteName(p.triggerNote).c_str());
    if (tf.caption) ImGui::PopFont();

    // Far Right inside QUICK EDIT: Vertical Metallic Level Fader
    ImGui::SetCursorPos(ImVec2(quickW - 42.0f, kHeaderH + 6.0f));
    float gainDb = MasterPanel::linearToDb(p.gain);
    char gainTxt[20];
    std::snprintf(gainTxt, sizeof(gainTxt), "%+.1f", gainDb);
    if (HardwareWidgets::verticalFader("##CellLevelFader", "LEVEL", &gainDb, -60.0f, 6.0f, 0.0f,
                                       36.0f, quickH - kHeaderH - 12.0f, gainTxt)) {
        p.gain = MasterPanel::dbToLinear(gainDb);
        changed = true;
    }

    if (changed) {
        m_engine.setCellParams(m_selectedCell, p);
    }

    ImGui::EndChild();
}

void MainEditor::renderBottomModuleBay(float bayHeight, ImTextureID noiseTex) {
    // Row 3 on 1140x760 chassis (y=544.5, h=200.5): ENV (258, w=187) | VEL (456, w=147) | ENGINE (614, w=163)
    CellParams p = m_engine.getUiCellParams(m_selectedCell);
    bool changed = false;

    const auto& c = Theme::colors();
    const auto tf = Theme::fonts();
    const SkinTextures skin = m_window ? m_window->getSkinTextures() : SkinTextures{};
    const bool hasChassis = (skin.chassis != static_cast<ImTextureID>(0));

    const float kHeaderH = 21.0f;
    const float envW = 187.0f;
    const float velW = 147.0f;
    const float engW = 163.0f;

    auto drawHeaderTitle = [&](const ImVec2& mMin, const ImVec2& mMax, const char* title, bool centered) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        if (!hasChassis) {
            HardwareWidgets::drawBeveledModule(dl, mMin, mMax, title, noiseTex, kHeaderH);
        } else {
            if (tf.caption) ImGui::PushFont(tf.caption);
            const ImVec2 tsz = ImGui::CalcTextSize(title);
            const float tx = std::floor(centered ? (mMin.x + (mMax.x - mMin.x - tsz.x) * 0.5f) : (mMin.x + 8.0f));
            const float ty = std::floor(mMin.y + (kHeaderH - tsz.y) * 0.5f);
            dl->AddText(ImVec2(tx, ty + 1.0f), IM_COL32(0, 0, 0, 190), title);
            dl->AddText(ImVec2(tx, ty), IM_COL32(242, 242, 246, 255), title);
            if (tf.caption) ImGui::PopFont();
        }
    };

    // 1. VOLUME ENVELOPE Module (x=258.0, w=187.0, h=200.5)
    {
        ImGui::SetCursorPos(ImVec2(258.0f, 544.5f));
        const ImVec2 mMin = ImGui::GetCursorScreenPos();
        const ImVec2 mMax(mMin.x + envW, mMin.y + bayHeight);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::BeginChild("EnvModule", ImVec2(envW, bayHeight), false,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        drawHeaderTitle(mMin, mMax, "VOLUME ENVELOPE", false);

        ImGui::SetCursorPos(ImVec2(envW - 38.0f, 3.0f));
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
        ImGui::SetCursorPos(ImVec2(12.0f, kHeaderH + 14.0f));
        if (HardwareWidgets::knob("##AtkK", "ATTACK", &p.attackMs, 0.0f, 200.0f, 0.0f, KnobSize::Tiny, atkTxt)) changed = true;
        ImGui::SameLine(0.0f, 15.0f);
        if (HardwareWidgets::knob("##HldK", "HOLD", &p.holdMs, 0.0f, 500.0f, 0.0f, KnobSize::Tiny, hldTxt)) changed = true;
        ImGui::SameLine(0.0f, 15.0f);
        if (HardwareWidgets::knob("##DecK", "DECAY", &p.decayMs, 0.0f, 1000.0f, 0.0f, KnobSize::Tiny, decTxt)) changed = true;

        // Row 2: Sustain, Release
        ImGui::SetCursorPos(ImVec2(36.0f, kHeaderH + 92.0f));
        if (HardwareWidgets::knob("##SusK", "SUSTAIN", &p.sustain, 0.0f, 1.0f, 1.0f, KnobSize::Tiny, susTxt)) changed = true;
        ImGui::SameLine(0.0f, 26.0f);
        if (HardwareWidgets::knob("##RelK", "RELEASE", &p.releaseMs, 2.0f, 1000.0f, 20.0f, KnobSize::Tiny, relTxt)) changed = true;
        ImGui::EndDisabled();

        ImGui::EndChild();
    }

    // 2. VELOCITY Module (x=456.0, w=147.0, h=200.5)
    {
        ImGui::SetCursorPos(ImVec2(456.0f, 544.5f));
        const ImVec2 mMin = ImGui::GetCursorScreenPos();
        const ImVec2 mMax(mMin.x + velW, mMin.y + bayHeight);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::BeginChild("VelModule", ImVec2(velW, bayHeight), false,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        drawHeaderTitle(mMin, mMax, "VELOCITY", true);

        char velGTxt[16], curveTxt[16], velLpfTxt[16];
        std::snprintf(velGTxt, sizeof(velGTxt), "%d%%", static_cast<int>(std::round(p.velToGain * 100.0f)));
        std::snprintf(curveTxt, sizeof(curveTxt), "%+.2f", p.velCurve);
        std::snprintf(velLpfTxt, sizeof(velLpfTxt), "%d%%", static_cast<int>(std::round(p.velToFilter * 100.0f)));

        ImGui::SetCursorPos(ImVec2(18.0f, kHeaderH + 14.0f));
        if (HardwareWidgets::knob("##CellVelG", "TO VOL", &p.velToGain, 0.0f, 1.0f, 1.0f, KnobSize::Tiny, velGTxt, false)) {
            changed = true;
        }
        ImGui::SameLine(0.0f, 22.0f);
        if (HardwareWidgets::knob("##CellVelLpf", "TO LPF", &p.velToFilter, 0.0f, 1.0f, 0.35f, KnobSize::Tiny, velLpfTxt, false)) {
            changed = true;
        }

        ImGui::SetCursorPos(ImVec2((velW - 44.0f) * 0.5f, kHeaderH + 88.0f));
        if (HardwareWidgets::knob("##CellCurve", "CURVE", &p.velCurve, -1.0f, 1.0f, 0.0f, KnobSize::Tiny, curveTxt, true)) {
            changed = true;
        }

        if (tf.caption) ImGui::PushFont(tf.caption);
        const char* refNote = "Ref Vel 110 = 0 dB";
        const ImVec2 rsz = ImGui::CalcTextSize(refNote);
        ImGui::SetCursorPos(ImVec2((velW - rsz.x) * 0.5f, bayHeight - 18.0f));
        ImGui::TextColored(c.textSecondary, "%s", refNote);
        if (tf.caption) ImGui::PopFont();

        ImGui::EndChild();
    }

    // 3. ENGINE Module (x=614.0, w=163.0, h=200.5)
    {
        ImGui::SetCursorPos(ImVec2(614.0f, 544.5f));
        const ImVec2 mMin = ImGui::GetCursorScreenPos();
        const ImVec2 mMax(mMin.x + engW, mMin.y + bayHeight);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::BeginChild("EngineModule", ImVec2(engW, bayHeight), false,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        drawHeaderTitle(mMin, mMax, "ENGINE", true);

        bool isHybrid = (p.mode == CellMode::Hybrid);
        ImGui::SetCursorPos(ImVec2(10.0f, kHeaderH + 10.0f));
        if (HardwareWidgets::segmentedToggle("##EngModeSeg", "Standard", "Hybrid", &isHybrid, engW - 20.0f, 22.0f)) {
            p.mode = isHybrid ? CellMode::Hybrid : CellMode::Standard;
            changed = true;
        }

        ImGui::SetCursorPos(ImVec2(10.0f, kHeaderH + 40.0f));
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
        ImGui::SetCursorPos(ImVec2((engW - 44.0f) * 0.5f, kHeaderH + 78.0f));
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
        ImGui::SetCursorPos(ImVec2((engW - rsz.x) * 0.5f, bayHeight - 18.0f));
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

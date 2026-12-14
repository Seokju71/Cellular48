#include "WaveformView.hpp"

#include "HardwareWidgets.hpp"
#include "Theme.hpp"
#include "engine/SampleLoader.hpp"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace cellular48 {

namespace {

// Compact omni-directional (horizontal & vertical drag + wheel + double/Alt-click reset) mini-knob for Trim S / E
bool drawTrimMiniKnob(const char* id,
                      const char* prefix,
                      float* value,
                      float minVal,
                      float maxVal,
                      float defaultVal,
                      const ImVec4& accentCol) {
    if (!value || maxVal <= minVal) return false;
    const auto& c = Theme::colors();
    const auto tf = Theme::fonts();

    constexpr float kW = 66.0f;
    constexpr float kH = 16.0f;
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + kW, p0.y + kH);

    ImGui::InvisibleButton(id, ImVec2(kW, kH));
    ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
    ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelX);

    const ImGuiIO& io = ImGui::GetIO();
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();
    bool changed = false;

    if (hovered || active) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
    }

    if (hovered && (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) ||
                    Theme::shouldResetToDefault(hovered, ImGui::IsMouseClicked(ImGuiMouseButton_Left), io.KeyAlt, io.KeySuper))) {
        const float def = std::max(minVal, std::min(maxVal, defaultVal));
        if (std::fabs(*value - def) > 1e-6f) {
            *value = def;
            changed = true;
        }
    } else if (active && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f) && !(io.KeyAlt || io.KeySuper)) {
        // Horizontal OR vertical drag (drag right or up = increase; Shift = 10x fine)
        const float dx = io.MouseDelta.x;
        const float dy = -io.MouseDelta.y;
        const float delta = (std::fabs(dx) >= std::fabs(dy)) ? dx : dy;
        if (delta != 0.0f) {
            const float sens = (maxVal - minVal) / (io.KeyShift ? 1600.0f : 160.0f);
            const float next = std::max(minVal, std::min(maxVal, *value + delta * sens));
            if (std::fabs(next - *value) > 1e-6f) {
                *value = next;
                changed = true;
            }
        }
    }

    const float wheelDelta = (io.MouseWheel != 0.0f) ? io.MouseWheel : io.MouseWheelH;
    if (hovered && wheelDelta != 0.0f) {
        const float next = Theme::applyWheelDelta(*value, minVal, maxVal, wheelDelta, io.KeyShift);
        if (std::fabs(next - *value) > 1e-6f) {
            *value = next;
            changed = true;
        }
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float norm = std::max(0.0f, std::min(1.0f, (*value - minVal) / (maxVal - minVal)));
    const ImU32 bgCol = active  ? IM_COL32(28, 28, 34, 255)
                      : hovered ? IM_COL32(42, 42, 49, 255)
                                : IM_COL32(24, 24, 29, 255);
    const ImU32 borderCol = active  ? ImGui::ColorConvertFloat4ToU32(accentCol)
                          : hovered ? IM_COL32(105, 105, 118, 255)
                                    : IM_COL32(58, 58, 68, 255);

    dl->AddRectFilled(p0, p1, bgCol, 3.0f);
    // Thin bottom progress bar
    if (norm > 0.005f) {
        dl->AddRectFilled(ImVec2(p0.x + 1.0f, p1.y - 2.5f),
                          ImVec2(p0.x + 1.0f + (kW - 2.0f) * norm, p1.y - 1.0f),
                          ImGui::ColorConvertFloat4ToU32(accentCol), 1.0f);
    }
    dl->AddRect(p0, p1, borderCol, 3.0f, 0, 1.0f);

    // Tiny rotary indicator dot on the left
    const ImVec2 kCenter(p0.x + 8.0f, p0.y + kH * 0.48f);
    dl->AddCircleFilled(kCenter, 4.2f, IM_COL32(46, 46, 54, 255), 14);
    dl->AddCircle(kCenter, 4.2f, ImGui::ColorConvertFloat4ToU32(accentCol), 14, 1.0f);
    const float angle = 3.14159265f * (0.75f + norm * 1.5f);
    dl->AddLine(kCenter,
                ImVec2(kCenter.x + std::cos(angle) * 3.6f, kCenter.y + std::sin(angle) * 3.6f),
                IM_COL32(240, 240, 245, 255), 1.2f);

    char txt[24];
    std::snprintf(txt, sizeof(txt), "%s%.1f%%", prefix, (*value) * 100.0f);
    if (tf.mono) ImGui::PushFont(tf.mono);
    const ImVec2 tsz = ImGui::CalcTextSize(txt);
    dl->AddText(ImVec2(p0.x + 15.0f, p0.y + (kH - tsz.y) * 0.45f),
                ImGui::ColorConvertFloat4ToU32(active ? accentCol : c.textPrimary), txt);
    if (tf.mono) ImGui::PopFont();

    if (hovered) {
        ImGui::SetTooltip("Drag horizontally or vertically (Shift=fine, Wheel, Double/Opt+Click=reset)");
    }
    return changed;
}

} // namespace

float WaveformView::pixelToNorm(float pixelX, float rectMinX, float rectWidth) noexcept {
    if (rectWidth <= 1e-5f) return 0.0f;
    const float n = (pixelX - rectMinX) / rectWidth;
    return std::max(0.0f, std::min(1.0f, n));
}

float WaveformView::normToPixel(float norm, float rectMinX, float rectWidth) noexcept {
    const float clamped = std::max(0.0f, std::min(1.0f, norm));
    return rectMinX + clamped * std::max(0.0f, rectWidth);
}

size_t WaveformView::normToSampleIndex(float norm, size_t totalFrames) noexcept {
    if (totalFrames == 0) return 0;
    const float clamped = std::max(0.0f, std::min(1.0f, norm));
    const size_t idx = static_cast<size_t>(std::round(clamped * static_cast<float>(totalFrames)));
    return std::min(idx, totalFrames);
}

void WaveformView::clampTrimRange(float& startNorm, float& endNorm, float minGap) noexcept {
    const float gap = std::max(1e-5f, std::min(0.5f, minGap));
    startNorm = std::max(0.0f, std::min(1.0f - gap, startNorm));
    endNorm = std::max(gap, std::min(1.0f, endNorm));
    if (startNorm > endNorm - gap) {
        if (endNorm + gap <= 1.0f) {
            endNorm = startNorm + gap;
        } else {
            startNorm = std::max(0.0f, endNorm - gap);
        }
    }
}

bool WaveformView::applyCropToCell(DrumEngine& engine, int cellIndex) {
    const SampleBuffer* buf = engine.getUiCellBuffer(cellIndex);
    if (!buf || buf->empty()) return false;

    CellParams p = engine.getUiCellParams(cellIndex);
    float s = p.startNorm;
    float e = p.endNorm;
    clampTrimRange(s, e);

    auto cropped = SampleLoader::cropBuffer(*buf, s, e);
    if (!cropped) return false;

    p.startNorm = 0.0f;
    p.endNorm = 1.0f;
    engine.setCellParams(cellIndex, p);
    return engine.swapCellSample(cellIndex, std::move(cropped));
}

void WaveformView::render(DrumEngine& engine, int cellIndex) {
    const SampleBuffer* buf = engine.getUiCellBuffer(cellIndex);
    CellParams params = engine.getUiCellParams(cellIndex);

    const auto& c = Theme::colors();
    const auto tf = Theme::fonts();

    if (tf.caption) ImGui::PushFont(tf.caption);
    if (buf && !buf->empty()) {
        ImGui::TextColored(c.textPrimary, "%s", buf->displayName.empty() ? "Sample" : buf->displayName.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("(%zu fr @ %uHz%s)",
                            buf->numFrames(),
                            buf->sampleRate,
                            buf->isBufferModified ? ", mod" : "");
        ImGui::SameLine();
        if (ImGui::SmallButton("Crop")) {
            if (tf.caption) ImGui::PopFont();
            applyCropToCell(engine, cellIndex);
            return;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Reset Trim")) {
            params.startNorm = 0.0f;
            params.endNorm = 1.0f;
            engine.setCellParams(cellIndex, params);
        }
        if (tf.caption) ImGui::PopFont();

        ImGui::SameLine(0.0f, 8.0f);
        bool trimKnobChanged = false;
        if (drawTrimMiniKnob("##WaveStartMini", "S:", &params.startNorm, 0.0f, 0.995f, 0.0f, c.accentOrangeBright)) {
            clampTrimRange(params.startNorm, params.endNorm);
            trimKnobChanged = true;
        }
        ImGui::SameLine(0.0f, 5.0f);
        if (drawTrimMiniKnob("##WaveEndMini", "E:", &params.endNorm, 0.005f, 1.0f, 1.0f, c.meterDanger)) {
            clampTrimRange(params.startNorm, params.endNorm);
            trimKnobChanged = true;
        }
        if (trimKnobChanged) {
            engine.setCellParams(cellIndex, params);
        }
    } else {
        ImGui::TextDisabled("Waveform (Drop WAV/FLAC onto any pad)");
        if (tf.caption) ImGui::PopFont();
    }

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float canvasW = std::max(100.0f, avail.x);
    const float canvasH = std::max(54.0f, avail.y);

    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + canvasW, p0.y + canvasH);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    // Recessed dark oscilloscope display (Battery 4 style)
    dl->AddRectFilled(p0, p1, IM_COL32(15, 15, 18, 255), 3.0f);
    dl->AddRectFilledMultiColor(p0, ImVec2(p1.x, p0.y + 8.0f),
                                IM_COL32(0, 0, 0, 110), IM_COL32(0, 0, 0, 110),
                                IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0));
    dl->AddRect(p0, p1, IM_COL32(10, 10, 12, 255), 3.0f);
    dl->AddLine(ImVec2(p0.x + 1.0f, p1.y), ImVec2(p1.x - 1.0f, p1.y), IM_COL32(255, 255, 255, 20), 1.0f);

    // Center lines for L and R channels
    const float midY = p0.y + canvasH * 0.5f;
    const float midL = p0.y + canvasH * 0.25f;
    const float midR = p0.y + canvasH * 0.75f;
    dl->AddLine(ImVec2(p0.x, midY), ImVec2(p1.x, midY), IM_COL32(48, 48, 54, 255));
    dl->AddLine(ImVec2(p0.x, midL), ImVec2(p1.x, midL), IM_COL32(36, 36, 42, 255));
    dl->AddLine(ImVec2(p0.x, midR), ImVec2(p1.x, midR), IM_COL32(36, 36, 42, 255));

    ImGui::InvisibleButton("WaveformCanvas", ImVec2(canvasW, canvasH));
    const ImGuiID canvasId = ImGui::GetItemID();
    const bool hovered = ImGui::IsItemHovered();

    // Inner 7px horizontal margin so 0% (Start) and 100% (End) handles are always cleanly grabbable inside the canvas
    constexpr float kWavePadX = 7.0f;
    const float waveX0 = p0.x + kWavePadX;
    const float waveX1 = p1.x - kWavePadX;
    const float waveW = std::max(20.0f, waveX1 - waveX0);

    if (buf && !buf->empty()) {
        const size_t total = buf->numFrames();
        const int cols = std::max(1, static_cast<int>(waveW));
        const float halfChH = canvasH * 0.22f;
        const ImU32 waveColL = ImGui::ColorConvertFloat4ToU32(ImVec4(c.accentOrange.x, c.accentOrange.y, c.accentOrange.z, 0.82f));
        const ImU32 waveColR = ImGui::ColorConvertFloat4ToU32(ImVec4(c.textPrimary.x, c.textPrimary.y, c.textPrimary.z, 0.55f));

        for (int x = 0; x < cols; ++x) {
            const size_t s0 = (static_cast<size_t>(x) * total) / static_cast<size_t>(cols);
            const size_t s1 = std::max(s0 + 1, (static_cast<size_t>(x + 1) * total) / static_cast<size_t>(cols));
            const size_t end = std::min(s1, total);

            float minL = 0.0f, maxL = 0.0f;
            float minR = 0.0f, maxR = 0.0f;
            const size_t step = std::max<size_t>(1, (end - s0) / 32);
            for (size_t i = s0; i < end; i += step) {
                minL = std::min(minL, buf->left[i]);
                maxL = std::max(maxL, buf->left[i]);
                minR = std::min(minR, buf->right[i]);
                maxR = std::max(maxR, buf->right[i]);
            }

            const float px = waveX0 + static_cast<float>(x);
            dl->AddLine(ImVec2(px, midL - maxL * halfChH), ImVec2(px, midL - minL * halfChH), waveColL);
            dl->AddLine(ImVec2(px, midR - maxR * halfChH), ImVec2(px, midR - minR * halfChH), waveColR);
        }

        // Trim region shading & interactive handles
        float sNorm = params.startNorm;
        float eNorm = params.endNorm;
        clampTrimRange(sNorm, eNorm);

        const float startX = normToPixel(sNorm, waveX0, waveW);
        const float endX = normToPixel(eNorm, waveX0, waveW);

        if (startX > p0.x) {
            dl->AddRectFilled(p0, ImVec2(startX, p1.y), IM_COL32(0, 0, 0, 125));
        }
        if (endX < p1.x) {
            dl->AddRectFilled(ImVec2(endX, p0.y), p1, IM_COL32(0, 0, 0, 125));
        }

        const ImU32 startCol = ImGui::ColorConvertFloat4ToU32(c.accentOrangeBright);
        const ImU32 endCol = ImGui::ColorConvertFloat4ToU32(c.meterDanger);
        dl->AddLine(ImVec2(startX, p0.y), ImVec2(startX, p1.y), startCol, 2.0f);
        dl->AddLine(ImVec2(endX, p0.y), ImVec2(endX, p1.y), endCol, 2.0f);

        // Visible top handle flags for Start (pointing right) & End (pointing left)
        dl->AddTriangleFilled(ImVec2(startX, p0.y + 1.0f), ImVec2(startX + 8.0f, p0.y + 1.0f),
                              ImVec2(startX, p0.y + 9.0f), startCol);
        dl->AddTriangleFilled(ImVec2(endX, p0.y + 1.0f), ImVec2(endX - 8.0f, p0.y + 1.0f),
                              ImVec2(endX, p0.y + 9.0f), endCol);

        // Live AHDSR Volume Envelope Graph Overlay (when ampEnvEnabled == true)
        if (params.ampEnvEnabled && endX > startX + 8.0f) {
            const float sr = (buf->sampleRate > 0) ? static_cast<float>(buf->sampleRate) : 44100.0f;
            const float trimFrames = std::max(1.0f, static_cast<float>(buf->numFrames()) * (eNorm - sNorm));
            const float durMs = std::max(20.0f, (trimFrames / sr) * 1000.0f);
            const float spanW = endX - startX;
            const float topY = p0.y + 4.0f;
            const float botY = p1.y - 3.0f;
            const float envH = std::max(8.0f, botY - topY);

            auto msToX = [&](float ms) -> float {
                return std::min(endX, startX + (ms / durMs) * spanW);
            };
            auto lvlToY = [&](float lvl) -> float {
                return botY - std::max(0.0f, std::min(1.0f, lvl)) * envH;
            };

            const float tAtk = std::max(0.0f, params.attackMs);
            const float tHld = tAtk + std::max(0.0f, params.holdMs);
            const float tDec = tHld + std::max(0.0f, params.decayMs);
            const float sus  = std::max(0.0f, std::min(1.0f, params.sustain));

            const float x0 = startX;
            const float xA = msToX(tAtk);
            const float xH = msToX(tHld);
            const float xD = msToX(tDec);
            const float yTop = lvlToY(1.0f);
            const float ySus = lvlToY(sus);
            const float yBot = lvlToY(0.0f);

            const ImU32 envLineCol = IM_COL32(255, 195, 138, 225);
            const ImU32 envFillCol = IM_COL32(255, 162, 94, 24);
            const ImU32 nodeCol    = IM_COL32(255, 210, 160, 240);

            // Attack segment
            if (xA > x0 + 0.5f) {
                dl->AddTriangleFilled(ImVec2(x0, yBot), ImVec2(xA, yTop), ImVec2(xA, yBot), envFillCol);
                dl->AddLine(ImVec2(x0, yBot), ImVec2(xA, yTop), envLineCol, 1.8f);
            } else {
                dl->AddLine(ImVec2(x0, yBot), ImVec2(x0, yTop), envLineCol, 1.4f);
            }

            // Hold segment
            if (xH > xA + 0.5f) {
                dl->AddRectFilled(ImVec2(xA, yTop), ImVec2(xH, yBot), envFillCol);
                dl->AddLine(ImVec2(xA, yTop), ImVec2(xH, yTop), envLineCol, 1.8f);
            }

            // Exponential Decay segment
            if (xD > xH + 0.5f && sus < 0.999f) {
                constexpr int kSteps = 12;
                ImVec2 prevPt(xH, yTop);
                for (int s = 1; s <= kSteps; ++s) {
                    const float u = static_cast<float>(s) / static_cast<float>(kSteps);
                    const float lvl = sus + (1.0f - sus) * std::exp(-4.6f * u);
                    const ImVec2 curPt(xH + (xD - xH) * u, lvlToY(lvl));
                    dl->AddQuadFilled(ImVec2(prevPt.x, yBot), prevPt, curPt, ImVec2(curPt.x, yBot), envFillCol);
                    dl->AddLine(prevPt, curPt, envLineCol, 1.8f);
                    prevPt = curPt;
                }
            } else if (sus < 0.999f) {
                dl->AddLine(ImVec2(xH, yTop), ImVec2(xH, ySus), envLineCol, 1.6f);
            }

            // Sustain & Release tail
            float xSusEnd = endX;
            if (!params.oneShot && params.releaseMs > 0.5f && endX > xD + 4.0f) {
                const float relW = std::min(endX - xD, (params.releaseMs / durMs) * spanW);
                xSusEnd = std::max(xD, endX - relW);
                if (xSusEnd > xD + 0.5f) {
                    dl->AddRectFilled(ImVec2(xD, ySus), ImVec2(xSusEnd, yBot), envFillCol);
                    dl->AddLine(ImVec2(xD, ySus), ImVec2(xSusEnd, ySus), envLineCol, 1.8f);
                }
                dl->AddTriangleFilled(ImVec2(xSusEnd, yBot), ImVec2(xSusEnd, ySus), ImVec2(endX, yBot), envFillCol);
                dl->AddLine(ImVec2(xSusEnd, ySus), ImVec2(endX, yBot), envLineCol, 1.8f);
            } else if (endX > xD + 0.5f) {
                dl->AddRectFilled(ImVec2(xD, ySus), ImVec2(endX, yBot), envFillCol);
                dl->AddLine(ImVec2(xD, ySus), ImVec2(endX, ySus), envLineCol, 1.8f);
            }

            // Inflection nodes
            dl->AddCircleFilled(ImVec2(xA, yTop), 2.5f, nodeCol);
            if (xH > xA + 2.0f) dl->AddCircleFilled(ImVec2(xH, yTop), 2.5f, nodeCol);
            if (xD > xH + 2.0f) dl->AddCircleFilled(ImVec2(xD, ySus), 2.5f, nodeCol);
        }

        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const float distS = std::fabs(mouse.x - startX);
        const float distE = std::fabs(mouse.x - endX);
        if (hovered && (distS <= 14.0f || distE <= 14.0f)) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        }
        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            if (distS <= 14.0f && distS <= distE) {
                m_dragging = DragHandle::Start;
                m_draggingCanvasId = canvasId;
            } else if (distE <= 14.0f) {
                m_dragging = DragHandle::End;
                m_draggingCanvasId = canvasId;
            }
        }
        if (m_dragging != DragHandle::None && m_draggingCanvasId == canvasId) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                const float n = pixelToNorm(mouse.x, waveX0, waveW);
                if (m_dragging == DragHandle::Start) {
                    sNorm = std::min(n, eNorm - 0.005f);
                } else {
                    eNorm = std::max(n, sNorm + 0.005f);
                }
                clampTrimRange(sNorm, eNorm);
                params.startNorm = sNorm;
                params.endNorm = eNorm;
                engine.setCellParams(cellIndex, params);
            } else {
                m_dragging = DragHandle::None;
                m_draggingCanvasId = 0;
            }
        }
    }
    // Keep original render() intact for Editor tab; add Hardware Dot-Matrix LCD renderer below
}

void WaveformView::renderLcd(DrumEngine& engine,
                             int cellIndex,
                             float width,
                             float height,
                             bool* editModeActive,
                             ImTextureID lcdBgTex) {
    const SampleBuffer* buf = engine.getUiCellBuffer(cellIndex);
    CellParams params = engine.getUiCellParams(cellIndex);
    const auto tf = Theme::fonts();

    // Hardware Dark-Amber Dot-Matrix Glass LCD Palette (matches assets/lcd_bg.png)
    constexpr ImU32 kColBg        = IM_COL32( 24,  21,   8, 255); // Dark amber-olive screen base
    constexpr ImU32 kColActive    = IM_COL32(245, 188,  46, 255); // #F5BC2E crisp amber pixels
    constexpr ImU32 kColGhost     = IM_COL32(245, 188,  46,  44); // Hover soft amber glow
    constexpr ImU32 kColTrimDim   = IM_COL32(126,  96,  24, 185); // Dimmed amber wave outside S..E
    constexpr ImU32 kColEnvShadow = IM_COL32(245, 178,  42,  42); // Subtle amber AHDSR shadow fill
    constexpr ImU32 kColEnvLine   = IM_COL32(245, 188,  46, 118); // Subtle AHDSR contour

    const ImVec2 outerMin(std::floor(ImGui::GetCursorScreenPos().x),
                          std::floor(ImGui::GetCursorScreenPos().y));
    const ImVec2 outerMax(std::floor(outerMin.x + width),
                          std::floor(outerMin.y + height));

    // Group the entire LCD so ImGui::SameLine() aligns sibling widgets to outerMin.y (top), not outerMax.y!
    ImGui::BeginGroup();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    const float bezel = 3.0f;
    const ImVec2 lcdMin(outerMin.x + bezel, outerMin.y + bezel);
    const ImVec2 lcdMax(outerMax.x - bezel, outerMax.y - bezel);
    const float lcdW = std::max(100.0f, lcdMax.x - lcdMin.x);
    const float lcdH = std::max(80.0f, lcdMax.y - lcdMin.y);

    if (lcdBgTex != static_cast<ImTextureID>(0)) {
        // Real dark-amber dot-matrix glass screen + diagonal reflection sheen
        dl->AddImage(lcdBgTex, outerMin, outerMax, ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, 255));
    } else {
        dl->AddRectFilled(outerMin, outerMax, IM_COL32(14, 14, 16, 255), 3.0f);
        dl->AddRectFilled(lcdMin, lcdMax, kColBg, 0.0f);
        dl->AddRect(lcdMin, lcdMax, IM_COL32(92, 72, 18, 160), 0.0f, 0, 1.0f);
    }

    // Clip all LCD contents strictly inside the screen
    dl->PushClipRect(lcdMin, lcdMax, true);

    const float padX = 6.0f;
    const float innerX0 = std::floor(lcdMin.x + padX);
    const float innerX1 = std::floor(lcdMax.x - padX);
    const float innerW = std::max(60.0f, innerX1 - innerX0);

    // Helper: Pixel-Stepped Dotted Hardware Soft-Key Button (Spec §5.D)
    auto drawLcdSoftKey = [&](const char* id, const char* label, const ImVec2& pos, const ImVec2& sz,
                              bool isSelected, const char* tooltip) -> bool {
        const ImVec2 p(std::floor(pos.x), std::floor(pos.y));
        const ImVec2 s(std::floor(sz.x), std::floor(sz.y));
        ImGui::SetCursorScreenPos(p);
        const bool pressed = ImGui::InvisibleButton(id, s);
        const bool hovered = ImGui::IsItemHovered();
        const bool invert = isSelected || ImGui::IsItemActive();

        const float step = 2.0f;
        if (invert || hovered) {
            dl->AddRectFilled(
                ImVec2(p.x + step, p.y + step),
                ImVec2(p.x + s.x - step, p.y + s.y - step),
                invert ? kColActive : kColGhost, 0.0f);
        }

        // Top & Bottom dotted borders (chamfered 2*step from corners)
        for (float x = p.x + step * 2.0f; x <= p.x + s.x - step * 3.0f; x += step * 1.5f) {
            const float rx = std::floor(x);
            dl->AddRectFilled(ImVec2(rx, p.y), ImVec2(rx + step, p.y + step), kColActive);
            dl->AddRectFilled(ImVec2(rx, p.y + s.y - step), ImVec2(rx + step, p.y + s.y), kColActive);
        }
        // Left & Right dotted borders
        for (float y = p.y + step * 2.0f; y <= p.y + s.y - step * 3.0f; y += step * 1.5f) {
            const float ry = std::floor(y);
            dl->AddRectFilled(ImVec2(p.x, ry), ImVec2(p.x + step, ry + step), kColActive);
            dl->AddRectFilled(ImVec2(p.x + s.x - step, ry), ImVec2(p.x + s.x, ry + step), kColActive);
        }
        // 4 Stepped corner pixels
        dl->AddRectFilled(ImVec2(p.x + step, p.y + step), ImVec2(p.x + step * 2.0f, p.y + step * 2.0f), kColActive);
        dl->AddRectFilled(ImVec2(p.x + s.x - step * 2.0f, p.y + step), ImVec2(p.x + s.x - step, p.y + step * 2.0f), kColActive);
        dl->AddRectFilled(ImVec2(p.x + step, p.y + s.y - step * 2.0f), ImVec2(p.x + step * 2.0f, p.y + s.y - step), kColActive);
        dl->AddRectFilled(ImVec2(p.x + s.x - step * 2.0f, p.y + s.y - step * 2.0f), ImVec2(p.x + s.x - step, p.y + s.y - step), kColActive);

        if (tf.lcdButton) ImGui::PushFont(tf.lcdButton);
        const ImVec2 tsz = ImGui::CalcTextSize(label);
        const ImVec2 tpos(std::floor(p.x + (s.x - tsz.x) * 0.5f),
                          std::floor(p.y + (s.y - tsz.y) * 0.5f));
        dl->AddText(tpos, invert ? kColBg : kColActive, label);
        if (tf.lcdButton) ImGui::PopFont();

        if (hovered && tooltip) {
            ImGui::SetTooltip("%s", tooltip);
        }
        return pressed;
    };

    // Helper: format cell short label (e.g. "A03 Kick_01")
    auto formatCellSlot = [&](int idx, char* out, size_t outSz) {
        if (idx < 0 || idx >= kNumCells) {
            std::snprintf(out, outSz, "--- Empty");
            return;
        }
        const char rowCh = static_cast<char>('A' + (idx / 12));
        const int colNum = (idx % 12) + 1;
        const SampleBuffer* b = engine.getUiCellBuffer(idx);
        if (b && !b->displayName.empty()) {
            std::snprintf(out, outSz, "%c%02d %s", rowCh, colNum, b->displayName.c_str());
        } else {
            std::snprintf(out, outSz, "%c%02d Empty Sample", rowCh, colNum);
        }
    };

    const bool inEditOverlay = (editModeActive && *editModeActive);

    // =========================================================================
    // ROW 1: Top Header (<- PREV | Sample Edit: Wave / Trim | NEXT ->)
    // =========================================================================
    const float row1Y = std::floor(lcdMin.y + 3.0f);
    {
        // Left: <- PREV (design-only button)
        if (tf.lcdSmall) ImGui::PushFont(tf.lcdSmall);
        const char* prevTxt = "< PREV";
        const ImVec2 prevSz = ImGui::CalcTextSize(prevTxt);
        ImGui::SetCursorScreenPos(ImVec2(innerX0, row1Y));
        ImGui::InvisibleButton("##LcdPrev", ImVec2(prevSz.x + 6.0f, prevSz.y + 2.0f));
        const bool prevAct = ImGui::IsItemActive();
        const bool prevHov = ImGui::IsItemHovered();
        if (prevAct || prevHov) {
            dl->AddRectFilled(ImVec2(innerX0 - 1.0f, row1Y - 1.0f),
                              ImVec2(innerX0 + prevSz.x + 5.0f, row1Y + prevSz.y + 1.0f),
                              prevAct ? kColActive : kColGhost, 0.0f);
        }
        dl->AddText(ImVec2(innerX0 + 2.0f, row1Y), prevAct ? kColBg : kColActive, prevTxt);
        if (prevHov) ImGui::SetTooltip("PREV (Planned — see docs/lcd_ui_todo.md)");

        // Right: NEXT -> (design-only button)
        const char* nextTxt = "NEXT >";
        const ImVec2 nextSz = ImGui::CalcTextSize(nextTxt);
        const float nextX = std::floor(innerX1 - nextSz.x - 4.0f);
        ImGui::SetCursorScreenPos(ImVec2(nextX, row1Y));
        ImGui::InvisibleButton("##LcdNext", ImVec2(nextSz.x + 6.0f, nextSz.y + 2.0f));
        const bool nextAct = ImGui::IsItemActive();
        const bool nextHov = ImGui::IsItemHovered();
        if (nextAct || nextHov) {
            dl->AddRectFilled(ImVec2(nextX - 1.0f, row1Y - 1.0f),
                              ImVec2(nextX + nextSz.x + 5.0f, row1Y + nextSz.y + 1.0f),
                              nextAct ? kColActive : kColGhost, 0.0f);
        }
        dl->AddText(ImVec2(nextX + 2.0f, row1Y), nextAct ? kColBg : kColActive, nextTxt);
        if (nextHov) ImGui::SetTooltip("NEXT (Planned — see docs/lcd_ui_todo.md)");

        // Sub-labels: Previous & Next slot names (truncated cleanly)
        char prevSlot[48], nextSlot[48];
        formatCellSlot(cellIndex - 1, prevSlot, sizeof(prevSlot));
        formatCellSlot(cellIndex + 1, nextSlot, sizeof(nextSlot));
        if (std::strlen(prevSlot) > 18) { prevSlot[15] = '.'; prevSlot[16] = '.'; prevSlot[17] = '.'; prevSlot[18] = '\0'; }
        if (std::strlen(nextSlot) > 18) { nextSlot[15] = '.'; nextSlot[16] = '.'; nextSlot[17] = '.'; nextSlot[18] = '\0'; }

        const float subY = std::floor(row1Y + 11.0f);
        dl->AddText(ImVec2(innerX0, subY), kColActive, prevSlot);
        const ImVec2 nsSz = ImGui::CalcTextSize(nextSlot);
        dl->AddText(ImVec2(std::floor(innerX1 - nsSz.x), subY), kColActive, nextSlot);
        if (tf.lcdSmall) ImGui::PopFont();

        // Center Title: Sample Edit: Wave (or Trim & Route when Edit overlay is active)
        if (tf.lcdTitle) ImGui::PushFont(tf.lcdTitle);
        const char* titleTxt = inEditOverlay ? "Sample Edit: Trim" : "Sample Edit: Wave";
        const ImVec2 tSz = ImGui::CalcTextSize(titleTxt);
        dl->AddText(ImVec2(std::floor(lcdMin.x + (lcdW - tSz.x) * 0.5f), std::floor(row1Y - 1.0f)),
                    kColActive, titleTxt);
        if (tf.lcdTitle) ImGui::PopFont();
    }

    // =========================================================================
    // ROW 4 (Layout Anchor): 6 Hardware Soft-Keys at Bottom of LCD
    // =========================================================================
    const float softKeyH = 22.0f;
    const float softKeyY = std::floor(lcdMax.y - softKeyH - 3.0f);
    const float metaRowH = 12.0f;
    const float metaRowY = std::floor(softKeyY - metaRowH - 2.0f);

    // =========================================================================
    // ROW 2: Either Dot-Matrix Waveform OR In-LCD 'Edit' Trim & Route Overlay
    // =========================================================================
    const float waveTopY = std::floor(row1Y + 23.0f);
    const float waveBotY = std::floor(metaRowY - 2.0f);
    const float waveH = std::max(24.0f, waveBotY - waveTopY);
    const float waveX0 = innerX0;
    const float waveX1 = innerX1;
    const float waveW = std::max(40.0f, waveX1 - waveX0);
    const float midY = std::floor(waveTopY + waveH * 0.5f);

    if (inEditOverlay) {
        // In-LCD Overlay: Precision Trim Start / End bars + Bus & Choke pixel steppers
        bool editChanged = false;
        const float halfW = std::floor((waveW - 10.0f) * 0.5f);
        const float barY0 = std::floor(waveTopY + 3.0f);
        const float barY1 = std::floor(waveTopY + 24.0f);
        const float barH = 14.0f;

        auto drawLcdPixelBar = [&](const char* id, const char* lbl, float* val, float minV, float maxV,
                                   float x0, float y0, float w) -> bool {
            if (tf.lcdSmall) ImGui::PushFont(tf.lcdSmall);
            char txt[32];
            std::snprintf(txt, sizeof(txt), "%s: %5.1f%%", lbl, (*val) * 100.0f);
            dl->AddText(ImVec2(x0, y0), kColActive, txt);
            const float bx0 = std::floor(x0 + 96.0f);
            const float bw = std::max(40.0f, std::floor(w - 98.0f));
            const float by0 = std::floor(y0);
            ImGui::SetCursorScreenPos(ImVec2(bx0, by0));
            ImGui::InvisibleButton(id, ImVec2(bw, barH));
            bool changed = false;
            if (ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                const float n = std::max(0.0f, std::min(1.0f, (ImGui::GetMousePos().x - bx0) / bw));
                const float next = minV + n * (maxV - minV);
                if (std::fabs(next - *val) > 1e-4f) {
                    *val = next;
                    changed = true;
                }
            }
            dl->AddRect(ImVec2(bx0, by0 + 1.0f), ImVec2(bx0 + bw, by0 + barH - 1.0f), kColActive, 0.0f, 0, 1.0f);
            const float norm = std::max(0.0f, std::min(1.0f, (*val - minV) / std::max(1e-5f, maxV - minV)));
            const float fillW = std::floor((bw - 4.0f) * norm);
            if (fillW > 1.0f) {
                dl->AddRectFilled(ImVec2(bx0 + 2.0f, by0 + 3.0f), ImVec2(bx0 + 2.0f + fillW, by0 + barH - 3.0f), kColActive);
            }
            if (tf.lcdSmall) ImGui::PopFont();
            return changed;
        };

        auto drawLcdStepper = [&](const char* idPrev, const char* idNext, const char* lbl, const char* valTxt,
                                  int* val, int minV, int maxV, float x0, float y0, float w) -> bool {
            bool changed = false;
            if (tf.lcdSmall) ImGui::PushFont(tf.lcdSmall);
            dl->AddText(ImVec2(x0, y0 + 2.0f), kColActive, lbl);
            const float btnW = 16.0f;
            const float ctrlX = std::floor(x0 + 78.0f);
            const float valW = std::max(44.0f, std::floor(w - 78.0f - btnW * 2.0f - 6.0f));

            // [-] button
            ImGui::SetCursorScreenPos(ImVec2(ctrlX, y0));
            if (ImGui::InvisibleButton(idPrev, ImVec2(btnW, barH))) {
                *val = std::max(minV, *val - 1);
                changed = true;
            }
            const bool pAct = ImGui::IsItemActive();
            dl->AddRectFilled(ImVec2(ctrlX, y0), ImVec2(ctrlX + btnW, y0 + barH), pAct ? kColActive : kColGhost);
            dl->AddRect(ImVec2(ctrlX, y0), ImVec2(ctrlX + btnW, y0 + barH), kColActive);
            dl->AddText(ImVec2(ctrlX + 5.0f, y0 + 2.0f), pAct ? kColBg : kColActive, "<");

            // Value badge
            const float vx = ctrlX + btnW + 3.0f;
            dl->AddRectFilled(ImVec2(vx, y0), ImVec2(vx + valW, y0 + barH), kColActive);
            const ImVec2 vsz = ImGui::CalcTextSize(valTxt);
            dl->AddText(ImVec2(std::floor(vx + (valW - vsz.x) * 0.5f), y0 + 2.0f), kColBg, valTxt);

            // [+] button
            const float nx = vx + valW + 3.0f;
            ImGui::SetCursorScreenPos(ImVec2(nx, y0));
            if (ImGui::InvisibleButton(idNext, ImVec2(btnW, barH))) {
                *val = std::min(maxV, *val + 1);
                changed = true;
            }
            const bool nAct = ImGui::IsItemActive();
            dl->AddRectFilled(ImVec2(nx, y0), ImVec2(nx + btnW, y0 + barH), nAct ? kColActive : kColGhost);
            dl->AddRect(ImVec2(nx, y0), ImVec2(nx + btnW, y0 + barH), kColActive);
            dl->AddText(ImVec2(nx + 5.0f, y0 + 2.0f), nAct ? kColBg : kColActive, ">");

            if (tf.lcdSmall) ImGui::PopFont();
            return changed;
        };

        if (drawLcdPixelBar("##LcdEditS", "TRIM S", &params.startNorm, 0.0f, 0.995f, waveX0, barY0, halfW)) {
            clampTrimRange(params.startNorm, params.endNorm);
            editChanged = true;
        }
        if (drawLcdPixelBar("##LcdEditE", "TRIM E", &params.endNorm, 0.005f, 1.0f, waveX0, barY1, halfW)) {
            clampTrimRange(params.startNorm, params.endNorm);
            editChanged = true;
        }

        const float rightX = std::floor(waveX0 + halfW + 10.0f);
        char busTxt[16], chkTxt[16];
        std::snprintf(busTxt, sizeof(busTxt), "BUS %d", params.outputBus + 1);
        if (params.chokeGroup == 0) std::snprintf(chkTxt, sizeof(chkTxt), "OFF");
        else std::snprintf(chkTxt, sizeof(chkTxt), "GRP %d", params.chokeGroup);

        if (drawLcdStepper("##LcdBusP", "##LcdBusN", "OUT BUS", busTxt, &params.outputBus, 0, kNumBuses - 1, rightX, barY0, halfW)) {
            editChanged = true;
        }
        if (drawLcdStepper("##LcdChkP", "##LcdChkN", "CHOKE", chkTxt, &params.chokeGroup, 0, 8, rightX, barY1, halfW)) {
            editChanged = true;
        }

        if (editChanged) {
            engine.setCellParams(cellIndex, params);
        }
    } else {
        // Subtle ruler tick marks at top and bottom of waveform zone
        for (int t = 0; t <= 16; ++t) {
            const float tx = std::floor(waveX0 + (waveW * static_cast<float>(t)) / 16.0f);
            const float tickH = (t % 4 == 0) ? 3.0f : 2.0f;
            dl->AddRectFilled(ImVec2(tx, waveTopY), ImVec2(tx + 1.0f, waveTopY + tickH), kColActive);
            dl->AddRectFilled(ImVec2(tx, waveBotY - tickH), ImVec2(tx + 1.0f, waveBotY), kColActive);
        }

        // Center zero-axis horizontal line (1px crisp dot-matrix bar)
        dl->AddRectFilled(ImVec2(waveX0, midY), ImVec2(waveX1, midY + 1.0f), kColActive);

        // Trim coordinates (with 4px inset so 0% and 100% handles stay cleanly inside)
        const float trimX0 = waveX0 + 4.0f;
        const float trimW = std::max(10.0f, waveW - 8.0f);
        float sNorm = params.startNorm;
        float eNorm = params.endNorm;
        clampTrimRange(sNorm, eNorm);
        const float startX = std::floor(normToPixel(sNorm, trimX0, trimW));
        const float endX = std::floor(normToPixel(eNorm, trimX0, trimW));

        // A. Subtle Background Shadow AHDSR Curve (drawn BEHIND waveform when ampEnvEnabled == true)
        if (buf && !buf->empty() && params.ampEnvEnabled && endX > startX + 8.0f) {
            const double sr = buf->sampleRate > 0 ? static_cast<double>(buf->sampleRate) : 44100.0;
            const size_t totalFrames = buf->numFrames();
            const size_t trimFrames = std::max<size_t>(1u, normToSampleIndex(eNorm, totalFrames) - normToSampleIndex(sNorm, totalFrames));
            const float regionMs = std::max(10.0f, static_cast<float>(static_cast<double>(trimFrames) * 1000.0 / sr));
            const float regionW = endX - startX;
            const float envTop = waveTopY + 3.0f;
            const float envBot = waveBotY - 2.0f;
            const float envH = std::max(6.0f, envBot - envTop);

            auto normTimeToX = [&](float ms) -> float {
                return startX + std::min(1.0f, std::max(0.0f, ms / regionMs)) * regionW;
            };
            const float xAtk = normTimeToX(params.attackMs);
            const float xHld = normTimeToX(params.attackMs + params.holdMs);
            const float xDec = normTimeToX(params.attackMs + params.holdMs + params.decayMs);
            const float ySus = envBot - std::max(0.0f, std::min(1.0f, params.sustain)) * envH;
            const float relW = (!params.oneShot && params.releaseMs > 0.1f)
                                   ? std::min(regionW * 0.25f, (params.releaseMs / regionMs) * regionW)
                                   : 0.0f;
            const float xRelStart = std::max(xDec, endX - relW);

            std::vector<ImVec2> envPts;
            envPts.reserve(24);
            envPts.push_back(ImVec2(startX, params.attackMs <= 0.01f ? envTop : envBot));
            if (params.attackMs > 0.01f) envPts.push_back(ImVec2(xAtk, envTop));
            if (xHld > xAtk + 0.5f) envPts.push_back(ImVec2(xHld, envTop));
            if (xDec > xHld + 1.0f && params.sustain < 0.999f) {
                constexpr int kDecSegs = 8;
                for (int k = 1; k <= kDecSegs; ++k) {
                    const float t = static_cast<float>(k) / static_cast<float>(kDecSegs);
                    const float expVal = params.sustain + (1.0f - params.sustain) * std::exp(-4.6f * t);
                    envPts.push_back(ImVec2(xHld + (xDec - xHld) * t, envBot - expVal * envH));
                }
            } else {
                envPts.push_back(ImVec2(xDec, ySus));
            }
            envPts.push_back(ImVec2(xRelStart, ySus));
            if (relW > 0.5f) {
                envPts.push_back(ImVec2(endX, envBot));
            } else {
                envPts.push_back(ImVec2(endX, ySus));
            }

            for (size_t i = 0; i + 1 < envPts.size(); ++i) {
                const ImVec2& a = envPts[i];
                const ImVec2& b = envPts[i + 1];
                dl->AddQuadFilled(a, b, ImVec2(b.x, envBot), ImVec2(a.x, envBot), kColEnvShadow);
                dl->AddLine(a, b, kColEnvLine, 1.0f);
            }
        }

        // B. Dot-Matrix Waveform Rendering (discrete 2x2px pixel columns with 1px gaps per Spec §6.2)
        if (buf && !buf->empty()) {
            const size_t totalFrames = buf->numFrames();
            const float colStep = 3.0f;
            const float rowStep = 3.0f;
            const float maxHalfH = (waveH * 0.5f) - 3.0f;
            const int numCols = std::max(1, static_cast<int>(trimW / colStep));

            for (int col = 0; col < numCols; ++col) {
                const float cx = std::floor(trimX0 + static_cast<float>(col) * colStep);
                const size_t f0 = (static_cast<size_t>(col) * totalFrames) / static_cast<size_t>(numCols);
                const size_t f1 = std::min(totalFrames, std::max(f0 + 1u, (static_cast<size_t>(col + 1) * totalFrames) / static_cast<size_t>(numCols)));
                const size_t stride = std::max<size_t>(1u, (f1 - f0) / 16u);

                float peak = 0.0f;
                for (size_t f = f0; f < f1; f += stride) {
                    const float a = std::max(std::fabs(buf->left[f]), std::fabs(buf->right[f]));
                    if (a > peak) peak = a;
                }
                peak = std::min(1.0f, peak);

                const float hPx = peak * maxHalfH;
                const int dots = static_cast<int>(hPx / rowStep);
                const bool inTrim = (cx >= startX - 1.0f && cx <= endX + 1.0f);
                const ImU32 dotCol = inTrim ? kColActive : kColTrimDim;

                dl->AddRectFilled(ImVec2(cx, midY - 1.0f), ImVec2(cx + 2.0f, midY + 1.0f), dotCol);
                for (int d = 1; d <= dots; ++d) {
                    const float dy = static_cast<float>(d) * rowStep;
                    dl->AddRectFilled(ImVec2(cx, midY - dy - 1.0f), ImVec2(cx + 2.0f, midY - dy + 1.0f), dotCol);
                    dl->AddRectFilled(ImVec2(cx, midY + dy - 1.0f), ImVec2(cx + 2.0f, midY + dy + 1.0f), dotCol);
                }
            }
        } else {
            if (tf.lcdSmall) ImGui::PushFont(tf.lcdSmall);
            const char* emptyTxt = "NO SAMPLE LOADED - DROP WAV/FLAC";
            const ImVec2 esz = ImGui::CalcTextSize(emptyTxt);
            dl->AddText(ImVec2(std::floor(waveX0 + (waveW - esz.x) * 0.5f), std::floor(midY - esz.y - 3.0f)),
                        kColActive, emptyTxt);
            if (tf.lcdSmall) ImGui::PopFont();
        }

        // C. S / E Trim Vertical Lines & Interactive Drag Handles
        dl->AddRectFilled(ImVec2(startX, waveTopY), ImVec2(startX + 2.0f, waveBotY), kColActive);
        dl->AddRectFilled(ImVec2(endX, waveTopY), ImVec2(endX + 2.0f, waveBotY), kColActive);

        if (tf.lcdSmall) ImGui::PushFont(tf.lcdSmall);
        char sPct[24], ePct[24];
        std::snprintf(sPct, sizeof(sPct), "S: %.1f%%", sNorm * 100.0f);
        std::snprintf(ePct, sizeof(ePct), "E: %.1f%%", eNorm * 100.0f);
        dl->AddText(ImVec2(waveX0 + 4.0f, waveTopY + 3.0f), kColActive, sPct);
        const ImVec2 ePctSz = ImGui::CalcTextSize(ePct);
        dl->AddText(ImVec2(std::floor(waveX1 - ePctSz.x - 4.0f), waveTopY + 3.0f), kColActive, ePct);
        if (endX < waveX1 - ePctSz.x - 16.0f && endX > startX + 18.0f) {
            dl->AddText(ImVec2(endX - 9.0f, waveTopY + 3.0f), kColActive, "E");
        }
        if (tf.lcdSmall) ImGui::PopFont();

        // Mouse drag interaction on LCD waveform canvas for S / E handles
        ImGui::SetCursorScreenPos(ImVec2(waveX0, waveTopY));
        ImGui::InvisibleButton("##LcdWaveCanvas", ImVec2(waveW, waveH));
        const uint32_t canvasId = ImGui::GetItemID();
        const bool waveHovered = ImGui::IsItemHovered();
        const ImVec2 mousePos = ImGui::GetMousePos();
        constexpr float kGrabRadius = 12.0f;

        if (waveHovered && m_dragging == DragHandle::None) {
            const float distS = std::fabs(mousePos.x - startX);
            const float distE = std::fabs(mousePos.x - endX);
            if (distS <= kGrabRadius || distE <= kGrabRadius) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            }
        }
        if (waveHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && buf && !buf->empty()) {
            const float distS = std::fabs(mousePos.x - startX);
            const float distE = std::fabs(mousePos.x - endX);
            if (distS <= kGrabRadius && distS <= distE) {
                m_dragging = DragHandle::Start;
                m_draggingCanvasId = canvasId;
            } else if (distE <= kGrabRadius) {
                m_dragging = DragHandle::End;
                m_draggingCanvasId = canvasId;
            }
        }
        if (m_dragging != DragHandle::None && m_draggingCanvasId == canvasId) {
            if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                const float newNorm = pixelToNorm(mousePos.x, trimX0, trimW);
                float ns = params.startNorm;
                float ne = params.endNorm;
                if (m_dragging == DragHandle::Start) {
                    ns = std::min(newNorm, ne - 0.001f);
                } else {
                    ne = std::max(newNorm, ns + 0.001f);
                }
                clampTrimRange(ns, ne);
                if (ns != params.startNorm || ne != params.endNorm) {
                    params.startNorm = ns;
                    params.endNorm = ne;
                    engine.setCellParams(cellIndex, params);
                }
            } else {
                m_dragging = DragHandle::None;
                m_draggingCanvasId = 0;
            }
        }
    }

    // =========================================================================
    // ROW 3: Metadata Bar (START: 00000 | END: 09680 | LOOP: [OFF] | ZOOM: 1:1)
    // =========================================================================
    {
        if (tf.lcdSmall) ImGui::PushFont(tf.lcdSmall);
        const size_t totalFrames = (buf && !buf->empty()) ? buf->numFrames() : 0u;
        const size_t startSample = normToSampleIndex(params.startNorm, totalFrames);
        const size_t endSample = normToSampleIndex(params.endNorm, totalFrames);

        char startTxt[32], endTxt[32];
        std::snprintf(startTxt, sizeof(startTxt), "START: %05zu", startSample);
        std::snprintf(endTxt, sizeof(endTxt), "END: %05zu", endSample);

        dl->AddText(ImVec2(innerX0, metaRowY), kColActive, startTxt);
        dl->AddText(ImVec2(std::floor(innerX0 + innerW * 0.28f), metaRowY), kColActive, endTxt);

        // Inverted LOOP: [OFF] badge (Spec §6.3)
        const float loopX = std::floor(innerX0 + innerW * 0.56f);
        const char* loopLbl = "LOOP: ";
        dl->AddText(ImVec2(loopX, metaRowY), kColActive, loopLbl);
        const float badgeX = std::floor(loopX + ImGui::CalcTextSize(loopLbl).x);
        const char* badgeTxt = "OFF";
        const ImVec2 badgeSz = ImGui::CalcTextSize(badgeTxt);
        dl->AddRectFilled(ImVec2(badgeX - 2.0f, metaRowY - 1.0f),
                          ImVec2(badgeX + badgeSz.x + 2.0f, metaRowY + badgeSz.y + 1.0f),
                          kColActive, 0.0f);
        dl->AddText(ImVec2(badgeX, metaRowY), kColBg, badgeTxt);

        // ZOOM: 1:1 (right aligned)
        const char* zoomTxt = "ZOOM: 1:1";
        const ImVec2 zSz = ImGui::CalcTextSize(zoomTxt);
        dl->AddText(ImVec2(std::floor(innerX1 - zSz.x), metaRowY), kColActive, zoomTxt);
        if (tf.lcdSmall) ImGui::PopFont();
    }

    // =========================================================================
    // ROW 4: 6 Hardware Soft-Keys (Utils^ | Name... | Crop | Edit | Export... | Info...)
    // =========================================================================
    {
        constexpr int kNumKeys = 6;
        const float gap = 3.0f;
        const float keyW = std::floor((innerW - gap * static_cast<float>(kNumKeys - 1)) / static_cast<float>(kNumKeys));
        const char* labels[kNumKeys] = {"Utils^", "Name...", "Crop", "Edit", "Export...", "Info..."};
        const char* ids[kNumKeys]    = {"##LcdKey0", "##LcdKey1", "##LcdKey2", "##LcdKey3", "##LcdKey4", "##LcdKey5"};
        const char* tips[kNumKeys]   = {
            "Utils menu (Planned — see docs/lcd_ui_todo.md)",
            "Rename sample/cell (Planned — see docs/lcd_ui_todo.md)",
            "Crop sample to current S..E trim range",
            "Toggle Sample Editor & Trim / Bus / Choke view",
            "Export cell WAV (Planned — see docs/lcd_ui_todo.md)",
            "Sample Info (Planned — see docs/lcd_ui_todo.md)"
        };

        for (int k = 0; k < kNumKeys; ++k) {
            const float kx = std::floor(innerX0 + static_cast<float>(k) * (keyW + gap));
            const float kw = (k == kNumKeys - 1) ? std::max(keyW, innerX1 - kx) : keyW;
            const bool selected = (k == 3 && editModeActive && *editModeActive);
            if (drawLcdSoftKey(ids[k], labels[k], ImVec2(kx, softKeyY), ImVec2(kw, softKeyH), selected, tips[k])) {
                if (k == 2) {
                    applyCropToCell(engine, cellIndex);
                } else if (k == 3 && editModeActive) {
                    *editModeActive = !(*editModeActive);
                }
            }
        }
    }

    dl->PopClipRect();

    // Reserve exact outer bounding box inside the group so SameLine() places the next widget cleanly beside LCD top
    ImGui::SetCursorScreenPos(outerMin);
    ImGui::Dummy(ImVec2(width, height));
    ImGui::EndGroup();
}

} // namespace cellular48

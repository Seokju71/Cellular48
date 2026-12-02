#include "WaveformView.hpp"

#include "HardwareWidgets.hpp"
#include "Theme.hpp"
#include "engine/SampleLoader.hpp"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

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
}

} // namespace cellular48

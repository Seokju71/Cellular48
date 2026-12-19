#include "HardwareWidgets.hpp"

#include "Theme.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <unordered_map>

namespace cellular48 {

namespace {

constexpr float kPiF = 3.14159265358979323846f;

inline ImU32 toU32(const ImVec4& c, float alphaMul = 1.0f) noexcept {
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, std::max(0.0f, std::min(1.0f, c.w * alphaMul))));
}

inline ImVec4 lerpColor(const ImVec4& a, const ImVec4& b, float t) noexcept {
    const float k = std::max(0.0f, std::min(1.0f, t));
    return ImVec4(
        a.x + (b.x - a.x) * k,
        a.y + (b.y - a.y) * k,
        a.z + (b.z - a.z) * k,
        a.w + (b.w - a.w) * k);
}

std::unordered_map<ImGuiID, float>& flashTimers() {
    static std::unordered_map<ImGuiID, float> s_timers;
    return s_timers;
}

float updateFlashTimer(ImGuiID id, bool changed, float dt) {
    auto& map = flashTimers();
    float& t = map[id];
    if (changed) {
        t = 0.150f;
    } else if (t > 0.0f) {
        t = std::max(0.0f, t - std::min(0.033f, dt));
    }
    return t / 0.150f;
}

std::string truncateToWidth(const std::string& text, float maxWidth) {
    if (text.empty() || maxWidth <= 8.0f) return {};
    if (ImGui::CalcTextSize(text.c_str()).x <= maxWidth) return text;
    std::string s = text;
    while (s.size() > 1) {
        do {
            s.pop_back();
        } while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0u) == 0x80u);
        std::string cand = s + "..";
        if (ImGui::CalcTextSize(cand.c_str()).x <= maxWidth) {
            return cand;
        }
    }
    return "..";
}

void drawTiledBrushedGrain(ImDrawList* dl,
                           const ImVec2& minPt,
                           const ImVec2& maxPt,
                           ImTextureID noiseTex,
                           float grainAlpha) {
    if (!dl || noiseTex == static_cast<ImTextureID>(0) || grainAlpha <= 0.001f) return;
    const int a = std::max(1, std::min(255, static_cast<int>(grainAlpha * 255.0f)));
    const ImU32 tint = IM_COL32(255, 255, 255, a);
    const float tile = 256.0f;
    for (float y = minPt.y; y < maxPt.y; y += tile) {
        const float y1 = std::min(maxPt.y, y + tile);
        const float v1 = (y1 - y) / tile;
        for (float x = minPt.x; x < maxPt.x; x += tile) {
            const float x1 = std::min(maxPt.x, x + tile);
            const float u1 = (x1 - x) / tile;
            dl->AddImage(noiseTex, ImVec2(x, y), ImVec2(x1, y1), ImVec2(0.0f, 0.0f), ImVec2(u1, v1), tint);
        }
    }
}

} // namespace

std::string HardwareWidgets::midiNoteName(int note) {
    static const char* kNames[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    const int n = std::max(0, std::min(127, note));
    const int oct = (n / 12) - 2;
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%s%d", kNames[n % 12], oct);
    return std::string(buf);
}

std::string HardwareWidgets::formatPan(float pan) {
    const int pct = static_cast<int>(std::round(pan * 100.0f));
    if (std::abs(pct) <= 1) return "C";
    char buf[16];
    if (pct < 0) std::snprintf(buf, sizeof(buf), "L%d", -pct);
    else         std::snprintf(buf, sizeof(buf), "R%d", pct);
    return std::string(buf);
}

void HardwareWidgets::drawAluminumBackground(ImDrawList* dl,
                                             const ImVec2& minPt,
                                             const ImVec2& maxPt,
                                             ImTextureID noiseTex,
                                             float grainAlpha) {
    if (!dl) return;
    // Gunmetal / Space Gray brushed metallic vertical gradient
    const ImU32 topCol = IM_COL32(45, 45, 51, 255);
    const ImU32 botCol = IM_COL32(25, 25, 29, 255);
    dl->AddRectFilledMultiColor(minPt, maxPt, topCol, topCol, botCol, botCol);
    drawTiledBrushedGrain(dl, minPt, maxPt, noiseTex, grainAlpha);
}

void HardwareWidgets::drawBeveledModule(ImDrawList* dl,
                                        const ImVec2& minPt,
                                        const ImVec2& maxPt,
                                        const char* title,
                                        ImTextureID noiseTex,
                                        float headerHeight) {
    if (!dl) return;
    const auto& c = Theme::colors();
    const auto tf = Theme::fonts();

    // Machined metallic body gradient
    const ImU32 bodyTop = IM_COL32(54, 54, 61, 255);
    const ImU32 bodyBot = IM_COL32(34, 34, 39, 255);
    dl->AddRectFilledMultiColor(minPt, maxPt, bodyTop, bodyTop, bodyBot, bodyBot);

    // Brushed metal horizontal grain
    drawTiledBrushedGrain(dl, minPt, maxPt, noiseTex, 0.095f);

    // Header strip (Battery 4 module header)
    if (headerHeight > 0.0f) {
        const ImVec2 hMax(maxPt.x, minPt.y + headerHeight);
        dl->AddRectFilledMultiColor(minPt, hMax,
                                    IM_COL32(66, 66, 74, 255), IM_COL32(66, 66, 74, 255),
                                    IM_COL32(46, 46, 52, 255), IM_COL32(46, 46, 52, 255));
        // Subtle 1px groove under header
        dl->AddLine(ImVec2(minPt.x + 1.0f, hMax.y), ImVec2(maxPt.x - 1.0f, hMax.y), IM_COL32(14, 14, 17, 255), 1.0f);
        dl->AddLine(ImVec2(minPt.x + 1.0f, hMax.y + 1.0f), ImVec2(maxPt.x - 1.0f, hMax.y + 1.0f), IM_COL32(255, 255, 255, 16), 1.0f);

        if (title && *title) {
            if (tf.caption) ImGui::PushFont(tf.caption);
            const ImVec2 tsz = ImGui::CalcTextSize(title);
            dl->AddText(ImVec2(minPt.x + 8.0f, minPt.y + (headerHeight - tsz.y) * 0.5f),
                        toU32(c.textPrimary, 0.92f), title);
            if (tf.caption) ImGui::PopFont();
        }
    }

    // 3D Bevel: bright top & left rim, dark outer groove
    dl->AddLine(ImVec2(minPt.x + 1.0f, minPt.y + 1.0f), ImVec2(maxPt.x - 1.0f, minPt.y + 1.0f), IM_COL32(255, 255, 255, 36), 1.0f);
    dl->AddLine(ImVec2(minPt.x + 1.0f, minPt.y + 1.0f), ImVec2(minPt.x + 1.0f, maxPt.y - 1.0f), IM_COL32(255, 255, 255, 18), 1.0f);
    dl->AddRect(minPt, maxPt, IM_COL32(10, 10, 12, 255), 2.0f, 0, 1.0f);
}

void HardwareWidgets::drawTopHighlight(ImDrawList* dl,
                                       const ImVec2& minPt,
                                       float width,
                                       float rounding,
                                       float alpha) {
    if (!dl || width <= rounding * 2.0f) return;
    const float a = std::max(0.0f, std::min(0.30f, alpha));
    const ImU32 col = IM_COL32(255, 255, 255, static_cast<int>(a * 255.0f));
    dl->AddLine(ImVec2(minPt.x + rounding, minPt.y + 1.0f),
                ImVec2(minPt.x + width - rounding, minPt.y + 1.0f),
                col, 1.0f);
}

bool HardwareWidgets::knob(const char* id,
                           const char* upperLabel,
                           float* value,
                           float minVal,
                           float maxVal,
                           float defaultVal,
                           KnobSize size,
                           const char* valueText,
                           bool bipolar) {
    if (!value || maxVal <= minVal) return false;

    const float diameter = static_cast<float>(size);
    const float outerPad = 4.0f;
    const float totalW = std::max(diameter + outerPad * 2.0f, 44.0f);
    const float knobAreaH = diameter + outerPad * 2.0f;
    const float labelGap = 4.5f; // Clean separation between knob outer ring and label text
    const float labelH = (upperLabel && *upperLabel) ? 11.5f : 0.0f;
    const float valH = (valueText && *valueText) ? 11.0f : 0.0f;
    const float totalH = knobAreaH + ((labelH > 0.0f || valH > 0.0f) ? labelGap : 0.0f) + labelH + valH;

    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(id, ImVec2(totalW, totalH));
    const ImGuiID widgetId = ImGui::GetItemID();

    ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
    ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelX);

    const ImGuiIO& io = ImGui::GetIO();
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();
    bool changed = false;

    if (hovered && (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) ||
                    Theme::shouldResetToDefault(hovered, ImGui::IsMouseClicked(ImGuiMouseButton_Left), io.KeyAlt, io.KeySuper))) {
        const float clampedDef = std::max(minVal, std::min(maxVal, defaultVal));
        if (*value != clampedDef) {
            *value = clampedDef;
            changed = true;
        }
    } else if (active && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f) && !(io.KeyAlt || io.KeySuper)) {
        const float dy = -io.MouseDelta.y;
        if (dy != 0.0f) {
            const float sens = (maxVal - minVal) / (io.KeyShift ? 1500.0f : 140.0f);
            const float next = std::max(minVal, std::min(maxVal, *value + dy * sens));
            if (next != *value) {
                *value = next;
                changed = true;
            }
        }
    }

    const float wheelDelta = (io.MouseWheel != 0.0f) ? io.MouseWheel : io.MouseWheelH;
    if (hovered && wheelDelta != 0.0f) {
        const float next = Theme::applyWheelDelta(*value, minVal, maxVal, wheelDelta, io.KeyShift);
        if (next != *value) {
            *value = next;
            changed = true;
        }
    }

    const float flash = updateFlashTimer(widgetId, changed, io.DeltaTime);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const auto& c = Theme::colors();
    const auto tf = Theme::fonts();
    const bool disabled = (ImGui::GetStyle().Alpha < 0.99f);

    const float radius = diameter * 0.5f;
    const ImVec2 center(p0.x + totalW * 0.5f, p0.y + outerPad + radius);
    const float norm = std::max(0.0f, std::min(1.0f, (*value - minVal) / (maxVal - minVal)));

    // -135 deg .. +135 deg (270 deg total sweep; 0 deg = right, +90 deg = bottom in ImGui)
    const float startAngle = kPiF * 0.75f;
    const float endAngle   = kPiF * 2.25f;
    const float valAngle   = startAngle + norm * (endAngle - startAngle);

    // =========================================================================
    // Matte Black Knob — Exact 8-Layer Stack (Matte Black Knob Spec §2..§12)
    // =========================================================================

    // [Layer 0] Outer Shadow (fixed, shifted +2.5px down, soft 4-ring feathered shadow)
    {
        const float shadowAlpha = disabled ? 0.20f : (active ? 0.25f : 0.36f);
        const ImVec2 shCenter(center.x, center.y + 2.5f);
        const float blurStep = (size == KnobSize::Large) ? 1.5f : 1.1f;
        for (int s = 3; s >= 0; --s) {
            const float sr = radius + 0.8f + static_cast<float>(s) * blurStep;
            const float ringA = shadowAlpha * (0.42f - 0.09f * static_cast<float>(s));
            dl->AddCircleFilled(shCenter, sr, IM_COL32(0, 0, 0, static_cast<int>(ringA * 255.0f)), 32);
        }
    }

    // [Layer 1] Body Vertical Gradient (fixed top -> bottom, Matte Black #3A3A40 -> #242428)
    {
        ImVec4 topCol, botCol;
        if (disabled) {
            topCol = ImVec4(0.165f, 0.165f, 0.180f, 1.0f); // #2A2A2E
            botCol = ImVec4(0.125f, 0.125f, 0.141f, 1.0f); // #202024
        } else if (active) {
            topCol = ImVec4(0.212f, 0.212f, 0.235f, 1.0f); // #36363C
            botCol = ImVec4(0.125f, 0.125f, 0.141f, 1.0f); // #202024
        } else if (hovered) {
            topCol = ImVec4(0.243f, 0.243f, 0.271f, 1.0f); // #3E3E45
            botCol = ImVec4(0.157f, 0.157f, 0.173f, 1.0f); // #28282C
        } else {
            topCol = ImVec4(0.227f, 0.227f, 0.251f, 1.0f); // #3A3A40
            botCol = ImVec4(0.141f, 0.141f, 0.157f, 1.0f); // #242428
        }

        // True circular vertical gradient via anti-aliased horizontal chord bands
        dl->AddCircleFilled(center, radius, toU32(botCol), 36);
        constexpr int kBands = 14;
        for (int b = 0; b < kBands; ++b) {
            const float t0 = static_cast<float>(b) / static_cast<float>(kBands);
            const float t1 = static_cast<float>(b + 1) / static_cast<float>(kBands);
            const float y0 = center.y - radius + t0 * (diameter);
            const float y1 = center.y - radius + t1 * (diameter);
            const float yMid = 0.5f * (y0 + y1) - center.y;
            const float halfChord = std::sqrt(std::max(0.0f, radius * radius - yMid * yMid));
            if (halfChord > 0.5f) {
                const ImVec4 bandCol = lerpColor(topCol, botCol, 0.5f * (t0 + t1));
                dl->AddRectFilled(ImVec2(center.x - halfChord, y0), ImVec2(center.x + halfChord, y1 + 0.5f),
                                  toU32(bandCol));
            }
        }

        // Optional Knurling on Large knobs ONLY (Spec §10 — fixed subtle perimeter grooves)
        if (size == KnobSize::Large) {
            constexpr int kTicks = 28;
            for (int t = 0; t < kTicks; ++t) {
                const float ang = (static_cast<float>(t) / static_cast<float>(kTicks)) * (2.0f * kPiF);
                const float ca = std::cos(ang), sa = std::sin(ang);
                const ImU32 kCol = (t & 1) ? IM_COL32(58, 58, 64, 52) : IM_COL32(32, 32, 36, 56);
                dl->AddLine(ImVec2(center.x + ca * (radius * 0.85f), center.y + sa * (radius * 0.85f)),
                            ImVec2(center.x + ca * (radius - 0.8f), center.y + sa * (radius - 0.8f)),
                            kCol, 1.0f);
            }
        }
    }

    // [Layer 2] Specular Highlight (11 o'clock diagonal, ~2/3 knob width, clipped strictly inside knob border)
    {
        const float offX = -0.36f * radius;
        const float offY = -0.40f * radius;
        const float baseRx = radius * 0.67f; // 2 * 0.67 * R = 67% (~2/3) of knob diameter
        const float baseRy = radius * 0.50f;
        const float maxR = std::max(2.0f, radius - 0.8f);
        const float tilt = -0.44f; // ~ -25 deg along 11 o'clock diagonal
        const float ct = std::cos(tilt), st = std::sin(tilt);
        const float peakAlpha = disabled ? 0.045f : 0.105f;

        constexpr int kPts = 32;
        ImVec2 poly[kPts];
        for (int layer = 2; layer >= 0; --layer) {
            const float scale = 0.60f + 0.20f * static_cast<float>(layer);
            const float rx = baseRx * scale;
            const float ry = baseRy * scale;
            const float a = peakAlpha * (0.42f - 0.10f * static_cast<float>(layer));

            for (int i = 0; i < kPts; ++i) {
                const float th = (static_cast<float>(i) / static_cast<float>(kPts)) * (2.0f * kPiF);
                const float ex = std::cos(th) * rx;
                const float ey = std::sin(th) * ry;
                float lx = offX + (ex * ct - ey * st);
                float ly = offY + (ex * st + ey * ct);
                const float dist = std::sqrt(lx * lx + ly * ly);
                if (dist > maxR) {
                    const float inv = maxR / dist;
                    lx *= inv;
                    ly *= inv;
                }
                poly[i] = ImVec2(center.x + lx, center.y + ly);
            }
            dl->AddConvexPolyFilled(poly, kPts, IM_COL32(255, 255, 255, static_cast<int>(a * 255.0f)));
        }
    }

    // Body 1px border (#4A4A52 normal, orange 0.60 dragging, #3A3A40 disabled)
    {
        const ImU32 bodyBorder = disabled ? IM_COL32(58, 58, 64, 255)
                               : active   ? toU32(c.accentOrange, 0.60f)
                                          : IM_COL32(74, 74, 82, 255);
        dl->AddCircle(center, radius, bodyBorder, 36, 1.0f);
    }

    // [Layer 3] Rim Light (5..7 o'clock bottom arc ONLY, 1px #FFFFFF Alpha 0.07, fixed per §6)
    {
        dl->PathClear();
        dl->PathArcTo(center, radius - 1.0f, kPiF * 0.34f, kPiF * 0.66f, 14);
        dl->PathStroke(IM_COL32(255, 255, 255, disabled ? 10 : 18), 0, 1.0f);
    }

    // [Layer 4] Inner Shadow (Dragging ONLY — top 1px #000000 Alpha 0.30 per §7)
    if (active && !disabled) {
        dl->PathClear();
        dl->PathArcTo(center, radius - 1.0f, kPiF * 1.15f, kPiF * 1.85f, 16);
        dl->PathStroke(IM_COL32(0, 0, 0, 78), 0, 1.2f);
    }

    // [Layer 5] Value Arc (Outer Ring, radius + 3px, -135 deg .. +135 deg per §8.2)
    {
        const float ringRadius = radius + 3.0f;
        const float ringThick = (size == KnobSize::Tiny || size == KnobSize::Small) ? 2.0f : 2.6f;
        dl->PathClear();
        dl->PathArcTo(center, ringRadius, startAngle, endAngle, 32);
        dl->PathStroke(IM_COL32(58, 58, 64, 240), 0, ringThick);

        if (!disabled) {
            const float arcFrom = bipolar ? (kPiF * 1.5f) : startAngle;
            const float a0 = std::min(arcFrom, valAngle);
            const float a1 = std::max(arcFrom, valAngle);
            if (a1 - a0 > 0.01f) {
                dl->PathClear();
                dl->PathArcTo(center, ringRadius, a0, a1, 32);
                dl->PathStroke(toU32(active ? c.accentOrangeBright : c.accentOrange), 0, ringThick);
            }
        }
    }

    // [Layer 6] Short Rim-Adjacent Indicator Notch (no center dot; sits cleanly near knob edge)
    {
        const float cosA = std::cos(valAngle);
        const float sinA = std::sin(valAngle);
        const float innerR = radius * 0.46f;
        const float outerR = radius * 0.88f;
        const float indThick = (size == KnobSize::Tiny || size == KnobSize::Small) ? 2.0f : 2.4f;
        ImVec4 indCol = c.textPrimary; // #E8E8EA
        if (disabled) {
            indCol = c.textDisabled;   // #5A5A60
        } else if (active) {
            indCol = c.accentOrange;   // #FFA25E
        } else if (flash > 0.0f) {
            indCol = lerpColor(c.textPrimary, c.accentOrange, flash);
        }
        dl->AddLine(ImVec2(center.x + cosA * innerR, center.y + sinA * innerR),
                    ImVec2(center.x + cosA * outerR, center.y + sinA * outerR),
                    toU32(indCol), indThick);
    }

    // Label & Value (4.5px clean gap below knob ring + high-legibility brightness)
    float textY = p0.y + knobAreaH + labelGap;
    ImFont* lblFont = tf.knobLabel ? tf.knobLabel : tf.caption;
    ImFont* valFont = tf.knobValue ? tf.knobValue : tf.mono;
    const ImVec4 lblColor = disabled ? c.textDisabled : ImVec4(0.88f, 0.88f, 0.91f, 1.0f);
    if (upperLabel && *upperLabel) {
        if (lblFont) ImGui::PushFont(lblFont);
        const ImVec2 sz = ImGui::CalcTextSize(upperLabel);
        const float tx = std::floor(p0.x + (totalW - sz.x) * 0.5f);
        const float ty = std::floor(textY);
        if (!disabled) {
            dl->AddText(ImVec2(tx, ty + 1.0f), IM_COL32(0, 0, 0, 175), upperLabel);
        }
        dl->AddText(ImVec2(tx, ty), toU32(lblColor), upperLabel);
        if (lblFont) ImGui::PopFont();
        textY += labelH;
    }
    if (valueText && *valueText) {
        if (valFont) ImGui::PushFont(valFont);
        const ImVec2 sz = ImGui::CalcTextSize(valueText);
        const ImVec4 baseValCol = disabled ? c.textDisabled : ImVec4(0.96f, 0.96f, 0.98f, 1.0f);
        const ImVec4 valCol = (!disabled && flash > 0.0f) ? lerpColor(baseValCol, c.accentOrange, flash) : baseValCol;
        const float tx = std::floor(p0.x + (totalW - sz.x) * 0.5f);
        const float ty = std::floor(textY);
        if (!disabled) {
            dl->AddText(ImVec2(tx, ty + 1.0f), IM_COL32(0, 0, 0, 185), valueText);
        }
        dl->AddText(ImVec2(tx, ty), toU32(valCol), valueText);
        if (valFont) ImGui::PopFont();
    }

    return changed;
}

bool HardwareWidgets::slider(const char* id,
                             const char* upperLabel,
                             float* value,
                             float minVal,
                             float maxVal,
                             float defaultVal,
                             float width,
                             const char* valueText) {
    if (!value || maxVal <= minVal) return false;

    const float totalW = std::max(54.0f, width);
    const float headerH = 13.0f;
    const float trackAreaH = 16.0f;
    const float totalH = headerH + trackAreaH;

    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(id, ImVec2(totalW, totalH));
    const ImGuiID widgetId = ImGui::GetItemID();

    ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
    ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelX);

    const ImGuiIO& io = ImGui::GetIO();
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();
    bool changed = false;

    const float padX = 6.0f;
    const float trackX0 = p0.x + padX;
    const float trackX1 = p0.x + totalW - padX;
    const float trackW = std::max(10.0f, trackX1 - trackX0);

    if (hovered && (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) ||
                    Theme::shouldResetToDefault(hovered, ImGui::IsMouseClicked(ImGuiMouseButton_Left), io.KeyAlt, io.KeySuper))) {
        const float clampedDef = std::max(minVal, std::min(maxVal, defaultVal));
        if (*value != clampedDef) {
            *value = clampedDef;
            changed = true;
        }
    } else if (active && ImGui::IsMouseDown(ImGuiMouseButton_Left) && !(io.KeyAlt || io.KeySuper)) {
        if (io.KeyShift && io.MouseDelta.x != 0.0f) {
            const float step = (maxVal - minVal) * (io.MouseDelta.x / (trackW * 8.0f));
            const float next = std::max(minVal, std::min(maxVal, *value + step));
            if (next != *value) {
                *value = next;
                changed = true;
            }
        } else if (!io.KeyShift) {
            const float norm = std::max(0.0f, std::min(1.0f, (io.MousePos.x - trackX0) / trackW));
            const float next = minVal + norm * (maxVal - minVal);
            if (std::fabs(next - *value) > 1e-6f) {
                *value = next;
                changed = true;
            }
        }
    }

    const float wheelDelta = (io.MouseWheel != 0.0f) ? io.MouseWheel : io.MouseWheelH;
    if (hovered && wheelDelta != 0.0f) {
        const float next = Theme::applyWheelDelta(*value, minVal, maxVal, wheelDelta, io.KeyShift);
        if (next != *value) {
            *value = next;
            changed = true;
        }
    }

    const float flash = updateFlashTimer(widgetId, changed, io.DeltaTime);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const auto& c = Theme::colors();
    const auto tf = Theme::fonts();

    if (upperLabel && *upperLabel) {
        if (tf.caption) ImGui::PushFont(tf.caption);
        dl->AddText(ImVec2(p0.x, p0.y), toU32(c.textSecondary), upperLabel);
        if (tf.caption) ImGui::PopFont();
    }
    if (valueText && *valueText) {
        if (tf.mono) ImGui::PushFont(tf.mono);
        const ImVec2 sz = ImGui::CalcTextSize(valueText);
        const ImVec4 valCol = (flash > 0.0f) ? lerpColor(c.textPrimary, c.accentOrange, flash) : c.textPrimary;
        dl->AddText(ImVec2(p0.x + totalW - sz.x, p0.y), toU32(valCol), valueText);
        if (tf.mono) ImGui::PopFont();
    }

    // Recessed slot track
    const float trackY = p0.y + headerH + trackAreaH * 0.5f;
    const float norm = std::max(0.0f, std::min(1.0f, (*value - minVal) / (maxVal - minVal)));
    const float fillX = trackX0 + norm * trackW;

    dl->AddRectFilled(ImVec2(trackX0, trackY - 2.5f), ImVec2(trackX1, trackY + 2.5f), IM_COL32(14, 14, 17, 255), 2.5f);
    dl->AddRect(ImVec2(trackX0, trackY - 2.5f), ImVec2(trackX1, trackY + 2.5f), IM_COL32(255, 255, 255, 16), 2.5f, 0, 1.0f);
    if (fillX > trackX0 + 1.0f) {
        dl->AddRectFilled(ImVec2(trackX0, trackY - 2.0f), ImVec2(fillX, trackY + 2.0f),
                          toU32(active ? c.accentOrangeBright : c.accentOrange), 2.0f);
    }

    // Machined metallic thumb cap
    const ImVec2 hCenter(fillX, trackY);
    dl->AddCircleFilled(ImVec2(hCenter.x, hCenter.y + 1.0f), 5.5f, IM_COL32(0, 0, 0, 120), 16);
    dl->AddCircleFilled(hCenter, 5.5f, IM_COL32(68, 68, 76, 255), 16);
    dl->AddCircle(hCenter, 5.5f, toU32(active ? c.accentOrange : c.borderStrong), 16, 1.1f);
    dl->PathClear();
    dl->PathArcTo(hCenter, 4.3f, kPiF * 1.15f, kPiF * 1.85f, 8);
    dl->PathStroke(IM_COL32(255, 255, 255, 55), 0, 1.0f);

    return changed;
}

bool HardwareWidgets::verticalFader(const char* id,
                                    const char* label,
                                    float* value,
                                    float minVal,
                                    float maxVal,
                                    float defaultVal,
                                    float width,
                                    float height,
                                    const char* valueText) {
    if (!value || maxVal <= minVal) return false;

    const float labelH = (label && *label) ? 13.0f : 0.0f;
    const float valH = (valueText && *valueText) ? 12.0f : 0.0f;
    const float trackH = std::max(36.0f, height - labelH - valH);

    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(id, ImVec2(width, height));
    const ImGuiID widgetId = ImGui::GetItemID();

    ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
    ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelX);

    const ImGuiIO& io = ImGui::GetIO();
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();
    bool changed = false;

    const float padY = 6.0f;
    const float slotY0 = p0.y + padY;
    const float slotY1 = p0.y + trackH - padY;
    const float slotH = std::max(12.0f, slotY1 - slotY0);

    if (hovered && (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) ||
                    Theme::shouldResetToDefault(hovered, ImGui::IsMouseClicked(ImGuiMouseButton_Left), io.KeyAlt, io.KeySuper))) {
        const float clampedDef = std::max(minVal, std::min(maxVal, defaultVal));
        if (*value != clampedDef) {
            *value = clampedDef;
            changed = true;
        }
    } else if (active && ImGui::IsMouseDown(ImGuiMouseButton_Left) && !(io.KeyAlt || io.KeySuper)) {
        if (io.KeyShift && io.MouseDelta.y != 0.0f) {
            const float step = (maxVal - minVal) * (-io.MouseDelta.y / (slotH * 8.0f));
            const float next = std::max(minVal, std::min(maxVal, *value + step));
            if (next != *value) {
                *value = next;
                changed = true;
            }
        } else if (!io.KeyShift) {
            const float norm = std::max(0.0f, std::min(1.0f, (slotY1 - io.MousePos.y) / slotH));
            const float next = minVal + norm * (maxVal - minVal);
            if (std::fabs(next - *value) > 1e-6f) {
                *value = next;
                changed = true;
            }
        }
    }

    const float wheelDelta = (io.MouseWheel != 0.0f) ? io.MouseWheel : io.MouseWheelH;
    if (hovered && wheelDelta != 0.0f) {
        const float next = Theme::applyWheelDelta(*value, minVal, maxVal, wheelDelta, io.KeyShift);
        if (next != *value) {
            *value = next;
            changed = true;
        }
    }

    const float flash = updateFlashTimer(widgetId, changed, io.DeltaTime);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const auto& c = Theme::colors();
    const auto tf = Theme::fonts();

    const float cx = p0.x + width * 0.5f;
    const float norm = std::max(0.0f, std::min(1.0f, (*value - minVal) / (maxVal - minVal)));
    const float thumbY = slotY1 - norm * slotH;

    // Tick marks on left & right of fader slot (Battery 4 style)
    for (int t = 0; t <= 6; ++t) {
        const float ty = slotY0 + (static_cast<float>(t) / 6.0f) * slotH;
        dl->AddLine(ImVec2(cx - 11.0f, ty), ImVec2(cx - 5.0f, ty), IM_COL32(110, 110, 120, 130), 1.0f);
        dl->AddLine(ImVec2(cx + 5.0f, ty), ImVec2(cx + 11.0f, ty), IM_COL32(110, 110, 120, 130), 1.0f);
    }

    // Recessed vertical slot
    dl->AddRectFilled(ImVec2(cx - 2.5f, slotY0), ImVec2(cx + 2.5f, slotY1), IM_COL32(12, 12, 15, 255), 2.0f);
    if (thumbY < slotY1 - 1.0f) {
        dl->AddRectFilled(ImVec2(cx - 1.8f, thumbY), ImVec2(cx + 1.8f, slotY1),
                          toU32(active ? c.accentOrangeBright : c.accentOrange), 1.5f);
    }

    // Machined metallic fader cap
    const ImVec2 capMin(cx - 11.0f, thumbY - 4.5f);
    const ImVec2 capMax(cx + 11.0f, thumbY + 4.5f);
    dl->AddRectFilled(ImVec2(capMin.x, capMin.y + 1.5f), ImVec2(capMax.x, capMax.y + 1.5f), IM_COL32(0, 0, 0, 140), 2.0f);
    dl->AddRectFilledMultiColor(capMin, capMax,
                                IM_COL32(95, 95, 105, 255), IM_COL32(95, 95, 105, 255),
                                IM_COL32(48, 48, 55, 255), IM_COL32(48, 48, 55, 255));
    dl->AddRect(capMin, capMax, toU32(active ? c.accentOrange : c.borderStrong), 2.0f, 0, 1.0f);
    dl->AddLine(ImVec2(capMin.x + 2.0f, thumbY), ImVec2(capMax.x - 2.0f, thumbY), IM_COL32(240, 240, 245, 220), 1.2f);

    float textY = p0.y + trackH;
    ImFont* lblFont = tf.knobLabel ? tf.knobLabel : tf.caption;
    ImFont* valFont = tf.knobValue ? tf.knobValue : tf.mono;
    if (label && *label) {
        if (lblFont) ImGui::PushFont(lblFont);
        const ImVec2 sz = ImGui::CalcTextSize(label);
        const float tx = std::floor(p0.x + (width - sz.x) * 0.5f);
        const float ty = std::floor(textY);
        dl->AddText(ImVec2(tx, ty + 1.0f), IM_COL32(0, 0, 0, 175), label);
        dl->AddText(ImVec2(tx, ty), toU32(c.textSecondary), label);
        if (lblFont) ImGui::PopFont();
        textY += labelH;
    }
    if (valueText && *valueText) {
        if (valFont) ImGui::PushFont(valFont);
        const ImVec2 sz = ImGui::CalcTextSize(valueText);
        const ImVec4 valCol = (flash > 0.0f) ? lerpColor(c.textPrimary, c.accentOrange, flash) : c.textPrimary;
        const float tx = std::floor(p0.x + (width - sz.x) * 0.5f);
        const float ty = std::floor(textY);
        dl->AddText(ImVec2(tx, ty + 1.0f), IM_COL32(0, 0, 0, 185), valueText);
        dl->AddText(ImVec2(tx, ty), toU32(valCol), valueText);
        if (valFont) ImGui::PopFont();
    }

    return changed;
}

PadInteractResult HardwareWidgets::drumPad(const char* id,
                                           const ImVec2& size,
                                           const PadVisualInfo& info,
                                           ImVec2* outMin,
                                           ImVec2* outMax) {
    PadInteractResult res{};
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + size.x, p0.y + size.y);
    if (outMin) *outMin = p0;
    if (outMax) *outMax = p1;

    // 4 Battery-style rounded LED indicators along bottom-left (compact so Bus# + MIDI Note fit cleanly beside)
    // [1: Mute (Red)] [2: Solo (Yellow)] [3: Hybrid (Soft Orange)] [4: Bus (Green) + bus#] ... [MIDI Note]
    const float ledY0 = p1.y - 13.0f;
    const float ledY1 = p1.y - 6.5f; // 6.5px tall, cleanly inside flat silicone plateau
    const float ledW  = 4.8f;
    const float ledGap = 1.6f;
    const float ledX0 = p0.x + 6.0f;

    const ImVec2 muteMin(ledX0, ledY0);
    const ImVec2 muteMax(ledX0 + ledW, ledY1);
    const ImVec2 soloMin(ledX0 + (ledW + ledGap) * 1.0f, ledY0);
    const ImVec2 soloMax(soloMin.x + ledW, ledY1);
    const ImVec2 hybMin(ledX0 + (ledW + ledGap) * 2.0f, ledY0);
    const ImVec2 hybMax(hybMin.x + ledW, ledY1);
    const ImVec2 busMin(ledX0 + (ledW + ledGap) * 3.0f, ledY0);
    const ImVec2 busMax(busMin.x + ledW, ledY1);

    const bool clicked = ImGui::InvisibleButton(id, size);
    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    const ImVec2 mp = ImGui::GetIO().MousePos;

    auto hitLed = [&](const ImVec2& a, const ImVec2& b) -> bool {
        return hovered && mp.x >= (a.x - 1.5f) && mp.x <= (b.x + 1.5f) &&
               mp.y >= (a.y - 2.0f) && mp.y <= (b.y + 2.0f);
    };
    const bool overMute = hitLed(muteMin, muteMax);
    const bool overSolo = hitLed(soloMin, soloMax);
    const bool overHyb  = hitLed(hybMin, hybMax);

    if (clicked) {
        if (overMute) {
            res.muteToggled = true;
        } else if (overSolo) {
            res.soloToggled = true;
        } else if (overHyb) {
            res.hybridToggled = true;
        } else {
            res.padClicked = true;
        }
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const auto& c = Theme::colors();
    const auto tf = Theme::fonts();
    const float rounding = 4.5f;
    const bool pressed = held && !overMute && !overSolo && !overHyb;
    const bool isDepressed = pressed || (info.animAlpha > 0.12f);
    const float pressDy = isDepressed ? 1.5f : 0.0f;

    // 1..3. Skinned 2x PNG Pad (unlit pad_idle.png / unlit pressed pad_active.png) OR procedural fallback
    const ImVec2 k0(p0.x, p0.y + pressDy);
    const ImVec2 k1(p1.x, p1.y + pressDy);

    if (info.padIdleTex != static_cast<ImTextureID>(0)) {
        const float padMx = size.x * 0.055f;
        const float padMy = size.y * 0.055f;
        const ImVec2 imgMin(p0.x - padMx, p0.y - padMy);
        const ImVec2 imgMax(p1.x + padMx, p1.y + padMy);

        const ImU32 padTint = isDepressed    ? IM_COL32(236, 236, 240, 255)
                            : info.isLoaded  ? (hovered ? IM_COL32(255, 255, 255, 255) : IM_COL32(242, 242, 246, 255))
                                             : (hovered ? IM_COL32(224, 224, 230, 255) : IM_COL32(206, 206, 214, 255));
        const ImTextureID padTex = (isDepressed && info.padActiveTex != static_cast<ImTextureID>(0))
                                       ? info.padActiveTex
                                       : info.padIdleTex;
        dl->AddImage(padTex, imgMin, imgMax, ImVec2(0, 0), ImVec2(1, 1), padTint);

        if (info.isMuted) {
            dl->AddRectFilled(k0, k1, IM_COL32(10, 10, 13, 130), rounding);
        }
    } else {
        // Procedural fallback when skin PNGs are not loaded
        dl->AddRectFilled(ImVec2(p0.x - 1.0f, p0.y - 1.0f), ImVec2(p1.x + 1.0f, p1.y + 1.0f),
                          IM_COL32(10, 10, 13, 220), rounding + 1.0f);
        if (!pressed) {
            dl->AddRectFilled(ImVec2(p0.x + 0.5f, p0.y + 2.5f), ImVec2(p1.x + 0.5f, p1.y + 3.0f),
                              IM_COL32(0, 0, 0, 95), rounding);
            dl->AddRectFilled(ImVec2(p0.x, p0.y + 1.5f), ImVec2(p1.x, p1.y + 2.0f),
                              IM_COL32(0, 0, 0, 135), rounding);
        }

        if (info.animAlpha > 0.01f && info.triggerVel > 0.20f) {
            const float glowStrength = info.animAlpha * std::min(1.0f, (info.triggerVel - 0.15f) / 0.85f);
            dl->AddRect(ImVec2(k0.x - 2.0f, k0.y - 2.0f), ImVec2(k1.x + 2.0f, k1.y + 2.0f),
                        toU32(c.accentOrange, 0.30f * glowStrength), rounding + 2.0f, 0, 2.5f);
        } else if (info.isSelected) {
            dl->AddRect(ImVec2(k0.x - 1.5f, k0.y - 1.5f), ImVec2(k1.x + 1.5f, k1.y + 1.5f),
                        toU32(c.accentOrange, 0.18f), rounding + 1.5f, 0, 2.5f);
        }

        if (pressed) {
            dl->AddRectFilled(k0, k1, info.isLoaded ? IM_COL32(34, 34, 40, 255) : IM_COL32(26, 26, 31, 255), rounding);
            dl->AddRect(ImVec2(k0.x + 1.0f, k0.y + 1.0f), ImVec2(k1.x - 1.0f, k1.y - 1.0f),
                        IM_COL32(0, 0, 0, 120), rounding - 1.0f, 0, 1.5f);
        } else if (info.isLoaded) {
            const ImU32 topC = hovered ? IM_COL32(66, 66, 76, 255) : IM_COL32(55, 55, 64, 255);
            const ImU32 botC = hovered ? IM_COL32(46, 46, 54, 255) : IM_COL32(38, 38, 45, 255);
            dl->AddRectFilled(k0, k1, botC, rounding);
            dl->AddRectFilledMultiColor(ImVec2(k0.x + 1.0f, k0.y + 1.0f), ImVec2(k1.x - 1.0f, k1.y - 1.0f),
                                        topC, topC, botC, botC);
            dl->AddRectFilled(ImVec2(k0.x + 2.5f, k0.y + 2.5f), ImVec2(k1.x - 2.5f, k1.y - 3.5f),
                              IM_COL32(255, 255, 255, hovered ? 11 : 7), rounding - 1.5f);
        } else {
            const ImU32 topC = hovered ? IM_COL32(48, 48, 56, 255) : IM_COL32(38, 38, 44, 255);
            const ImU32 botC = hovered ? IM_COL32(36, 36, 42, 255) : IM_COL32(29, 29, 34, 255);
            dl->AddRectFilled(k0, k1, botC, rounding);
            dl->AddRectFilledMultiColor(ImVec2(k0.x + 1.0f, k0.y + 1.0f), ImVec2(k1.x - 1.0f, k1.y - 1.0f),
                                        topC, topC, botC, botC);
        }

        if (info.isMuted) {
            dl->AddRectFilled(k0, k1, IM_COL32(10, 10, 13, 130), rounding);
        }

        if (info.animAlpha > 0.005f) {
            const float v = std::max(0.0f, std::min(1.0f, info.triggerVel));
            const float maxA = (v > 0.72f) ? 0.56f : (v > 0.32f ? 0.38f : 0.22f);
            const ImVec4 ovCol = (v > 0.72f) ? c.accentOrangeBright : c.accentOrange;
            dl->AddRectFilled(k0, k1, toU32(ovCol, info.animAlpha * maxA), rounding);
        }
    }

    // 5. Machined Silicone Edge Highlights (only for procedural fallback; skinned pad PNG already has bevel shading)
    if (!pressed && info.padIdleTex == static_cast<ImTextureID>(0)) {
        dl->AddLine(ImVec2(k0.x + 3.0f, k0.y + 1.0f), ImVec2(k1.x - 3.0f, k0.y + 1.0f),
                    IM_COL32(255, 255, 255, info.isLoaded ? 42 : 20), 1.0f);
        dl->AddLine(ImVec2(k0.x + 3.0f, k1.y - 1.0f), ImVec2(k1.x - 3.0f, k1.y - 1.0f),
                    IM_COL32(0, 0, 0, 135), 1.0f);
    }

    // 6. Top Sample Name (compact LCD pixel font, inset ~1 char inside left/right silicone plateau; no cell meter bar)
    if (info.isLoaded && !info.label.empty()) {
        ImFont* nameFont = tf.lcdSmall ? tf.lcdSmall : tf.caption;
        if (nameFont) ImGui::PushFont(nameFont);
        const float padTextInsetX = 9.0f; // ~1 char margin on left & right inside pad plateau
        const float textMaxW = std::max(12.0f, size.x - padTextInsetX * 2.0f);
        const std::string trunc = truncateToWidth(info.label, textMaxW);
        dl->AddText(ImVec2(std::floor(k0.x + padTextInsetX), std::floor(k0.y + 7.0f)),
                    toU32(info.isMuted ? c.textSecondary : c.textPrimary), trunc.c_str());
        if (nameFont) ImGui::PopFont();
    }

    // 7. 4 Battery-style Rounded LED Indicators (text-free; Bus# only beside 4th Green LED when routed)
    // - ON: soft near-black charcoal border around illuminated LED
    // - OFF (loaded): original subtle recessed fill & faint light rim (not overly stark)
    // - OFF (empty pad): very faint, blending into the empty pad surface
    auto drawLed = [&](const ImVec2& a, const ImVec2& b, bool on, ImU32 onCol, bool isHovered) {
        const float r = 1.8f;
        if (on) {
            const ImU32 softDarkBorder = IM_COL32(20, 20, 24, 215);
            dl->AddRectFilled(ImVec2(a.x - 1.0f, a.y - 1.0f), ImVec2(b.x + 1.0f, b.y + 1.0f),
                              (onCol & 0x00FFFFFFu) | 0x45000000u, r + 1.0f);
            dl->AddRectFilled(a, b, onCol, r);
            dl->AddRect(a, b, softDarkBorder, r, 0, 1.0f);
        } else if (info.isLoaded) {
            dl->AddRectFilled(a, b, isHovered ? IM_COL32(95, 95, 105, 220) : IM_COL32(26, 26, 30, 170), r);
            dl->AddRect(a, b, IM_COL32(255, 255, 255, isHovered ? 75 : 26), r, 0, 0.8f);
        } else {
            if (isHovered) {
                dl->AddRectFilled(a, b, IM_COL32(26, 26, 30, 140), r);
            }
            dl->AddRect(a, b, IM_COL32(18, 18, 22, isHovered ? 200 : 120), r, 0, 0.8f);
        }
    };

    auto shiftLed = [&](const ImVec2& pt) { return ImVec2(pt.x, pt.y + pressDy); };
    drawLed(shiftLed(muteMin), shiftLed(muteMax), info.isMuted,        IM_COL32(232, 76, 68, 255),  overMute); // 1: Red = Mute
    drawLed(shiftLed(soloMin), shiftLed(soloMax), info.isSoloed,       IM_COL32(244, 204, 72, 255), overSolo); // 2: Yellow = Solo
    drawLed(shiftLed(hybMin),  shiftLed(hybMax),  info.isHybrid,       IM_COL32(245, 188, 46, 255), overHyb);  // 3: LCD Amber = Hybrid
    const bool routedToAuxBus = (info.outputBus > 0);
    drawLed(shiftLed(busMin),  shiftLed(busMax),  routedToAuxBus,      IM_COL32(76, 217, 100, 255), false);    // 4: Green = Bus 2..8

    // Bus# (when routed to Bus 2..8) + MIDI Key Note (C1, C#1...) moving down together with pad surface when pressed
    ImFont* footFont = tf.lcdSmall ? tf.lcdSmall : tf.caption;
    if (footFont) ImGui::PushFont(footFont);
    const float footY = std::floor(ledY0 + pressDy - 1.5f);
    float noteX = busMax.x + 3.5f;
    if (routedToAuxBus) {
        char busNum[8];
        std::snprintf(busNum, sizeof(busNum), "%d", info.outputBus + 1);
        dl->AddText(ImVec2(std::floor(busMax.x + 2.0f), footY),
                    IM_COL32(120, 232, 140, 240), busNum);
        noteX = busMax.x + 2.0f + ImGui::CalcTextSize(busNum).x + 2.5f;
    }
    if (!info.subLabel.empty()) {
        const ImVec2 noteSz = ImGui::CalcTextSize(info.subLabel.c_str());
        const float maxNoteX = std::floor(k1.x - 7.5f - noteSz.x);
        const float drawX = std::floor(std::min(noteX, maxNoteX));
        const ImU32 noteCol = info.isLoaded ? IM_COL32(168, 168, 178, 225) : IM_COL32(124, 124, 134, 175);
        dl->AddText(ImVec2(drawX, footY), noteCol, info.subLabel.c_str());
    }
    if (footFont) ImGui::PopFont();

    // 8. Outer Border (Swap source / Selected / Triggered in LCD Amber #F5BC2E, no bright pad glow)
    constexpr ImU32 kLcdAmber = IM_COL32(245, 188, 46, 255);
    ImU32 borderCol = info.isLoaded ? IM_COL32(76, 76, 86, 220) : IM_COL32(52, 52, 60, 200);
    float borderThick = 1.0f;
    if (info.isSwapSource) {
        borderCol = kLcdAmber;
        borderThick = 2.0f;
    } else if (info.isSelected) {
        borderCol = kLcdAmber;
        borderThick = 1.5f;
    } else if (info.animAlpha > 0.05f) {
        const int a = static_cast<int>(std::round((0.45f + 0.55f * info.animAlpha) * 255.0f));
        borderCol = IM_COL32(245, 188, 46, std::max(0, std::min(255, a)));
        borderThick = 1.4f;
    } else if (hovered) {
        borderCol = IM_COL32(125, 125, 138, 255);
    }
    dl->AddRect(p0, p1, borderCol, rounding, 0, borderThick);

    return res;
}

bool HardwareWidgets::segmentedToggle(const char* id,
                                      const char* leftLabel,
                                      const char* rightLabel,
                                      bool* isRightSelected,
                                      float width,
                                      float height) {
    if (!isRightSelected) return false;

    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + width, p0.y + height);
    const float halfW = width * 0.5f;
    const float rounding = 4.0f;

    ImGui::InvisibleButton(id, ImVec2(width, height));
    const bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
    bool changed = false;

    if (clicked) {
        const bool clickedRight = (ImGui::GetIO().MousePos.x >= p0.x + halfW);
        if (clickedRight != *isRightSelected) {
            *isRightSelected = clickedRight;
            changed = true;
        }
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const auto& c = Theme::colors();

    dl->AddRectFilled(p0, p1, IM_COL32(20, 20, 24, 255), rounding);
    if (!*isRightSelected) {
        dl->AddRectFilled(p0, ImVec2(p0.x + halfW, p1.y), toU32(c.accentOrange), rounding);
    } else {
        dl->AddRectFilled(ImVec2(p0.x + halfW, p0.y), p1, toU32(c.accentOrange), rounding);
    }
    dl->AddRect(p0, p1, IM_COL32(80, 80, 90, 220), rounding, 0, 1.0f);

    const ImVec2 lSz = ImGui::CalcTextSize(leftLabel);
    const ImVec2 rSz = ImGui::CalcTextSize(rightLabel);
    const ImU32 activeTxt = IM_COL32(20, 20, 24, 255);
    const ImU32 inactiveTxt = toU32(c.textSecondary);

    dl->AddText(ImVec2(p0.x + (halfW - lSz.x) * 0.5f, p0.y + (height - lSz.y) * 0.5f),
                !*isRightSelected ? activeTxt : inactiveTxt, leftLabel);
    dl->AddText(ImVec2(p0.x + halfW + (halfW - rSz.x) * 0.5f, p0.y + (height - rSz.y) * 0.5f),
                *isRightSelected ? activeTxt : inactiveTxt, rightLabel);

    return changed;
}

void HardwareWidgets::drawNineSliceImage(ImDrawList* dl,
                                         ImTextureID tex,
                                         const ImVec2& p0,
                                         const ImVec2& p1,
                                         float borderX,
                                         float borderY,
                                         ImU32 tint) {
    if (!dl || tex == static_cast<ImTextureID>(0)) return;
    const float w = p1.x - p0.x;
    const float h = p1.y - p0.y;
    if (w <= 1.0f || h <= 1.0f) return;

    const float bx = std::min(borderX, w * 0.45f);
    const float by = std::min(borderY, h * 0.45f);
    // Source button PNG is 192x62: corner UV slice ~14% horizontal, ~24% vertical
    const float u0 = 0.0f, u1 = 0.14f, u2 = 0.86f, u3 = 1.0f;
    const float v0 = 0.0f, v1 = 0.24f, v2 = 0.76f, v3 = 1.0f;

    const float xs[4] = {p0.x, p0.x + bx, p1.x - bx, p1.x};
    const float ys[4] = {p0.y, p0.y + by, p1.y - by, p1.y};
    const float us[4] = {u0, u1, u2, u3};
    const float vs[4] = {v0, v1, v2, v3};

    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) {
            dl->AddImage(tex,
                         ImVec2(xs[col], ys[row]),
                         ImVec2(xs[col + 1], ys[row + 1]),
                         ImVec2(us[col], vs[row]),
                         ImVec2(us[col + 1], vs[row + 1]),
                         tint);
        }
    }
}

bool HardwareWidgets::skinnedButton(const char* id,
                                    const char* label,
                                    const ImVec2& size,
                                    ImTextureID normalTex,
                                    ImTextureID pressedTex,
                                    bool isToggled,
                                    ImU32 activeTextCol) {
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + size.x, p0.y + size.y);
    const bool clicked = ImGui::InvisibleButton(id, size);
    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool showPressed = held || isToggled;
    const ImTextureID tex = showPressed ? (pressedTex ? pressedTex : normalTex) : normalTex;

    if (tex != static_cast<ImTextureID>(0)) {
        const ImU32 tint = hovered ? IM_COL32(255, 255, 255, 255) : IM_COL32(238, 238, 242, 255);
        drawNineSliceImage(dl, tex, p0, p1, 6.0f, 5.0f, tint);
    } else {
        const ImU32 bg = showPressed ? IM_COL32(26, 26, 31, 255) : (hovered ? IM_COL32(52, 52, 60, 255) : IM_COL32(36, 36, 43, 255));
        dl->AddRectFilled(p0, p1, bg, 3.0f);
        dl->AddRect(p0, p1, IM_COL32(16, 16, 20, 240), 3.0f);
    }

    if (label && *label) {
        const auto tf = Theme::fonts();
        if (tf.buttonBold) ImGui::PushFont(tf.buttonBold);
        const ImVec2 sz = ImGui::CalcTextSize(label);
        const float yOff = showPressed ? 0.5f : 0.0f;
        const float tx = std::floor(p0.x + (size.x - sz.x) * 0.5f);
        const float ty = std::floor(p0.y + (size.y - sz.y) * 0.5f + yOff);
        const ImU32 tCol = isToggled ? activeTextCol : (hovered ? IM_COL32(252, 252, 255, 255) : IM_COL32(232, 232, 238, 255));
        dl->AddText(ImVec2(tx, ty + 1.0f), IM_COL32(0, 0, 0, 175), label);
        dl->AddText(ImVec2(tx, ty), tCol, label);
        if (tf.buttonBold) ImGui::PopFont();
    }
    return clicked;
}

bool HardwareWidgets::hardwareToggleButton(const char* id,
                                           const char* label,
                                           bool* enabled,
                                           float width,
                                           float height,
                                           ImU32 ledOnColor,
                                           ImTextureID btnNormalTex,
                                           ImTextureID btnPressedTex) {
    if (!enabled) return false;
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float ledZoneW = 14.0f;
    const float btnW = std::max(28.0f, width - ledZoneW);
    const ImVec2 bMin = p0;
    const ImVec2 bMax(p0.x + btnW, p0.y + height);

    ImGui::InvisibleButton(id, ImVec2(width, height));
    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    bool changed = false;
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
        *enabled = !(*enabled);
        changed = true;
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const auto tf = Theme::fonts();
    const float r = 2.5f;

    const ImTextureID capTex = (held || *enabled) ? (btnPressedTex ? btnPressedTex : btnNormalTex) : btnNormalTex;
    const ImVec2 k0 = held ? ImVec2(bMin.x, bMin.y + 0.5f) : bMin;
    const ImVec2 k1 = held ? ImVec2(bMax.x, bMax.y + 0.5f) : bMax;

    if (capTex != static_cast<ImTextureID>(0)) {
        const ImU32 tint = hovered ? IM_COL32(255, 255, 255, 255) : IM_COL32(236, 236, 240, 255);
        drawNineSliceImage(dl, capTex, k0, k1, 6.0f, 5.0f, tint);
    } else {
        if (!held) {
            dl->AddRectFilled(ImVec2(bMin.x, bMin.y + 1.5f), ImVec2(bMax.x, bMax.y + 1.5f), IM_COL32(0, 0, 0, 125), r);
        }
        const ImU32 topC = *enabled ? (hovered ? IM_COL32(74, 74, 84, 255) : IM_COL32(64, 64, 73, 255))
                                    : (hovered ? IM_COL32(52, 52, 60, 255) : IM_COL32(42, 42, 49, 255));
        const ImU32 botC = *enabled ? IM_COL32(46, 46, 54, 255) : IM_COL32(30, 30, 36, 255);
        dl->AddRectFilledMultiColor(k0, k1, topC, topC, botC, botC);
        dl->AddLine(ImVec2(k0.x + 1.5f, k0.y + 1.0f), ImVec2(k1.x - 1.5f, k0.y + 1.0f),
                    IM_COL32(255, 255, 255, *enabled ? 48 : 24), 1.0f);
        dl->AddRect(k0, k1, IM_COL32(16, 16, 20, 240), r, 0, 1.0f);
    }

    // Centered crisp bold label
    if (label && *label) {
        ImFont* btnFont = tf.buttonBold ? tf.buttonBold : tf.knobLabel;
        if (btnFont) ImGui::PushFont(btnFont);
        const ImVec2 sz = ImGui::CalcTextSize(label);
        const float tx = std::floor(k0.x + (btnW - sz.x) * 0.5f);
        const float ty = std::floor(k0.y + (height - sz.y) * 0.5f);
        dl->AddText(ImVec2(tx, ty + 1.0f), IM_COL32(0, 0, 0, 175), label);
        dl->AddText(ImVec2(tx, ty),
                    *enabled ? IM_COL32(246, 246, 252, 255) : IM_COL32(182, 182, 192, 235), label);
        if (btnFont) ImGui::PopFont();
    }

    // Adjacent recessed round hardware LED (SSL style)
    const ImVec2 ledC(bMax.x + 7.5f, p0.y + height * 0.5f);
    dl->AddCircleFilled(ledC, 3.8f, IM_COL32(12, 12, 15, 255), 14);
    if (*enabled) {
        dl->AddCircleFilled(ledC, 5.2f, (ledOnColor & 0x00FFFFFFu) | 0x40000000u, 14);
        dl->AddCircleFilled(ledC, 2.8f, ledOnColor, 14);
        dl->AddCircleFilled(ImVec2(ledC.x - 0.7f, ledC.y - 0.7f), 1.0f, IM_COL32(255, 255, 255, 130), 8);
    } else {
        dl->AddCircleFilled(ledC, 2.6f, IM_COL32(34, 34, 40, 255), 14);
    }
    dl->AddCircle(ledC, 3.6f, IM_COL32(72, 72, 82, 180), 14, 0.8f);

    return changed;
}

} // namespace cellular48

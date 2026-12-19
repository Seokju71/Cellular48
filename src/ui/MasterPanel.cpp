#include "MasterPanel.hpp"

#include "HardwareWidgets.hpp"
#include "Theme.hpp"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace cellular48 {

MasterPanel::MasterPanel() {
    for (int b = 0; b < kNumBuses; ++b) {
        m_busPeakDb[b] = -60.0f;
    }
}

float MasterPanel::linearToDb(float lin) noexcept {
    if (lin <= 1e-6f) return -60.0f;
    return std::max(-60.0f, 20.0f * std::log10(lin));
}

float MasterPanel::dbToLinear(float db) noexcept {
    if (db <= -60.0f) return 0.0f;
    return std::pow(10.0f, db / 20.0f);
}

void MasterPanel::resetPeakHold() {
    m_peakHoldDb = m_displayPeakDb;
    m_peakHoldTimer = 0.0f;
    m_peakHoldDbL = m_displayPeakDbL;
    m_peakHoldDbR = m_displayPeakDbR;
    m_peakHoldTimerL = 0.0f;
    m_peakHoldTimerR = 0.0f;
}

void MasterPanel::resetLufs() {
    m_masterBlocks.clear();
    m_masterBlocksTotalFrames = 0;
    m_lufsMomentary = -70.0f;
    m_lufsShort = -70.0f;
    m_rmsDb = -60.0f;
    m_crestDb = 0.0f;
    m_lufsAutoHeld = false;
    m_silenceTimer = 0.0f;
}

float MasterPanel::busPeakDb(int bus) const noexcept {
    if (bus < 0 || bus >= kNumBuses) return -60.0f;
    return m_busPeakDb[bus];
}

void MasterPanel::ingestSnapshot(const MeterSnapshot& snap) {
    if (snap.sampleRate > 0) m_sampleRate = snap.sampleRate;
    m_lastSamplePosition = snap.samplePosition;

    const float blockSec = (m_sampleRate > 0)
                               ? (static_cast<float>(snap.numFrames) / static_cast<float>(m_sampleRate))
                               : 0.01f;

    // 1. Master Sample Peak (instant attack) & 3-second Peak Hold (Mono max + Stereo L/R)
    const float peakDb = linearToDb(snap.masterSamplePeak);
    if (peakDb >= m_displayPeakDb) {
        m_displayPeakDb = peakDb;
    }
    if (peakDb >= m_peakHoldDb) {
        m_peakHoldDb = peakDb;
        m_peakHoldTimer = 3.0f;
    }

    const float rawL = (snap.masterSamplePeakL > 0.0f || snap.masterSamplePeakR > 0.0f)
                           ? snap.masterSamplePeakL
                           : snap.masterSamplePeak;
    const float rawR = (snap.masterSamplePeakL > 0.0f || snap.masterSamplePeakR > 0.0f)
                           ? snap.masterSamplePeakR
                           : snap.masterSamplePeak;
    const float peakDbL = linearToDb(rawL);
    const float peakDbR = linearToDb(rawR);
    if (peakDbL >= m_displayPeakDbL) m_displayPeakDbL = peakDbL;
    if (peakDbR >= m_displayPeakDbR) m_displayPeakDbR = peakDbR;
    if (peakDbL >= m_peakHoldDbL) { m_peakHoldDbL = peakDbL; m_peakHoldTimerL = 3.0f; }
    if (peakDbR >= m_peakHoldDbR) { m_peakHoldDbR = peakDbR; m_peakHoldTimerR = 3.0f; }

    // Track silence for 2-second Drum LUFS auto-hold (§2.2.3)
    if (snap.masterSamplePeak > 1e-5f) {
        m_silenceTimer = 0.0f;
        m_lufsAutoHeld = false;
    } else {
        m_silenceTimer += blockSec;
        if (m_silenceTimer >= 2.0f) {
            m_lufsAutoHeld = true;
        }
    }

    // 2. Push block into sliding 1.0s window for RMS (300ms) + Drum LUFS (400ms & 1s)
    if (!m_lufsAutoHeld && snap.numFrames > 0) {
        m_masterBlocks.push_back({snap.numFrames, snap.masterSumSquares, snap.masterKWeightedSumSquares});
        m_masterBlocksTotalFrames += snap.numFrames;
        const uint32_t maxFrames = m_sampleRate; // 1.0 second window
        while (m_masterBlocksTotalFrames > maxFrames && m_masterBlocks.size() > 1) {
            m_masterBlocksTotalFrames -= m_masterBlocks.front().frames;
            m_masterBlocks.pop_front();
        }
        recomputeWindowedMeters();
    }

    // 3. Clipper Gain Reduction (linear ratio -> dB on UI thread!)
    if (snap.clipMinGainRatio < 0.9999f && snap.clipMinGainRatio > 1e-6f) {
        const float gr = 20.0f * std::log10(snap.clipMinGainRatio);
        if (gr < m_clipGrDb) m_clipGrDb = gr;
    }

    // 4. Limiter Indicator (minimum 500ms hold)
    if (snap.limiterActive) {
        m_limiterHoldTimer = 0.55f;
        ++m_limiterTriggerCount;
    }

    // 5. Bus 1..8 mini meters
    for (int b = 0; b < kNumBuses; ++b) {
        const float bDb = linearToDb(snap.busSamplePeak[b]);
        if (bDb >= m_busPeakDb[b]) {
            m_busPeakDb[b] = bDb;
        }
    }

    // 6. Selected Cell Meter (reset immediately if cell changed!)
    if (snap.selectedCellIndex != m_lastSelectedCell) {
        m_lastSelectedCell = snap.selectedCellIndex;
        m_cellBlocks.clear();
        m_cellBlocksTotalFrames = 0;
        m_selCellPeakDb = -60.0f;
        m_selCellLufsMomentary = -70.0f;
    }
    if (snap.selectedCellIndex >= 0 && snap.numFrames > 0) {
        const float cPeakDb = linearToDb(snap.selectedCellPeak);
        if (cPeakDb >= m_selCellPeakDb) m_selCellPeakDb = cPeakDb;

        m_cellBlocks.push_back({snap.numFrames, 0.0f, snap.selectedCellKWeightedSumSquares});
        m_cellBlocksTotalFrames += snap.numFrames;
        const uint32_t maxCellFrames = static_cast<uint32_t>(m_sampleRate * 0.4); // 400ms Momentary
        while (m_cellBlocksTotalFrames > maxCellFrames && m_cellBlocks.size() > 1) {
            m_cellBlocksTotalFrames -= m_cellBlocks.front().frames;
            m_cellBlocks.pop_front();
        }

        double kSum = 0.0;
        uint32_t frames = 0;
        for (const auto& blk : m_cellBlocks) {
            kSum += static_cast<double>(blk.kSumSq);
            frames += blk.frames;
        }
        if (frames > 0 && kSum > 1e-12) {
            const float lufs = -0.691f + 10.0f * std::log10(static_cast<float>(kSum / static_cast<double>(frames)));
            m_selCellLufsMomentary = std::max(-70.0f, lufs);
        } else {
            m_selCellLufsMomentary = -70.0f;
        }
    }
}

void MasterPanel::recomputeWindowedMeters() {
    const uint32_t rmsWinFrames = static_cast<uint32_t>(m_sampleRate * 0.300);
    const uint32_t momWinFrames = static_cast<uint32_t>(m_sampleRate * 0.400);
    const uint32_t shortWinFrames = m_sampleRate; // 1.0s

    double rmsSum = 0.0;
    uint32_t rmsN = 0;
    double momKSum = 0.0;
    uint32_t momN = 0;
    double shortKSum = 0.0;
    uint32_t shortN = 0;

    // Traverse newest -> oldest
    for (auto it = m_masterBlocks.rbegin(); it != m_masterBlocks.rend(); ++it) {
        if (rmsN < rmsWinFrames) {
            rmsSum += static_cast<double>(it->sumSq);
            rmsN += it->frames;
        }
        if (momN < momWinFrames) {
            momKSum += static_cast<double>(it->kSumSq);
            momN += it->frames;
        }
        if (shortN < shortWinFrames) {
            shortKSum += static_cast<double>(it->kSumSq);
            shortN += it->frames;
        }
    }

    if (rmsN > 0 && rmsSum > 1e-12) {
        m_rmsDb = std::max(-60.0f, 10.0f * std::log10(static_cast<float>(rmsSum / static_cast<double>(rmsN))));
    } else {
        m_rmsDb = -60.0f;
    }

    // BS.1770 Drum LUFS = -0.691 + 10 * log10(mean K-weighted stereo sum of squares)
    // Absolute gate at -70 LUFS, NO relative gate, silence included!
    if (momN > 0 && momKSum > 1e-12) {
        const float lufs = -0.691f + 10.0f * std::log10(static_cast<float>(momKSum / static_cast<double>(momN)));
        m_lufsMomentary = (lufs < -70.0f) ? -70.0f : lufs;
    } else {
        m_lufsMomentary = -70.0f;
    }

    if (shortN > 0 && shortKSum > 1e-12) {
        const float lufs = -0.691f + 10.0f * std::log10(static_cast<float>(shortKSum / static_cast<double>(shortN)));
        m_lufsShort = (lufs < -70.0f) ? -70.0f : lufs;
    } else {
        m_lufsShort = -70.0f;
    }

    m_crestDb = std::max(0.0f, m_displayPeakDb - m_rmsDb);
}

void MasterPanel::advanceUiTime(float dtSeconds) {
    const float dt = std::max(0.001f, std::min(0.1f, dtSeconds));

    // Smooth Peak release (~28 dB/sec -> ~2s full scale, ~400ms for typical 12dB drop)
    const float releaseDb = 28.0f * dt;
    m_displayPeakDb = std::max(-60.0f, m_displayPeakDb - releaseDb);
    m_displayPeakDbL = std::max(-60.0f, m_displayPeakDbL - releaseDb);
    m_displayPeakDbR = std::max(-60.0f, m_displayPeakDbR - releaseDb);
    m_selCellPeakDb = std::max(-60.0f, m_selCellPeakDb - releaseDb);
    for (int b = 0; b < kNumBuses; ++b) {
        m_busPeakDb[b] = std::max(-60.0f, m_busPeakDb[b] - releaseDb);
    }

    // Peak hold 3s decay
    if (m_peakHoldTimer > 0.0f) {
        m_peakHoldTimer -= dt;
        if (m_peakHoldTimer <= 0.0f) {
            m_peakHoldTimer = 0.0f;
            m_peakHoldDb = m_displayPeakDb;
        }
    }
    if (m_peakHoldTimerL > 0.0f) {
        m_peakHoldTimerL -= dt;
        if (m_peakHoldTimerL <= 0.0f) {
            m_peakHoldTimerL = 0.0f;
            m_peakHoldDbL = m_displayPeakDbL;
        }
    }
    if (m_peakHoldTimerR > 0.0f) {
        m_peakHoldTimerR -= dt;
        if (m_peakHoldTimerR <= 0.0f) {
            m_peakHoldTimerR = 0.0f;
            m_peakHoldDbR = m_displayPeakDbR;
        }
    }

    // Clip GR smooth decay back to 0 dB
    if (m_clipGrDb < 0.0f) {
        m_clipGrDb = std::min(0.0f, m_clipGrDb + 18.0f * dt);
    }

    // Limiter indicator 500ms+ hold timer
    if (m_limiterHoldTimer > 0.0f) {
        m_limiterHoldTimer = std::max(0.0f, m_limiterHoldTimer - dt);
    }
}

void MasterPanel::drawVerticalMeterBar(const char* /*id*/, float dbValue, float minDb, float maxDb, float width, float height) {
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + width, p0.y + height);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const auto& c = Theme::colors();

    dl->AddRectFilled(p0, p1, IM_COL32(18, 20, 25, 255), 2.0f);

    const float norm = std::max(0.0f, std::min(1.0f, (dbValue - minDb) / (maxDb - minDb)));
    const float fillH = height * norm;
    if (fillH > 0.5f) {
        ImVec4 col = c.meterSafe;
        if (dbValue >= 0.0f)       col = c.meterDanger;
        else if (dbValue >= -3.0f) col = c.meterClipper;
        else if (dbValue >= -12.0f) col = c.meterCaution;

        dl->AddRectFilled(
            ImVec2(p0.x + 1.0f, p1.y - fillH),
            ImVec2(p1.x - 1.0f, p1.y - 1.0f),
            ImGui::ColorConvertFloat4ToU32(col),
            1.5f);
    }

    dl->AddRect(p0, p1, IM_COL32(55, 62, 74, 255), 2.0f);
    ImGui::Dummy(ImVec2(width, height));
}

void MasterPanel::drawStereoSegmentedMeter(float dbL,
                                           float dbR,
                                           float holdDbL,
                                           float holdDbR,
                                           float width,
                                           float height) {
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const auto tf = Theme::fonts();

    const float scaleW = 19.0f;
    const float barGap = 3.0f;
    const float barW = std::max(8.0f, (width - scaleW - barGap - 2.0f) * 0.5f);
    const float labelH = 13.0f;
    const float meterH = std::max(60.0f, height - labelH);

    // SSL E-Channel inspired 16-segment logarithmic dB thresholds (top = 0 dB, bottom = -50 dB)
    static constexpr int kSegs = 16;
    static constexpr float kSegDb[kSegs] = {
        0.0f, -1.5f, -3.0f, -5.0f, -7.0f, -9.0f, -12.0f, -15.0f,
        -18.0f, -21.0f, -25.0f, -29.0f, -34.0f, -39.0f, -45.0f, -52.0f
    };

    const float segGap = 1.5f;
    const float segH = (meterH - 4.0f - segGap * (kSegs - 1)) / static_cast<float>(kSegs);

    auto drawColumn = [&](float colX, float curDb, float holdDb, const char* chLbl) {
        const ImVec2 cMin(colX, p0.y);
        const ImVec2 cMax(colX + barW, p0.y + meterH);
        dl->AddRectFilled(cMin, cMax, IM_COL32(14, 14, 17, 255), 2.0f);
        dl->AddRect(cMin, cMax, IM_COL32(52, 52, 60, 220), 2.0f);

        int holdIdx = -1;
        if (holdDb > -52.0f) {
            for (int s = 0; s < kSegs; ++s) {
                if (holdDb >= kSegDb[s]) {
                    holdIdx = s;
                    break;
                }
            }
        }

        for (int s = 0; s < kSegs; ++s) {
            const float sy0 = p0.y + 2.0f + static_cast<float>(s) * (segH + segGap);
            const float sy1 = sy0 + segH;
            const bool lit = (curDb >= kSegDb[s]) || (s == holdIdx);

            // SSL console LED colors: Red (>= -1.5), Amber/Orange (-3..-7), Green (<= -9)
            ImU32 colLit, colOff;
            if (s <= 1) {
                colLit = IM_COL32(236, 72, 64, 255);
                colOff = IM_COL32(58, 26, 26, 255);
            } else if (s <= 4) {
                colLit = IM_COL32(255, 168, 86, 255);
                colOff = IM_COL32(60, 44, 26, 255);
            } else {
                colLit = IM_COL32(102, 212, 118, 255);
                colOff = IM_COL32(30, 48, 34, 255);
            }
            dl->AddRectFilled(ImVec2(colX + 1.5f, sy0), ImVec2(colX + barW - 1.5f, sy1),
                              lit ? colLit : colOff, 1.0f);
        }

        if (tf.knobLabel) ImGui::PushFont(tf.knobLabel);
        const ImVec2 lsz = ImGui::CalcTextSize(chLbl);
        dl->AddText(ImVec2(colX + (barW - lsz.x) * 0.5f, p0.y + meterH + 2.0f),
                    IM_COL32(180, 180, 190, 230), chLbl);
        if (tf.knobLabel) ImGui::PopFont();
    };

    // Left dB scale ticks (0, 6, 12, 20, 30, 45)
    if (tf.knobValue) ImGui::PushFont(tf.knobValue);
    struct TickMark { int seg; const char* txt; };
    static constexpr TickMark kTicks[] = {
        {0, "0"}, {3, "5"}, {6, "12"}, {9, "20"}, {12, "34"}, {14, "45"}
    };
    for (const auto& tk : kTicks) {
        const float sy = p0.y + 2.0f + static_cast<float>(tk.seg) * (segH + segGap) + (segH - ImGui::GetTextLineHeight()) * 0.5f;
        const ImVec2 tsz = ImGui::CalcTextSize(tk.txt);
        dl->AddText(ImVec2(p0.x + scaleW - tsz.x - 3.0f, sy), IM_COL32(150, 150, 162, 215), tk.txt);
    }
    if (tf.knobValue) ImGui::PopFont();

    const float colLX = p0.x + scaleW;
    const float colRX = colLX + barW + barGap;
    drawColumn(colLX, dbL, holdDbL, "L");
    drawColumn(colRX, dbR, holdDbR, "R");

    ImGui::Dummy(ImVec2(width, height));
}

void MasterPanel::render(DrumEngine& engine, int selectedCellIndex, const std::string& selectedCellLabel, float height) {
    engine.setSelectedCellForMeter(selectedCellIndex);

    // Advance UI ballistics and drain all queued MeterSnapshots from Audio thread
    advanceUiTime(ImGui::GetIO().DeltaTime);
    MeterSnapshot snap{};
    while (engine.popMeterSnapshot(snap)) {
        ingestSnapshot(snap);
    }

    const auto& c = Theme::colors();
    const auto tf = Theme::fonts();

    ImGui::BeginChild("MasterRightPanel", ImVec2(kPanelWidth, height), true, ImGuiWindowFlags_NoScrollWithMouse);
    const ImVec2 panelMin = ImGui::GetWindowPos();
    HardwareWidgets::drawTopHighlight(ImGui::GetWindowDrawList(), panelMin, kPanelWidth, 6.0f, 0.08f);

    if (tf.caption) ImGui::PushFont(tf.caption);
    ImGui::TextColored(c.textSecondary, "MASTER");
    ImGui::SameLine();
    if (m_limiterHoldTimer > 0.0f) {
        ImGui::TextColored(c.meterDanger, "[LIMIT]");
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Safety Limiter active (-0.3 dBFS). Lower Master Gain or cell levels.");
        }
    } else {
        ImGui::TextDisabled("[SAFE]");
    }
    if (tf.caption) ImGui::PopFont();
    ImGui::Separator();

    // 1. Vertical 3-Bar Meter: Peak | RMS | Drum LUFS
    const float barW = 14.0f;
    const float barH = 82.0f;
    ImGui::BeginGroup();
    drawVerticalMeterBar("PkBar", m_displayPeakDb, -60.0f, 3.0f, barW, barH);
    ImGui::SameLine(0.0f, 5.0f);
    drawVerticalMeterBar("RmsBar", m_rmsDb, -60.0f, 3.0f, barW, barH);
    ImGui::SameLine(0.0f, 5.0f);
    drawVerticalMeterBar("LufsBar", m_lufsMomentary, -60.0f, 0.0f, barW, barH);
    if (tf.caption) ImGui::PushFont(tf.caption);
    ImGui::TextColored(c.textSecondary, "PK RM LU");
    if (tf.caption) ImGui::PopFont();
    ImGui::EndGroup();

    ImGui::SameLine(0.0f, 7.0f);
    ImGui::BeginGroup();
    if (tf.mono) ImGui::PushFont(tf.mono);
    ImGui::Text("Pk:%+.1f", m_displayPeakDb);
    char hdBuf[24];
    std::snprintf(hdBuf, sizeof(hdBuf), "Hd:%+.1f", m_peakHoldDb);
    if (ImGui::Selectable(hdBuf, false, 0, ImVec2(72.0f, 0.0f))) {
        resetPeakHold();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Peak Hold (3s). Click to reset.");
    ImGui::Text("RM:%.1f", m_rmsDb);
    ImGui::Text("Cr:%.1f", m_crestDb);
    ImGui::TextColored(m_clipGrDb < -0.1f ? c.accentOrange : c.textSecondary, "GR:%.1f", m_clipGrDb);
    if (tf.mono) ImGui::PopFont();
    ImGui::EndGroup();

    // Drum LUFS readout + manual reset
    if (tf.mono) ImGui::PushFont(tf.mono);
    ImGui::Text("LU M:%.1f S:%.1f", m_lufsMomentary, m_lufsShort);
    if (tf.mono) ImGui::PopFont();
    if (ImGui::IsItemClicked()) resetLufs();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Drum LUFS (400ms / 1s). Click to reset.");

    ImGui::Separator();

    // 2. Master Gain Large Circular Knob (64px)
    float masterDb = linearToDb(engine.getUiMasterGain());
    char mgTxt[24];
    std::snprintf(mgTxt, sizeof(mgTxt), "%+.1f dB", masterDb);
    ImGui::SetCursorPosX((kPanelWidth - 74.0f) * 0.5f);
    if (HardwareWidgets::knob("##MasterGainKnob", "MASTER GAIN", &masterDb, -60.0f, 12.0f, 0.0f,
                              KnobSize::Large, mgTxt, false)) {
        engine.setMasterGain(dbToLinear(masterDb));
    }

    ImGui::Separator();

    // 3. Soft Clipper (ON/OFF + Medium Drive Knob + Small Thresh Knob)
    MasterSectionParams mp = engine.getUiMasterSectionParams();
    bool mpChanged = false;
    bool limiterToggled = false;

    if (ImGui::Checkbox("CLIPPER", &mp.clipperEnabled)) mpChanged = true;
    ImGui::BeginDisabled(!mp.clipperEnabled);
    char drvTxt[24], thrTxt[24];
    std::snprintf(drvTxt, sizeof(drvTxt), "%+.1f dB", mp.clipperDriveDb);
    std::snprintf(thrTxt, sizeof(thrTxt), "%.1f dB", mp.clipperThresholdDb);
    if (HardwareWidgets::knob("##ClipDriveKnob", "DRIVE", &mp.clipperDriveDb, -12.0f, 12.0f, 0.0f,
                              KnobSize::Medium, drvTxt, true)) {
        mpChanged = true;
    }
    ImGui::SameLine(0.0f, 8.0f);
    if (HardwareWidgets::knob("##ClipThreshKnob", "THRESH", &mp.clipperThresholdDb, -6.0f, 0.0f, -1.0f,
                              KnobSize::Small, thrTxt, false)) {
        mpChanged = true;
    }
    ImGui::EndDisabled();

    ImGui::Separator();

    // 4. Safety Limiter (ON/OFF + Fixed -0.3 / Auto label)
    if (ImGui::Checkbox("LIMITER", &mp.limiterEnabled)) {
        mpChanged = true;
        limiterToggled = true;
    }
    if (tf.caption) ImGui::PushFont(tf.caption);
    ImGui::SameLine();
    ImGui::TextColored(c.textSecondary, "-0.3 / Auto");
    if (tf.caption) ImGui::PopFont();

    if (mpChanged) {
        engine.setMasterSectionParams(mp);
        if (limiterToggled && m_onLatencyChanged) {
            m_onLatencyChanged();
        }
    }

    ImGui::Separator();

    // 5. Bus 1~8 Mini Meters (collapsible, collapsed by default)
    if (ImGui::CollapsingHeader("BUSES 1-8")) {
        for (int b = 0; b < kNumBuses; ++b) {
            const float norm = std::max(0.0f, std::min(1.0f, (m_busPeakDb[b] + 60.0f) / 60.0f));
            char overlay[24];
            std::snprintf(overlay, sizeof(overlay), "B%d %.0f", b + 1, m_busPeakDb[b]);
            ImGui::ProgressBar(norm, ImVec2(-1.0f, 11.0f), overlay);
        }
    }

    // 6. Selected Cell Meter
    if (selectedCellIndex >= 0) {
        if (tf.caption) ImGui::PushFont(tf.caption);
        ImGui::TextColored(c.textSecondary, "SELECTED: %s", selectedCellLabel.c_str());
        if (tf.caption) ImGui::PopFont();
        if (tf.mono) ImGui::PushFont(tf.mono);
        ImGui::Text("Pk:%.1f LU:%.1f", m_selCellPeakDb, m_selCellLufsMomentary);
        if (tf.mono) ImGui::PopFont();
    }

    ImGui::EndChild();
}

void MasterPanel::renderCompact(DrumEngine& engine,
                                int selectedCellIndex,
                                const std::string& /*selectedCellLabel*/,
                                float width,
                                float height,
                                ImTextureID noiseTex,
                                const SkinTextures* skin) {
    engine.setSelectedCellForMeter(selectedCellIndex);

    advanceUiTime(ImGui::GetIO().DeltaTime);
    MeterSnapshot snap{};
    while (engine.popMeterSnapshot(snap)) {
        ingestSnapshot(snap);
    }

    const auto& c = Theme::colors();
    const auto tf = Theme::fonts();

    const ImVec2 modMin = ImGui::GetCursorScreenPos();
    const ImVec2 modMax(modMin.x + width, modMin.y + height);

    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::BeginChild("MasterCompactModule", ImVec2(width, height), false,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool hasChassis = (skin && skin->chassis != static_cast<ImTextureID>(0));
    const float kHeaderH = hasChassis ? 18.0f : 20.0f;
    if (!hasChassis) {
        HardwareWidgets::drawBeveledModule(dl, modMin, modMax, "MASTER", noiseTex, kHeaderH);
    } else {
        // Draw crisp title directly inside the chassis's dark top title bar strip
        if (tf.caption) ImGui::PushFont(tf.caption);
        const ImVec2 tsz = ImGui::CalcTextSize("MASTER");
        dl->AddText(ImVec2(modMin.x + 8.0f, modMin.y + (kHeaderH - tsz.y) * 0.5f),
                    IM_COL32(215, 215, 222, 235), "MASTER");
        if (tf.caption) ImGui::PopFont();
    }

    // Status pill right-aligned in header
    {
        if (tf.caption) ImGui::PushFont(tf.caption);
        const char* statusTxt = (m_limiterHoldTimer > 0.0f) ? "[LIMIT]" : "[SAFE]";
        const ImVec2 sz = ImGui::CalcTextSize(statusTxt);
        dl->AddText(ImVec2(modMax.x - sz.x - 8.0f, modMin.y + (kHeaderH - sz.y) * 0.5f),
                    ImGui::ColorConvertFloat4ToU32(m_limiterHoldTimer > 0.0f ? c.meterDanger : c.textSecondary),
                    statusTxt);
        if (tf.caption) ImGui::PopFont();
    }

    const float pad = 6.0f;
    const float contentY = kHeaderH + 6.0f;
    const float meterColW = hasChassis ? 52.0f : 58.0f;
    const float leftColW = std::max(140.0f, width - meterColW - pad * 2.5f);
    const bool tallRack = (height >= 260.0f);
    const ImTextureID btnN = skin ? skin->btnNormal : static_cast<ImTextureID>(0);
    const ImTextureID btnP = skin ? skin->btnPressed : static_cast<ImTextureID>(0);

    // Left Column: Master Knobs + SSL CLIP/LIMIT buttons + Studio Readouts + Bus 1-8 LED strip
    ImGui::SetCursorPos(ImVec2(pad, contentY));
    ImGui::BeginGroup();
    {
        float masterDb = linearToDb(engine.getUiMasterGain());
        char mgTxt[20];
        std::snprintf(mgTxt, sizeof(mgTxt), "%+.1f", masterDb);

        MasterSectionParams mp = engine.getUiMasterSectionParams();
        bool mpChanged = false;
        bool limiterToggled = false;
        char drvTxt[20], thrTxt[20];
        std::snprintf(drvTxt, sizeof(drvTxt), "%+.1f", mp.clipperDriveDb);
        std::snprintf(thrTxt, sizeof(thrTxt), "%.1f", mp.clipperThresholdDb);

        if (tallRack) {
            // Full-Height Master Rack Layout (230 x 305 px on 872x620 chassis)
            ImGui::SetCursorPos(ImVec2(pad + 4.0f, contentY + 8.0f));
            if (HardwareWidgets::knob("##MasterGainCmp", "MASTER", &masterDb, -60.0f, 12.0f, 0.0f,
                                      KnobSize::Tiny, mgTxt, false)) {
                engine.setMasterGain(dbToLinear(masterDb));
            }
            ImGui::SameLine(0.0f, 8.0f);
            ImGui::BeginDisabled(!mp.clipperEnabled);
            if (HardwareWidgets::knob("##ClipDrvCmp", "DRIVE", &mp.clipperDriveDb, -12.0f, 12.0f, 0.0f,
                                      KnobSize::Tiny, drvTxt, true)) {
                mpChanged = true;
            }
            ImGui::SameLine(0.0f, 8.0f);
            if (HardwareWidgets::knob("##ClipThrCmp", "THRESH", &mp.clipperThresholdDb, -6.0f, 0.0f, -1.0f,
                                      KnobSize::Tiny, thrTxt, false)) {
                mpChanged = true;
            }
            ImGui::EndDisabled();

            // Row 2: 9-slice skinned CLIP & LIMIT hardware push buttons with SSL LEDs
            ImGui::SetCursorPos(ImVec2(pad + 4.0f, contentY + 92.0f));
            if (HardwareWidgets::hardwareToggleButton("##ClipBtn", "CLIP", &mp.clipperEnabled, 70.0f, 22.0f,
                                                      IM_COL32(255, 162, 94, 255), btnN, btnP)) {
                mpChanged = true;
            }
            ImGui::SameLine(0.0f, 8.0f);
            if (HardwareWidgets::hardwareToggleButton("##LimBtn", "LIMIT", &mp.limiterEnabled, 74.0f, 22.0f,
                                                      IM_COL32(102, 212, 118, 255), btnN, btnP)) {
                mpChanged = true;
                limiterToggled = true;
            }

            if (mpChanged) {
                engine.setMasterSectionParams(mp);
                if (limiterToggled && m_onLatencyChanged) {
                    m_onLatencyChanged();
                }
            }

            // Row 3: Original Monospace Readouts (Peak / Hold / GR + LUFS / Crest)
            if (tf.mono) ImGui::PushFont(tf.mono);
            ImGui::SetCursorPos(ImVec2(pad + 4.0f, contentY + 134.0f));
            ImGui::Text("Pk:%+.1f", m_displayPeakDb);
            ImGui::SameLine(0.0f, 4.0f);
            char hdBuf[20];
            std::snprintf(hdBuf, sizeof(hdBuf), "Hd:%+.1f", m_peakHoldDb);
            if (ImGui::Selectable(hdBuf, false, 0, ImVec2(50.0f, 0.0f))) {
                resetPeakHold();
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Peak Hold (3s). Click to reset.");
            ImGui::SameLine(0.0f, 4.0f);
            ImGui::TextColored(m_clipGrDb < -0.1f ? c.accentOrange : c.textSecondary, "GR:%.1f", m_clipGrDb);

            ImGui::SetCursorPos(ImVec2(pad + 4.0f, contentY + 154.0f));
            ImGui::Text("LU:%.1f/%.1f Cr:%.1f", m_lufsMomentary, m_lufsShort, m_crestDb);
            if (ImGui::IsItemClicked()) resetLufs();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Drum LUFS (M/S) & Crest. Click to reset.");
            if (tf.mono) ImGui::PopFont();

            // Row 4: Bus 1-8 Mini LED Strip cleanly positioned below readouts
            ImGui::SetCursorPos(ImVec2(pad + 2.0f, contentY + 188.0f));
        } else {
            // Legacy Compact Layout (for shorter heights)
            if (HardwareWidgets::knob("##MasterGainCmp", "MASTER", &masterDb, -60.0f, 12.0f, 0.0f,
                                      KnobSize::Small, mgTxt, false)) {
                engine.setMasterGain(dbToLinear(masterDb));
            }
            ImGui::SameLine(0.0f, 5.0f);
            ImGui::BeginDisabled(!mp.clipperEnabled);
            if (HardwareWidgets::knob("##ClipDrvCmp", "DRIVE", &mp.clipperDriveDb, -12.0f, 12.0f, 0.0f,
                                      KnobSize::Tiny, drvTxt, true)) {
                mpChanged = true;
            }
            ImGui::SameLine(0.0f, 5.0f);
            if (HardwareWidgets::knob("##ClipThrCmp", "THRESH", &mp.clipperThresholdDb, -6.0f, 0.0f, -1.0f,
                                      KnobSize::Tiny, thrTxt, false)) {
                mpChanged = true;
            }
            ImGui::EndDisabled();

            if (HardwareWidgets::hardwareToggleButton("##ClipBtn", "CLIP", &mp.clipperEnabled, 68.0f, 18.0f,
                                                      IM_COL32(255, 162, 94, 255))) {
                mpChanged = true;
            }
            ImGui::SameLine(0.0f, 10.0f);
            if (HardwareWidgets::hardwareToggleButton("##LimBtn", "LIMIT", &mp.limiterEnabled, 74.0f, 18.0f,
                                                      IM_COL32(102, 212, 118, 255))) {
                mpChanged = true;
                limiterToggled = true;
            }

            if (mpChanged) {
                engine.setMasterSectionParams(mp);
                if (limiterToggled && m_onLatencyChanged) {
                    m_onLatencyChanged();
                }
            }

            if (tf.mono) ImGui::PushFont(tf.mono);
            ImGui::Text("Pk:%+.1f", m_displayPeakDb);
            ImGui::SameLine(0.0f, 4.0f);
            char hdBuf[20];
            std::snprintf(hdBuf, sizeof(hdBuf), "Hd:%+.1f", m_peakHoldDb);
            if (ImGui::Selectable(hdBuf, false, 0, ImVec2(52.0f, 0.0f))) {
                resetPeakHold();
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Peak Hold (3s). Click to reset.");
            ImGui::SameLine(0.0f, 4.0f);
            ImGui::TextColored(m_clipGrDb < -0.1f ? c.accentOrange : c.textSecondary, "GR:%.1f", m_clipGrDb);

            ImGui::Text("LU:%.1f/%.1f Cr:%.1f", m_lufsMomentary, m_lufsShort, m_crestDb);
            if (ImGui::IsItemClicked()) resetLufs();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Drum LUFS (M/S) & Crest. Click to reset.");
            if (tf.mono) ImGui::PopFont();
        }

        // Ultra-minimal Bus 1-8 mini LED strip
        const ImVec2 busP0 = ImGui::GetCursorScreenPos();
        const float busGap = 2.5f;
        const float busW = (leftColW - busGap * 7.0f) / 8.0f;
        const float busH = 12.0f;
        for (int b = 0; b < kNumBuses; ++b) {
            const float bx0 = busP0.x + static_cast<float>(b) * (busW + busGap);
            const ImVec2 bMin(bx0, busP0.y + 1.0f);
            const ImVec2 bMax(bx0 + busW, busP0.y + 1.0f + busH);
            dl->AddRectFilled(bMin, bMax, IM_COL32(14, 14, 17, 255), 1.5f);
            const float norm = std::max(0.0f, std::min(1.0f, (m_busPeakDb[b] + 60.0f) / 60.0f));
            if (norm > 0.02f) {
                const float fw = (busW - 2.0f) * norm;
                dl->AddRectFilled(ImVec2(bMin.x + 1.0f, bMin.y + 1.0f),
                                  ImVec2(bMin.x + 1.0f + fw, bMax.y - 1.0f),
                                  ImGui::ColorConvertFloat4ToU32(m_busPeakDb[b] >= -3.0f ? c.meterDanger : c.accentOrange),
                                  1.0f);
            }
            dl->AddRect(bMin, bMax, IM_COL32(60, 60, 68, 220), 1.5f);
            if (tf.caption) ImGui::PushFont(tf.caption);
            char bLbl[8];
            std::snprintf(bLbl, sizeof(bLbl), "%d", b + 1);
            const ImVec2 tsz = ImGui::CalcTextSize(bLbl);
            dl->AddText(ImVec2(bMin.x + (busW - tsz.x) * 0.5f, bMin.y + (busH - tsz.y) * 0.5f - 0.5f),
                        IM_COL32(195, 195, 205, 215), bLbl);
            if (tf.caption) ImGui::PopFont();
        }
        ImGui::Dummy(ImVec2(leftColW, busH + 3.0f));
    }
    ImGui::EndGroup();

    // Right Column: Full-Height SSL-style Stereo L / R 16-Segment LED Peak Meter + dB scale
    ImGui::SetCursorPos(ImVec2(width - meterColW - pad, contentY));
    drawStereoSegmentedMeter(m_displayPeakDbL, m_displayPeakDbR, m_peakHoldDbL, m_peakHoldDbR,
                             meterColW, std::max(100.0f, height - contentY - 8.0f));

    ImGui::EndChild();
}

void MasterPanel::renderMasterModule(DrumEngine& engine,
                                     int selectedCellIndex,
                                     const std::string& /*selectedCellLabel*/,
                                     float width,
                                     float height,
                                     ImTextureID noiseTex,
                                     const SkinTextures* skin) {
    engine.setSelectedCellForMeter(selectedCellIndex);

    advanceUiTime(ImGui::GetIO().DeltaTime);
    MeterSnapshot snap{};
    while (engine.popMeterSnapshot(snap)) {
        ingestSnapshot(snap);
    }

    const auto& c = Theme::colors();
    const auto tf = Theme::fonts();

    const ImVec2 modMin = ImGui::GetCursorScreenPos();
    const ImVec2 modMax(modMin.x + width, modMin.y + height);

    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::BeginChild("MasterHorizModule", ImVec2(width, height), false,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool hasChassis = (skin && skin->chassis != static_cast<ImTextureID>(0));
    const float kHeaderH = 21.0f;
    if (!hasChassis) {
        HardwareWidgets::drawBeveledModule(dl, modMin, modMax, "MASTER", noiseTex, kHeaderH);
    } else {
        if (tf.caption) ImGui::PushFont(tf.caption);
        const ImVec2 tsz = ImGui::CalcTextSize("MASTER");
        const float tx = std::floor(modMin.x + (width - tsz.x) * 0.5f);
        const float ty = std::floor(modMin.y + (kHeaderH - tsz.y) * 0.5f);
        dl->AddText(ImVec2(tx, ty + 1.0f), IM_COL32(0, 0, 0, 190), "MASTER");
        dl->AddText(ImVec2(tx, ty), IM_COL32(242, 242, 246, 255), "MASTER");
        if (tf.caption) ImGui::PopFont();
    }

    const ImTextureID btnN = skin ? skin->btnNormal : static_cast<ImTextureID>(0);
    const ImTextureID btnP = skin ? skin->btnPressed : static_cast<ImTextureID>(0);

    float masterDb = linearToDb(engine.getUiMasterGain());
    char mgTxt[20];
    std::snprintf(mgTxt, sizeof(mgTxt), "%+.1f", masterDb);

    MasterSectionParams mp = engine.getUiMasterSectionParams();
    bool mpChanged = false;
    bool limiterToggled = false;
    char drvTxt[20], thrTxt[20];
    std::snprintf(drvTxt, sizeof(drvTxt), "%+.1f", mp.clipperDriveDb);
    std::snprintf(thrTxt, sizeof(thrTxt), "%.1f", mp.clipperThresholdDb);

    // Row 1: 3 evenly centered knobs (MASTER, DRIVE, THRESH)
    const float knobRowW = 3.0f * 50.0f + 2.0f * 26.0f;
    const float knobStartX = std::max(10.0f, (width - knobRowW) * 0.5f);
    ImGui::SetCursorPos(ImVec2(knobStartX, kHeaderH + 6.0f));
    if (HardwareWidgets::knob("##MasterGainH", "MASTER", &masterDb, -60.0f, 12.0f, 0.0f,
                              KnobSize::Tiny, mgTxt, false)) {
        engine.setMasterGain(dbToLinear(masterDb));
    }
    ImGui::SameLine(0.0f, 26.0f);
    ImGui::BeginDisabled(!mp.clipperEnabled);
    if (HardwareWidgets::knob("##ClipDrvH", "DRIVE", &mp.clipperDriveDb, -12.0f, 12.0f, 0.0f,
                              KnobSize::Tiny, drvTxt, true)) {
        mpChanged = true;
    }
    ImGui::SameLine(0.0f, 26.0f);
    if (HardwareWidgets::knob("##ClipThrH", "THRESH", &mp.clipperThresholdDb, -6.0f, 0.0f, -1.0f,
                              KnobSize::Tiny, thrTxt, false)) {
        mpChanged = true;
    }
    ImGui::EndDisabled();

    // Row 2: CLIP & LIMIT hardware push buttons with status LEDs
    const float padX = 12.0f;
    const float btnGap = 14.0f;
    const float btnW = (width - padX * 2.0f - btnGap) * 0.5f;
    ImGui::SetCursorPos(ImVec2(padX, kHeaderH + 74.0f));
    if (HardwareWidgets::hardwareToggleButton("##ClipBtnH", "CLIP", &mp.clipperEnabled, btnW, 21.0f,
                                              IM_COL32(255, 162, 94, 255), btnN, btnP)) {
        mpChanged = true;
    }
    ImGui::SameLine(0.0f, btnGap);
    if (HardwareWidgets::hardwareToggleButton("##LimBtnH", "LIMIT", &mp.limiterEnabled, btnW, 21.0f,
                                              IM_COL32(102, 212, 118, 255), btnN, btnP)) {
        mpChanged = true;
        limiterToggled = true;
    }

    if (mpChanged) {
        engine.setMasterSectionParams(mp);
        if (limiterToggled && m_onLatencyChanged) {
            m_onLatencyChanged();
        }
    }

    // Row 3: Recessed dark readout bar (Pk / Hd / GR + LU / Cr)
    const float boxY = kHeaderH + 102.0f;
    const float boxH = 36.0f;
    const ImVec2 boxMin(modMin.x + padX, modMin.y + boxY);
    const ImVec2 boxMax(modMax.x - padX, modMin.y + boxY + boxH);
    dl->AddRectFilled(boxMin, boxMax, IM_COL32(18, 18, 21, 235), 3.0f);
    dl->AddRect(boxMin, boxMax, IM_COL32(66, 66, 74, 200), 3.0f);

    if (tf.mono) ImGui::PushFont(tf.mono);
    ImGui::SetCursorPos(ImVec2(padX + 8.0f, boxY + 4.0f));
    ImGui::Text("Pk:%+.1f", m_displayPeakDb);
    ImGui::SameLine(0.0f, 8.0f);
    char hdBuf[20];
    std::snprintf(hdBuf, sizeof(hdBuf), "Hd:%+.1f", m_peakHoldDb);
    if (ImGui::Selectable(hdBuf, false, 0, ImVec2(58.0f, 0.0f))) {
        resetPeakHold();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Peak Hold (3s). Click to reset.");
    ImGui::SameLine(0.0f, 8.0f);
    ImGui::TextColored(m_clipGrDb < -0.1f ? c.accentOrange : c.textSecondary, "GR:%.1f", m_clipGrDb);

    ImGui::SetCursorPos(ImVec2(padX + 8.0f, boxY + 19.0f));
    ImGui::Text("LU:%.1f/%.1f  CR:%.1f", m_lufsMomentary, m_lufsShort, m_crestDb);
    if (ImGui::IsItemClicked()) resetLufs();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Drum LUFS (M/S) & Crest. Click to reset.");
    if (tf.mono) ImGui::PopFont();

    // Row 4: Bus 1..8 LED strip along bottom
    const float busY = kHeaderH + 146.0f;
    const float busAreaW = width - padX * 2.0f;
    const float busGap = 3.5f;
    const float busW = (busAreaW - busGap * 7.0f) / 8.0f;
    const float busH = 16.0f;
    const ImVec2 busP0(modMin.x + padX, modMin.y + busY);
    for (int b = 0; b < kNumBuses; ++b) {
        const float bx0 = busP0.x + static_cast<float>(b) * (busW + busGap);
        const ImVec2 bMin(bx0, busP0.y);
        const ImVec2 bMax(bx0 + busW, busP0.y + busH);
        dl->AddRectFilled(bMin, bMax, IM_COL32(20, 20, 24, 245), 2.0f);
        const float norm = std::max(0.0f, std::min(1.0f, (m_busPeakDb[b] + 60.0f) / 60.0f));
        if (norm > 0.02f) {
            const float fw = (busW - 2.0f) * norm;
            dl->AddRectFilled(ImVec2(bMin.x + 1.0f, bMin.y + 1.0f),
                              ImVec2(bMin.x + 1.0f + fw, bMax.y - 1.0f),
                              ImGui::ColorConvertFloat4ToU32(m_busPeakDb[b] >= -3.0f ? c.meterDanger : c.accentOrange),
                              1.5f);
        }
        dl->AddRect(bMin, bMax, IM_COL32(66, 66, 74, 220), 2.0f);
        if (tf.caption) ImGui::PushFont(tf.caption);
        char bLbl[8];
        std::snprintf(bLbl, sizeof(bLbl), "%d", b + 1);
        const ImVec2 tsz = ImGui::CalcTextSize(bLbl);
        dl->AddText(ImVec2(bMin.x + (busW - tsz.x) * 0.5f, bMin.y + (busH - tsz.y) * 0.5f - 0.5f),
                    IM_COL32(215, 215, 224, 230), bLbl);
        if (tf.caption) ImGui::PopFont();
    }

    ImGui::EndChild();
}

void MasterPanel::renderMeterStrip(float width,
                                   float height,
                                   ImTextureID noiseTex,
                                   const SkinTextures* skin) {
    const auto& c = Theme::colors();
    const auto tf = Theme::fonts();

    const ImVec2 modMin = ImGui::GetCursorScreenPos();
    const ImVec2 modMax(modMin.x + width, modMin.y + height);

    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::BeginChild("MasterMeterStrip", ImVec2(width, height), false,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool hasChassis = (skin && skin->chassis != static_cast<ImTextureID>(0));
    const float kHeaderH = 21.0f;
    if (!hasChassis) {
        HardwareWidgets::drawBeveledModule(dl, modMin, modMax, "", noiseTex, kHeaderH);
    }

    // Centered [SAFE] / [LIMIT] status in header
    {
        if (tf.caption) ImGui::PushFont(tf.caption);
        const char* statusTxt = (m_limiterHoldTimer > 0.0f) ? "[LIMIT]" : "[SAFE]";
        const ImVec2 sz = ImGui::CalcTextSize(statusTxt);
        const float tx = std::floor(modMin.x + (width - sz.x) * 0.5f);
        const float ty = std::floor(modMin.y + (kHeaderH - sz.y) * 0.5f);
        dl->AddText(ImVec2(tx, ty + 1.0f), IM_COL32(0, 0, 0, 190), statusTxt);
        dl->AddText(ImVec2(tx, ty),
                    ImGui::ColorConvertFloat4ToU32(m_limiterHoldTimer > 0.0f ? c.meterDanger : c.textPrimary),
                    statusTxt);
        if (tf.caption) ImGui::PopFont();
    }

    const float padX = 4.0f;
    const float meterTopY = kHeaderH + 8.0f;
    const float meterH = std::max(120.0f, height - meterTopY - 8.0f);
    ImGui::SetCursorPos(ImVec2(padX, meterTopY));
    drawStereoSegmentedMeter(m_displayPeakDbL, m_displayPeakDbR, m_peakHoldDbL, m_peakHoldDbR,
                             width - padX * 2.0f, meterH);

    ImGui::EndChild();
}

} // namespace cellular48

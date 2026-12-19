#include "SampleFinder.hpp"

#include "HardwareWidgets.hpp"
#include "Theme.hpp"
#include "engine/SampleLoader.hpp"

#include <ghc/filesystem.hpp>
#include <imgui.h>

#include <algorithm>
#include <cstdlib>

namespace cellular48 {

namespace fs = ghc::filesystem;

namespace {

// Converts macOS APFS/HFS+ UTF-8 NFD Hangul Jamo (U+1100..U+11FF) into NFC precomposed syllables (U+AC00..U+D7A3)
// so Korean folder & file names render cleanly with Daum_Regular.ttf instead of "??".
std::string normalizeHangulNfdToNfc(const std::string& utf8) {
    if (utf8.empty()) return utf8;

    std::vector<uint32_t> cps;
    cps.reserve(utf8.size());
    const unsigned char* s = reinterpret_cast<const unsigned char*>(utf8.data());
    const size_t len = utf8.size();
    for (size_t i = 0; i < len;) {
        uint32_t cp = 0;
        const unsigned char c0 = s[i];
        if (c0 < 0x80u) {
            cp = c0;
            i += 1;
        } else if ((c0 & 0xE0u) == 0xC0u && i + 1 < len) {
            cp = ((c0 & 0x1Fu) << 6) | (s[i + 1] & 0x3Fu);
            i += 2;
        } else if ((c0 & 0xF0u) == 0xE0u && i + 2 < len) {
            cp = ((c0 & 0x0Fu) << 12) | ((s[i + 1] & 0x3Fu) << 6) | (s[i + 2] & 0x3Fu);
            i += 3;
        } else if ((c0 & 0xF8u) == 0xF0u && i + 3 < len) {
            cp = ((c0 & 0x07u) << 18) | ((s[i + 1] & 0x3Fu) << 12) | ((s[i + 2] & 0x3Fu) << 6) | (s[i + 3] & 0x3Fu);
            i += 4;
        } else {
            cp = 0xFFFDu;
            i += 1;
        }

        // Compose L (U+1100..U+1112) + V (U+1161..U+1175) -> LV syllable
        if (!cps.empty() && cp >= 0x1161u && cp <= 0x1175u) {
            const uint32_t prev = cps.back();
            if (prev >= 0x1100u && prev <= 0x1112u) {
                const uint32_t lIdx = prev - 0x1100u;
                const uint32_t vIdx = cp - 0x1161u;
                cps.back() = 0xAC00u + (lIdx * 21u + vIdx) * 28u;
                continue;
            }
        }
        // Compose LV syllable (T == 0) + T (U+11A8..U+11C2) -> LVT syllable
        if (!cps.empty() && cp >= 0x11A8u && cp <= 0x11C2u) {
            const uint32_t prev = cps.back();
            if (prev >= 0xAC00u && prev <= 0xD7A3u && ((prev - 0xAC00u) % 28u) == 0u) {
                const uint32_t tIdx = (cp - 0x11A8u) + 1u;
                cps.back() = prev + tIdx;
                continue;
            }
        }
        cps.push_back(cp);
    }

    std::string out;
    out.reserve(utf8.size());
    for (uint32_t cp : cps) {
        if (cp < 0x80u) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800u) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp < 0x10000u) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }
    return out;
}

} // namespace

SampleFinder::SampleFinder(UserPrefs* prefsPtr)
    : m_prefs(prefsPtr) {
    // Restore last opened directory if still valid; otherwise fall back to HOME
    const std::string lastDir = prefs().lastOpenDir();
    if (!lastDir.empty() && setDirectory(lastDir)) {
        return;
    }

    const char* home = std::getenv("HOME");
    if (home && *home) {
        setDirectory(home);
    } else {
        std::error_code ec;
        setDirectory(fs::current_path(ec).u8string());
    }
}

float SampleFinder::auditionVolume() const {
    return prefs().auditionVolume();
}

void SampleFinder::setAuditionVolume(float vol) {
    prefs().setAuditionVolume(vol);
}

bool SampleFinder::setDirectory(const std::string& dirPath) {
    if (dirPath.empty()) return false;
    std::error_code ec;
    const fs::path p = fs::u8path(dirPath);
    if (!fs::exists(p, ec) || !fs::is_directory(p, ec)) {
        return false;
    }
    m_currentDir = p.u8string();
    m_selectedIndex = -1;
    prefs().setLastOpenDir(m_currentDir);
    scanCurrentDirectory();
    return true;
}

bool SampleFinder::navigateUp() {
    if (m_currentDir.empty()) return false;
    const fs::path parent = fs::u8path(m_currentDir).parent_path();
    if (parent.empty() || parent.u8string() == m_currentDir) return false;
    return setDirectory(parent.u8string());
}

void SampleFinder::scanCurrentDirectory() {
    m_entries.clear();
    if (m_currentDir.empty()) return;

    std::error_code ec;
    const fs::path dir = fs::u8path(m_currentDir);
    if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec)) return;

    std::vector<Entry> dirs;
    std::vector<Entry> files;

    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path p = it->path();
        const std::string name = p.filename().u8string();
        if (name.empty() || name[0] == '.') continue;

        std::error_code typeEc;
        if (fs::is_directory(p, typeEc)) {
            dirs.push_back({normalizeHangulNfdToNfc(name), p.u8string(), true});
        } else if (fs::is_regular_file(p, typeEc)) {
            if (SampleLoader::isSupportedAudioExtension(p.u8string())) {
                files.push_back({normalizeHangulNfdToNfc(name), p.u8string(), false});
            }
        }
    }

    auto byName = [](const Entry& a, const Entry& b) { return a.name < b.name; };
    std::sort(dirs.begin(), dirs.end(), byName);
    std::sort(files.begin(), files.end(), byName);

    m_entries.reserve(dirs.size() + files.size());
    m_entries.insert(m_entries.end(), dirs.begin(), dirs.end());
    m_entries.insert(m_entries.end(), files.begin(), files.end());
}

bool SampleFinder::selectAndAudition(int entryIndex, DrumEngine& engine) {
    if (entryIndex < 0 || entryIndex >= static_cast<int>(m_entries.size())) return false;
    m_selectedIndex = entryIndex;
    const auto& entry = m_entries[entryIndex];
    if (entry.isDirectory) return false;

    auto buf = SampleLoader::loadFromFile(entry.fullPath);
    if (!buf) return false;
    return engine.auditionBuffer(std::move(buf), auditionVolume());
}

void SampleFinder::addFavorite(const std::string& dirPath) {
    prefs().addFavorite(dirPath);
}

void SampleFinder::removeFavorite(const std::string& dirPath) {
    prefs().removeFavorite(dirPath);
}

std::vector<std::string> SampleFinder::favorites() const {
    return prefs().favorites();
}

void SampleFinder::render(DrumEngine& engine, int targetCellIndex, PlatformWindow* window) {
    const auto tf = Theme::fonts();
    ImFont* finderFont = tf.finder ? tf.finder : tf.body;
    if (finderFont) ImGui::PushFont(finderFont);

    // Warm dark amber-tinted hardware browser palette (matching integrated chassis LCD style)
    const ImVec4 amberBright(0.98f, 0.78f, 0.42f, 1.0f);
    const ImVec4 amberText(0.93f, 0.80f, 0.56f, 1.0f);
    const ImVec4 amberMuted(0.70f, 0.56f, 0.34f, 1.0f);

    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.24f, 0.19f, 0.11f, 0.95f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.36f, 0.27f, 0.14f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.46f, 0.34f, 0.16f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.30f, 0.22f, 0.11f, 0.90f));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.40f, 0.29f, 0.14f, 0.95f));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0.48f, 0.34f, 0.16f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, amberText);
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.48f, 0.35f, 0.16f, 0.75f));

    ImGui::TextColored(amberBright, "Files");
    if (tf.buttonBold) ImGui::PushFont(tf.buttonBold);
    ImGui::SameLine(0.0f, 5.0f);
    if (ImGui::SmallButton("Up")) {
        navigateUp();
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::SmallButton("Folder")) {
        if (window) {
            const auto dir = window->selectFolderDialog("Select Sample Folder", prefs().lastOpenDir());
            if (!dir.empty()) setDirectory(dir);
        }
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::SmallButton("+Fav")) {
        addFavorite(m_currentDir);
    }
    if (tf.buttonBold) ImGui::PopFont();

    // Favorites strip
    const auto favs = favorites();
    if (!favs.empty()) {
        if (ImGui::CollapsingHeader("Favorites", ImGuiTreeNodeFlags_DefaultOpen)) {
            std::string toRemove;
            for (size_t i = 0; i < favs.size(); ++i) {
                ImGui::PushID(static_cast<int>(i));
                const std::string label = normalizeHangulNfdToNfc(fs::u8path(favs[i]).filename().u8string());
                if (ImGui::SmallButton("x")) {
                    toRemove = favs[i];
                }
                ImGui::SameLine();
                if (ImGui::Selectable(label.empty() ? favs[i].c_str() : label.c_str(),
                                      favs[i] == m_currentDir)) {
                    setDirectory(favs[i]);
                }
                ImGui::PopID();
            }
            if (!toRemove.empty()) removeFavorite(toRemove);
        }
    }

    ImGui::Separator();
    ImGui::TextColored(amberMuted, "%s", normalizeHangulNfdToNfc(fs::u8path(m_currentDir).filename().u8string()).c_str());

    // Recessed amber-tinted zebra-striped file list (leaving 40px at bottom for audition volume)
    const float listH = std::max(80.0f, ImGui::GetContentRegionAvail().y - 40.0f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.095f, 0.075f, 0.042f, 0.96f));
    ImGui::BeginChild("SampleList", ImVec2(0.0f, listH), true);
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !m_entries.empty()) {
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) {
            const int next = std::min(static_cast<int>(m_entries.size()) - 1, m_selectedIndex + 1);
            selectAndAudition(next, engine);
        } else if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) {
            const int prev = std::max(0, m_selectedIndex - 1);
            selectAndAudition(prev, engine);
        }
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float rowW = ImGui::GetContentRegionAvail().x;
    const float rowH = ImGui::GetTextLineHeightWithSpacing();

    for (int i = 0; i < static_cast<int>(m_entries.size()); ++i) {
        const auto& e = m_entries[i];
        ImGui::PushID(i);

        // Alternating subtle warm zebra row background
        const ImVec2 rowMin = ImGui::GetCursorScreenPos();
        if ((i & 1) == 1) {
            dl->AddRectFilled(rowMin, ImVec2(rowMin.x + rowW, rowMin.y + rowH), IM_COL32(36, 28, 16, 175));
        }

        const std::string display = e.isDirectory ? ("[DIR] " + e.name) : e.name;
        const bool isSelected = (i == m_selectedIndex);

        if (ImGui::Selectable(display.c_str(), isSelected, ImGuiSelectableFlags_AllowDoubleClick)) {
            if (e.isDirectory) {
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                    setDirectory(e.fullPath);
                    ImGui::PopID();
                    break;
                }
                m_selectedIndex = i;
            } else {
                selectAndAudition(i, engine);
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                    auto loaded = SampleLoader::loadFromFile(e.fullPath);
                    if (loaded) {
                        engine.swapCellSample(targetCellIndex, std::move(loaded));
                        prefs().pushRecentSample(e.fullPath);
                    }
                }
            }
        }

        // Drag sample file directly onto a pad
        if (!e.isDirectory && ImGui::BeginDragDropSource()) {
            ImGui::SetDragDropPayload("CELLULAR48_SAMPLE_PATH", e.fullPath.c_str(), e.fullPath.size() + 1);
            ImGui::Text("Load: %s", e.name.c_str());
            ImGui::EndDragDropSource();
        }

        ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor(); // ChildBg

    ImGui::PopStyleColor(8);

    // Bottom Audition Volume slider
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 3.0f);
    float audVol = auditionVolume();
    char audTxt[16];
    std::snprintf(audTxt, sizeof(audTxt), "%d%%", static_cast<int>(audVol * 100.0f + 0.5f));
    if (HardwareWidgets::slider("##AudVol", "AUDITION", &audVol, 0.0f, 1.5f, 0.85f, ImGui::GetContentRegionAvail().x, audTxt)) {
        setAuditionVolume(audVol);
    }

    if (finderFont) ImGui::PopFont();
}

} // namespace cellular48

#include "Theme.hpp"
#include "LcdFontsData.hpp"
#if defined(CELLULAR48_HAS_EMBEDDED_ASSETS)
#include "EmbeddedAssets.hpp"
#endif

#include <ghc/filesystem.hpp>

#include <algorithm>
#include <cmath>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(__APPLE__) || defined(__linux__)
#include <dlfcn.h>
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace cellular48 {

namespace fs = ghc::filesystem;

namespace {

std::mutex g_fontMapMutex;
std::unordered_map<ImGuiContext*, ThemeFonts> g_contextFonts;

std::string findFirstExistingFont(const std::vector<std::string>& candidates) {
    for (const auto& path : candidates) {
        if (path.empty()) continue;
        std::error_code ec;
        const fs::path p = fs::u8path(path);
        if (fs::exists(p, ec) && fs::is_regular_file(p, ec)) {
            return p.u8string();
        }
    }
    return {};
}

std::vector<std::string> resolveDaumFontCandidates() {
    std::vector<std::string> list;
    std::error_code ec;
#if defined(__APPLE__) || defined(__linux__)
    Dl_info info{};
    if (dladdr(reinterpret_cast<const void*>(&resolveDaumFontCandidates), &info) != 0 && info.dli_fname) {
        fs::path binPath = fs::canonical(fs::u8path(info.dli_fname), ec);
        if (ec || binPath.empty()) binPath = fs::u8path(info.dli_fname);
        const fs::path binDir = binPath.parent_path();

        // 1. Inside macOS bundle Contents/Resources/Daum_Regular.ttf
        if (binDir.filename() == "MacOS" && binDir.parent_path().filename() == "Contents") {
            list.push_back((binDir.parent_path() / "Resources" / "Daum_Regular.ttf").u8string());
            const fs::path bundleParent = binDir.parent_path().parent_path().parent_path();
            list.push_back((bundleParent / "Daum_Regular.ttf").u8string());
            list.push_back((bundleParent.parent_path() / "Daum_Regular.ttf").u8string());
        } else {
            list.push_back((binDir / "Daum_Regular.ttf").u8string());
            list.push_back((binDir.parent_path() / "Daum_Regular.ttf").u8string());
        }
    }
#elif defined(_WIN32)
    char buf[MAX_PATH] = {};
    HMODULE hm = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(&resolveDaumFontCandidates), &hm)) {
        if (GetModuleFileNameA(hm, buf, MAX_PATH) > 0) {
            const fs::path dir = fs::u8path(buf).parent_path();
            list.push_back((dir / "Daum_Regular.ttf").u8string());
            list.push_back((dir.parent_path() / "Daum_Regular.ttf").u8string());
        }
    }
#endif
    const fs::path cwd = fs::current_path(ec);
    if (!cwd.empty()) {
        list.push_back((cwd / "Daum_Regular.ttf").u8string());
    }
    return list;
}

} // namespace

const ThemeColors& Theme::colors() noexcept {
    static const ThemeColors kColors{};
    return kColors;
}

ImVec4 Theme::profileAccentColor(AugmentProfile profile) noexcept {
    // Unified hardware palette: soft apricot orange accents per UI Spec §2.2
    const auto& c = colors();
    switch (profile) {
        case AugmentProfile::Membrane:     return c.accentOrange;
        case AugmentProfile::SnareRattler: return c.accentOrangeBright;
        case AugmentProfile::Metallic:     return c.accentOrangeDim;
        case AugmentProfile::Rigid:        return c.textPrimary;
    }
    return c.accentOrange;
}

void Theme::apply(ImGuiStyle& style, float dpiScale) {
    // Custom Space Gray Aluminum hardware style — do NOT call StyleColorsDark() (UI Spec §1.2, §9)
    style = ImGuiStyle();

    style.WindowRounding    = 0.0f;
    style.ChildRounding     = 6.0f;
    style.FrameRounding     = 8.0f;
    style.PopupRounding     = 6.0f;
    style.ScrollbarRounding = 6.0f;
    style.GrabRounding      = 10.0f;
    style.TabRounding       = 6.0f;

    style.WindowBorderSize  = 0.0f;
    style.ChildBorderSize   = 1.0f;
    style.PopupBorderSize   = 1.0f;
    style.FrameBorderSize   = 0.0f;

    style.WindowPadding     = ImVec2(12.0f, 10.0f);
    style.FramePadding      = ImVec2(8.0f, 5.0f);
    style.ItemSpacing       = ImVec2(6.0f, 6.0f);
    style.ItemInnerSpacing  = ImVec2(6.0f, 4.0f);
    style.ScrollbarSize     = 10.0f;
    style.GrabMinSize       = 10.0f;

    const auto& c = colors();
    ImVec4* col = style.Colors;

    col[ImGuiCol_Text]                 = c.textPrimary;
    col[ImGuiCol_TextDisabled]         = c.textDisabled;
    col[ImGuiCol_WindowBg]             = c.bgBase;
    col[ImGuiCol_ChildBg]              = c.bgPanel;
    col[ImGuiCol_PopupBg]              = ImVec4(0.137f, 0.137f, 0.153f, 0.98f);
    col[ImGuiCol_Border]               = c.borderSubtle;
    col[ImGuiCol_BorderShadow]         = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);

    // Unified darker gunmetal surface for buttons & pulldown menus (~12-15% darker than brushed metal background)
    const ImVec4 ctrlBg        = ImVec4(0.118f, 0.118f, 0.136f, 1.00f);
    const ImVec4 ctrlBgHover   = ImVec4(0.168f, 0.168f, 0.192f, 1.00f);
    const ImVec4 ctrlBgActive  = ImVec4(0.098f, 0.098f, 0.114f, 1.00f);

    col[ImGuiCol_FrameBg]              = ctrlBg;
    col[ImGuiCol_FrameBgHovered]       = ctrlBgHover;
    col[ImGuiCol_FrameBgActive]        = ctrlBgActive;

    col[ImGuiCol_TitleBg]              = c.bgPanel;
    col[ImGuiCol_TitleBgActive]        = c.surface;
    col[ImGuiCol_TitleBgCollapsed]     = c.bgBase;
    col[ImGuiCol_MenuBarBg]            = c.bgPanel;

    col[ImGuiCol_ScrollbarBg]          = c.bgBase;
    col[ImGuiCol_ScrollbarGrab]        = c.borderSubtle;
    col[ImGuiCol_ScrollbarGrabHovered] = c.borderStrong;
    col[ImGuiCol_ScrollbarGrabActive]  = c.accentOrangeDim;

    col[ImGuiCol_CheckMark]            = c.accentOrange;
    col[ImGuiCol_SliderGrab]           = c.accentOrange;
    col[ImGuiCol_SliderGrabActive]     = c.accentOrangeBright;

    col[ImGuiCol_Button]               = ctrlBg;
    col[ImGuiCol_ButtonHovered]        = ctrlBgHover;
    col[ImGuiCol_ButtonActive]         = ctrlBgActive;

    col[ImGuiCol_Header]               = c.surface;
    col[ImGuiCol_HeaderHovered]        = c.surfaceHighlight;
    col[ImGuiCol_HeaderActive]         = ImVec4(c.accentOrange.x, c.accentOrange.y, c.accentOrange.z, 0.35f);

    col[ImGuiCol_Separator]            = c.borderSubtle;
    col[ImGuiCol_SeparatorHovered]     = c.borderStrong;
    col[ImGuiCol_SeparatorActive]      = c.accentOrange;

    col[ImGuiCol_ResizeGrip]           = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    col[ImGuiCol_ResizeGripHovered]    = c.borderStrong;
    col[ImGuiCol_ResizeGripActive]     = c.accentOrange;

    col[ImGuiCol_PlotHistogram]        = c.accentOrange;
    col[ImGuiCol_PlotHistogramHovered] = c.accentOrangeBright;
    col[ImGuiCol_TextSelectedBg]       = ImVec4(c.accentOrange.x, c.accentOrange.y, c.accentOrange.z, 0.30f);
    col[ImGuiCol_DragDropTarget]       = c.accentOrange;
    col[ImGuiCol_NavCursor]            = c.accentOrange;
    col[ImGuiCol_ModalWindowDimBg]     = ImVec4(0.05f, 0.05f, 0.06f, 0.65f);

    (void)dpiScale;
}

void Theme::loadFonts(ImGuiIO& io, float dpiScale) {
    const float rasterScale = std::max(0.75f, std::min(3.0f, dpiScale));
    io.Fonts->Clear();

    // 1. Primary UI font: Daum_Regular.ttf (bundled in Contents/Resources or workspace root; English + Korean)
    auto daumCandidates = resolveDaumFontCandidates();
    const std::string daumPath = findFirstExistingFont(daumCandidates);

#if defined(__APPLE__)
    const std::string dinCondensedPath = findFirstExistingFont({
        "/System/Library/Fonts/Supplemental/DIN Condensed Bold.ttf",
        "/Library/Fonts/DIN Condensed Bold.ttf",
        "/System/Library/Fonts/Supplemental/DIN Alternate Bold.ttf",
        "/Library/Fonts/DIN Alternate Bold.ttf",
        "/System/Library/Fonts/Supplemental/Arial Narrow Bold.ttf"
    });
    const std::string dinBodyPath = findFirstExistingFont({
        "/System/Library/Fonts/Supplemental/DIN Alternate Bold.ttf",
        "/Library/Fonts/DIN Alternate Bold.ttf",
        "/System/Library/Fonts/Supplemental/DIN Condensed Bold.ttf",
        "/Library/Fonts/DIN Condensed Bold.ttf",
        "/System/Library/Fonts/SFNS.ttf"
    });
    const std::string fallbackUiPath = findFirstExistingFont({
        "/System/Library/Fonts/SFNS.ttf",
        "/System/Library/Fonts/HelveticaNeue.ttc"
    });
    const std::string boldBtnPath = findFirstExistingFont({
        "/System/Library/Fonts/Supplemental/Arial Bold.ttf",
        "/Library/Fonts/Arial Bold.ttf",
        "/System/Library/Fonts/Supplemental/DIN Alternate Bold.ttf"
    });
    const std::string fallbackKoPath = findFirstExistingFont({
        "/System/Library/Fonts/Supplemental/AppleGothic.ttf",
        "/System/Library/Fonts/AppleSDGothicNeo.ttc"
    });
    const std::string monoPath = findFirstExistingFont({
        "/System/Library/Fonts/SFNSMono.ttf",
        "/System/Library/Fonts/Menlo.ttc"
    });
#elif defined(_WIN32)
    const std::string dinCondensedPath = findFirstExistingFont({"C:/Windows/Fonts/bahnschrift.ttf", "C:/Windows/Fonts/arialnb.ttf"});
    const std::string dinBodyPath = findFirstExistingFont({"C:/Windows/Fonts/bahnschrift.ttf", "C:/Windows/Fonts/segoeui.ttf"});
    const std::string fallbackUiPath = findFirstExistingFont({"C:/Windows/Fonts/segoeui.ttf"});
    const std::string boldBtnPath = findFirstExistingFont({"C:/Windows/Fonts/segoeuib.ttf", "C:/Windows/Fonts/arialbd.ttf"});
    const std::string fallbackKoPath = findFirstExistingFont({"C:/Windows/Fonts/malgun.ttf"});
    const std::string monoPath = findFirstExistingFont({"C:/Windows/Fonts/consola.ttf"});
#else
    const std::string dinCondensedPath = findFirstExistingFont({
        "/usr/share/fonts/truetype/dejavu/DejaVuSansCondensed-Bold.ttf",
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSansCondensed-Bold.ttf",
        "/usr/share/fonts/google-droid-sans-fonts/DroidSans-Bold.ttf",
        "/usr/share/fonts/abattis-cantarell-fonts/Cantarell-Bold.otf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
        "/usr/share/fonts/liberation-sans/LiberationSans-Bold.ttf",
        "/usr/share/fonts/TTF/DejaVuSansCondensed-Bold.ttf"
    });
    const std::string dinBodyPath = findFirstExistingFont({
        "/usr/share/fonts/truetype/dejavu/DejaVuSansCondensed.ttf",
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSansCondensed.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
        "/usr/share/fonts/adwaita-sans-fonts/AdwaitaSans-Regular.ttf",
        "/usr/share/fonts/google-droid-sans-fonts/DroidSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/liberation-sans/LiberationSans-Regular.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf"
    });
    const std::string fallbackUiPath = findFirstExistingFont({
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
        "/usr/share/fonts/adwaita-sans-fonts/AdwaitaSans-Regular.ttf",
        "/usr/share/fonts/google-droid-sans-fonts/DroidSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf"
    });
    const std::string boldBtnPath = findFirstExistingFont({
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/google-droid-sans-fonts/DroidSans-Bold.ttf",
        "/usr/share/fonts/abattis-cantarell-fonts/Cantarell-Bold.otf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
        "/usr/share/fonts/liberation-sans/LiberationSans-Bold.ttf",
        "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf"
    });
    const std::string fallbackKoPath = findFirstExistingFont({
        "/usr/share/fonts/truetype/nanum/NanumGothic.ttf",
        "/usr/share/fonts/google-noto-sans-cjk-vf-fonts/NotoSansCJK-VF.ttc",
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/truetype/noto/NotoSansKR-Regular.ttf",
        "/usr/share/fonts/google-noto-cjk/NotoSansCJKkr-Regular.otf"
    });
    const std::string monoPath = findFirstExistingFont({
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
        "/usr/share/fonts/dejavu-sans-mono-fonts/DejaVuSansMono.ttf",
        "/usr/share/fonts/adwaita-mono-fonts/AdwaitaMono-Regular.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf",
        "/usr/share/fonts/liberation-mono/LiberationMono-Regular.ttf",
        "/usr/share/fonts/TTF/DejaVuSansMono.ttf"
    });
#endif

    // Helper: load a specific font file (with optional Korean merge from embedded/disk Daum_Regular / system KO)
#if defined(CELLULAR48_HAS_EMBEDDED_ASSETS)
    const embedded::AssetView embeddedDaum = embedded::getAsset("Daum_Regular.ttf");
#endif
    auto hasDaum = [&]() -> bool {
#if defined(CELLULAR48_HAS_EMBEDDED_ASSETS)
        if (embeddedDaum) return true;
#endif
        return !daumPath.empty();
    };
    auto addDaumFont = [&](float px, ImFontConfig& cfg, const ImWchar* ranges) -> ImFont* {
#if defined(CELLULAR48_HAS_EMBEDDED_ASSETS)
        if (embeddedDaum) {
            cfg.FontDataOwnedByAtlas = false;
            return io.Fonts->AddFontFromMemoryTTF(
                const_cast<unsigned char*>(embeddedDaum.data),
                static_cast<int>(embeddedDaum.size),
                px, &cfg, ranges);
        }
#endif
        if (!daumPath.empty()) {
            return io.Fonts->AddFontFromFileTTF(daumPath.c_str(), px, &cfg, ranges);
        }
        return nullptr;
    };
    auto mergeKoreanFont = [&](float px) {
        ImFontConfig koCfg;
        koCfg.MergeMode = true;
        koCfg.OversampleH = 1;
        koCfg.OversampleV = 1;
        koCfg.PixelSnapH = true;
        if (hasDaum()) {
            addDaumFont(px, koCfg, io.Fonts->GetGlyphRangesKorean());
        } else if (!fallbackKoPath.empty()) {
            io.Fonts->AddFontFromFileTTF(fallbackKoPath.c_str(), px, &koCfg, io.Fonts->GetGlyphRangesKorean());
        }
    };

    const char* kEmbeddedDaumKey = "__embedded_daum__";
    const std::string daumRef = hasDaum() ? (daumPath.empty() ? std::string(kEmbeddedDaumKey) : daumPath) : std::string();

    auto loadFontFromPath = [&](const std::string& path, float logicalPx, bool mergeKorean) -> ImFont* {
        const float px = logicalPx * rasterScale;
        ImFont* f = nullptr;
        const bool isDaum = (!daumRef.empty() && path == daumRef);
        if (!path.empty()) {
            ImFontConfig cfg;
            cfg.OversampleH = 2;
            cfg.OversampleV = 1;
            cfg.PixelSnapH = true;
            const ImWchar* ranges = (mergeKorean && isDaum)
                                        ? io.Fonts->GetGlyphRangesKorean()
                                        : io.Fonts->GetGlyphRangesDefault();
            if (isDaum) {
                f = addDaumFont(px, cfg, ranges);
            } else {
                f = io.Fonts->AddFontFromFileTTF(path.c_str(), px, &cfg, ranges);
            }
        }
        if (!f && !fallbackUiPath.empty()) {
            ImFontConfig cfg;
            cfg.OversampleH = 2;
            cfg.OversampleV = 1;
            cfg.PixelSnapH = true;
            f = io.Fonts->AddFontFromFileTTF(fallbackUiPath.c_str(), px, &cfg, io.Fonts->GetGlyphRangesDefault());
        }
        if (!f) {
            ImFontConfig defCfg;
            defCfg.SizePixels = px;
            f = io.Fonts->AddFontDefault(&defCfg);
        }
        if (mergeKorean && !isDaum) {
            mergeKoreanFont(px * 0.94f);
        }
        return f;
    };

    const std::string& hwDisplayPath = !dinBodyPath.empty() ? dinBodyPath : (!dinCondensedPath.empty() ? dinCondensedPath : (!daumRef.empty() ? daumRef : fallbackUiPath));
    const std::string& hwBodyPath    = !dinBodyPath.empty() ? dinBodyPath : (!daumRef.empty() ? daumRef : fallbackUiPath);
    const std::string& finderPath    = !daumRef.empty()     ? daumRef     : fallbackUiPath;

    ThemeFonts tf{};
    tf.body      = loadFontFromPath(hwBodyPath,    14.0f, true);  // Hardware DIN Alternate Bold (Korean merged)
    tf.finder    = loadFontFromPath(finderPath,    13.5f, true);  // Daum_Regular for Sample Finder
    tf.title     = loadFontFromPath(hwDisplayPath, 17.0f, false); // DIN Alternate Bold (Logo)
    tf.caption   = loadFontFromPath(hwDisplayPath, 12.5f, false); // DIN Alternate Bold (Module headers / labels)
    tf.buttonBold = loadFontFromPath(!boldBtnPath.empty() ? boldBtnPath : hwDisplayPath, 12.0f, false); // Heavy Bold (Buttons)
    tf.knobLabel = loadFontFromPath(hwDisplayPath, 11.5f, false); // DIN Alternate Bold (Knob labels)

    if (!monoPath.empty()) {
        ImFontConfig mCfg;
        mCfg.OversampleH = 2;
        mCfg.OversampleV = 1;
        mCfg.PixelSnapH = true;
        tf.mono      = io.Fonts->AddFontFromFileTTF(monoPath.c_str(), 11.8f * rasterScale, &mCfg, io.Fonts->GetGlyphRangesDefault());
        tf.knobValue = io.Fonts->AddFontFromFileTTF(monoPath.c_str(), 11.2f * rasterScale, &mCfg, io.Fonts->GetGlyphRangesDefault());
    }
    if (!tf.mono)      tf.mono = tf.body;
    if (!tf.knobValue) tf.knobValue = tf.mono;

    // Embedded Hardware LCD Pixel Fonts (zero oversampling + integer pixel snapping per LCD spec)
    {
        ImFontConfig lcdCfg;
        lcdCfg.OversampleH = 1;
        lcdCfg.OversampleV = 1;
        lcdCfg.PixelSnapH = true;

        tf.lcdTitle = io.Fonts->AddFontFromMemoryCompressedTTF(
            LcdDotMatrix_compressed_data,
            static_cast<int>(LcdDotMatrix_compressed_size),
            18.0f * rasterScale,
            &lcdCfg,
            io.Fonts->GetGlyphRangesDefault());

        tf.lcdButton = io.Fonts->AddFontFromMemoryCompressedTTF(
            LcdDotMatrix_compressed_data,
            static_cast<int>(LcdDotMatrix_compressed_size),
            14.0f * rasterScale,
            &lcdCfg,
            io.Fonts->GetGlyphRangesDefault());

        tf.lcdSmall = io.Fonts->AddFontFromMemoryCompressedTTF(
            LcdSilkscreen_compressed_data,
            static_cast<int>(LcdSilkscreen_compressed_size),
            11.5f * rasterScale,
            &lcdCfg,
            io.Fonts->GetGlyphRangesDefault());

        // Merge Korean fallback into lcdSmall so Korean WAV filenames never render as '??'
        if (tf.lcdSmall) {
            mergeKoreanFont(11.5f * rasterScale);
        }
    }
    if (!tf.lcdTitle)  tf.lcdTitle = tf.title;
    if (!tf.lcdButton) tf.lcdButton = tf.caption;
    if (!tf.lcdSmall)  tf.lcdSmall = tf.mono;

    io.FontDefault = tf.body;
    io.FontGlobalScale = 1.0f / rasterScale;

    ImGuiContext* ctx = ImGui::GetCurrentContext();
    if (ctx) {
        std::lock_guard<std::mutex> lock(g_fontMapMutex);
        g_contextFonts[ctx] = tf;
    }
}

void Theme::unloadFontsForContext(ImGuiContext* ctx) {
    if (!ctx) return;
    std::lock_guard<std::mutex> lock(g_fontMapMutex);
    g_contextFonts.erase(ctx);
}

ThemeFonts Theme::fonts() {
    ImGuiContext* ctx = ImGui::GetCurrentContext();
    if (!ctx) return {};
    std::lock_guard<std::mutex> lock(g_fontMapMutex);
    auto it = g_contextFonts.find(ctx);
    return (it != g_contextFonts.end()) ? it->second : ThemeFonts{};
}

float Theme::applyWheelDelta(float current,
                             float minVal,
                             float maxVal,
                             float wheelDelta,
                             bool shiftHeld) noexcept {
    if (wheelDelta == 0.0f || maxVal <= minVal) return current;
    const float range = maxVal - minVal;
    // Normal wheel: 2.5% per notch; Shift+Wheel: 0.25% per notch (10x finer)
    const float step = range * (shiftHeld ? 0.0025f : 0.025f);
    const float next = current + wheelDelta * step;
    return std::max(minVal, std::min(maxVal, next));
}

bool Theme::shouldResetToDefault(bool hovered,
                                 bool leftClicked,
                                 bool altHeld,
                                 bool superHeld) noexcept {
    return hovered && leftClicked && (altHeld || superHeld);
}

bool Theme::sliderFloat(const char* label,
                        float* value,
                        float minVal,
                        float maxVal,
                        float defaultVal,
                        const char* format) {
    if (!value) return false;

    const ImGuiIO& io = ImGui::GetIO();
    const bool modifierHeld = io.KeyAlt || io.KeySuper;

    const float prevVal = *value;
    bool changed = ImGui::SliderFloat(label, value, minVal, maxVal, format);

    ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
    ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelX);

    const bool hovered = ImGui::IsItemHovered();
    if (shouldResetToDefault(hovered, ImGui::IsMouseClicked(ImGuiMouseButton_Left), io.KeyAlt, io.KeySuper)) {
        *value = std::max(minVal, std::min(maxVal, defaultVal));
        return (*value != prevVal) || changed;
    }

    if (hovered && modifierHeld && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        *value = std::max(minVal, std::min(maxVal, defaultVal));
        return (*value != prevVal);
    }

    const float wheelDelta = (io.MouseWheel != 0.0f) ? io.MouseWheel : io.MouseWheelH;
    if (hovered && wheelDelta != 0.0f) {
        const float next = applyWheelDelta(*value, minVal, maxVal, wheelDelta, io.KeyShift);
        if (next != *value) {
            *value = next;
            changed = true;
        }
    }

    return changed;
}

} // namespace cellular48

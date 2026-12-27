// Linux X11 / Xwayland + GLX OpenGL + Dear ImGui (Multi-Instance Isolated)
#include "PlatformWindow.hpp"
#include "ui/Theme.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#if !defined(__APPLE__) && !defined(_WIN32)

#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <GL/gl.h>
#include <GL/glx.h>
#include <dlfcn.h>
#include <ghc/filesystem.hpp>

#include <imgui.h>
#include <imgui_impl_opengl3.h>

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#include <stb_image.h>

#if defined(CELLULAR48_HAS_EMBEDDED_ASSETS)
#include "EmbeddedAssets.hpp"
#endif

#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif

namespace cellular48 {

namespace {

// Scoped X11 error handler guard so host-side BadWindow / BadMatch never aborts the DAW
struct ScopedXErrorHandler {
    using HandlerFn = int (*)(Display*, XErrorEvent*);
    HandlerFn prev = nullptr;
    static int ignoreError(Display*, XErrorEvent*) { return 0; }
    ScopedXErrorHandler() { prev = XSetErrorHandler(&ignoreError); }
    ~ScopedXErrorHandler() { XSetErrorHandler(prev); }
};

std::string shellQuoteSingle(const std::string& s) {
    std::string out = "'";
    for (char ch : s) {
        if (ch == '\'') out += "'\\''";
        else out.push_back(ch);
    }
    out.push_back('\'');
    return out;
}

std::string runDialogCommand(const std::string& cmd) {
    FILE* pipe = popen(cmd.c_str(), "r");
    if (!pipe) return {};
    std::string result;
    char buf[512];
    while (std::fgets(buf, sizeof(buf), pipe) != nullptr) {
        result += buf;
    }
    const int rc = pclose(pipe);
    if (rc != 0) return {};
    while (!result.empty() && (result.back() == '\n' || result.back() == '\r')) {
        result.pop_back();
    }
    return result;
}

bool commandExists(const char* name) {
    const std::string cmd = std::string("command -v ") + name + " >/dev/null 2>&1";
    return std::system(cmd.c_str()) == 0;
}

std::string resolveAssetPngPath(const char* filename) {
    namespace fs = ghc::filesystem;
    if (!filename || !*filename) return {};
    std::vector<fs::path> candidates;
    std::error_code ec;

    Dl_info info{};
    if (dladdr(reinterpret_cast<const void*>(&resolveAssetPngPath), &info) != 0 && info.dli_fname) {
        fs::path binPath = fs::canonical(fs::u8path(info.dli_fname), ec);
        if (ec || binPath.empty()) binPath = fs::u8path(info.dli_fname);
        const fs::path binDir = binPath.parent_path();
        candidates.push_back(binDir / "assets" / filename);
        candidates.push_back(binDir / filename);
        candidates.push_back(binDir.parent_path() / "assets" / filename);
    }

    const fs::path cwd = fs::current_path(ec);
    if (!cwd.empty()) {
        candidates.push_back(cwd / "assets" / filename);
    }

    for (const auto& p : candidates) {
        ec.clear();
        if (fs::exists(p, ec) && fs::is_regular_file(p, ec)) {
            return p.u8string();
        }
    }
    return {};
}

GLuint loadPngGlTexture(const char* filename) {
    int w = 0, h = 0, comp = 0;
    unsigned char* pixels = nullptr;

#if defined(CELLULAR48_HAS_EMBEDDED_ASSETS)
    if (const embedded::AssetView asset = embedded::getAsset(filename)) {
        pixels = stbi_load_from_memory(asset.data, static_cast<int>(asset.size), &w, &h, &comp, 4);
    }
#endif
    if (!pixels) {
        const std::string path = resolveAssetPngPath(filename);
        if (path.empty()) return 0;
        pixels = stbi_load(path.c_str(), &w, &h, &comp, 4);
    }
    if (!pixels || w <= 0 || h <= 0) {
        if (pixels) stbi_image_free(pixels);
        return 0;
    }

    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glBindTexture(GL_TEXTURE_2D, 0);

    stbi_image_free(pixels);
    return tex;
}

int hexVal(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
    if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
    return -1;
}

std::string percentDecode(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            const int hi = hexVal(s[i + 1]);
            const int lo = hexVal(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        out.push_back(s[i]);
    }
    return out;
}

std::vector<std::string> parseUriList(const char* data, size_t len) {
    std::vector<std::string> paths;
    if (!data || len == 0) return paths;
    const std::string text(data, len);
    size_t pos = 0;
    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(pos, end - pos);
        pos = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
            line.pop_back();
        }
        if (line.empty() || line[0] == '#') continue;
        if (line.rfind("file://", 0) == 0) {
            std::string pathPart = line.substr(7);
            if (pathPart.rfind("localhost/", 0) == 0) {
                pathPart = pathPart.substr(9);
            }
            if (!pathPart.empty() && pathPart[0] == '/') {
                paths.push_back(percentDecode(pathPart));
            }
        }
    }
    return paths;
}

ImGuiKey x11KeySymToImGuiKey(KeySym ks) {
    switch (ks) {
        case XK_Tab:       return ImGuiKey_Tab;
        case XK_Left:      return ImGuiKey_LeftArrow;
        case XK_Right:     return ImGuiKey_RightArrow;
        case XK_Up:        return ImGuiKey_UpArrow;
        case XK_Down:      return ImGuiKey_DownArrow;
        case XK_Page_Up:   return ImGuiKey_PageUp;
        case XK_Page_Down: return ImGuiKey_PageDown;
        case XK_Home:      return ImGuiKey_Home;
        case XK_End:       return ImGuiKey_End;
        case XK_Insert:    return ImGuiKey_Insert;
        case XK_Delete:    return ImGuiKey_Delete;
        case XK_BackSpace: return ImGuiKey_Backspace;
        case XK_space:     return ImGuiKey_Space;
        case XK_Return:    return ImGuiKey_Enter;
        case XK_Escape:    return ImGuiKey_Escape;
        case XK_f: case XK_F: return ImGuiKey_F;
        case XK_h: case XK_H: return ImGuiKey_H;
        case XK_m: case XK_M: return ImGuiKey_M;
        case XK_s: case XK_S: return ImGuiKey_S;
        case XK_e: case XK_E: return ImGuiKey_E;
        default: return ImGuiKey_None;
    }
}

} // namespace

class LinuxPlatformWindow final : public PlatformWindow {
public:
    LinuxPlatformWindow() = default;
    ~LinuxPlatformWindow() override { destroy(); }

    bool createEmbedded(void* parentNativeHandle,
                        uint32_t width,
                        uint32_t height,
                        RenderCallback renderCb) override {
        const Window parentWin = static_cast<Window>(reinterpret_cast<uintptr_t>(parentNativeHandle));
        return createInternal(parentWin, "Cellular48", width, height, true, std::move(renderCb));
    }

    bool createFloating(const std::string& title,
                        uint32_t width,
                        uint32_t height,
                        RenderCallback renderCb) override {
        return createInternal(0, title, width, height, false, std::move(renderCb));
    }

    void destroy() override {
        if (!m_display) {
            m_isOpen = false;
            return;
        }
        ScopedXErrorHandler errGuard;
        if (m_imguiCtx) {
            ScopedImGuiContext guard(m_imguiCtx);
            if (m_glxCtx && m_window) {
                glXMakeCurrent(m_display, m_window, m_glxCtx);
                if (m_noiseGlTex != 0) {
                    glDeleteTextures(1, &m_noiseGlTex);
                    m_noiseGlTex = 0;
                }
                if (m_padGlTex != 0) {
                    glDeleteTextures(1, &m_padGlTex);
                    m_padGlTex = 0;
                }
                for (GLuint& tex : m_skinGlTex) {
                    if (tex != 0) {
                        glDeleteTextures(1, &tex);
                        tex = 0;
                    }
                }
                ImGui_ImplOpenGL3_Shutdown();
                glXMakeCurrent(m_display, None, nullptr);
            }
            Theme::unloadFontsForContext(m_imguiCtx);
            ImGui::DestroyContext(m_imguiCtx);
            m_imguiCtx = nullptr;
        }
        if (m_glxCtx) {
            glXDestroyContext(m_display, m_glxCtx);
            m_glxCtx = nullptr;
        }
        if (m_window) {
            XDestroyWindow(m_display, m_window);
            m_window = 0;
        }
        if (m_colormap) {
            XFreeColormap(m_display, m_colormap);
            m_colormap = 0;
        }
        XCloseDisplay(m_display);
        m_display = nullptr;
        m_isOpen = false;
    }

    void setSize(uint32_t width, uint32_t height) override {
        m_width = std::max<uint32_t>(m_minWidth, width);
        m_height = std::max<uint32_t>(m_minHeight, height);
        if (m_imguiCtx) {
            ScopedImGuiContext guard(m_imguiCtx);
            ImGui::GetIO().DisplaySize = ImVec2(static_cast<float>(m_width), static_cast<float>(m_height));
        }
        if (m_display && m_window) {
            ScopedXErrorHandler errGuard;
            if (!m_embedded) {
                XSizeHints hints{};
                hints.flags = PMinSize | PMaxSize;
                hints.min_width = static_cast<int>(m_width);
                hints.max_width = static_cast<int>(m_width);
                hints.min_height = static_cast<int>(m_height);
                hints.max_height = static_cast<int>(m_height);
                XSetWMNormalHints(m_display, m_window, &hints);
            }
            XResizeWindow(m_display, m_window, m_width, m_height);
            XFlush(m_display);
        }
    }

    void setMinSize(uint32_t minWidth, uint32_t minHeight) override {
        m_minWidth = std::max<uint32_t>(320, minWidth);
        m_minHeight = std::max<uint32_t>(200, minHeight);
    }

    void setScale(double scale) override {
        m_scale = std::max(0.5, std::min(4.0, scale));
        if (m_imguiCtx) {
            ScopedImGuiContext guard(m_imguiCtx);
            Theme::loadFonts(ImGui::GetIO(), static_cast<float>(m_scale));
        }
    }

    void setUiScale(float uiScale) override {
        m_uiScale = std::max(0.5f, std::min(2.0f, uiScale));
    }

    float getUiScale() const noexcept override {
        return m_uiScale;
    }

    void show() override {
        if (m_display && m_window) {
            ScopedXErrorHandler errGuard;
            XMapWindow(m_display, m_window);
            XFlush(m_display);
        }
    }

    void hide() override {
        if (m_display && m_window) {
            ScopedXErrorHandler errGuard;
            XUnmapWindow(m_display, m_window);
            XFlush(m_display);
        }
    }

    void runEventLoop() override {
        using clock = std::chrono::steady_clock;
        m_lastRenderTime = clock::now();
        while (m_isOpen && m_display) {
            while (XPending(m_display) > 0) {
                XEvent ev{};
                XNextEvent(m_display, &ev);
                handleXEvent(ev);
            }
            const auto now = clock::now();
            const float dt = std::chrono::duration<float>(now - m_lastRenderTime).count();
            if (dt >= (1.0f / 60.0f)) {
                m_lastRenderTime = now;
                renderFrame(dt);
            }
            struct timespec ts{0, 4000000L}; // 4ms
            nanosleep(&ts, nullptr);
        }
    }

    void tickEmbedded() override {
        if (!m_isOpen || !m_display) return;
        {
            ScopedXErrorHandler errGuard;
            while (XPending(m_display) > 0) {
                XEvent ev{};
                XNextEvent(m_display, &ev);
                handleXEvent(ev);
            }
        }
        using clock = std::chrono::steady_clock;
        const auto now = clock::now();
        if (m_lastRenderTime.time_since_epoch().count() == 0) {
            m_lastRenderTime = now;
        }
        const float dt = std::chrono::duration<float>(now - m_lastRenderTime).count();
        m_lastRenderTime = now;
        renderFrame(dt);
    }

    void requestClose() override { m_isOpen = false; }
    bool isOpen() const override { return m_isOpen; }

    void setFileDropCallback(FileDropCallback cb) override { m_fileDropCb = std::move(cb); }

    ImTextureID getNoiseTexture() const noexcept override {
        return static_cast<ImTextureID>(static_cast<uintptr_t>(m_noiseGlTex));
    }

    ImTextureID getPadTexture() const noexcept override {
        return static_cast<ImTextureID>(static_cast<uintptr_t>(m_padGlTex));
    }

    SkinTextures getSkinTextures() const noexcept override {
        SkinTextures st{};
        st.chassis    = static_cast<ImTextureID>(static_cast<uintptr_t>(m_skinGlTex[0]));
        st.lcdBg      = static_cast<ImTextureID>(static_cast<uintptr_t>(m_skinGlTex[1]));
        st.padIdle    = static_cast<ImTextureID>(static_cast<uintptr_t>(m_skinGlTex[2]));
        st.padActive  = static_cast<ImTextureID>(static_cast<uintptr_t>(m_skinGlTex[3]));
        st.btnNormal  = static_cast<ImTextureID>(static_cast<uintptr_t>(m_skinGlTex[4]));
        st.btnPressed = static_cast<ImTextureID>(static_cast<uintptr_t>(m_skinGlTex[5]));
        return st;
    }

    bool revealFileInExplorer(const std::string& filePath) override {
        if (filePath.empty()) return false;
        const std::string parent = ghc::filesystem::u8path(filePath).parent_path().u8string();
        if (parent.empty()) return false;
        const std::string cmd = "xdg-open " + shellQuoteSingle(parent) + " >/dev/null 2>&1 &";
        return std::system(cmd.c_str()) == 0;
    }

    std::string openFileDialog(const std::string& title,
                               const std::vector<std::string>& allowedExtensions,
                               const std::string& initialDir = "") override {
        if (commandExists("zenity")) {
            std::string cmd = "zenity --file-selection --title=" + shellQuoteSingle(title);
            if (!initialDir.empty()) {
                cmd += " --filename=" + shellQuoteSingle(initialDir + "/");
            }
            if (!allowedExtensions.empty()) {
                cmd += " --file-filter=";
                std::string flt = "Audio/Kit |";
                for (const auto& ext : allowedExtensions) flt += " *." + ext;
                cmd += shellQuoteSingle(flt);
            }
            return runDialogCommand(cmd);
        }
        if (commandExists("kdialog")) {
            std::string cmd = "kdialog --getopenfilename " + shellQuoteSingle(initialDir.empty() ? "." : initialDir);
            return runDialogCommand(cmd);
        }
        return {};
    }

    std::string saveFileDialog(const std::string& title,
                               const std::string& defaultFileName,
                               const std::string& extension,
                               const std::string& initialDir = "") override {
        if (commandExists("zenity")) {
            std::string start = initialDir.empty() ? defaultFileName : (initialDir + "/" + defaultFileName);
            std::string cmd = "zenity --file-selection --save --confirm-overwrite --title=" + shellQuoteSingle(title) +
                              " --filename=" + shellQuoteSingle(start);
            if (!extension.empty()) {
                cmd += " --file-filter=" + shellQuoteSingle("*." + extension + " | *." + extension);
            }
            return runDialogCommand(cmd);
        }
        if (commandExists("kdialog")) {
            std::string start = initialDir.empty() ? defaultFileName : (initialDir + "/" + defaultFileName);
            return runDialogCommand("kdialog --getsavefilename " + shellQuoteSingle(start));
        }
        return {};
    }

    std::string selectFolderDialog(const std::string& title,
                                   const std::string& initialDir = "") override {
        if (commandExists("zenity")) {
            std::string cmd = "zenity --file-selection --directory --title=" + shellQuoteSingle(title);
            if (!initialDir.empty()) cmd += " --filename=" + shellQuoteSingle(initialDir + "/");
            return runDialogCommand(cmd);
        }
        if (commandExists("kdialog")) {
            return runDialogCommand("kdialog --getexistingdirectory " + shellQuoteSingle(initialDir.empty() ? "." : initialDir));
        }
        return {};
    }

private:
    bool createInternal(Window parentWin,
                        const std::string& title,
                        uint32_t width,
                        uint32_t height,
                        bool embedded,
                        RenderCallback renderCb) {
        ScopedXErrorHandler errGuard;
        m_embedded = embedded;
        m_width = std::max<uint32_t>(320, width);
        m_height = std::max<uint32_t>(200, height);
        m_minWidth = m_width;
        m_minHeight = m_height;
        m_renderCb = std::move(renderCb);

        m_display = XOpenDisplay(nullptr);
        if (!m_display) return false;

        const int screen = DefaultScreen(m_display);
        int attribs[] = {
            GLX_RGBA,
            GLX_DOUBLEBUFFER,
            GLX_DEPTH_SIZE, 24,
            GLX_RED_SIZE, 8,
            GLX_GREEN_SIZE, 8,
            GLX_BLUE_SIZE, 8,
            GLX_ALPHA_SIZE, 8,
            None
        };
        XVisualInfo* vi = glXChooseVisual(m_display, screen, attribs);
        if (!vi) {
            destroy();
            return false;
        }

        const Window root = embedded && parentWin ? parentWin : RootWindow(m_display, screen);
        m_colormap = XCreateColormap(m_display, root, vi->visual, AllocNone);

        XSetWindowAttributes swa{};
        swa.colormap = m_colormap;
        swa.event_mask = ExposureMask | KeyPressMask | KeyReleaseMask |
                         ButtonPressMask | ButtonReleaseMask | PointerMotionMask |
                         StructureNotifyMask;

        m_window = XCreateWindow(m_display, root, 0, 0, m_width, m_height, 0,
                                 vi->depth, InputOutput, vi->visual,
                                 CWColormap | CWEventMask, &swa);
        if (!m_window) {
            XFree(vi);
            destroy();
            return false;
        }

        if (!embedded) {
            XStoreName(m_display, m_window, title.c_str());
            m_wmDeleteAtom = XInternAtom(m_display, "WM_DELETE_WINDOW", False);
            XSetWMProtocols(m_display, m_window, &m_wmDeleteAtom, 1);

            XSizeHints hints{};
            hints.flags = PMinSize | PMaxSize;
            hints.min_width = static_cast<int>(m_width);
            hints.max_width = static_cast<int>(m_width);
            hints.min_height = static_cast<int>(m_height);
            hints.max_height = static_cast<int>(m_height);
            XSetWMNormalHints(m_display, m_window, &hints);
        }

        // Enable XDND v5 file drag-and-drop support
        m_xdndAwareAtom     = XInternAtom(m_display, "XdndAware", False);
        m_xdndEnterAtom     = XInternAtom(m_display, "XdndEnter", False);
        m_xdndPositionAtom  = XInternAtom(m_display, "XdndPosition", False);
        m_xdndStatusAtom    = XInternAtom(m_display, "XdndStatus", False);
        m_xdndDropAtom      = XInternAtom(m_display, "XdndDrop", False);
        m_xdndFinishedAtom  = XInternAtom(m_display, "XdndFinished", False);
        m_xdndSelectionAtom = XInternAtom(m_display, "XdndSelection", False);
        m_xdndActionCopy    = XInternAtom(m_display, "XdndActionCopy", False);
        m_xdndTypeListAtom  = XInternAtom(m_display, "XdndTypeList", False);
        m_uriListAtom       = XInternAtom(m_display, "text/uri-list", False);
        const Atom xdndVersion = 5;
        XChangeProperty(m_display, m_window, m_xdndAwareAtom, XA_ATOM, 32,
                        PropModeReplace, reinterpret_cast<const unsigned char*>(&xdndVersion), 1);

        XMapWindow(m_display, m_window);
        m_glxCtx = glXCreateContext(m_display, vi, nullptr, GL_TRUE);
        XFree(vi);
        if (!m_glxCtx || !glXMakeCurrent(m_display, m_window, m_glxCtx)) {
            destroy();
            return false;
        }

        m_imguiCtx = ImGui::CreateContext();
        {
            ScopedImGuiContext guard(m_imguiCtx);
            ImGuiIO& io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
            io.DisplaySize = ImVec2(static_cast<float>(m_width), static_cast<float>(m_height));
            Theme::apply(ImGui::GetStyle(), static_cast<float>(m_scale));
            Theme::loadFonts(io, static_cast<float>(m_scale));
            ImGui_ImplOpenGL3_Init("#version 130");
            createBrushedMetalTexture();
            m_padGlTex = loadPngGlTexture("pad_silicone.png");
            static constexpr const char* kSkinFiles[6] = {
                "chassis_2x.png", "lcd_bg.png", "pad_idle.png",
                "pad_active.png", "btn_normal.png", "btn_pressed.png"
            };
            for (int si = 0; si < 6; ++si) {
                m_skinGlTex[si] = loadPngGlTexture(kSkinFiles[si]);
            }
        }
        glXMakeCurrent(m_display, None, nullptr);

        m_lastRenderTime = std::chrono::steady_clock::now();
        m_isOpen = true;
        return true;
    }

    void createBrushedMetalTexture() {
        std::vector<uint8_t> pixels(256u * 256u * 4u);
        uint32_t seed = 0xC48A105Eu;
        auto nextRand = [&seed]() -> float {
            seed ^= seed << 13;
            seed ^= seed >> 17;
            seed ^= seed << 5;
            return static_cast<float>(seed & 0xFFFFu) / 65535.0f;
        };
        for (size_t y = 0; y < 256u; ++y) {
            const float rowBase = 112.0f + nextRand() * 34.0f;
            float rowVals[256];
            float acc = rowBase;
            for (int pass = 0; pass < 2; ++pass) {
                for (size_t x = 0; x < 256u; ++x) {
                    const float target = rowBase + (nextRand() - 0.5f) * 56.0f;
                    acc = acc * 0.91f + target * 0.09f;
                    rowVals[x] = acc;
                }
            }
            for (size_t x = 0; x < 256u; ++x) {
                const float grit = (nextRand() - 0.5f) * 18.0f;
                const float val = std::max(0.0f, std::min(255.0f, rowVals[x] + grit));
                const uint8_t v = static_cast<uint8_t>(val);
                const size_t idx = (y * 256u + x) * 4u;
                pixels[idx + 0] = v;
                pixels[idx + 1] = v;
                pixels[idx + 2] = static_cast<uint8_t>(std::min(255.0f, val + 3.0f));
                pixels[idx + 3] = 255;
            }
        }
        glGenTextures(1, &m_noiseGlTex);
        glBindTexture(GL_TEXTURE_2D, m_noiseGlTex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        glBindTexture(GL_TEXTURE_2D, 0);
    }

    void handleXEvent(XEvent& ev) {
        if (!m_imguiCtx) return;
        ScopedImGuiContext guard(m_imguiCtx);
        ImGuiIO& io = ImGui::GetIO();

        switch (ev.type) {
            case MotionNotify:
                io.AddMousePosEvent(static_cast<float>(ev.xmotion.x) / m_uiScale,
                                    static_cast<float>(ev.xmotion.y) / m_uiScale);
                break;
            case ButtonPress:
            case ButtonRelease: {
                const bool down = (ev.type == ButtonPress);
                if (ev.xbutton.button == Button1) io.AddMouseButtonEvent(0, down);
                else if (ev.xbutton.button == Button3) io.AddMouseButtonEvent(1, down);
                else if (ev.xbutton.button == Button2) io.AddMouseButtonEvent(2, down);
                else if (down && ev.xbutton.button == Button4) io.AddMouseWheelEvent(0.0f, +1.0f);
                else if (down && ev.xbutton.button == Button5) io.AddMouseWheelEvent(0.0f, -1.0f);
                break;
            }
            case KeyPress:
            case KeyRelease: {
                const bool down = (ev.type == KeyPress);
                io.AddKeyEvent(ImGuiMod_Shift, (ev.xkey.state & ShiftMask) != 0);
                io.AddKeyEvent(ImGuiMod_Ctrl, (ev.xkey.state & ControlMask) != 0);
                io.AddKeyEvent(ImGuiMod_Alt, (ev.xkey.state & Mod1Mask) != 0);
                char txt[16] = {};
                KeySym ks = NoSymbol;
                const int n = XLookupString(&ev.xkey, txt, sizeof(txt) - 1, &ks, nullptr);
                const ImGuiKey ik = x11KeySymToImGuiKey(ks);
                if (ik != ImGuiKey_None) io.AddKeyEvent(ik, down);
                if (down && n > 0) {
                    txt[n] = '\0';
                    io.AddInputCharactersUTF8(txt);
                }
                break;
            }
            case ConfigureNotify:
                m_width = std::max<uint32_t>(1, static_cast<uint32_t>(ev.xconfigure.width));
                m_height = std::max<uint32_t>(1, static_cast<uint32_t>(ev.xconfigure.height));
                break;
            case ClientMessage:
                if (static_cast<Atom>(ev.xclient.data.l[0]) == m_wmDeleteAtom) {
                    m_isOpen = false;
                } else if (ev.xclient.message_type == m_xdndEnterAtom) {
                    handleXdndEnter(ev.xclient);
                } else if (ev.xclient.message_type == m_xdndPositionAtom) {
                    handleXdndPosition(ev.xclient);
                } else if (ev.xclient.message_type == m_xdndDropAtom) {
                    handleXdndDrop(ev.xclient);
                }
                break;
            case SelectionNotify:
                if (ev.xselection.selection == m_xdndSelectionAtom) {
                    handleXdndSelectionNotify(ev.xselection);
                }
                break;
            default:
                break;
        }
    }

    void handleXdndEnter(const XClientMessageEvent& msg) {
        m_xdndSource = static_cast<Window>(msg.data.l[0]);
        m_xdndHasUriList = false;
        const bool moreThanThree = (msg.data.l[1] & 1) != 0;
        if (moreThanThree) {
            Atom actualType = None;
            int actualFormat = 0;
            unsigned long nItems = 0;
            unsigned long bytesAfter = 0;
            unsigned char* data = nullptr;
            if (XGetWindowProperty(m_display, m_xdndSource, m_xdndTypeListAtom, 0, 1024,
                                   False, XA_ATOM, &actualType, &actualFormat,
                                   &nItems, &bytesAfter, &data) == Success && data) {
                const Atom* atoms = reinterpret_cast<const Atom*>(data);
                for (unsigned long i = 0; i < nItems; ++i) {
                    if (atoms[i] == m_uriListAtom) {
                        m_xdndHasUriList = true;
                        break;
                    }
                }
                XFree(data);
            }
        } else {
            for (int i = 2; i < 5; ++i) {
                if (static_cast<Atom>(msg.data.l[i]) == m_uriListAtom) {
                    m_xdndHasUriList = true;
                    break;
                }
            }
        }
    }

    void handleXdndPosition(const XClientMessageEvent& msg) {
        m_xdndSource = static_cast<Window>(msg.data.l[0]);
        const int rootX = static_cast<int>((msg.data.l[2] >> 16) & 0xFFFF);
        const int rootY = static_cast<int>(msg.data.l[2] & 0xFFFF);
        int localX = 0, localY = 0;
        Window child = None;
        XTranslateCoordinates(m_display, DefaultRootWindow(m_display), m_window,
                              rootX, rootY, &localX, &localY, &child);
        m_xdndDropX = static_cast<float>(localX) / m_uiScale;
        m_xdndDropY = static_cast<float>(localY) / m_uiScale;

        XClientMessageEvent reply{};
        reply.type = ClientMessage;
        reply.display = m_display;
        reply.window = m_xdndSource;
        reply.message_type = m_xdndStatusAtom;
        reply.format = 32;
        reply.data.l[0] = static_cast<long>(m_window);
        reply.data.l[1] = m_xdndHasUriList ? 1L : 0L;
        reply.data.l[2] = 0;
        reply.data.l[3] = 0;
        reply.data.l[4] = m_xdndHasUriList ? static_cast<long>(m_xdndActionCopy) : static_cast<long>(None);
        XSendEvent(m_display, m_xdndSource, False, NoEventMask, reinterpret_cast<XEvent*>(&reply));
        XFlush(m_display);
    }

    void handleXdndDrop(const XClientMessageEvent& msg) {
        m_xdndSource = static_cast<Window>(msg.data.l[0]);
        const Time dropTime = static_cast<Time>(msg.data.l[2]);
        if (m_xdndHasUriList && m_uriListAtom != None) {
            XConvertSelection(m_display, m_xdndSelectionAtom, m_uriListAtom,
                              m_xdndSelectionAtom, m_window, dropTime);
            XFlush(m_display);
        } else {
            sendXdndFinished(false);
        }
    }

    void handleXdndSelectionNotify(const XSelectionEvent& ev) {
        bool accepted = false;
        if (ev.property != None && ev.target == m_uriListAtom) {
            Atom actualType = None;
            int actualFormat = 0;
            unsigned long nItems = 0;
            unsigned long bytesAfter = 0;
            unsigned char* data = nullptr;
            if (XGetWindowProperty(m_display, m_window, ev.property, 0, 65536,
                                   True, AnyPropertyType, &actualType, &actualFormat,
                                   &nItems, &bytesAfter, &data) == Success && data) {
                if (actualFormat == 8 && nItems > 0) {
                    const auto paths = parseUriList(reinterpret_cast<const char*>(data), static_cast<size_t>(nItems));
                    if (!paths.empty() && m_fileDropCb) {
                        m_fileDropCb(paths, m_xdndDropX, m_xdndDropY);
                        accepted = true;
                    }
                }
                XFree(data);
            }
        }
        sendXdndFinished(accepted);
    }

    void sendXdndFinished(bool accepted) {
        if (!m_display || !m_xdndSource) return;
        XClientMessageEvent reply{};
        reply.type = ClientMessage;
        reply.display = m_display;
        reply.window = m_xdndSource;
        reply.message_type = m_xdndFinishedAtom;
        reply.format = 32;
        reply.data.l[0] = static_cast<long>(m_window);
        reply.data.l[1] = accepted ? 1L : 0L;
        reply.data.l[2] = accepted ? static_cast<long>(m_xdndActionCopy) : static_cast<long>(None);
        XSendEvent(m_display, m_xdndSource, False, NoEventMask, reinterpret_cast<XEvent*>(&reply));
        XFlush(m_display);
        m_xdndSource = 0;
        m_xdndHasUriList = false;
    }

    void renderFrame(float dt) {
        if (!m_isOpen || !m_imguiCtx || !m_display || !m_window || !m_glxCtx) return;
        ScopedXErrorHandler errGuard;
        if (!glXMakeCurrent(m_display, m_window, m_glxCtx)) return;

        ScopedImGuiContext guard(m_imguiCtx);
        ImGuiIO& io = ImGui::GetIO();
        const float logicalW = static_cast<float>(m_width) / m_uiScale;
        const float logicalH = static_cast<float>(m_height) / m_uiScale;
        const uint32_t renderW = static_cast<uint32_t>(std::max<long>(1, std::lround(logicalW)));
        const uint32_t renderH = static_cast<uint32_t>(std::max<long>(1, std::lround(logicalH)));
        io.DisplaySize = ImVec2(logicalW, logicalH);
        io.DisplayFramebufferScale = ImVec2(m_uiScale, m_uiScale);
        io.DeltaTime = std::max(0.001f, std::min(0.1f, dt));

        ImGui_ImplOpenGL3_NewFrame();
        ImGui::NewFrame();

        if (m_renderCb) {
            m_renderCb(renderW, renderH, m_scale);
        }

        ImGui::Render();
        glViewport(0, 0, static_cast<GLsizei>(m_width), static_cast<GLsizei>(m_height));
        glClearColor(0.106f, 0.106f, 0.118f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        glXSwapBuffers(m_display, m_window);
        glXMakeCurrent(m_display, None, nullptr);
    }

    Display* m_display = nullptr;
    Window m_window = 0;
    Colormap m_colormap = 0;
    GLXContext m_glxCtx = nullptr;
    Atom m_wmDeleteAtom = 0;
    Atom m_xdndAwareAtom = 0;
    Atom m_xdndEnterAtom = 0;
    Atom m_xdndPositionAtom = 0;
    Atom m_xdndStatusAtom = 0;
    Atom m_xdndDropAtom = 0;
    Atom m_xdndFinishedAtom = 0;
    Atom m_xdndSelectionAtom = 0;
    Atom m_xdndActionCopy = 0;
    Atom m_xdndTypeListAtom = 0;
    Atom m_uriListAtom = 0;
    Window m_xdndSource = 0;
    bool m_xdndHasUriList = false;
    float m_xdndDropX = 0.0f;
    float m_xdndDropY = 0.0f;
    GLuint m_noiseGlTex = 0;
    GLuint m_padGlTex = 0;
    GLuint m_skinGlTex[6] = {};
    bool m_embedded = false;

    ImGuiContext* m_imguiCtx = nullptr;
    uint32_t m_width = 1140;
    uint32_t m_height = 760;
    uint32_t m_minWidth = 1140;
    uint32_t m_minHeight = 760;
    double m_scale = 1.0;
    float m_uiScale = 1.0f;
    bool m_isOpen = false;
    std::chrono::steady_clock::time_point m_lastRenderTime{};
    RenderCallback m_renderCb;
    FileDropCallback m_fileDropCb;
};

std::unique_ptr<PlatformWindow> PlatformWindow::create() {
    return std::make_unique<LinuxPlatformWindow>();
}

} // namespace cellular48

#endif // !__APPLE__ && !_WIN32

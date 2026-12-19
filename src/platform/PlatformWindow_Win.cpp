// Windows x64 Win32 HWND + WGL OpenGL + Dear ImGui (Multi-Instance Isolated)
#include "PlatformWindow.hpp"
#include "ui/Theme.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <GL/gl.h>

#include <imgui.h>
#include <imgui_impl_opengl3.h>
#include <imgui_impl_win32.h>

#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace cellular48 {

namespace {

std::wstring utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) return {};
    const int len = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), &out[0], len);
    return out;
}

std::string wideToUtf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    const int len = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), &out[0], len, nullptr, nullptr);
    return out;
}

const wchar_t* kWinClassName = L"Cellular48PluginWindowClass";

} // namespace

class WinPlatformWindow final : public PlatformWindow {
public:
    WinPlatformWindow() = default;
    ~WinPlatformWindow() override { destroy(); }

    bool createEmbedded(void* parentNativeHandle,
                        uint32_t width,
                        uint32_t height,
                        RenderCallback renderCb) override {
        return createInternal(reinterpret_cast<HWND>(parentNativeHandle),
                              "Cellular48",
                              width,
                              height,
                              true,
                              std::move(renderCb));
    }

    bool createFloating(const std::string& title,
                        uint32_t width,
                        uint32_t height,
                        RenderCallback renderCb) override {
        return createInternal(nullptr, title, width, height, false, std::move(renderCb));
    }

    void destroy() override {
        if (m_hwnd && m_timerId) {
            KillTimer(m_hwnd, m_timerId);
            m_timerId = 0;
        }
        if (m_imguiCtx) {
            ScopedImGuiContext guard(m_imguiCtx);
            if (m_hdc && m_hglrc) {
                wglMakeCurrent(m_hdc, m_hglrc);
                if (m_noiseGlTex != 0) {
                    glDeleteTextures(1, &m_noiseGlTex);
                    m_noiseGlTex = 0;
                }
                ImGui_ImplOpenGL3_Shutdown();
                wglMakeCurrent(nullptr, nullptr);
            }
            ImGui_ImplWin32_Shutdown();
            Theme::unloadFontsForContext(m_imguiCtx);
            ImGui::DestroyContext(m_imguiCtx);
            m_imguiCtx = nullptr;
        }
        if (m_hglrc) {
            wglDeleteContext(m_hglrc);
            m_hglrc = nullptr;
        }
        if (m_hwnd && m_hdc) {
            ReleaseDC(m_hwnd, m_hdc);
            m_hdc = nullptr;
        }
        if (m_hwnd) {
            SetWindowLongPtrW(m_hwnd, GWLP_USERDATA, 0);
            DestroyWindow(m_hwnd);
            m_hwnd = nullptr;
        }
        m_isOpen = false;
    }

    void setSize(uint32_t width, uint32_t height) override {
        m_width = std::max<uint32_t>(m_minWidth, width);
        m_height = std::max<uint32_t>(m_minHeight, height);
        if (m_imguiCtx) {
            ScopedImGuiContext guard(m_imguiCtx);
            ImGui::GetIO().DisplaySize = ImVec2(static_cast<float>(m_width), static_cast<float>(m_height));
        }
        if (m_hwnd) {
            if (m_embedded) {
                SetWindowPos(m_hwnd, nullptr, 0, 0, static_cast<int>(m_width), static_cast<int>(m_height),
                             SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            } else {
                RECT rc{0, 0, static_cast<LONG>(m_width), static_cast<LONG>(m_height)};
                AdjustWindowRectEx(&rc, static_cast<DWORD>(GetWindowLongW(m_hwnd, GWL_STYLE)), FALSE,
                                   static_cast<DWORD>(GetWindowLongW(m_hwnd, GWL_EXSTYLE)));
                SetWindowPos(m_hwnd, nullptr, 0, 0, rc.right - rc.left, rc.bottom - rc.top,
                             SWP_NOMOVE | SWP_NOZORDER);
            }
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
        if (m_hwnd) ShowWindow(m_hwnd, SW_SHOW);
    }

    void hide() override {
        if (m_hwnd) ShowWindow(m_hwnd, SW_HIDE);
    }

    void runEventLoop() override {
        MSG msg{};
        while (m_isOpen && GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    void requestClose() override {
        m_isOpen = false;
        if (m_hwnd) {
            PostMessageW(m_hwnd, WM_CLOSE, 0, 0);
        }
    }

    bool isOpen() const override { return m_isOpen; }

    void setFileDropCallback(FileDropCallback cb) override { m_fileDropCb = std::move(cb); }

    ImTextureID getNoiseTexture() const noexcept override {
        return static_cast<ImTextureID>(static_cast<uintptr_t>(m_noiseGlTex));
    }

    bool revealFileInExplorer(const std::string& filePath) override {
        if (filePath.empty()) return false;
        const std::wstring wPath = utf8ToWide(filePath);
        if (wPath.empty()) return false;
        const std::wstring arg = L"/select,\"" + wPath + L"\"";
        const HINSTANCE res = ShellExecuteW(nullptr, L"open", L"explorer.exe", arg.c_str(), nullptr, SW_SHOWNORMAL);
        return reinterpret_cast<intptr_t>(res) > 32;
    }

    std::string openFileDialog(const std::string& title,
                               const std::vector<std::string>& allowedExtensions,
                               const std::string& initialDir = "") override {
        wchar_t fileBuf[MAX_PATH * 4] = {};
        std::wstring wTitle = utf8ToWide(title);
        std::wstring wDir = utf8ToWide(initialDir);

        std::wstring filter;
        if (!allowedExtensions.empty()) {
            filter += L"Supported Files\0";
            for (size_t i = 0; i < allowedExtensions.size(); ++i) {
                if (i > 0) filter += L";";
                filter += L"*." + utf8ToWide(allowedExtensions[i]);
            }
            filter.push_back(L'\0');
        }
        filter.append(L"All Files\0*.*\0\0", 16);

        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = m_hwnd;
        ofn.lpstrFile = fileBuf;
        ofn.nMaxFile = sizeof(fileBuf) / sizeof(wchar_t);
        ofn.lpstrFilter = filter.c_str();
        ofn.nFilterIndex = 1;
        ofn.lpstrTitle = wTitle.empty() ? nullptr : wTitle.c_str();
        ofn.lpstrInitialDir = wDir.empty() ? nullptr : wDir.c_str();
        ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;

        if (GetOpenFileNameW(&ofn)) {
            return wideToUtf8(fileBuf);
        }
        return {};
    }

    std::string saveFileDialog(const std::string& title,
                               const std::string& defaultFileName,
                               const std::string& extension,
                               const std::string& initialDir = "") override {
        wchar_t fileBuf[MAX_PATH * 4] = {};
        const std::wstring wDef = utf8ToWide(defaultFileName);
        if (!wDef.empty() && wDef.size() < (sizeof(fileBuf) / sizeof(wchar_t))) {
            std::copy(wDef.begin(), wDef.end(), fileBuf);
        }
        std::wstring wTitle = utf8ToWide(title);
        std::wstring wDir = utf8ToWide(initialDir);
        std::wstring wExt = utf8ToWide(extension);

        std::wstring filter;
        if (!wExt.empty()) {
            filter += wExt + L" Files\0*." + wExt + L"\0";
        }
        filter.append(L"All Files\0*.*\0\0", 16);

        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = m_hwnd;
        ofn.lpstrFile = fileBuf;
        ofn.nMaxFile = sizeof(fileBuf) / sizeof(wchar_t);
        ofn.lpstrFilter = filter.c_str();
        ofn.lpstrDefExt = wExt.empty() ? nullptr : wExt.c_str();
        ofn.lpstrTitle = wTitle.empty() ? nullptr : wTitle.c_str();
        ofn.lpstrInitialDir = wDir.empty() ? nullptr : wDir.c_str();
        ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;

        if (GetSaveFileNameW(&ofn)) {
            return wideToUtf8(fileBuf);
        }
        return {};
    }

    std::string selectFolderDialog(const std::string& title,
                                   const std::string& /*initialDir*/ = "") override {
        std::wstring wTitle = utf8ToWide(title);
        BROWSEINFOW bi{};
        bi.hwndOwner = m_hwnd;
        bi.lpszTitle = wTitle.empty() ? L"Select Folder" : wTitle.c_str();
        bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
        PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
        if (!pidl) return {};

        wchar_t pathBuf[MAX_PATH * 4] = {};
        std::string result;
        if (SHGetPathFromIDListW(pidl, pathBuf)) {
            result = wideToUtf8(pathBuf);
        }
        CoTaskMemFree(pidl);
        return result;
    }

private:
    bool createInternal(HWND parent,
                        const std::string& title,
                        uint32_t width,
                        uint32_t height,
                        bool embedded,
                        RenderCallback renderCb) {
        m_embedded = embedded;
        m_width = std::max<uint32_t>(320, width);
        m_height = std::max<uint32_t>(200, height);
        m_minWidth = m_width;
        m_minHeight = m_height;
        m_renderCb = std::move(renderCb);

        HINSTANCE hInst = GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_OWNDC | CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = &WinPlatformWindow::wndProcStatic;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kWinClassName;
        RegisterClassExW(&wc);

        DWORD style = embedded ? (WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN)
                               : (WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_VISIBLE);
        RECT rc{0, 0, static_cast<LONG>(m_width), static_cast<LONG>(m_height)};
        if (!embedded) {
            AdjustWindowRectEx(&rc, style, FALSE, 0);
        }

        const std::wstring wTitle = utf8ToWide(title);
        m_hwnd = CreateWindowExW(
            0,
            kWinClassName,
            wTitle.c_str(),
            style,
            embedded ? 0 : CW_USEDEFAULT,
            embedded ? 0 : CW_USEDEFAULT,
            rc.right - rc.left,
            rc.bottom - rc.top,
            parent,
            nullptr,
            hInst,
            this);
        if (!m_hwnd) return false;

        DragAcceptFiles(m_hwnd, TRUE);

        m_hdc = GetDC(m_hwnd);
        if (!m_hdc) {
            destroy();
            return false;
        }

        PIXELFORMATDESCRIPTOR pfd{};
        pfd.nSize = sizeof(pfd);
        pfd.nVersion = 1;
        pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
        pfd.iPixelType = PFD_TYPE_RGBA;
        pfd.cColorBits = 32;
        pfd.cDepthBits = 24;
        pfd.iLayerType = PFD_MAIN_PLANE;

        const int pf = ChoosePixelFormat(m_hdc, &pfd);
        if (pf == 0 || !SetPixelFormat(m_hdc, pf, &pfd)) {
            destroy();
            return false;
        }

        m_hglrc = wglCreateContext(m_hdc);
        if (!m_hglrc || !wglMakeCurrent(m_hdc, m_hglrc)) {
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

            ImGui_ImplWin32_InitForOpenGL(m_hwnd);
            ImGui_ImplOpenGL3_Init("#version 130");
            createBrushedMetalTexture();
        }
        wglMakeCurrent(nullptr, nullptr);

        m_timerId = SetTimer(m_hwnd, 1, 16, nullptr);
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

    void renderFrame() {
        if (!m_isOpen || !m_imguiCtx || !m_hdc || !m_hglrc) return;
        if (!wglMakeCurrent(m_hdc, m_hglrc)) return;

        ScopedImGuiContext guard(m_imguiCtx);
        ImGuiIO& io = ImGui::GetIO();

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplWin32_NewFrame();

        const float logicalW = static_cast<float>(m_width) / m_uiScale;
        const float logicalH = static_cast<float>(m_height) / m_uiScale;
        const uint32_t renderW = static_cast<uint32_t>(std::max<long>(1, std::lround(logicalW)));
        const uint32_t renderH = static_cast<uint32_t>(std::max<long>(1, std::lround(logicalH)));
        io.DisplaySize = ImVec2(logicalW, logicalH);
        io.DisplayFramebufferScale = ImVec2(m_uiScale, m_uiScale);
        if (io.MousePos.x > -1e10f && io.MousePos.y > -1e10f) {
            io.MousePos.x /= m_uiScale;
            io.MousePos.y /= m_uiScale;
        }

        ImGui::NewFrame();

        if (m_renderCb) {
            m_renderCb(renderW, renderH, m_scale);
        }

        ImGui::Render();
        glViewport(0, 0, static_cast<GLsizei>(m_width), static_cast<GLsizei>(m_height));
        glClearColor(0.106f, 0.106f, 0.118f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        SwapBuffers(m_hdc);
        wglMakeCurrent(nullptr, nullptr);
    }

    static LRESULT CALLBACK wndProcStatic(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (msg == WM_NCCREATE) {
            const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }
        auto* self = reinterpret_cast<WinPlatformWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (self) {
            return self->wndProc(hwnd, msg, wParam, lParam);
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    LRESULT wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (m_imguiCtx) {
            ScopedImGuiContext guard(m_imguiCtx);
            if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam)) {
                return 1;
            }
        }

        switch (msg) {
            case WM_SIZE:
                if (wParam != SIZE_MINIMIZED) {
                    m_width = std::max<uint32_t>(1, LOWORD(lParam));
                    m_height = std::max<uint32_t>(1, HIWORD(lParam));
                }
                return 0;
            case WM_TIMER:
                if (wParam == 1) renderFrame();
                return 0;
            case WM_PAINT: {
                PAINTSTRUCT ps{};
                BeginPaint(hwnd, &ps);
                renderFrame();
                EndPaint(hwnd, &ps);
                return 0;
            }
            case WM_DROPFILES: {
                HDROP hDrop = reinterpret_cast<HDROP>(wParam);
                const UINT count = DragQueryFileW(hDrop, 0xFFFFFFFFu, nullptr, 0);
                std::vector<std::string> paths;
                paths.reserve(count);
                for (UINT i = 0; i < count; ++i) {
                    const UINT chars = DragQueryFileW(hDrop, i, nullptr, 0);
                    std::wstring buf(chars + 1, L'\0');
                    DragQueryFileW(hDrop, i, &buf[0], chars + 1);
                    buf.resize(chars);
                    paths.push_back(wideToUtf8(buf));
                }
                POINT pt{};
                DragQueryPoint(hDrop, &pt);
                DragFinish(hDrop);
                if (m_fileDropCb && !paths.empty()) {
                    m_fileDropCb(paths, static_cast<float>(pt.x), static_cast<float>(pt.y));
                }
                return 0;
            }
            case WM_CLOSE:
                m_isOpen = false;
                if (!m_embedded) {
                    PostQuitMessage(0);
                }
                return 0;
            default:
                break;
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    HWND m_hwnd = nullptr;
    HDC m_hdc = nullptr;
    HGLRC m_hglrc = nullptr;
    UINT_PTR m_timerId = 0;
    GLuint m_noiseGlTex = 0;
    bool m_embedded = false;

    ImGuiContext* m_imguiCtx = nullptr;
    uint32_t m_width = 872;
    uint32_t m_height = 620;
    uint32_t m_minWidth = 872;
    uint32_t m_minHeight = 620;
    double m_scale = 1.0;
    float m_uiScale = 1.0f;
    bool m_isOpen = false;
    RenderCallback m_renderCb;
    FileDropCallback m_fileDropCb;
};

std::unique_ptr<PlatformWindow> PlatformWindow::create() {
    return std::make_unique<WinPlatformWindow>();
}

} // namespace cellular48

#endif // _WIN32

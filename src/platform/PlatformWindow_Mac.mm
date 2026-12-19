#import "PlatformWindow.hpp"

#include "ui/Theme.hpp"

#import <Cocoa/Cocoa.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <OpenGL/gl3.h>

#include <imgui.h>
#include <backends/imgui_impl_metal.h>
#include <backends/imgui_impl_opengl3.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <dlfcn.h>

namespace cellular48 {
class MacPlatformWindow;
}

namespace {

bool loadAssetPngRgba(const char* filename, std::vector<uint8_t>& outRgba, int& outW, int& outH) {
    if (!filename || !filename[0]) return false;
    @autoreleasepool {
        NSString* fname = [NSString stringWithUTF8String:filename];
        NSMutableArray<NSString*>* candidates = [NSMutableArray array];
        Dl_info info{};
        if (dladdr(reinterpret_cast<const void*>(&loadAssetPngRgba), &info) != 0 && info.dli_fname) {
            NSString* binPath = [NSString stringWithUTF8String:info.dli_fname];
            if (binPath) {
                NSString* binDir = [binPath stringByDeletingLastPathComponent];
                NSString* contentsDir = [binDir stringByDeletingLastPathComponent];
                [candidates addObject:[[contentsDir stringByAppendingPathComponent:@"Resources"] stringByAppendingPathComponent:fname]];
                NSString* bundleParent = [[contentsDir stringByDeletingLastPathComponent] stringByDeletingLastPathComponent];
                [candidates addObject:[[bundleParent stringByAppendingPathComponent:@"assets"] stringByAppendingPathComponent:fname]];
                [candidates addObject:[[[bundleParent stringByDeletingLastPathComponent] stringByAppendingPathComponent:@"assets"] stringByAppendingPathComponent:fname]];
            }
        }
        NSString* cwd = [[NSFileManager defaultManager] currentDirectoryPath];
        if (cwd) {
            [candidates addObject:[[cwd stringByAppendingPathComponent:@"assets"] stringByAppendingPathComponent:fname]];
        }

        NSData* data = nil;
        for (NSString* p in candidates) {
            if ([[NSFileManager defaultManager] fileExistsAtPath:p]) {
                data = [NSData dataWithContentsOfFile:p];
                if (data) break;
            }
        }
        if (!data) return false;

        NSBitmapImageRep* rep = [NSBitmapImageRep imageRepWithData:data];
        if (!rep) return false;
        CGImageRef cgImg = [rep CGImage];
        if (!cgImg) return false;

        outW = static_cast<int>(CGImageGetWidth(cgImg));
        outH = static_cast<int>(CGImageGetHeight(cgImg));
        if (outW <= 0 || outH <= 0) return false;

        outRgba.assign(static_cast<size_t>(outW) * static_cast<size_t>(outH) * 4u, 0u);
        CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
        CGContextRef ctx = CGBitmapContextCreate(outRgba.data(), static_cast<size_t>(outW), static_cast<size_t>(outH),
                                                 8, static_cast<size_t>(outW) * 4u, cs,
                                                 kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
        if (!ctx) {
            CGColorSpaceRelease(cs);
            return false;
        }
        CGContextDrawImage(ctx, CGRectMake(0, 0, outW, outH), cgImg);
        CGContextRelease(ctx);
        CGColorSpaceRelease(cs);
        return true;
    }
}

bool loadPadSiliconeRgba(std::vector<uint8_t>& outRgba, int& outW, int& outH) {
    return loadAssetPngRgba("pad_silicone.png", outRgba, outW, outH);
}

} // namespace

// =============================================================================
// Objective-C View hosting Dear ImGui (Metal primary + OpenGL 3.2 Core fallback)
// =============================================================================
@interface Cellular48MacView : NSView <NSWindowDelegate> {
    @public
    cellular48::MacPlatformWindow* owner;
    BOOL useMetal;

    // Metal state
    id<MTLDevice> metalDevice;
    id<MTLCommandQueue> metalCommandQueue;
    CAMetalLayer* metalLayer;
    MTLRenderPassDescriptor* metalPassDesc;
    id<MTLTexture> noiseMetalTexture;
    id<MTLTexture> padMetalTexture;
    id<MTLTexture> skinMetalTextures[6]; // chassis, lcdBg, padIdle, padActive, btnNormal, btnPressed

    // OpenGL 3.2 Core fallback state
    NSOpenGLContext* glContext;
    NSOpenGLPixelFormat* glPixelFormat;
    GLuint noiseGlTexture;
    GLuint padGlTexture;
    GLuint skinGlTextures[6];

    NSTimer* renderTimer;
    NSTrackingArea* trackingArea;
    double lastFrameTime;
    double lastInteractionTime;
    CGFloat lastDrawableW;
    CGFloat lastDrawableH;
    CGFloat lastBackingScale;
    float lastFontRasterScale;
}
- (instancetype)initWithFrame:(NSRect)frame owner:(cellular48::MacPlatformWindow*)winOwner;
- (void)startRenderTimer;
- (void)stopRenderTimer;
- (ImTextureID)noiseTextureId;
- (ImTextureID)padTextureId;
- (cellular48::SkinTextures)skinTextures;
- (void)renderFrame;
- (void)shutdownGraphics;
- (void)updateDrawableSize;
- (ImTextureID)noiseTextureId;
@end

namespace cellular48 {

class MacPlatformWindow final : public PlatformWindow {
public:
    MacPlatformWindow() = default;
    ~MacPlatformWindow() override { destroy(); }

    bool createEmbedded(void* parentNativeHandle,
                        uint32_t width,
                        uint32_t height,
                        RenderCallback renderCb) override {
        destroy();
        m_renderCb = std::move(renderCb);
        m_width = std::max<uint32_t>(320, width);
        m_height = std::max<uint32_t>(200, height);
        m_minWidth = m_width;
        m_minHeight = m_height;
        m_isFloating = false;

        initImGuiContext();

        NSView* parentView = (__bridge NSView*)parentNativeHandle;
        NSRect frame = NSMakeRect(0, 0, m_width, m_height);
        m_view = [[Cellular48MacView alloc] initWithFrame:frame owner:this];
        if (!m_view) {
            destroyImGuiContext();
            return false;
        }
        [m_view setAutoresizingMask:(NSViewWidthSizable | NSViewHeightSizable)];
        if (parentView) {
            [parentView addSubview:m_view];
        }
        m_isOpen = true;
        [m_view startRenderTimer];
        return true;
    }

    bool createFloating(const std::string& title,
                        uint32_t width,
                        uint32_t height,
                        RenderCallback renderCb) override {
        destroy();
        m_renderCb = std::move(renderCb);
        m_width = std::max<uint32_t>(320, width);
        m_height = std::max<uint32_t>(200, height);
        m_minWidth = m_width;
        m_minHeight = m_height;
        m_isFloating = true;

        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];

        initImGuiContext();

        NSRect frame = NSMakeRect(120, 120, m_width, m_height);
        NSWindowStyleMask style = NSWindowStyleMaskTitled |
                                  NSWindowStyleMaskClosable |
                                  NSWindowStyleMaskMiniaturizable;
        m_window = [[NSWindow alloc] initWithContentRect:frame
                                               styleMask:style
                                                 backing:NSBackingStoreBuffered
                                                   defer:NO];
        if (!m_window) {
            destroyImGuiContext();
            return false;
        }

        [m_window setTitle:[NSString stringWithUTF8String:title.c_str()]];
        [m_window setReleasedWhenClosed:NO];
        [m_window setContentMinSize:NSMakeSize(m_width, m_height)];
        [m_window setContentMaxSize:NSMakeSize(m_width, m_height)];

        m_view = [[Cellular48MacView alloc] initWithFrame:NSMakeRect(0, 0, m_width, m_height) owner:this];
        if (!m_view) {
            [m_window close];
            m_window = nil;
            destroyImGuiContext();
            return false;
        }
        [m_window setContentView:m_view];
        [m_window setDelegate:m_view];
        [m_window makeFirstResponder:m_view];
        [m_window center];

        m_isOpen = true;
        [m_view startRenderTimer];
        return true;
    }

    void destroy() override {
        if (m_view) {
            [m_view stopRenderTimer];
            [m_view shutdownGraphics];
            [m_view removeFromSuperview];
            m_view->owner = nullptr;
            m_view = nil;
        }
        if (m_window) {
            [m_window setDelegate:nil];
            [m_window close];
            m_window = nil;
        }
        destroyImGuiContext();
        m_isOpen = false;
    }

    void setSize(uint32_t width, uint32_t height) override {
        m_width = std::max<uint32_t>(m_minWidth, width);
        m_height = std::max<uint32_t>(m_minHeight, height);
        if (m_imguiCtx) {
            ScopedImGuiContext guard(m_imguiCtx);
            ImGui::GetIO().DisplaySize = ImVec2(static_cast<float>(m_width) / m_uiScale,
                                                static_cast<float>(m_height) / m_uiScale);
        }
        if (m_window) {
            [m_window setContentMinSize:NSMakeSize(m_width, m_height)];
            [m_window setContentMaxSize:NSMakeSize(m_width, m_height)];
            [m_window setContentSize:NSMakeSize(m_width, m_height)];
        }
        if (m_view) {
            [m_view setFrameSize:NSMakeSize(m_width, m_height)];
            [m_view updateDrawableSize];
        }
    }

    void setMinSize(uint32_t minWidth, uint32_t minHeight) override {
        m_minWidth = std::max<uint32_t>(320, minWidth);
        m_minHeight = std::max<uint32_t>(200, minHeight);
        if (m_window) {
            [m_window setContentMinSize:NSMakeSize(m_minWidth, m_minHeight)];
            NSRect contentRect = [m_window contentRectForFrameRect:m_window.frame];
            if (contentRect.size.width < m_minWidth || contentRect.size.height < m_minHeight) {
                [m_window setContentSize:NSMakeSize(
                    std::max<CGFloat>(contentRect.size.width, m_minWidth),
                    std::max<CGFloat>(contentRect.size.height, m_minHeight))];
            }
        }
    }

    void setScale(double scale) override {
        m_scale = std::max(0.5, std::min(4.0, scale));
        if (m_imguiCtx) {
            ScopedImGuiContext guard(m_imguiCtx);
            ImGui::GetIO().DisplayFramebufferScale = ImVec2(static_cast<float>(m_scale) * m_uiScale,
                                                            static_cast<float>(m_scale) * m_uiScale);
        }
        if (m_view) {
            [m_view updateDrawableSize];
        }
    }

    void setUiScale(float uiScale) override {
        m_uiScale = std::max(0.5f, std::min(2.0f, uiScale));
        if (m_view) {
            [m_view updateDrawableSize];
        }
    }

    float getUiScale() const noexcept override {
        return m_uiScale;
    }

    void show() override {
        if (m_window) {
            [m_window makeKeyAndOrderFront:nil];
            [NSApp activateIgnoringOtherApps:YES];
        }
        if (m_view) {
            [m_view setHidden:NO];
        }
    }

    void hide() override {
        if (m_window) {
            [m_window orderOut:nil];
        }
        if (m_view) {
            [m_view setHidden:YES];
        }
    }

    void runEventLoop() override {
        if (!m_isFloating) return;
        show();
        [NSApp run];
    }

    void requestClose() override {
        m_isOpen = false;
        if (m_window) {
            [m_window close];
        }
        if (m_isFloating) {
            [NSApp stop:nil];
        }
    }

    bool isOpen() const override {
        return m_isOpen;
    }

    void setFileDropCallback(FileDropCallback cb) override {
        m_fileDropCb = std::move(cb);
    }

    ImTextureID getNoiseTexture() const noexcept override {
        return m_view ? [m_view noiseTextureId] : static_cast<ImTextureID>(0);
    }

    ImTextureID getPadTexture() const noexcept override {
        return m_view ? [m_view padTextureId] : static_cast<ImTextureID>(0);
    }

    SkinTextures getSkinTextures() const noexcept override {
        return m_view ? [m_view skinTextures] : SkinTextures{};
    }

    bool revealFileInExplorer(const std::string& filePath) override {
        if (filePath.empty()) return false;
        @autoreleasepool {
            NSString* nsPath = [NSString stringWithUTF8String:filePath.c_str()];
            if (!nsPath) return false;
            NSURL* url = [NSURL fileURLWithPath:nsPath];
            if (!url) return false;
            [[NSWorkspace sharedWorkspace] activateFileViewerSelectingURLs:@[url]];
            return true;
        }
    }

    std::string openFileDialog(const std::string& title,
                               const std::vector<std::string>& allowedExtensions,
                               const std::string& initialDir = "") override {
        @autoreleasepool {
            NSOpenPanel* panel = [NSOpenPanel openPanel];
            [panel setTitle:[NSString stringWithUTF8String:title.c_str()]];
            [panel setCanChooseFiles:YES];
            [panel setCanChooseDirectories:NO];
            [panel setAllowsMultipleSelection:NO];
            if (!initialDir.empty()) {
                NSString* nsDir = [NSString stringWithUTF8String:initialDir.c_str()];
                if (nsDir && [[NSFileManager defaultManager] fileExistsAtPath:nsDir]) {
                    [panel setDirectoryURL:[NSURL fileURLWithPath:nsDir isDirectory:YES]];
                }
            }
            if (!allowedExtensions.empty()) {
                NSMutableArray<NSString*>* types = [NSMutableArray array];
                for (const auto& ext : allowedExtensions) {
                    [types addObject:[NSString stringWithUTF8String:ext.c_str()]];
                }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
                [panel setAllowedFileTypes:types];
#pragma clang diagnostic pop
            }
            if ([panel runModal] == NSModalResponseOK && panel.URL) {
                const char* utf8 = [panel.URL.path UTF8String];
                return utf8 ? std::string(utf8) : std::string();
            }
            return {};
        }
    }

    std::string saveFileDialog(const std::string& title,
                               const std::string& defaultFileName,
                               const std::string& extension,
                               const std::string& initialDir = "") override {
        @autoreleasepool {
            NSSavePanel* panel = [NSSavePanel savePanel];
            [panel setTitle:[NSString stringWithUTF8String:title.c_str()]];
            if (!initialDir.empty()) {
                NSString* nsDir = [NSString stringWithUTF8String:initialDir.c_str()];
                if (nsDir && [[NSFileManager defaultManager] fileExistsAtPath:nsDir]) {
                    [panel setDirectoryURL:[NSURL fileURLWithPath:nsDir isDirectory:YES]];
                }
            }
            if (!defaultFileName.empty()) {
                [panel setNameFieldStringValue:[NSString stringWithUTF8String:defaultFileName.c_str()]];
            }
            if (!extension.empty()) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
                [panel setAllowedFileTypes:@[[NSString stringWithUTF8String:extension.c_str()]]];
#pragma clang diagnostic pop
            }
            if ([panel runModal] == NSModalResponseOK && panel.URL) {
                const char* utf8 = [panel.URL.path UTF8String];
                return utf8 ? std::string(utf8) : std::string();
            }
            return {};
        }
    }

    std::string selectFolderDialog(const std::string& title,
                                   const std::string& initialDir = "") override {
        @autoreleasepool {
            NSOpenPanel* panel = [NSOpenPanel openPanel];
            [panel setTitle:[NSString stringWithUTF8String:title.c_str()]];
            [panel setCanChooseFiles:NO];
            [panel setCanChooseDirectories:YES];
            [panel setCanCreateDirectories:YES];
            [panel setAllowsMultipleSelection:NO];
            if (!initialDir.empty()) {
                NSString* nsDir = [NSString stringWithUTF8String:initialDir.c_str()];
                if (nsDir && [[NSFileManager defaultManager] fileExistsAtPath:nsDir]) {
                    [panel setDirectoryURL:[NSURL fileURLWithPath:nsDir isDirectory:YES]];
                }
            }
            if ([panel runModal] == NSModalResponseOK && panel.URL) {
                const char* utf8 = [panel.URL.path UTF8String];
                return utf8 ? std::string(utf8) : std::string();
            }
            return {};
        }
    }

    // Internal accessors for Cellular48MacView
    ImGuiContext* imguiContext() const noexcept { return m_imguiCtx; }
    uint32_t width() const noexcept { return m_width; }
    uint32_t height() const noexcept { return m_height; }
    double scale() const noexcept { return m_scale; }
    bool isFloating() const noexcept { return m_isFloating; }

    void invokeRender(uint32_t w, uint32_t h, double s) {
        m_width = w;
        m_height = h;
        m_scale = s;
        if (m_renderCb) {
            m_renderCb(w, h, s);
        }
    }

    void invokeFileDrop(const std::vector<std::string>& paths, float x, float y) {
        if (m_fileDropCb) {
            m_fileDropCb(paths, x, y);
        }
    }

    void markClosedFromWindow() {
        m_isOpen = false;
        if (m_isFloating) {
            [NSApp stop:nil];
        }
    }

private:
    void initImGuiContext() {
        m_imguiCtx = ImGui::CreateContext();
        ScopedImGuiContext guard(m_imguiCtx);
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr; // Do not pollute working dir with imgui.ini
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        CGFloat backingScale = [NSScreen mainScreen] ? [NSScreen mainScreen].backingScaleFactor : 1.0;
        if (backingScale < 1.0) backingScale = 1.0;
        const float fontScale = std::max(0.75f, std::min(3.0f, static_cast<float>(backingScale) * m_uiScale));
        Theme::apply(ImGui::GetStyle(), fontScale);
        Theme::loadFonts(io, fontScale);
    }

    void destroyImGuiContext() {
        if (m_imguiCtx) {
            Theme::unloadFontsForContext(m_imguiCtx);
            ImGui::DestroyContext(m_imguiCtx);
            m_imguiCtx = nullptr;
        }
    }

    ImGuiContext* m_imguiCtx = nullptr;
    NSWindow* m_window = nil;
    Cellular48MacView* m_view = nil;
    uint32_t m_width = 920;
    uint32_t m_height = 400;
    uint32_t m_minWidth = 920;
    uint32_t m_minHeight = 400;
    double m_scale = 1.0;
    float m_uiScale = 1.0f;
    bool m_isFloating = false;
    bool m_isOpen = false;
    RenderCallback m_renderCb;
    FileDropCallback m_fileDropCb;
};

std::unique_ptr<PlatformWindow> PlatformWindow::create() {
    return std::make_unique<MacPlatformWindow>();
}

} // namespace cellular48

// =============================================================================
// Cellular48MacView Implementation
// =============================================================================
@implementation Cellular48MacView

- (instancetype)initWithFrame:(NSRect)frame owner:(cellular48::MacPlatformWindow*)winOwner {
    self = [super initWithFrame:frame];
    if (!self) return nil;

    owner = winOwner;
    lastFrameTime = CACurrentMediaTime();

    // Register for OS file drag & drop (macOS 10.13 compatible)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    [self registerForDraggedTypes:@[NSFilenamesPboardType]];
#pragma clang diagnostic pop

    // Runtime GPU check: prefer Metal, fall back to OpenGL 3.2 Core (SPEC Section 1)
    metalDevice = MTLCreateSystemDefaultDevice();
    if (metalDevice != nil) {
        useMetal = YES;
        [self setWantsLayer:YES];
        metalLayer = [CAMetalLayer layer];
        metalLayer.device = metalDevice;
        metalLayer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        metalLayer.framebufferOnly = YES;
        [self setLayer:metalLayer];

        metalCommandQueue = [metalDevice newCommandQueue];
        metalPassDesc = [MTLRenderPassDescriptor renderPassDescriptor];

        // Create procedural 256x256 seamless horizontal brushed metal texture
        {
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
                // Two passes for seamless horizontal wrapping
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
                    pixels[idx + 2] = static_cast<uint8_t>(std::min(255.0f, val + 3.0f)); // subtle cool steel tint
                    pixels[idx + 3] = 255;
                }
            }
            MTLTextureDescriptor* desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                            width:256
                                                                                           height:256
                                                                                        mipmapped:NO];
            desc.usage = MTLTextureUsageShaderRead;
            noiseMetalTexture = [metalDevice newTextureWithDescriptor:desc];
            [noiseMetalTexture replaceRegion:MTLRegionMake2D(0, 0, 256, 256)
                                 mipmapLevel:0
                                   withBytes:pixels.data()
                                 bytesPerRow:256 * 4];
        }

        // Load silicone pad shading PNG texture (multiplied with Deep Sage tint in HardwareWidgets)
        {
            std::vector<uint8_t> padRgba;
            int pw = 0, ph = 0;
            if (loadPadSiliconeRgba(padRgba, pw, ph)) {
                MTLTextureDescriptor* pdesc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                                 width:static_cast<NSUInteger>(pw)
                                                                                                height:static_cast<NSUInteger>(ph)
                                                                                             mipmapped:NO];
                pdesc.usage = MTLTextureUsageShaderRead;
                padMetalTexture = [metalDevice newTextureWithDescriptor:pdesc];
                [padMetalTexture replaceRegion:MTLRegionMake2D(0, 0, static_cast<NSUInteger>(pw), static_cast<NSUInteger>(ph))
                                   mipmapLevel:0
                                     withBytes:padRgba.data()
                                   bytesPerRow:static_cast<NSUInteger>(pw) * 4u];
            }
        }

        // Load 2x Retina Hardware Skin PNG textures (chassis, dark amber LCD, pads, 9-slice buttons)
        {
            const char* kSkinFiles[6] = {
                "chassis_2x.png", "lcd_bg.png", "pad_idle.png",
                "pad_active.png", "btn_normal.png", "btn_pressed.png"
            };
            for (int si = 0; si < 6; ++si) {
                std::vector<uint8_t> rgba;
                int sw = 0, sh = 0;
                if (loadAssetPngRgba(kSkinFiles[si], rgba, sw, sh)) {
                    MTLTextureDescriptor* sdesc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                                     width:static_cast<NSUInteger>(sw)
                                                                                                    height:static_cast<NSUInteger>(sh)
                                                                                                 mipmapped:NO];
                    sdesc.usage = MTLTextureUsageShaderRead;
                    skinMetalTextures[si] = [metalDevice newTextureWithDescriptor:sdesc];
                    [skinMetalTextures[si] replaceRegion:MTLRegionMake2D(0, 0, static_cast<NSUInteger>(sw), static_cast<NSUInteger>(sh))
                                             mipmapLevel:0
                                               withBytes:rgba.data()
                                             bytesPerRow:static_cast<NSUInteger>(sw) * 4u];
                }
            }
        }

        cellular48::ScopedImGuiContext guard(owner->imguiContext());
        ImGui_ImplMetal_Init(metalDevice);
    } else {
        useMetal = NO;
        NSOpenGLPixelFormatAttribute attrs[] = {
            NSOpenGLPFAOpenGLProfile, NSOpenGLProfileVersion3_2Core,
            NSOpenGLPFAColorSize, 24,
            NSOpenGLPFAAlphaSize, 8,
            NSOpenGLPFADoubleBuffer,
            NSOpenGLPFAAccelerated,
            0
        };
        glPixelFormat = [[NSOpenGLPixelFormat alloc] initWithAttributes:attrs];
        glContext = [[NSOpenGLContext alloc] initWithFormat:glPixelFormat shareContext:nil];
        [glContext setView:self];
        [glContext makeCurrentContext];

        // Create procedural 256x256 seamless horizontal brushed metal texture for OpenGL fallback
        {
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
            glGenTextures(1, &noiseGlTexture);
            glBindTexture(GL_TEXTURE_2D, noiseGlTexture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            glBindTexture(GL_TEXTURE_2D, 0);
        }

        // Load silicone pad shading PNG texture for OpenGL fallback
        {
            std::vector<uint8_t> padRgba;
            int pw = 0, ph = 0;
            if (loadPadSiliconeRgba(padRgba, pw, ph)) {
                glGenTextures(1, &padGlTexture);
                glBindTexture(GL_TEXTURE_2D, padGlTexture);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, pw, ph, 0, GL_RGBA, GL_UNSIGNED_BYTE, padRgba.data());
                glBindTexture(GL_TEXTURE_2D, 0);
            }
        }

        // Load 2x Retina Hardware Skin PNG textures for OpenGL fallback
        {
            const char* kSkinFiles[6] = {
                "chassis_2x.png", "lcd_bg.png", "pad_idle.png",
                "pad_active.png", "btn_normal.png", "btn_pressed.png"
            };
            for (int si = 0; si < 6; ++si) {
                std::vector<uint8_t> rgba;
                int sw = 0, sh = 0;
                if (loadAssetPngRgba(kSkinFiles[si], rgba, sw, sh)) {
                    glGenTextures(1, &skinGlTextures[si]);
                    glBindTexture(GL_TEXTURE_2D, skinGlTextures[si]);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, sw, sh, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
                    glBindTexture(GL_TEXTURE_2D, 0);
                }
            }
        }

        cellular48::ScopedImGuiContext guard(owner->imguiContext());
        ImGui_ImplOpenGL3_Init("#version 150");
    }

    [self updateDrawableSize];
    return self;
}

- (BOOL)isFlipped {
    return YES;
}

- (BOOL)acceptsFirstResponder {
    return YES;
}

- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    if (trackingArea) {
        [self removeTrackingArea:trackingArea];
        trackingArea = nil;
    }
    NSTrackingAreaOptions opts = NSTrackingMouseMoved |
                                 NSTrackingMouseEnteredAndExited |
                                 NSTrackingActiveAlways |
                                 NSTrackingInVisibleRect;
    trackingArea = [[NSTrackingArea alloc] initWithRect:self.bounds options:opts owner:self userInfo:nil];
    [self addTrackingArea:trackingArea];
}

- (void)updateDrawableSize {
    if (!owner) return;
    CGFloat backingScale = self.window ? self.window.backingScaleFactor : [NSScreen mainScreen].backingScaleFactor;
    if (backingScale < 1.0) backingScale = 1.0;

    NSRect bounds = self.bounds;
    const CGFloat dw = std::max<CGFloat>(1.0, bounds.size.width * backingScale);
    const CGFloat dh = std::max<CGFloat>(1.0, bounds.size.height * backingScale);
    if (dw == lastDrawableW && dh == lastDrawableH && backingScale == lastBackingScale) {
        return;
    }
    lastDrawableW = dw;
    lastDrawableH = dh;
    lastBackingScale = backingScale;

    if (useMetal && metalLayer) {
        metalLayer.contentsScale = backingScale;
        metalLayer.drawableSize = CGSizeMake(dw, dh);
    } else if (glContext) {
        [glContext update];
    }
}

- (void)setFrameSize:(NSSize)newSize {
    [super setFrameSize:newSize];
    [self updateDrawableSize];
}

- (void)startRenderTimer {
    if (renderTimer) return;
    renderTimer = [NSTimer timerWithTimeInterval:(1.0 / 60.0)
                                          target:self
                                        selector:@selector(renderFrame)
                                        userInfo:nil
                                         repeats:YES];
    [[NSRunLoop mainRunLoop] addTimer:renderTimer forMode:NSRunLoopCommonModes];
}

- (void)stopRenderTimer {
    if (renderTimer) {
        [renderTimer invalidate];
        renderTimer = nil;
    }
}

- (ImTextureID)noiseTextureId {
    if (useMetal) {
        return static_cast<ImTextureID>(reinterpret_cast<uintptr_t>((__bridge void*)noiseMetalTexture));
    }
    return static_cast<ImTextureID>(static_cast<uintptr_t>(noiseGlTexture));
}

- (ImTextureID)padTextureId {
    if (useMetal) {
        return static_cast<ImTextureID>(reinterpret_cast<uintptr_t>((__bridge void*)padMetalTexture));
    }
    return static_cast<ImTextureID>(static_cast<uintptr_t>(padGlTexture));
}

- (cellular48::SkinTextures)skinTextures {
    cellular48::SkinTextures st{};
    auto getTex = [&](int idx) -> ImTextureID {
        if (useMetal) {
            return static_cast<ImTextureID>(reinterpret_cast<uintptr_t>((__bridge void*)skinMetalTextures[idx]));
        }
        return static_cast<ImTextureID>(static_cast<uintptr_t>(skinGlTextures[idx]));
    };
    st.chassis    = getTex(0);
    st.lcdBg      = getTex(1);
    st.padIdle    = getTex(2);
    st.padActive  = getTex(3);
    st.btnNormal  = getTex(4);
    st.btnPressed = getTex(5);
    return st;
}

- (void)shutdownGraphics {
    if (!owner || !owner->imguiContext()) return;
    cellular48::ScopedImGuiContext guard(owner->imguiContext());
    if (useMetal) {
        ImGui_ImplMetal_Shutdown();
        for (int si = 0; si < 6; ++si) skinMetalTextures[si] = nil;
        padMetalTexture = nil;
        noiseMetalTexture = nil;
        metalPassDesc = nil;
        metalCommandQueue = nil;
        metalLayer = nil;
        metalDevice = nil;
    } else {
        if (glContext) {
            [glContext makeCurrentContext];
            for (int si = 0; si < 6; ++si) {
                if (skinGlTextures[si] != 0) {
                    glDeleteTextures(1, &skinGlTextures[si]);
                    skinGlTextures[si] = 0;
                }
            }
            if (padGlTexture != 0) {
                glDeleteTextures(1, &padGlTexture);
                padGlTexture = 0;
            }
            if (noiseGlTexture != 0) {
                glDeleteTextures(1, &noiseGlTexture);
                noiseGlTexture = 0;
            }
            ImGui_ImplOpenGL3_Shutdown();
            [NSOpenGLContext clearCurrentContext];
            glContext = nil;
            glPixelFormat = nil;
        }
    }
}

- (void)renderFrame {
    if (!owner || !owner->imguiContext() || self.isHidden || !self.window || !self.window.isVisible) return;

    const double now = CACurrentMediaTime();
    if ([NSEvent pressedMouseButtons] != 0) {
        lastInteractionTime = now;
    }
    // Adaptive frame rate: 60 FPS during active interaction, 30 FPS during idle/playback
    const double dt = now - lastFrameTime;
    if ((now - lastInteractionTime) > 0.5 && dt > 0.0 && dt < (1.0 / 30.0 - 0.002)) {
        return;
    }
    lastFrameTime = now;

    cellular48::ScopedImGuiContext guard(owner->imguiContext());
    ImGuiIO& io = ImGui::GetIO();
    io.DeltaTime = (dt > 0.0 && dt < 0.25) ? static_cast<float>(dt) : (1.0f / 30.0f);

    NSRect bounds = self.bounds;
    const uint32_t w = static_cast<uint32_t>(std::max<CGFloat>(1.0, bounds.size.width));
    const uint32_t h = static_cast<uint32_t>(std::max<CGFloat>(1.0, bounds.size.height));
    CGFloat backingScale = self.window ? self.window.backingScaleFactor : [NSScreen mainScreen].backingScaleFactor;
    if (backingScale < 1.0) backingScale = 1.0;

    const float uiScale = owner->getUiScale();
    const float logicalW = static_cast<float>(w) / uiScale;
    const float logicalH = static_cast<float>(h) / uiScale;
    const uint32_t renderW = static_cast<uint32_t>(std::max<long>(1, std::lround(logicalW)));
    const uint32_t renderH = static_cast<uint32_t>(std::max<long>(1, std::lround(logicalH)));

    io.DisplaySize = ImVec2(logicalW, logicalH);
    io.DisplayFramebufferScale = ImVec2(static_cast<float>(backingScale) * uiScale,
                                        static_cast<float>(backingScale) * uiScale);

    // 1:1 physical pixel-matched font atlas rebuild when display backingScale or uiScale changes
    const float desiredFontScale = std::max(0.75f, std::min(3.0f, static_cast<float>(backingScale) * uiScale));
    if (std::fabs(desiredFontScale - lastFontRasterScale) > 0.02f) {
        lastFontRasterScale = desiredFontScale;
        cellular48::Theme::loadFonts(io, desiredFontScale);
        if (useMetal && metalDevice) {
            ImGui_ImplMetal_DestroyFontsTexture();
            ImGui_ImplMetal_CreateFontsTexture(metalDevice);
        } else if (glContext) {
            [glContext makeCurrentContext];
            ImGui_ImplOpenGL3_DestroyFontsTexture();
            ImGui_ImplOpenGL3_CreateFontsTexture();
        }
    }

    if (useMetal) {
        @autoreleasepool {
            [self updateDrawableSize];
            id<CAMetalDrawable> drawable = [metalLayer nextDrawable];
            if (!drawable) return;

            metalPassDesc.colorAttachments[0].texture = drawable.texture;
            metalPassDesc.colorAttachments[0].loadAction = MTLLoadActionClear;
            metalPassDesc.colorAttachments[0].storeAction = MTLStoreActionStore;
            metalPassDesc.colorAttachments[0].clearColor = MTLClearColorMake(0.106, 0.106, 0.118, 1.0);

            ImGui_ImplMetal_NewFrame(metalPassDesc);
            ImGui::NewFrame();
            owner->invokeRender(renderW, renderH, static_cast<double>(backingScale));
            ImGui::Render();

            id<MTLCommandBuffer> cmdBuf = [metalCommandQueue commandBuffer];
            id<MTLRenderCommandEncoder> encoder = [cmdBuf renderCommandEncoderWithDescriptor:metalPassDesc];
            ImGui_ImplMetal_RenderDrawData(ImGui::GetDrawData(), cmdBuf, encoder);
            [encoder endEncoding];
            [cmdBuf presentDrawable:drawable];
            [cmdBuf commit];
        }
    } else if (glContext) {
        [glContext makeCurrentContext];
        glViewport(0, 0,
                   static_cast<GLsizei>(w * backingScale),
                   static_cast<GLsizei>(h * backingScale));
        glClearColor(0.106f, 0.106f, 0.118f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);

        ImGui_ImplOpenGL3_NewFrame();
        ImGui::NewFrame();
        owner->invokeRender(renderW, renderH, static_cast<double>(backingScale));
        ImGui::Render();
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

        [glContext flushBuffer];
    }
}

// =============================================================================
// Input Events (All guarded by ScopedImGuiContext!)
// =============================================================================
- (void)updateModifiers:(NSEventModifierFlags)flags {
    if (!owner || !owner->imguiContext()) return;
    cellular48::ScopedImGuiContext guard(owner->imguiContext());
    ImGuiIO& io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiMod_Shift, (flags & NSEventModifierFlagShift) != 0);
    io.AddKeyEvent(ImGuiMod_Alt,   (flags & NSEventModifierFlagOption) != 0);
    io.AddKeyEvent(ImGuiMod_Ctrl,  (flags & NSEventModifierFlagControl) != 0);
    io.AddKeyEvent(ImGuiMod_Super, (flags & NSEventModifierFlagCommand) != 0);
}

- (void)updateMousePos:(NSEvent*)event {
    if (!owner || !owner->imguiContext()) return;
    cellular48::ScopedImGuiContext guard(owner->imguiContext());
    NSPoint pt = [self convertPoint:[event locationInWindow] fromView:nil];
    const float uiScale = owner->getUiScale();
    ImGui::GetIO().AddMousePosEvent(static_cast<float>(pt.x) / uiScale, static_cast<float>(pt.y) / uiScale);
}

- (void)mouseMoved:(NSEvent*)event        { [self updateMousePos:event]; [self updateModifiers:event.modifierFlags]; }
- (void)mouseDragged:(NSEvent*)event      { [self updateMousePos:event]; [self updateModifiers:event.modifierFlags]; }
- (void)rightMouseDragged:(NSEvent*)event { [self updateMousePos:event]; [self updateModifiers:event.modifierFlags]; }

- (void)mouseDown:(NSEvent*)event {
    if (!owner || !owner->imguiContext()) return;
    [self.window makeFirstResponder:self];
    [self updateMousePos:event];
    [self updateModifiers:event.modifierFlags];
    cellular48::ScopedImGuiContext guard(owner->imguiContext());
    ImGui::GetIO().AddMouseButtonEvent(0, true);
}

- (void)mouseUp:(NSEvent*)event {
    if (!owner || !owner->imguiContext()) return;
    [self updateMousePos:event];
    [self updateModifiers:event.modifierFlags];
    cellular48::ScopedImGuiContext guard(owner->imguiContext());
    ImGui::GetIO().AddMouseButtonEvent(0, false);
}

- (void)rightMouseDown:(NSEvent*)event {
    if (!owner || !owner->imguiContext()) return;
    [self.window makeFirstResponder:self];
    [self updateMousePos:event];
    [self updateModifiers:event.modifierFlags];
    cellular48::ScopedImGuiContext guard(owner->imguiContext());
    ImGui::GetIO().AddMouseButtonEvent(1, true);
}

- (void)rightMouseUp:(NSEvent*)event {
    if (!owner || !owner->imguiContext()) return;
    [self updateMousePos:event];
    [self updateModifiers:event.modifierFlags];
    cellular48::ScopedImGuiContext guard(owner->imguiContext());
    ImGui::GetIO().AddMouseButtonEvent(1, false);
}

- (void)scrollWheel:(NSEvent*)event {
    if (!owner || !owner->imguiContext()) return;
    [self updateModifiers:event.modifierFlags];
    cellular48::ScopedImGuiContext guard(owner->imguiContext());
    const double scale = [event hasPreciseScrollingDeltas] ? 0.1 : 0.5;
    ImGui::GetIO().AddMouseWheelEvent(static_cast<float>(event.scrollingDeltaX * scale),
                                      static_cast<float>(event.scrollingDeltaY * scale));
}

- (void)flagsChanged:(NSEvent*)event {
    [self updateModifiers:event.modifierFlags];
}

static ImGuiKey mapMacKeyEvent(NSEvent* event) {
    switch (event.keyCode) {
        case 53:  return ImGuiKey_Escape;
        case 36:  return ImGuiKey_Enter;
        case 48:  return ImGuiKey_Tab;
        case 51:  return ImGuiKey_Backspace;
        case 117: return ImGuiKey_Delete;
        case 123: return ImGuiKey_LeftArrow;
        case 124: return ImGuiKey_RightArrow;
        case 125: return ImGuiKey_DownArrow;
        case 126: return ImGuiKey_UpArrow;
        case 49:  return ImGuiKey_Space;
        default: break;
    }
    NSString* noMod = event.charactersIgnoringModifiers;
    if (noMod && noMod.length > 0) {
        unichar ch = [noMod characterAtIndex:0];
        if (ch >= 'a' && ch <= 'z') return static_cast<ImGuiKey>(ImGuiKey_A + (ch - 'a'));
        if (ch >= 'A' && ch <= 'Z') return static_cast<ImGuiKey>(ImGuiKey_A + (ch - 'A'));
        if (ch >= '0' && ch <= '9') return static_cast<ImGuiKey>(ImGuiKey_0 + (ch - '0'));
    }
    return ImGuiKey_None;
}

- (void)keyDown:(NSEvent*)event {
    if (!owner || !owner->imguiContext()) return;
    [self updateModifiers:event.modifierFlags];
    cellular48::ScopedImGuiContext guard(owner->imguiContext());
    ImGuiIO& io = ImGui::GetIO();
    ImGuiKey k = mapMacKeyEvent(event);
    if (k != ImGuiKey_None) {
        io.AddKeyEvent(k, true);
    }
    NSString* chars = event.characters;
    if (chars && chars.length > 0) {
        for (NSUInteger i = 0; i < chars.length; ++i) {
            unichar c = [chars characterAtIndex:i];
            if (c >= 32 && c != 127) {
                io.AddInputCharacter(c);
            }
        }
    }
}

- (void)keyUp:(NSEvent*)event {
    if (!owner || !owner->imguiContext()) return;
    [self updateModifiers:event.modifierFlags];
    cellular48::ScopedImGuiContext guard(owner->imguiContext());
    ImGuiKey k = mapMacKeyEvent(event);
    if (k != ImGuiKey_None) {
        ImGui::GetIO().AddKeyEvent(k, false);
    }
}

// =============================================================================
// OS File Drag & Drop
// =============================================================================
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender {
    (void)sender;
    return NSDragOperationCopy;
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender {
    if (!owner || !owner->imguiContext()) return NO;
    cellular48::ScopedImGuiContext guard(owner->imguiContext());
    NSPasteboard* pb = [sender draggingPasteboard];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    NSArray* files = [pb propertyListForType:NSFilenamesPboardType];
#pragma clang diagnostic pop
    if (!files || files.count == 0) return NO;

    std::vector<std::string> paths;
    for (id item in files) {
        if ([item isKindOfClass:[NSString class]]) {
            const char* utf8 = [(NSString*)item UTF8String];
            if (utf8) paths.emplace_back(utf8);
        }
    }
    NSPoint pt = [self convertPoint:[sender draggingLocation] fromView:nil];
    owner->invokeFileDrop(paths, static_cast<float>(pt.x), static_cast<float>(pt.y));
    return YES;
}

- (void)windowWillClose:(NSNotification*)notification {
    (void)notification;
    if (owner) {
        owner->markClosedFromWindow();
    }
}

@end

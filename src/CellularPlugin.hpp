#pragma once

#include "engine/DrumEngine.hpp"
#include "platform/PlatformWindow.hpp"
#include "ui/MainEditor.hpp"

#include <clap/clap.h>
#include <clap/helpers/plugin.hh>

#include <atomic>
#include <memory>

namespace cellular48 {

using ClapPluginBase = clap::helpers::Plugin<
    clap::helpers::MisbehaviourHandler::Ignore,
    clap::helpers::CheckingLevel::Minimal>;

enum ParamId : clap_id {
    kParamMasterGain = 0,
    kParamHiHatOpenness = 1,
    kParamCount = 2
};

class CellularPlugin final : public ClapPluginBase {
public:
    static const clap_plugin_descriptor* getDescriptor() noexcept;

    explicit CellularPlugin(const clap_host* host);
    ~CellularPlugin() override;

    DrumEngine& engine() noexcept { return m_engine; }

protected:
    // clap_plugin
    bool init() noexcept override;
    bool activate(double sampleRate, uint32_t minFrameCount, uint32_t maxFrameCount) noexcept override;
    void deactivate() noexcept override;
    bool startProcessing() noexcept override;
    void stopProcessing() noexcept override;
    void reset() noexcept override;
    clap_process_status process(const clap_process* process) noexcept override;
    void onMainThread() noexcept override;

    // clap_plugin_latency (1ms lookahead when Safety Limiter is ON, 0 when OFF)
    bool implementsLatency() const noexcept override { return true; }
    uint32_t latencyGet() const noexcept override;

    // clap_plugin_tail (prevents DAWs like Cubase ASIO-Guard from prematurely cutting one-shot tails)
    bool implementsTail() const noexcept override { return true; }
    uint32_t tailGet() const noexcept override;

    // clap_plugin_audio_ports (8 stereo output buses)
    bool implementsAudioPorts() const noexcept override { return true; }
    uint32_t audioPortsCount(bool isInput) const noexcept override;
    bool audioPortsInfo(uint32_t index, bool isInput, clap_audio_port_info* info) const noexcept override;

    // clap_plugin_note_ports (1 note input)
    bool implementsNotePorts() const noexcept override { return true; }
    uint32_t notePortsCount(bool isInput) const noexcept override;
    bool notePortsInfo(uint32_t index, bool isInput, clap_note_port_info* info) const noexcept override;

    // clap_plugin_params
    bool implementsParams() const noexcept override { return true; }
    uint32_t paramsCount() const noexcept override;
    bool paramsInfo(uint32_t paramIndex, clap_param_info* info) const noexcept override;
    bool paramsValue(clap_id paramId, double* value) noexcept override;
    bool paramsValueToText(clap_id paramId, double value, char* display, uint32_t size) noexcept override;
    bool paramsTextToValue(clap_id paramId, const char* display, double* value) noexcept override;
    void paramsFlush(const clap_input_events* in, const clap_output_events* out) noexcept override;

    // clap_plugin_state
    bool implementsState() const noexcept override { return true; }
    bool stateSave(const clap_ostream* stream) noexcept override;
    bool stateLoad(const clap_istream* stream) noexcept override;

    // clap_plugin_gui
    bool implementsGui() const noexcept override { return true; }
    bool guiIsApiSupported(const char* api, bool isFloating) noexcept override;
    bool guiGetPreferredApi(const char** api, bool* isFloating) noexcept override;
    bool guiCreate(const char* api, bool isFloating) noexcept override;
    void guiDestroy() noexcept override;
    bool guiSetScale(double scale) noexcept override;
    bool guiGetSize(uint32_t* width, uint32_t* height) noexcept override;
    bool guiCanResize() const noexcept override { return true; }
    bool guiAdjustSize(uint32_t* width, uint32_t* height) noexcept override;
    bool guiSetSize(uint32_t width, uint32_t height) noexcept override;
    bool guiSetParent(const clap_window* window) noexcept override;
    bool guiShow() noexcept override;
    bool guiHide() noexcept override;

    // clap_plugin_timer_support (drives Linux X11 embedded GUI events & GLX rendering on host main thread)
    bool implementsTimerSupport() const noexcept override {
#if !defined(__APPLE__) && !defined(_WIN32)
        return true;
#else
        return false;
#endif
    }
    void onTimer(clap_id timerId) noexcept override;

private:
    void handleClapEvent(const clap_event_header* hdr) noexcept;
    void startGuiTimer() noexcept;
    void stopGuiTimer() noexcept;

    DrumEngine m_engine;
    double m_sampleRate = 44100.0;
    bool m_isPrepared = false;
    std::atomic<double> m_paramMasterGain{1.0};
    std::atomic<double> m_paramHiHatOpenness{1.0};

    std::unique_ptr<PlatformWindow> m_guiWindow;
    std::unique_ptr<MainEditor> m_editor;
    uint32_t m_guiWidth = MainEditor::kBaseWidth;
    uint32_t m_guiHeight = MainEditor::kBaseHeight;
    double m_guiScale = 1.0;
    bool m_guiIsFloating = false;
    clap_id m_guiTimerId = CLAP_INVALID_ID;
};

} // namespace cellular48

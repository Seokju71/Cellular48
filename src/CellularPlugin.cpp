#include "CellularPlugin.hpp"

#include "preset/KitSerializer.hpp"

#include <clap/helpers/host-proxy.hxx>
#include <clap/helpers/plugin.hxx>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace cellular48 {

namespace {

constexpr uint32_t kNumOutputBuses = 8;

const char* const kPluginFeatures[] = {
    CLAP_PLUGIN_FEATURE_INSTRUMENT,
    CLAP_PLUGIN_FEATURE_DRUM_MACHINE,
    CLAP_PLUGIN_FEATURE_SAMPLER,
    CLAP_PLUGIN_FEATURE_STEREO,
    nullptr
};

const clap_plugin_descriptor kDescriptor = {
    CLAP_VERSION,
    "com.seokju.cellular48",
    "Cellular48",
    "Seokju",
    "https://github.com/seokju/Cellular48",
    "",
    "",
    "2.2.0",
    "Cross-Platform Hybrid Drum Sampler (48-cell 12x4 matrix)",
    kPluginFeatures
};

} // namespace

const clap_plugin_descriptor* CellularPlugin::getDescriptor() noexcept {
    return &kDescriptor;
}

CellularPlugin::CellularPlugin(const clap_host* host)
    : ClapPluginBase(&kDescriptor, host) {}

CellularPlugin::~CellularPlugin() {
    guiDestroy();
    m_engine.reclaimRetiredBuffers();
}

bool CellularPlugin::init() noexcept {
    return true;
}

bool CellularPlugin::activate(double sampleRate, uint32_t /*minFrameCount*/, uint32_t maxFrameCount) noexcept {
    const double sr = sampleRate > 0.0 ? sampleRate : 44100.0;
    // Preserve active voices across same-sample-rate reactivations (e.g. Cubase ASIO-Guard handoff)
    if (!m_isPrepared || std::fabs(sr - m_sampleRate) > 1e-6) {
        m_sampleRate = sr;
        m_engine.prepare(m_sampleRate);
        m_isPrepared = true;
    }
    try {
        m_engine.ensureScratchCapacity(maxFrameCount);
    } catch (...) {
    }
    return true;
}

void CellularPlugin::deactivate() noexcept {
    // Do not hard-reset voices on deactivate: Cubase ASIO-Guard toggles active state on track focus
    m_engine.reclaimRetiredBuffers();
}

bool CellularPlugin::startProcessing() noexcept {
    return true;
}

void CellularPlugin::stopProcessing() noexcept {}

void CellularPlugin::reset() noexcept {
    m_engine.reset();
}

void CellularPlugin::onMainThread() noexcept {
    m_engine.reclaimRetiredBuffers();
}

uint32_t CellularPlugin::latencyGet() const noexcept {
    return m_engine.getMasterLatencySamples();
}

uint32_t CellularPlugin::tailGet() const noexcept {
    // One-shot drum samples can ring for several seconds; report infinite tail so hosts
    // (e.g. Cubase ASIO-Guard) do not suspend processing mid-decay.
    return UINT32_MAX;
}

void CellularPlugin::handleClapEvent(const clap_event_header* hdr) noexcept {
    if (!hdr) return;
    if (hdr->space_id != CLAP_CORE_EVENT_SPACE_ID) return;

    switch (hdr->type) {
        case CLAP_EVENT_NOTE_ON: {
            const auto* ev = reinterpret_cast<const clap_event_note*>(hdr);
            MidiEvent m{};
            m.type = MidiEvent::Type::NoteOn;
            m.channel = static_cast<uint8_t>(std::max<int16_t>(0, ev->channel) & 0x0F);
            m.data1 = static_cast<uint8_t>(std::max<int16_t>(0, std::min<int16_t>(127, ev->key)));
            m.velocityFloat = static_cast<float>(std::max(0.0, std::min(1.0, ev->velocity)));
            m.data2 = static_cast<uint8_t>(std::round(m.velocityFloat * 127.0f));
            m_engine.handleMidiEventAudioThread(m);
            break;
        }
        case CLAP_EVENT_NOTE_OFF: {
            const auto* ev = reinterpret_cast<const clap_event_note*>(hdr);
            MidiEvent m{};
            m.type = MidiEvent::Type::NoteOff;
            m.channel = static_cast<uint8_t>(std::max<int16_t>(0, ev->channel) & 0x0F);
            m.data1 = static_cast<uint8_t>(std::max<int16_t>(0, std::min<int16_t>(127, ev->key)));
            m_engine.handleMidiEventAudioThread(m);
            break;
        }
        case CLAP_EVENT_MIDI: {
            const auto* ev = reinterpret_cast<const clap_event_midi*>(hdr);
            const uint8_t status = ev->data[0] & 0xF0u;
            const uint8_t ch = ev->data[0] & 0x0Fu;
            const uint8_t d1 = ev->data[1] & 0x7Fu;
            const uint8_t d2 = ev->data[2] & 0x7Fu;
            MidiEvent m{};
            m.channel = ch;
            m.data1 = d1;
            m.data2 = d2;
            if (status == 0x90u && d2 > 0) {
                m.type = MidiEvent::Type::NoteOn;
                m_engine.handleMidiEventAudioThread(m);
            } else if (status == 0x80u || (status == 0x90u && d2 == 0)) {
                m.type = MidiEvent::Type::NoteOff;
                m_engine.handleMidiEventAudioThread(m);
            } else if (status == 0xB0u) {
                m.type = MidiEvent::Type::ControlChange;
                if (d1 == 4) {
                    const double open = 1.0 - static_cast<double>(d2) / 127.0;
                    m_paramHiHatOpenness.store(open, std::memory_order_relaxed);
                }
                m_engine.handleMidiEventAudioThread(m);
            }
            break;
        }
        case CLAP_EVENT_PARAM_VALUE: {
            const auto* ev = reinterpret_cast<const clap_event_param_value*>(hdr);
            if (ev->param_id == kParamMasterGain) {
                const double val = std::max(0.0, std::min(4.0, ev->value));
                m_paramMasterGain.store(val, std::memory_order_relaxed);
                m_engine.setMasterGainDirect(static_cast<float>(val));
            } else if (ev->param_id == kParamHiHatOpenness) {
                const double val = std::max(0.0, std::min(1.0, ev->value));
                m_paramHiHatOpenness.store(val, std::memory_order_relaxed);
                m_engine.setHiHatOpennessDirect(static_cast<float>(val));
            }
            break;
        }
        default:
            break;
    }
}

clap_process_status CellularPlugin::process(const clap_process* process) noexcept {
    if (!process) return CLAP_PROCESS_ERROR;

    const uint32_t totalFrames = process->frames_count;
    const uint32_t eventCount = process->in_events ? process->in_events->size(process->in_events) : 0u;

    if (totalFrames == 0) {
        for (uint32_t i = 0; i < eventCount; ++i) {
            handleClapEvent(process->in_events->get(process->in_events, i));
        }
        return m_engine.hasActiveVoices() ? CLAP_PROCESS_CONTINUE : CLAP_PROCESS_SLEEP;
    }

    float* baseBusL[kNumOutputBuses] = {};
    float* baseBusR[kNumOutputBuses] = {};
    const uint32_t numBuses = std::min<uint32_t>(process->audio_outputs_count, kNumOutputBuses);
    for (uint32_t b = 0; b < numBuses; ++b) {
        const auto& out = process->audio_outputs[b];
        if (out.data32 && out.channel_count >= 2) {
            baseBusL[b] = out.data32[0];
            baseBusR[b] = out.data32[1];
        }
    }

    // Sample-accurate event slicing: split the audio block at each event's hdr->time offset
    // so notes and parameter changes fire at their exact sample position regardless of host
    // block size (e.g. Bitwig's larger anticipative buffer on unfocused tracks).
    uint32_t nextEventIdx = 0;
    uint32_t currentFrame = 0;
    bool anyActive = false;

    while (currentFrame < totalFrames) {
        while (nextEventIdx < eventCount) {
            const clap_event_header* hdr = process->in_events->get(process->in_events, nextEventIdx);
            if (!hdr) {
                ++nextEventIdx;
                continue;
            }
            if (hdr->time > currentFrame) {
                break;
            }
            handleClapEvent(hdr);
            ++nextEventIdx;
        }

        uint32_t sliceEnd = totalFrames;
        if (nextEventIdx < eventCount) {
            const clap_event_header* nextHdr = process->in_events->get(process->in_events, nextEventIdx);
            if (nextHdr && nextHdr->time < sliceEnd) {
                sliceEnd = nextHdr->time;
            }
        }

        const uint32_t sliceFrames = sliceEnd - currentFrame;
        if (sliceFrames > 0) {
            float* sliceBusL[kNumOutputBuses] = {};
            float* sliceBusR[kNumOutputBuses] = {};
            for (uint32_t b = 0; b < numBuses; ++b) {
                if (baseBusL[b]) sliceBusL[b] = baseBusL[b] + currentFrame;
                if (baseBusR[b]) sliceBusR[b] = baseBusR[b] + currentFrame;
            }
            if (m_engine.process(sliceBusL, sliceBusR, numBuses, sliceFrames)) {
                anyActive = true;
            }
            currentFrame = sliceEnd;
        }
    }

    while (nextEventIdx < eventCount) {
        handleClapEvent(process->in_events->get(process->in_events, nextEventIdx));
        ++nextEventIdx;
    }

    return (anyActive || m_engine.hasMasterTail()) ? CLAP_PROCESS_CONTINUE : CLAP_PROCESS_SLEEP;
}

uint32_t CellularPlugin::audioPortsCount(bool isInput) const noexcept {
    return isInput ? 0u : kNumOutputBuses;
}

bool CellularPlugin::audioPortsInfo(uint32_t index, bool isInput, clap_audio_port_info* info) const noexcept {
    if (isInput || index >= kNumOutputBuses || !info) return false;

    std::memset(info, 0, sizeof(*info));
    info->id = index;
    if (index == 0) {
        std::snprintf(info->name, sizeof(info->name), "Main");
        info->flags = CLAP_AUDIO_PORT_IS_MAIN;
    } else {
        std::snprintf(info->name, sizeof(info->name), "Bus %u", index + 1);
        info->flags = 0;
    }
    info->channel_count = 2;
    info->port_type = CLAP_PORT_STEREO;
    info->in_place_pair = CLAP_INVALID_ID;
    return true;
}

uint32_t CellularPlugin::notePortsCount(bool isInput) const noexcept {
    return isInput ? 1u : 0u;
}

bool CellularPlugin::notePortsInfo(uint32_t index, bool isInput, clap_note_port_info* info) const noexcept {
    if (!isInput || index != 0 || !info) return false;

    std::memset(info, 0, sizeof(*info));
    info->id = 0;
    info->supported_dialects = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
    info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
    std::snprintf(info->name, sizeof(info->name), "MIDI In");
    return true;
}

uint32_t CellularPlugin::paramsCount() const noexcept {
    return kParamCount;
}

bool CellularPlugin::paramsInfo(uint32_t paramIndex, clap_param_info* info) const noexcept {
    if (!info || paramIndex >= kParamCount) return false;
    std::memset(info, 0, sizeof(*info));

    if (paramIndex == kParamMasterGain) {
        info->id = kParamMasterGain;
        info->flags = CLAP_PARAM_IS_AUTOMATABLE;
        std::snprintf(info->name, sizeof(info->name), "Master Gain");
        std::snprintf(info->module, sizeof(info->module), "Master");
        info->min_value = 0.0;
        info->max_value = 4.0;
        info->default_value = 1.0;
        return true;
    }
    if (paramIndex == kParamHiHatOpenness) {
        info->id = kParamHiHatOpenness;
        info->flags = CLAP_PARAM_IS_AUTOMATABLE;
        std::snprintf(info->name, sizeof(info->name), "Hi-Hat Openness (CC4)");
        std::snprintf(info->module, sizeof(info->module), "Global");
        info->min_value = 0.0;
        info->max_value = 1.0;
        info->default_value = 1.0;
        return true;
    }
    return false;
}

bool CellularPlugin::paramsValue(clap_id paramId, double* value) noexcept {
    if (!value) return false;
    if (paramId == kParamMasterGain) {
        *value = m_paramMasterGain.load(std::memory_order_relaxed);
        return true;
    }
    if (paramId == kParamHiHatOpenness) {
        *value = m_paramHiHatOpenness.load(std::memory_order_relaxed);
        return true;
    }
    return false;
}

bool CellularPlugin::paramsValueToText(clap_id paramId, double value, char* display, uint32_t size) noexcept {
    if (!display || size == 0) return false;
    if (paramId == kParamMasterGain) {
        std::snprintf(display, size, "%.3f", value);
        return true;
    }
    if (paramId == kParamHiHatOpenness) {
        std::snprintf(display, size, "%.1f%%", value * 100.0);
        return true;
    }
    return false;
}

bool CellularPlugin::paramsTextToValue(clap_id paramId, const char* display, double* value) noexcept {
    if (!display || !value) return false;
    char* endPtr = nullptr;
    const double parsed = std::strtod(display, &endPtr);
    if (endPtr == display) return false;

    if (paramId == kParamMasterGain) {
        *value = std::max(0.0, std::min(4.0, parsed));
        return true;
    }
    if (paramId == kParamHiHatOpenness) {
        double v = parsed;
        if (std::strchr(display, '%') != nullptr || v > 1.0) {
            v *= 0.01;
        }
        *value = std::max(0.0, std::min(1.0, v));
        return true;
    }
    return false;
}

void CellularPlugin::paramsFlush(const clap_input_events* in, const clap_output_events* /*out*/) noexcept {
    if (!in) return;
    const uint32_t count = in->size(in);
    for (uint32_t i = 0; i < count; ++i) {
        handleClapEvent(in->get(in, i));
    }
}

bool CellularPlugin::stateSave(const clap_ostream* stream) noexcept {
    if (!stream || !stream->write) return false;
    try {
        std::vector<uint8_t> bytes;
        const double mg = m_paramMasterGain.load(std::memory_order_relaxed);
        const double hh = m_paramHiHatOpenness.load(std::memory_order_relaxed);
        if (!KitSerializer::serializeStateToBytes(m_engine, mg, hh, bytes)) {
            return false;
        }

        size_t totalWritten = 0;
        while (totalWritten < bytes.size()) {
            const int64_t written = stream->write(
                stream,
                bytes.data() + totalWritten,
                static_cast<uint64_t>(bytes.size() - totalWritten));
            if (written <= 0) return false;
            totalWritten += static_cast<size_t>(written);
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool CellularPlugin::stateLoad(const clap_istream* stream) noexcept {
    if (!stream || !stream->read) return false;
    try {
        // Reclaim any previously retired buffers even when GUI is closed
        m_engine.reclaimRetiredBuffers();

        std::vector<uint8_t> bytes;
        uint8_t chunk[4096];
        for (;;) {
            const int64_t n = stream->read(stream, chunk, sizeof(chunk));
            if (n < 0) return false;
            if (n == 0) break;
            bytes.insert(bytes.end(), chunk, chunk + n);
            if (bytes.size() > 512u * 1024u * 1024u) {
                return false; // Sanity cap (512 MB)
            }
        }
        if (bytes.empty()) return false;

        double mg = 1.0;
        double hh = 1.0;
        if (!KitSerializer::deserializeStateFromBytes(m_engine, bytes.data(), bytes.size(), mg, hh)) {
            return false;
        }

        m_paramMasterGain.store(mg, std::memory_order_relaxed);
        m_paramHiHatOpenness.store(hh, std::memory_order_relaxed);
        m_engine.setMasterGainDirect(static_cast<float>(mg));
        m_engine.setHiHatOpennessDirect(static_cast<float>(hh));
        return true;
    } catch (...) {
        return false;
    }
}

// =============================================================================
// clap_plugin_gui
// =============================================================================

namespace {
const char* preferredWindowApi() noexcept {
#if defined(__APPLE__)
    return CLAP_WINDOW_API_COCOA;
#elif defined(_WIN32)
    return CLAP_WINDOW_API_WIN32;
#else
    return CLAP_WINDOW_API_X11;
#endif
}
} // namespace

bool CellularPlugin::guiIsApiSupported(const char* api, bool isFloating) noexcept {
    if (isFloating) return false;
    if (!api) return false;
    return std::strcmp(api, preferredWindowApi()) == 0;
}

bool CellularPlugin::guiGetPreferredApi(const char** api, bool* isFloating) noexcept {
    if (api) *api = preferredWindowApi();
    if (isFloating) *isFloating = false;
    return true;
}

bool CellularPlugin::guiCreate(const char* api, bool isFloating) noexcept {
    if (!guiIsApiSupported(api, isFloating)) return false;
    try {
        guiDestroy();
        m_guiIsFloating = isFloating;
        m_guiWindow = PlatformWindow::create();
        m_editor = std::make_unique<MainEditor>(m_engine, m_guiWindow.get());
        MainEditor::computeWindowSize(m_editor->showFinder(), m_editor->showEdit(),
                                      m_guiWidth, m_guiHeight, m_editor->uiScale());
        m_editor->setResizeRequestCallback([this](uint32_t w, uint32_t h) {
            m_guiWidth = w;
            m_guiHeight = h;
            if (_host.canUseGui()) {
                _host.guiRequestResize(w, h);
            } else if (m_guiWindow) {
                m_guiWindow->setSize(w, h);
            }
        });
        m_editor->setLatencyChangedCallback([this]() {
            if (_host.canUseLatency()) {
                _host.latencyChanged();
            }
        });
        return m_guiWindow != nullptr;
    } catch (...) {
        return false;
    }
}

void CellularPlugin::guiDestroy() noexcept {
    stopGuiTimer();
    if (m_guiWindow) {
        m_guiWindow->destroy();
        m_guiWindow.reset();
    }
    m_editor.reset();
}

bool CellularPlugin::guiSetScale(double scale) noexcept {
    m_guiScale = std::max(0.5, std::min(4.0, scale));
    if (m_guiWindow) {
        m_guiWindow->setScale(m_guiScale);
    }
    return true;
}

bool CellularPlugin::guiGetSize(uint32_t* width, uint32_t* height) noexcept {
    if (width) *width = m_guiWidth;
    if (height) *height = m_guiHeight;
    return true;
}

bool CellularPlugin::guiAdjustSize(uint32_t* width, uint32_t* height) noexcept {
    uint32_t minW = MainEditor::kBaseWidth;
    uint32_t minH = MainEditor::kBaseHeight;
    if (m_editor) {
        MainEditor::computeWindowSize(m_editor->showFinder(), m_editor->showEdit(),
                                      minW, minH, m_editor->uiScale());
    }
    if (width) *width = std::max<uint32_t>(minW, *width);
    if (height) *height = std::max<uint32_t>(minH, *height);
    return true;
}

bool CellularPlugin::guiSetSize(uint32_t width, uint32_t height) noexcept {
    uint32_t minW = MainEditor::kBaseWidth;
    uint32_t minH = MainEditor::kBaseHeight;
    if (m_editor) {
        MainEditor::computeWindowSize(m_editor->showFinder(), m_editor->showEdit(),
                                      minW, minH, m_editor->uiScale());
    }
    m_guiWidth = std::max<uint32_t>(minW, width);
    m_guiHeight = std::max<uint32_t>(minH, height);
    if (m_guiWindow) {
        m_guiWindow->setMinSize(minW, minH);
        m_guiWindow->setSize(m_guiWidth, m_guiHeight);
    }
    return true;
}

bool CellularPlugin::guiSetParent(const clap_window* window) noexcept {
    if (!window || !m_guiWindow || !m_editor) return false;
    void* nativeHandle = nullptr;
#if defined(__APPLE__)
    nativeHandle = window->cocoa;
#elif defined(_WIN32)
    nativeHandle = window->win32;
#else
    nativeHandle = reinterpret_cast<void*>(static_cast<uintptr_t>(window->x11));
#endif
    m_guiWindow->setFileDropCallback([this](const std::vector<std::string>& paths, float, float) {
        if (m_editor) m_editor->handleExternalFileDrop(paths);
    });
    return m_guiWindow->createEmbedded(nativeHandle, m_guiWidth, m_guiHeight,
                                       [this](uint32_t w, uint32_t h, double /*scale*/) {
                                           if (m_editor) m_editor->render(w, h);
                                       });
}

bool CellularPlugin::guiShow() noexcept {
    if (!m_guiWindow) return false;
    m_guiWindow->show();
    startGuiTimer();
    return true;
}

bool CellularPlugin::guiHide() noexcept {
    stopGuiTimer();
    if (!m_guiWindow) return false;
    m_guiWindow->hide();
    return true;
}

void CellularPlugin::startGuiTimer() noexcept {
#if !defined(__APPLE__) && !defined(_WIN32)
    if (m_guiTimerId != CLAP_INVALID_ID) return;
    if (_host.canUseTimerSupport()) {
        clap_id id = CLAP_INVALID_ID;
        if (_host.timerSupportRegister(16, &id)) {
            m_guiTimerId = id;
        }
    }
#endif
}

void CellularPlugin::stopGuiTimer() noexcept {
#if !defined(__APPLE__) && !defined(_WIN32)
    if (m_guiTimerId == CLAP_INVALID_ID) return;
    if (_host.canUseTimerSupport()) {
        _host.timerSupportUnregister(m_guiTimerId);
    }
    m_guiTimerId = CLAP_INVALID_ID;
#endif
}

void CellularPlugin::onTimer(clap_id timerId) noexcept {
#if !defined(__APPLE__) && !defined(_WIN32)
    if (timerId == m_guiTimerId && m_guiWindow) {
        m_guiWindow->tickEmbedded();
    }
#else
    (void)timerId;
#endif
}

} // namespace cellular48

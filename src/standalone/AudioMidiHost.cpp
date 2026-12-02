#include "AudioMidiHost.hpp"

#define MINIAUDIO_IMPLEMENTATION
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#include <miniaudio.h>

#include <ghc/filesystem.hpp>
#include <json.hpp>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fstream>

namespace cellular48 {

struct AudioMidiHost::AudioImpl {
    ma_context context{};
    bool contextInit = false;
    ma_device device{};
    bool deviceInit = false;

    DrumEngine* engine = nullptr;
    std::vector<float> busL[kNumBuses];
    std::vector<float> busR[kNumBuses];
    float* ptrL[kNumBuses]{};
    float* ptrR[kNumBuses]{};

    static void dataCallback(ma_device* pDevice, void* pOutput, const void* /*pInput*/, ma_uint32 frameCount) {
        auto* self = static_cast<AudioImpl*>(pDevice->pUserData);
        float* outInterleaved = static_cast<float*>(pOutput);
        if (!self || !self->engine || !outInterleaved) return;

        // Zero output first
        std::memset(outInterleaved, 0, static_cast<size_t>(frameCount) * 2 * sizeof(float));

        const uint32_t maxChunk = static_cast<uint32_t>(self->busL[0].size());
        uint32_t offset = 0;
        while (offset < frameCount) {
            const uint32_t chunk = std::min<uint32_t>(frameCount - offset, maxChunk);
            self->engine->process(self->ptrL, self->ptrR, kNumBuses, chunk);

            // DrumEngine sums all 8 buses into Bus 0 and applies Master Section (Gain -> Clipper -> Limiter)
            for (uint32_t i = 0; i < chunk; ++i) {
                outInterleaved[(offset + i) * 2 + 0] = self->busL[0][i];
                outInterleaved[(offset + i) * 2 + 1] = self->busR[0][i];
            }
            offset += chunk;
        }
    }
};

AudioMidiHost::AudioMidiHost(DrumEngine& engine)
    : m_engine(engine),
      m_audio(std::make_unique<AudioImpl>()),
      m_midi(MidiInputBackend::create()) {
    m_engine.setSumAllBusesToMain(true);
    m_audio->engine = &m_engine;
    for (int b = 0; b < kNumBuses; ++b) {
        m_audio->busL[b].assign(4096, 0.0f);
        m_audio->busR[b].assign(4096, 0.0f);
        m_audio->ptrL[b] = m_audio->busL[b].data();
        m_audio->ptrR[b] = m_audio->busR[b].data();
    }
    if (ma_context_init(nullptr, 0, nullptr, &m_audio->context) == MA_SUCCESS) {
        m_audio->contextInit = true;
    }
}

AudioMidiHost::~AudioMidiHost() {
    closeMidi();
    stopAudio();
    if (m_audio && m_audio->contextInit) {
        ma_context_uninit(&m_audio->context);
        m_audio->contextInit = false;
    }
}

std::vector<AudioDeviceInfo> AudioMidiHost::enumerateAudioDevices() {
    std::vector<AudioDeviceInfo> list;
    if (!m_audio || !m_audio->contextInit) return list;

    ma_device_info* pPlaybackInfos = nullptr;
    ma_uint32 playbackCount = 0;
    if (ma_context_get_devices(&m_audio->context, &pPlaybackInfos, &playbackCount, nullptr, nullptr) == MA_SUCCESS) {
        for (ma_uint32 i = 0; i < playbackCount; ++i) {
            AudioDeviceInfo info;
            info.index = static_cast<int>(i);
            info.name = pPlaybackInfos[i].name;
            info.isDefault = (pPlaybackInfos[i].isDefault != 0);
            list.push_back(std::move(info));
        }
    }
    return list;
}

std::vector<MidiDeviceInfo> AudioMidiHost::enumerateMidiDevices() {
    if (!m_midi) return {};
    return m_midi->enumerateDevices();
}

bool AudioMidiHost::startAudio(int deviceIndex, uint32_t sampleRate, uint32_t bufferSizeFrames) {
    stopAudio();
    if (!m_audio || !m_audio->contextInit) return false;

    const uint32_t sr = (sampleRate >= 22050 && sampleRate <= 192000) ? sampleRate : 44100;
    const uint32_t bufFrames = (bufferSizeFrames >= 64 && bufferSizeFrames <= 2048) ? bufferSizeFrames : 256;

    ma_device_config config = ma_device_config_init(ma_device_type_playback);
    config.playback.format = ma_format_f32;
    config.playback.channels = 2;
    config.sampleRate = sr;
    config.periodSizeInFrames = bufFrames;
    config.dataCallback = &AudioImpl::dataCallback;
    config.pUserData = m_audio.get();

    if (deviceIndex >= 0) {
        ma_device_info* pPlaybackInfos = nullptr;
        ma_uint32 playbackCount = 0;
        if (ma_context_get_devices(&m_audio->context, &pPlaybackInfos, &playbackCount, nullptr, nullptr) == MA_SUCCESS) {
            if (static_cast<ma_uint32>(deviceIndex) < playbackCount) {
                config.playback.pDeviceID = &pPlaybackInfos[deviceIndex].id;
            }
        }
    }

    if (ma_device_init(&m_audio->context, &config, &m_audio->device) != MA_SUCCESS) {
        return false;
    }
    m_audio->deviceInit = true;

    m_engine.prepare(static_cast<double>(m_audio->device.sampleRate));

    if (ma_device_start(&m_audio->device) != MA_SUCCESS) {
        ma_device_uninit(&m_audio->device);
        m_audio->deviceInit = false;
        return false;
    }

    m_settings.audioDeviceIndex = deviceIndex;
    m_settings.sampleRate = m_audio->device.sampleRate;
    m_settings.bufferSizeFrames = bufFrames;
    m_audioRunning = true;
    return true;
}

void AudioMidiHost::stopAudio() {
    if (m_audio && m_audio->deviceInit) {
        ma_device_uninit(&m_audio->device);
        m_audio->deviceInit = false;
    }
    m_audioRunning = false;
}

bool AudioMidiHost::openMidiDevice(int deviceIndex) {
    if (!m_midi) return false;
    if (deviceIndex < 0) {
        m_midi->close();
        m_settings.midiDeviceIndex = -1;
        return true;
    }
    const bool ok = m_midi->openDevice(deviceIndex, [this](const MidiEvent& ev) {
        m_engine.pushMidiEvent(ev);
    });
    if (ok) {
        m_settings.midiDeviceIndex = deviceIndex;
    }
    return ok;
}

void AudioMidiHost::closeMidi() {
    if (m_midi) {
        m_midi->close();
    }
}

bool AudioMidiHost::saveSettings(const std::string& jsonPath) const {
    namespace fs = ghc::filesystem;
    if (jsonPath.empty()) return false;
    const fs::path p = fs::u8path(jsonPath);
    if (!p.parent_path().empty()) {
        std::error_code ec;
        fs::create_directories(p.parent_path(), ec);
    }

    nlohmann::json j;
    j["audioDeviceIndex"] = m_settings.audioDeviceIndex;
    j["sampleRate"] = m_settings.sampleRate;
    j["bufferSizeFrames"] = m_settings.bufferSizeFrames;
    j["midiDeviceIndex"] = m_settings.midiDeviceIndex;

    std::ofstream ofs(jsonPath, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs << j.dump(2);
    return ofs.good();
}

bool AudioMidiHost::loadSettings(const std::string& jsonPath) {
    if (jsonPath.empty()) return false;
    std::ifstream ifs(jsonPath, std::ios::binary);
    if (!ifs) return false;
    try {
        nlohmann::json j;
        ifs >> j;
        m_settings.audioDeviceIndex = j.value("audioDeviceIndex", -1);
        m_settings.sampleRate = j.value("sampleRate", 44100u);
        m_settings.bufferSizeFrames = j.value("bufferSizeFrames", 256u);
        m_settings.midiDeviceIndex = j.value("midiDeviceIndex", -1);
        return true;
    } catch (...) {
        return false;
    }
}

std::string AudioMidiHost::defaultSettingsPath() {
    namespace fs = ghc::filesystem;
    const char* home = std::getenv("HOME");
    if (home && *home) {
        return (fs::u8path(home) / ".cellular48" / "standalone_config.json").u8string();
    }
    return (fs::temp_directory_path() / "cellular48_standalone_config.json").u8string();
}

} // namespace cellular48

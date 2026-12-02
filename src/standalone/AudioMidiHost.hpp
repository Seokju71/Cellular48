#pragma once

#include "engine/DrumEngine.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace cellular48 {

struct AudioDeviceInfo {
    int index = -1;
    std::string name;
    bool isDefault = false;
};

struct MidiDeviceInfo {
    int index = -1;
    std::string name;
};

struct StandaloneSettings {
    int audioDeviceIndex = -1; // -1 = system default
    uint32_t sampleRate = 44100;
    uint32_t bufferSizeFrames = 256;
    int midiDeviceIndex = -1;  // -1 = all / none
};

// Abstract OS-specific MIDI input interface (implemented in MidiInput_Mac.mm / _Linux.cpp / _Win.cpp)
class MidiInputBackend {
public:
    using MidiCallback = std::function<void(const MidiEvent&)>;

    virtual ~MidiInputBackend() = default;
    virtual std::vector<MidiDeviceInfo> enumerateDevices() = 0;
    virtual bool openDevice(int deviceIndex, MidiCallback cb) = 0;
    virtual void close() = 0;
    virtual int currentDeviceIndex() const = 0;

    static std::unique_ptr<MidiInputBackend> create();
};

class AudioMidiHost {
public:
    explicit AudioMidiHost(DrumEngine& engine);
    ~AudioMidiHost();

    AudioMidiHost(const AudioMidiHost&) = delete;
    AudioMidiHost& operator=(const AudioMidiHost&) = delete;

    std::vector<AudioDeviceInfo> enumerateAudioDevices();
    std::vector<MidiDeviceInfo> enumerateMidiDevices();

    bool startAudio(int deviceIndex, uint32_t sampleRate, uint32_t bufferSizeFrames);
    void stopAudio();
    bool isAudioRunning() const noexcept { return m_audioRunning; }

    bool openMidiDevice(int deviceIndex);
    void closeMidi();

    const StandaloneSettings& settings() const noexcept { return m_settings; }

    bool saveSettings(const std::string& jsonPath) const;
    bool loadSettings(const std::string& jsonPath);

    static std::string defaultSettingsPath();

private:
    struct AudioImpl;

    DrumEngine& m_engine;
    std::unique_ptr<AudioImpl> m_audio;
    std::unique_ptr<MidiInputBackend> m_midi;
    StandaloneSettings m_settings{};
    bool m_audioRunning = false;
};

} // namespace cellular48

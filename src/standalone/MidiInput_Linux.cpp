// 2nd-Stage Porting Target: Linux ALSA Sequencer MIDI Input
#include "AudioMidiHost.hpp"

namespace cellular48 {

class LinuxMidiInputBackend final : public MidiInputBackend {
public:
    ~LinuxMidiInputBackend() override { close(); }

    std::vector<MidiDeviceInfo> enumerateDevices() override {
        // TODO (Linux 2nd-stage): Enumerate ALSA Sequencer client/ports via snd_seq_query_next_client
        return {};
    }

    bool openDevice(int deviceIndex, MidiCallback cb) override {
        (void)deviceIndex;
        (void)cb;
        return false;
    }

    void close() override {
        m_currentDevice = -1;
    }

    int currentDeviceIndex() const override {
        return m_currentDevice;
    }

private:
    int m_currentDevice = -1;
};

#if !defined(__APPLE__) && !defined(_WIN32)
std::unique_ptr<MidiInputBackend> MidiInputBackend::create() {
    return std::make_unique<LinuxMidiInputBackend>();
}
#endif

} // namespace cellular48

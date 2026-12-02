// 2nd-Stage Porting Target: Windows WinMM MIDI Input
#include "AudioMidiHost.hpp"

namespace cellular48 {

class WinMidiInputBackend final : public MidiInputBackend {
public:
    ~WinMidiInputBackend() override { close(); }

    std::vector<MidiDeviceInfo> enumerateDevices() override {
        // TODO (Windows 2nd-stage): Enumerate WinMM devices via midiInGetNumDevs / midiInGetDevCapsW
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

#if defined(_WIN32)
std::unique_ptr<MidiInputBackend> MidiInputBackend::create() {
    return std::make_unique<WinMidiInputBackend>();
}
#endif

} // namespace cellular48

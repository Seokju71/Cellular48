// Linux ALSA Sequencer MIDI Input (auto-enabled when libasound / alsa-lib-devel is present)
#include "AudioMidiHost.hpp"

#if !defined(__APPLE__) && !defined(_WIN32)

#if defined(CELLULAR48_HAVE_ALSA)
#include <alsa/asoundlib.h>
#include <poll.h>
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#endif

namespace cellular48 {

#if defined(CELLULAR48_HAVE_ALSA)

namespace {

struct AlsaPortAddr {
    int client = -1;
    int port = -1;
    std::string name;
};

std::vector<AlsaPortAddr> queryAlsaInputPorts(snd_seq_t* seq) {
    std::vector<AlsaPortAddr> ports;
    if (!seq) return ports;

    snd_seq_client_info_t* cinfo = nullptr;
    snd_seq_port_info_t* pinfo = nullptr;
    snd_seq_client_info_alloca(&cinfo);
    snd_seq_port_info_alloca(&pinfo);

    const int selfClient = snd_seq_client_id(seq);
    snd_seq_client_info_set_client(cinfo, -1);
    while (snd_seq_query_next_client(seq, cinfo) >= 0) {
        const int client = snd_seq_client_info_get_client(cinfo);
        if (client == selfClient || client == SND_SEQ_CLIENT_SYSTEM) continue;

        snd_seq_port_info_set_client(pinfo, client);
        snd_seq_port_info_set_port(pinfo, -1);
        while (snd_seq_query_next_port(seq, pinfo) >= 0) {
            const unsigned int caps = snd_seq_port_info_get_capability(pinfo);
            const unsigned int type = snd_seq_port_info_get_type(pinfo);
            const bool canRead = (caps & (SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ)) ==
                                 (SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ);
            const bool isMidi = (type & SND_SEQ_PORT_TYPE_MIDI_GENERIC) != 0;
            if (!canRead || !isMidi) continue;

            AlsaPortAddr addr;
            addr.client = client;
            addr.port = snd_seq_port_info_get_port(pinfo);
            addr.name = std::string(snd_seq_client_info_get_name(cinfo)) + ": " +
                        snd_seq_port_info_get_name(pinfo);
            ports.push_back(std::move(addr));
        }
    }
    return ports;
}

} // namespace

class LinuxMidiInputBackend final : public MidiInputBackend {
public:
    ~LinuxMidiInputBackend() override { close(); }

    std::vector<MidiDeviceInfo> enumerateDevices() override {
        std::vector<MidiDeviceInfo> list;
        snd_seq_t* seq = nullptr;
        if (snd_seq_open(&seq, "default", SND_SEQ_OPEN_INPUT, 0) < 0 || !seq) {
            return list;
        }
        const auto ports = queryAlsaInputPorts(seq);
        snd_seq_close(seq);

        list.reserve(ports.size());
        for (size_t i = 0; i < ports.size(); ++i) {
            MidiDeviceInfo info;
            info.index = static_cast<int>(i);
            info.name = ports[i].name;
            list.push_back(std::move(info));
        }
        return list;
    }

    bool openDevice(int deviceIndex, MidiCallback cb) override {
        close();
        if (deviceIndex < 0 || !cb) return false;

        if (snd_seq_open(&m_seq, "default", SND_SEQ_OPEN_INPUT, SND_SEQ_NONBLOCK) < 0 || !m_seq) {
            m_seq = nullptr;
            return false;
        }
        snd_seq_set_client_name(m_seq, "Cellular48");

        const auto ports = queryAlsaInputPorts(m_seq);
        if (deviceIndex >= static_cast<int>(ports.size())) {
            snd_seq_close(m_seq);
            m_seq = nullptr;
            return false;
        }

        m_inPort = snd_seq_create_simple_port(
            m_seq, "Cellular48 MIDI In",
            SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE,
            SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
        if (m_inPort < 0) {
            snd_seq_close(m_seq);
            m_seq = nullptr;
            return false;
        }

        const auto& target = ports[static_cast<size_t>(deviceIndex)];
        if (snd_seq_connect_from(m_seq, m_inPort, target.client, target.port) < 0) {
            snd_seq_delete_simple_port(m_seq, m_inPort);
            m_inPort = -1;
            snd_seq_close(m_seq);
            m_seq = nullptr;
            return false;
        }

        m_callback = std::move(cb);
        m_currentDevice = deviceIndex;
        m_running.store(true);
        m_thread = std::thread([this]() { pollLoop(); });
        return true;
    }

    void close() override {
        m_running.store(false);
        if (m_thread.joinable()) {
            m_thread.join();
        }
        if (m_seq) {
            if (m_inPort >= 0) {
                snd_seq_delete_simple_port(m_seq, m_inPort);
                m_inPort = -1;
            }
            snd_seq_close(m_seq);
            m_seq = nullptr;
        }
        m_callback = nullptr;
        m_currentDevice = -1;
    }

    int currentDeviceIndex() const override {
        return m_currentDevice;
    }

private:
    void pollLoop() {
        const int npfd = snd_seq_poll_descriptors_count(m_seq, POLLIN);
        if (npfd <= 0) return;
        std::vector<struct pollfd> pfds(static_cast<size_t>(npfd));
        snd_seq_poll_descriptors(m_seq, pfds.data(), static_cast<unsigned int>(npfd), POLLIN);

        while (m_running.load()) {
            if (poll(pfds.data(), static_cast<nfds_t>(pfds.size()), 20) <= 0) continue;

            snd_seq_event_t* ev = nullptr;
            while (m_running.load() && snd_seq_event_input(m_seq, &ev) >= 0 && ev) {
                MidiEvent msg{};
                bool send = false;
                switch (ev->type) {
                    case SND_SEQ_EVENT_NOTEON:
                        msg.channel = static_cast<uint8_t>(ev->data.note.channel & 0x0F);
                        msg.data1 = static_cast<uint8_t>(ev->data.note.note & 0x7F);
                        msg.data2 = static_cast<uint8_t>(ev->data.note.velocity & 0x7F);
                        msg.type = (msg.data2 > 0) ? MidiEvent::Type::NoteOn : MidiEvent::Type::NoteOff;
                        send = true;
                        break;
                    case SND_SEQ_EVENT_NOTEOFF:
                        msg.type = MidiEvent::Type::NoteOff;
                        msg.channel = static_cast<uint8_t>(ev->data.note.channel & 0x0F);
                        msg.data1 = static_cast<uint8_t>(ev->data.note.note & 0x7F);
                        msg.data2 = static_cast<uint8_t>(ev->data.note.velocity & 0x7F);
                        send = true;
                        break;
                    case SND_SEQ_EVENT_CONTROLLER:
                        msg.type = MidiEvent::Type::ControlChange;
                        msg.channel = static_cast<uint8_t>(ev->data.control.channel & 0x0F);
                        msg.data1 = static_cast<uint8_t>(ev->data.control.param & 0x7F);
                        msg.data2 = static_cast<uint8_t>(ev->data.control.value & 0x7F);
                        send = true;
                        break;
                    default:
                        break;
                }
                if (send && m_callback) {
                    m_callback(msg);
                }
                snd_seq_free_event(ev);
            }
        }
    }

    snd_seq_t* m_seq = nullptr;
    int m_inPort = -1;
    int m_currentDevice = -1;
    std::atomic<bool> m_running{false};
    std::thread m_thread;
    MidiCallback m_callback;
};

#else

class LinuxMidiInputBackend final : public MidiInputBackend {
public:
    ~LinuxMidiInputBackend() override { close(); }

    std::vector<MidiDeviceInfo> enumerateDevices() override {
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

#endif // CELLULAR48_HAVE_ALSA

std::unique_ptr<MidiInputBackend> MidiInputBackend::create() {
    return std::make_unique<LinuxMidiInputBackend>();
}

} // namespace cellular48

#endif // !__APPLE__ && !_WIN32

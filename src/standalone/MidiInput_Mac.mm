#include "AudioMidiHost.hpp"

#import <CoreMIDI/CoreMIDI.h>
#import <Foundation/Foundation.h>

namespace cellular48 {

namespace {

std::string cfStringToStdString(CFStringRef str) {
    if (!str) return {};
    const char* ptr = CFStringGetCStringPtr(str, kCFStringEncodingUTF8);
    if (ptr) return std::string(ptr);
    CFIndex len = CFStringGetLength(str);
    CFIndex maxSize = CFStringGetMaximumSizeForEncoding(len, kCFStringEncodingUTF8) + 1;
    std::string buf(static_cast<size_t>(maxSize), '\0');
    if (CFStringGetCString(str, &buf[0], maxSize, kCFStringEncodingUTF8)) {
        buf.resize(std::strlen(buf.c_str()));
        return buf;
    }
    return {};
}

class MacMidiInputBackend final : public MidiInputBackend {
public:
    MacMidiInputBackend() {
        MIDIClientCreate(CFSTR("Cellular48StandaloneMIDI"), nullptr, nullptr, &m_client);
    }

    ~MacMidiInputBackend() override {
        close();
        if (m_client) {
            MIDIClientDispose(m_client);
            m_client = 0;
        }
    }

    std::vector<MidiDeviceInfo> enumerateDevices() override {
        std::vector<MidiDeviceInfo> list;
        const ItemCount count = MIDIGetNumberOfSources();
        for (ItemCount i = 0; i < count; ++i) {
            MIDIEndpointRef src = MIDIGetSource(i);
            CFStringRef nameRef = nullptr;
            MIDIObjectGetStringProperty(src, kMIDIPropertyDisplayName, &nameRef);
            if (!nameRef) {
                MIDIObjectGetStringProperty(src, kMIDIPropertyName, &nameRef);
            }
            MidiDeviceInfo info;
            info.index = static_cast<int>(i);
            info.name = nameRef ? cfStringToStdString(nameRef) : ("MIDI In " + std::to_string(i + 1));
            if (nameRef) CFRelease(nameRef);
            list.push_back(std::move(info));
        }
        return list;
    }

    bool openDevice(int deviceIndex, MidiCallback cb) override {
        close();
        if (!m_client || deviceIndex < 0) return false;
        const ItemCount count = MIDIGetNumberOfSources();
        if (static_cast<ItemCount>(deviceIndex) >= count) return false;

        m_callback = std::move(cb);
        OSStatus status = MIDIInputPortCreate(
            m_client,
            CFSTR("Cellular48InputPort"),
            &MacMidiInputBackend::midiReadProc,
            this,
            &m_inPort);
        if (status != noErr) {
            m_inPort = 0;
            return false;
        }

        m_connectedSource = MIDIGetSource(static_cast<ItemCount>(deviceIndex));
        status = MIDIPortConnectSource(m_inPort, m_connectedSource, nullptr);
        if (status != noErr) {
            MIDIPortDispose(m_inPort);
            m_inPort = 0;
            m_connectedSource = 0;
            return false;
        }

        m_currentDevice = deviceIndex;
        return true;
    }

    void close() override {
        if (m_inPort && m_connectedSource) {
            MIDIPortDisconnectSource(m_inPort, m_connectedSource);
        }
        if (m_inPort) {
            MIDIPortDispose(m_inPort);
            m_inPort = 0;
        }
        m_connectedSource = 0;
        m_currentDevice = -1;
        m_callback = nullptr;
    }

    int currentDeviceIndex() const override { return m_currentDevice; }

private:
    static void midiReadProc(const MIDIPacketList* pktlist,
                             void* readProcRefCon,
                             void* /*srcConnRefCon*/) {
        auto* self = static_cast<MacMidiInputBackend*>(readProcRefCon);
        if (!self || !self->m_callback || !pktlist) return;

        const MIDIPacket* packet = &pktlist->packet[0];
        for (UInt32 i = 0; i < pktlist->numPackets; ++i) {
            UInt16 pos = 0;
            while (pos < packet->length) {
                const uint8_t statusByte = packet->data[pos];
                const uint8_t type = statusByte & 0xF0u;
                const uint8_t ch = statusByte & 0x0Fu;

                if ((type == 0x90u || type == 0x80u || type == 0xB0u) && pos + 2 < packet->length) {
                    const uint8_t d1 = packet->data[pos + 1] & 0x7Fu;
                    const uint8_t d2 = packet->data[pos + 2] & 0x7Fu;

                    MidiEvent ev{};
                    ev.channel = ch;
                    ev.data1 = d1;
                    ev.data2 = d2;

                    if (type == 0x90u && d2 > 0) {
                        ev.type = MidiEvent::Type::NoteOn;
                        self->m_callback(ev);
                    } else if (type == 0x80u || (type == 0x90u && d2 == 0)) {
                        ev.type = MidiEvent::Type::NoteOff;
                        self->m_callback(ev);
                    } else if (type == 0xB0u) {
                        ev.type = MidiEvent::Type::ControlChange;
                        self->m_callback(ev);
                    }
                    pos += 3;
                } else {
                    ++pos;
                }
            }
            packet = MIDIPacketNext(packet);
        }
    }

    MIDIClientRef m_client = 0;
    MIDIPortRef m_inPort = 0;
    MIDIEndpointRef m_connectedSource = 0;
    int m_currentDevice = -1;
    MidiCallback m_callback;
};

} // namespace

std::unique_ptr<MidiInputBackend> MidiInputBackend::create() {
    return std::make_unique<MacMidiInputBackend>();
}

} // namespace cellular48

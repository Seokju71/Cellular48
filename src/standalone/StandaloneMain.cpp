#include "engine/DrumEngine.hpp"
#include "platform/PlatformWindow.hpp"
#include "standalone/AudioMidiHost.hpp"
#include "ui/MainEditor.hpp"

#include <imgui.h>

#include <cstdio>
#include <memory>
#include <vector>

using namespace cellular48;

int main() {
    DrumEngine engine;
    AudioMidiHost host(engine);

    const std::string cfgPath = AudioMidiHost::defaultSettingsPath();
    host.loadSettings(cfgPath);

    auto s = host.settings();
    host.startAudio(s.audioDeviceIndex, s.sampleRate, s.bufferSizeFrames);
    if (s.midiDeviceIndex >= 0) {
        host.openMidiDevice(s.midiDeviceIndex);
    }

    auto window = PlatformWindow::create();
    MainEditor editor(engine, window.get());

    std::vector<AudioDeviceInfo> audioDevices = host.enumerateAudioDevices();
    std::vector<MidiDeviceInfo> midiDevices = host.enumerateMidiDevices();

    editor.setStandaloneToolbarCallback([&]() {
        if (ImGui::Button("Audio/MIDI", ImVec2(0.0f, 20.0f))) {
            audioDevices = host.enumerateAudioDevices();
            midiDevices = host.enumerateMidiDevices();
            ImGui::OpenPopup("StandaloneAudioMidiPopup");
        }
        if (ImGui::BeginPopup("StandaloneAudioMidiPopup")) {
            const auto& cur = host.settings();

            ImGui::TextUnformatted("Audio Output Device");
            if (ImGui::BeginCombo("##AudioDev",
                                  (cur.audioDeviceIndex >= 0 && cur.audioDeviceIndex < static_cast<int>(audioDevices.size()))
                                      ? audioDevices[cur.audioDeviceIndex].name.c_str()
                                      : "System Default")) {
                if (ImGui::Selectable("System Default", cur.audioDeviceIndex == -1)) {
                    host.startAudio(-1, cur.sampleRate, cur.bufferSizeFrames);
                    host.saveSettings(cfgPath);
                }
                for (const auto& d : audioDevices) {
                    if (ImGui::Selectable(d.name.c_str(), cur.audioDeviceIndex == d.index)) {
                        host.startAudio(d.index, cur.sampleRate, cur.bufferSizeFrames);
                        host.saveSettings(cfgPath);
                    }
                }
                ImGui::EndCombo();
            }

            const uint32_t sampleRates[] = {44100, 48000, 88200, 96000};
            char srLabel[32];
            std::snprintf(srLabel, sizeof(srLabel), "%u Hz", cur.sampleRate);
            if (ImGui::BeginCombo("Sample Rate", srLabel)) {
                for (uint32_t sr : sampleRates) {
                    char item[32];
                    std::snprintf(item, sizeof(item), "%u Hz", sr);
                    if (ImGui::Selectable(item, cur.sampleRate == sr)) {
                        host.startAudio(cur.audioDeviceIndex, sr, cur.bufferSizeFrames);
                        host.saveSettings(cfgPath);
                    }
                }
                ImGui::EndCombo();
            }

            const uint32_t bufSizes[] = {64, 128, 256, 512, 1024};
            char bufLabel[32];
            std::snprintf(bufLabel, sizeof(bufLabel), "%u samples", cur.bufferSizeFrames);
            if (ImGui::BeginCombo("Buffer Size", bufLabel)) {
                for (uint32_t bs : bufSizes) {
                    char item[32];
                    std::snprintf(item, sizeof(item), "%u samples", bs);
                    if (ImGui::Selectable(item, cur.bufferSizeFrames == bs)) {
                        host.startAudio(cur.audioDeviceIndex, cur.sampleRate, bs);
                        host.saveSettings(cfgPath);
                    }
                }
                ImGui::EndCombo();
            }

            ImGui::Separator();
            ImGui::TextUnformatted("MIDI Input Device");
            if (ImGui::BeginCombo("##MidiDev",
                                  (cur.midiDeviceIndex >= 0 && cur.midiDeviceIndex < static_cast<int>(midiDevices.size()))
                                      ? midiDevices[cur.midiDeviceIndex].name.c_str()
                                      : "None")) {
                if (ImGui::Selectable("None", cur.midiDeviceIndex == -1)) {
                    host.openMidiDevice(-1);
                    host.saveSettings(cfgPath);
                }
                for (const auto& m : midiDevices) {
                    if (ImGui::Selectable(m.name.c_str(), cur.midiDeviceIndex == m.index)) {
                        host.openMidiDevice(m.index);
                        host.saveSettings(cfgPath);
                    }
                }
                ImGui::EndCombo();
            }

            ImGui::EndPopup();
        }
    });

    window->setFileDropCallback([&](const std::vector<std::string>& paths, float /*x*/, float /*y*/) {
        editor.handleExternalFileDrop(paths);
    });

    uint32_t initW = MainEditor::kBaseWidth;
    uint32_t initH = MainEditor::kBaseHeight;
    MainEditor::computeWindowSize(editor.showFinder(), editor.showEdit(), initW, initH, editor.uiScale());
    if (!window->createFloating("Cellular48 Standalone", initW, initH,
                                [&](uint32_t w, uint32_t h, double /*scale*/) {
                                    editor.render(w, h);
                                })) {
        return 1;
    }

    window->runEventLoop();
    host.saveSettings(cfgPath);
    window->destroy();
    return 0;
}

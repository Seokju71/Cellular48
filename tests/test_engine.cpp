#include "engine/AugmentDsp.hpp"
#include "engine/DrumEngine.hpp"
#include "engine/DspUtils.hpp"
#include "engine/MasterSection.hpp"
#include "engine/SampleBuffer.hpp"
#include "engine/SampleLoader.hpp"
#include "engine/SpscQueue.hpp"
#include "engine/Voice.hpp"
#include "platform/PlatformWindow.hpp"
#include "preset/KitSerializer.hpp"
#include "ui/HardwareWidgets.hpp"
#include "ui/MainEditor.hpp"
#include "ui/MasterPanel.hpp"
#include "ui/SampleFinder.hpp"
#include "ui/Theme.hpp"
#include "ui/UserPrefs.hpp"
#include "ui/WaveformView.hpp"

#include <ghc/filesystem.hpp>
#include <json.hpp>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <thread>
#include <vector>

using namespace cellular48;

namespace {

int g_failedTests = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " — " #cond << "\n";          \
            ++g_failedTests;                                                                       \
        }                                                                                          \
    } while (0)

SampleBuffer makeSineBuffer(size_t frames, uint32_t sampleRate = 44100, float freq = 220.0f) {
    SampleBuffer buf;
    buf.sampleRate = sampleRate;
    buf.originalChannels = 2;
    buf.displayName = "test_sine.wav";
    buf.left.resize(frames);
    buf.right.resize(frames);
    for (size_t i = 0; i < frames; ++i) {
        const float v = 0.5f * std::sin(2.0f * kPi * freq * static_cast<float>(i) / static_cast<float>(sampleRate));
        buf.left[i] = v;
        buf.right[i] = -v;
    }
    return buf;
}

void testSampleLoaderCropReverseAndWavRoundtrip() {
    auto src = makeSineBuffer(1000, 44100, 440.0f);
    CHECK(!src.isBufferModified);

    // Normal crop
    auto cropped = SampleLoader::cropBuffer(src, 0.25f, 0.75f);
    CHECK(cropped != nullptr);
    CHECK(cropped->numFrames() == 500);
    CHECK(cropped->isBufferModified == true);
    CHECK(std::fabs(cropped->left[0] - src.left[250]) < 1e-6f);

    // Inverted bounds defense
    CHECK(SampleLoader::cropBuffer(src, 0.75f, 0.25f) == nullptr);
    CHECK(SampleLoader::cropBuffer(src, 0.5f, 0.5f) == nullptr);

    // Reverse
    auto rev = SampleLoader::reverseBuffer(src);
    CHECK(rev != nullptr);
    CHECK(rev->isBufferModified == true);
    CHECK(rev->numFrames() == src.numFrames());
    CHECK(std::fabs(rev->left[0] - src.left[999]) < 1e-6f);
    CHECK(std::fabs(rev->right[0] - src.right[999]) < 1e-6f);

    // 32-bit float WAV save & load roundtrip
    const auto tmpPath = (ghc::filesystem::temp_directory_path() / "cellular48_test_roundtrip.wav").u8string();
    CHECK(SampleLoader::saveToWavFloat32(src, tmpPath));
    auto loaded = SampleLoader::loadFromFile(tmpPath);
    CHECK(loaded != nullptr);
    CHECK(loaded->numFrames() == src.numFrames());
    CHECK(loaded->sampleRate == src.sampleRate);
    float maxDiff = 0.0f;
    for (size_t i = 0; i < src.numFrames(); ++i) {
        maxDiff = std::max(maxDiff, std::fabs(loaded->left[i] - src.left[i]));
        maxDiff = std::max(maxDiff, std::fabs(loaded->right[i] - src.right[i]));
    }
    CHECK(maxDiff == 0.0f);

    std::error_code ec;
    ghc::filesystem::remove(ghc::filesystem::u8path(tmpPath), ec);
}

void testSvfStabilityAndDenormals() {
    // ScopedNoDenormals activation & restoration
    const bool before = ScopedNoDenormals::isActive();
    {
        ScopedNoDenormals guard;
        CHECK(ScopedNoDenormals::isActive());
    }
    CHECK(ScopedNoDenormals::isActive() == before);

    // Denormal flush
    CHECK(flushDenormal(1e-25f) == 0.0f);
    CHECK(flushDenormal(-1e-25f) == 0.0f);
    CHECK(flushDenormal(1e-10f) == 1e-10f);

    // Extreme SVF params (cutoff = 20kHz, Q = 10.0 @ 44.1kHz)
    TptSvf svf;
    svf.prepare(44100.0);
    svf.setParams(20000.0f, 10.0f, TptSvf::Mode::LowPass);
    for (int i = 0; i < 4096; ++i) {
        const float in = (i == 0) ? 1.0f : 0.0f;
        const float out = svf.process(in);
        CHECK(std::isfinite(out));
    }

    svf.reset();
    svf.setParams(20000.0f, 10.0f, TptSvf::Mode::Peak, 12.0f);
    for (int i = 0; i < 4096; ++i) {
        const float in = (i < 64) ? std::sin(0.5f * static_cast<float>(i)) : 0.0f;
        const float out = svf.process(in);
        CHECK(std::isfinite(out));
    }
}

void testParameterSmoothing() {
    OnePoleSmoother sm;
    sm.prepare(44100.0, 7.0f);
    sm.reset(0.0f);
    sm.setTarget(1.0f);

    float prev = 0.0f;
    float maxStep = 0.0f;
    for (int i = 0; i < 4000; ++i) {
        const float cur = sm.process();
        CHECK(cur >= prev); // Monotonic convergence
        maxStep = std::max(maxStep, cur - prev);
        prev = cur;
    }
    CHECK(maxStep < 0.01f); // No sudden zipper jump
    CHECK(std::fabs(prev - 1.0f) < 1e-4f);
}

void testAugmentDspProfilesAndAntiMg() {
    AugmentDsp dsp;
    dsp.prepare(44100.0);

    // 1. Membrane: high velocity -> nextPitchRatio > 1.0f then decays
    dsp.trigger(AugmentProfile::Membrane, 1.0f, 1.0f, 500.0f, 12345u);
    const float p0 = dsp.nextPitchRatio();
    CHECK(p0 > 1.05f);
    float pLater = p0;
    for (int i = 0; i < 2000; ++i) pLater = dsp.nextPitchRatio();
    CHECK(pLater < p0);
    CHECK(pLater >= 1.0f);

    // 2. Metallic & Rigid: strictly 1.0f at all velocities
    for (float vel : {0.1f, 0.5f, 1.0f}) {
        dsp.trigger(AugmentProfile::Metallic, vel, 1.0f, 500.0f, 42u);
        for (int i = 0; i < 256; ++i) {
            CHECK(dsp.nextPitchRatio() == 1.0f);
        }
        dsp.trigger(AugmentProfile::Rigid, vel, 1.0f, 500.0f, 42u);
        for (int i = 0; i < 256; ++i) {
            CHECK(dsp.nextPitchRatio() == 1.0f);
        }
    }

    // 3. SnareRattler: high velocity produces parallel wire noise energy even on silent input
    auto measureWireEnergy = [&](float vel) {
        dsp.trigger(AugmentProfile::SnareRattler, vel, 1.0f, 500.0f, 99u);
        double energy = 0.0;
        for (int i = 0; i < 2048; ++i) {
            float l = 0.0f, r = 0.0f;
            dsp.processSample(l, r, 1.0f, 1.0f);
            energy += static_cast<double>(l * l + r * r);
        }
        return energy;
    };
    const double lowVelWire = measureWireEnergy(0.15f);
    const double highVelWire = measureWireEnergy(0.95f);
    CHECK(highVelWire > lowVelWire + 0.1);

    // 4. Anti-Machine-Gun: deltaTimeMs = 40ms causes waveform/phase differences on identical input
    auto src = makeSineBuffer(512, 44100, 300.0f);
    std::vector<float> out1(512), out2(512);

    dsp.trigger(AugmentProfile::Membrane, 0.8f, 0.8f, 40.0f, 1001u);
    for (size_t i = 0; i < 512; ++i) {
        float l = src.left[i], r = src.right[i];
        dsp.processSample(l, r, 0.8f, 1.0f);
        out1[i] = l;
    }

    dsp.trigger(AugmentProfile::Membrane, 0.8f, 0.8f, 40.0f, 2002u);
    for (size_t i = 0; i < 512; ++i) {
        float l = src.left[i], r = src.right[i];
        dsp.processSample(l, r, 0.8f, 1.0f);
        out2[i] = l;
    }

    double diffEnergy = 0.0;
    for (size_t i = 0; i < 512; ++i) {
        const double d = static_cast<double>(out1[i] - out2[i]);
        diffEnergy += d * d;
    }
    CHECK(diffEnergy > 1e-3);
}

struct MultiBusBuffers {
    std::array<std::vector<float>, kNumBuses> left;
    std::array<std::vector<float>, kNumBuses> right;
    std::array<float*, kNumBuses> ptrL{};
    std::array<float*, kNumBuses> ptrR{};

    explicit MultiBusBuffers(uint32_t frames) {
        for (int b = 0; b < kNumBuses; ++b) {
            left[b].assign(frames, 0.0f);
            right[b].assign(frames, 0.0f);
            ptrL[b] = left[b].data();
            ptrR[b] = right[b].data();
        }
    }

    double busEnergy(int bus) const {
        double e = 0.0;
        for (size_t i = 0; i < left[bus].size(); ++i) {
            e += static_cast<double>(left[bus][i]) * left[bus][i] +
                 static_cast<double>(right[bus][i]) * right[bus][i];
        }
        return e;
    }
};

void testStandardModeBitExact() {
    DrumEngine engine;
    engine.prepare(44100.0);
    // Master Section Spec §8.2: Bit-Exact requires Clipper OFF, Limiter OFF, Master Gain 0.0 dB
    MasterSectionParams mp{};
    mp.clipperEnabled = false;
    mp.limiterEnabled = false;
    engine.setMasterSectionParams(mp);

    auto src = makeSineBuffer(512, 44100, 330.0f);
    auto copy = src.clone();

    CellParams p = DrumEngine::makeDefaultCellParams(0);
    p.mode = CellMode::Standard;
    p.gain = 1.0f;
    p.pan = 0.0f;
    p.startNorm = 0.0f;
    p.endNorm = 1.0f;
    p.attackMs = 0.0f;
    p.sustain = 1.0f;
    p.outputBus = 0;
    p.triggerNote = 36;

    CHECK(engine.setCellParams(0, p));
    CHECK(engine.swapCellSample(0, std::move(copy)));
    CHECK(engine.triggerCellFromUi(0, 1.0f));

    MultiBusBuffers bufs(512);
    engine.process(bufs.ptrL.data(), bufs.ptrR.data(), kNumBuses, 512);

    float maxDiff = 0.0f;
    for (size_t i = 0; i < 512; ++i) {
        maxDiff = std::max(maxDiff, std::fabs(bufs.left[0][i] - src.left[i]));
        maxDiff = std::max(maxDiff, std::fabs(bufs.right[0][i] - src.right[i]));
    }
    CHECK(maxDiff == 0.0f);
}

void testLayeringAndMultiBus() {
    DrumEngine engine;
    engine.prepare(44100.0);

    auto s0 = makeSineBuffer(512, 44100, 200.0f).clone();
    auto s1 = makeSineBuffer(512, 44100, 600.0f).clone();

    CellParams p0 = DrumEngine::makeDefaultCellParams(0);
    p0.triggerNote = 38;
    p0.outputBus = 0;

    CellParams p1 = DrumEngine::makeDefaultCellParams(1);
    p1.triggerNote = 38; // Same note (1:N layering)
    p1.outputBus = 2;    // Bus 2

    CHECK(engine.setCellParams(0, p0));
    CHECK(engine.setCellParams(1, p1));
    CHECK(engine.swapCellSample(0, std::move(s0)));
    CHECK(engine.swapCellSample(1, std::move(s1)));

    MidiEvent noteOn{};
    noteOn.type = MidiEvent::Type::NoteOn;
    noteOn.data1 = 38;
    noteOn.data2 = 127;
    CHECK(engine.pushMidiEvent(noteOn));

    MultiBusBuffers bufs(512);
    engine.process(bufs.ptrL.data(), bufs.ptrR.data(), kNumBuses, 512);

    CHECK(bufs.busEnergy(0) > 1.0);
    CHECK(bufs.busEnergy(1) == 0.0);
    CHECK(bufs.busEnergy(2) > 1.0);
    CHECK(bufs.busEnergy(3) == 0.0);
}

void testChokeGroupAndMetallicCC4() {
    DrumEngine engine;
    engine.prepare(44100.0);

    // Choke test: cell 0 (long buffer, choke group 1) choked by cell 1 (short impulse, choke group 1)
    auto longBuf = makeSineBuffer(44100, 44100, 440.0f).clone();
    auto shortBuf = makeSineBuffer(64, 44100, 880.0f).clone();

    CellParams p0 = DrumEngine::makeDefaultCellParams(0);
    p0.chokeGroup = 1;
    p0.triggerNote = 46;
    CellParams p1 = DrumEngine::makeDefaultCellParams(1);
    p1.chokeGroup = 1;
    p1.triggerNote = 42;

    engine.setCellParams(0, p0);
    engine.setCellParams(1, p1);
    engine.swapCellSample(0, std::move(longBuf));
    engine.swapCellSample(1, std::move(shortBuf));

    engine.triggerCellFromUi(0, 1.0f);
    MultiBusBuffers bufs(256);
    engine.process(bufs.ptrL.data(), bufs.ptrR.data(), kNumBuses, 256);
    CHECK(engine.getActiveVoiceCount() == 1);

    // Trigger cell 1 -> chokes cell 0 within 2ms (~88 samples @ 44.1kHz)
    engine.triggerCellFromUi(1, 1.0f);
    engine.process(bufs.ptrL.data(), bufs.ptrR.data(), kNumBuses, 256);
    CHECK(engine.getActiveVoiceCount() == 0); // Both 64-sample trigger & 88-sample 2ms choke finished within 256 samples

    // Metallic CC4 openness test
    auto measureMetallicEnergy = [](uint8_t cc4Val) {
        DrumEngine eng;
        eng.prepare(44100.0);
        // High-frequency rich noise-like metallic sample
        auto hat = std::make_unique<SampleBuffer>();
        hat->sampleRate = 44100;
        hat->originalChannels = 2;
        hat->left.resize(8192);
        hat->right.resize(8192);
        FastPrng prng;
        prng.seed(777u);
        for (size_t i = 0; i < 8192; ++i) {
            const float v = prng.nextBipolar() * 0.5f;
            hat->left[i] = v;
            hat->right[i] = v;
        }
        CellParams pm = DrumEngine::makeDefaultCellParams(2);
        pm.mode = CellMode::Hybrid;
        pm.augmentProfile = AugmentProfile::Metallic;
        pm.dynamicDepth = 0.8f;
        pm.triggerNote = 46;
        eng.setCellParams(2, pm);
        eng.swapCellSample(2, std::move(hat));

        MidiEvent cc{};
        cc.type = MidiEvent::Type::ControlChange;
        cc.data1 = 4;
        cc.data2 = cc4Val; // 0 = open, 127 = closed
        eng.pushMidiEvent(cc);

        MidiEvent on{};
        on.type = MidiEvent::Type::NoteOn;
        on.data1 = 46;
        on.data2 = 127;
        eng.pushMidiEvent(on);

        MultiBusBuffers b(4096);
        eng.process(b.ptrL.data(), b.ptrR.data(), kNumBuses, 4096);
        return b.busEnergy(0);
    };

    const double openEnergy = measureMetallicEnergy(0);
    const double closedEnergy = measureMetallicEnergy(127);
    CHECK(openEnergy > closedEnergy * 2.0);
}

void testUnloadFadeOutAndReclaimOnce() {
    DrumEngine engine;
    engine.prepare(44100.0);

    auto buf = makeSineBuffer(44100, 44100, 220.0f).clone();
    const SampleBuffer* rawPtr = buf.get();
    engine.swapCellSample(0, std::move(buf));
    engine.triggerCellFromUi(0, 1.0f);

    MultiBusBuffers bufs(256);
    engine.process(bufs.ptrL.data(), bufs.ptrR.data(), kNumBuses, 256);
    CHECK(engine.getActiveVoiceCount() == 1);

    // Unload while playing -> 2ms fadeout (~88 samples), should complete in next 256-sample block
    CHECK(engine.unloadCellSample(0));
    engine.process(bufs.ptrL.data(), bufs.ptrR.data(), kNumBuses, 256);
    CHECK(engine.getActiveVoiceCount() == 0);

    // Must be returned via audioToUiReclaimQueue EXACTLY ONCE
    const SampleBuffer* reclaimed = nullptr;
    int reclaimCount = 0;
    while (engine.popReclaimedRawForTest(reclaimed)) {
        if (reclaimed == rawPtr) {
            ++reclaimCount;
        }
        delete reclaimed;
    }
    CHECK(reclaimCount == 1);

    // Subsequent process must not return it again
    engine.process(bufs.ptrL.data(), bufs.ptrR.data(), kNumBuses, 256);
    CHECK(engine.getReclaimQueueSize() == 0);
}

void testReclaimQueueOverflowNonBlocking() {
    DrumEngine engine;
    engine.prepare(44100.0);
    MultiBusBuffers bufs(64);

    // Push more swaps than kReclaimQueueCapacity (63 usable slots) without draining reclaim queue
    constexpr int kTotalSwaps = 80;
    for (int i = 0; i < kTotalSwaps; ++i) {
        auto b = makeSineBuffer(64, 44100, 220.0f).clone();
        CHECK(engine.swapCellSample(0, std::move(b)));
        engine.process(bufs.ptrL.data(), bufs.ptrR.data(), kNumBuses, 64);
    }
    // Unload final buffer as well -> total 80 retired buffers
    CHECK(engine.unloadCellSample(0));
    engine.process(bufs.ptrL.data(), bufs.ptrR.data(), kNumBuses, 64);

    // Reclaim queue must be full (63) and remaining (17) held in pending retired slots without blocking
    constexpr size_t kMaxReclaim = kReclaimQueueCapacity - 1;
    CHECK(engine.getReclaimQueueSize() == kMaxReclaim);
    CHECK(engine.getPendingRetiredCount() == static_cast<size_t>(kTotalSwaps) - kMaxReclaim);

    // Drain reclaim queue, then run one more process() -> remaining pending slots flush cleanly
    size_t freed = engine.reclaimRetiredBuffers();
    engine.process(bufs.ptrL.data(), bufs.ptrR.data(), kNumBuses, 64);
    freed += engine.reclaimRetiredBuffers();

    CHECK(freed == static_cast<size_t>(kTotalSwaps));
    CHECK(engine.getPendingRetiredCount() == 0);
    CHECK(engine.getReclaimQueueSize() == 0);
}

void testCopyMoveSwapIntegrity() {
    DrumEngine engine;
    engine.prepare(44100.0);
    MultiBusBuffers bufs(256);

    CellParams p0 = DrumEngine::makeDefaultCellParams(0);
    p0.triggerNote = 36;
    p0.outputBus = 3;
    p0.gain = 0.75f;
    p0.mode = CellMode::Hybrid;
    p0.augmentProfile = AugmentProfile::SnareRattler;

    CellParams p1 = DrumEngine::makeDefaultCellParams(1);
    p1.triggerNote = 40; // Distinct MIDI note on dst cell 1

    engine.setCellParams(0, p0);
    engine.setCellParams(1, p1);
    engine.swapCellSample(0, makeSineBuffer(256, 44100, 300.0f).clone());
    engine.swapCellSample(1, makeSineBuffer(256, 44100, 500.0f).clone());
    engine.process(bufs.ptrL.data(), bufs.ptrR.data(), kNumBuses, 256);

    // Copy 0 -> 1: must deep clone SampleBuffer, preserve cell 1's triggerNote (40), and reclaim cell 1's old buffer
    CHECK(engine.copyCell(0, 1));
    CHECK(engine.getUiCellParams(1).triggerNote == 40);
    CHECK(engine.getUiCellParams(1).outputBus == 3);
    CHECK(engine.getUiCellBuffer(0) != nullptr);
    CHECK(engine.getUiCellBuffer(1) != nullptr);
    CHECK(engine.getUiCellBuffer(0) != engine.getUiCellBuffer(1)); // Distinct allocations!

    engine.process(bufs.ptrL.data(), bufs.ptrR.data(), kNumBuses, 256);
    CHECK(engine.reclaimRetiredBuffers() == 1); // Old buffer of cell 1 reclaimed

    // Unload both independently -> no double-free!
    CHECK(engine.unloadCellSample(0));
    CHECK(engine.unloadCellSample(1));
    engine.process(bufs.ptrL.data(), bufs.ptrR.data(), kNumBuses, 256);
    CHECK(engine.reclaimRetiredBuffers() == 2);

    // Move 0 -> 2 (with cell 2 occupied): preserves cell 2 triggerNote, resets cell 0, reclaims old cell 2 buffer
    CellParams p2 = DrumEngine::makeDefaultCellParams(2);
    p2.triggerNote = 55;
    engine.setCellParams(2, p2);
    engine.swapCellSample(0, makeSineBuffer(128, 44100, 200.0f).clone());
    engine.swapCellSample(2, makeSineBuffer(128, 44100, 400.0f).clone());
    engine.process(bufs.ptrL.data(), bufs.ptrR.data(), kNumBuses, 256);

    CHECK(engine.moveCell(0, 2));
    CHECK(engine.getUiCellParams(2).triggerNote == 55);
    CHECK(engine.getUiCellBuffer(0) == nullptr);
    CHECK(engine.getUiCellBuffer(2) != nullptr);
    engine.process(bufs.ptrL.data(), bufs.ptrR.data(), kNumBuses, 256);
    CHECK(engine.reclaimRetiredBuffers() == 1);

    // Swap 2 <-> 3
    CellParams p3 = DrumEngine::makeDefaultCellParams(3);
    p3.triggerNote = 60;
    engine.setCellParams(3, p3);
    const SampleBuffer* buf2Before = engine.getUiCellBuffer(2);
    CHECK(engine.swapCells(2, 3, true));
    CHECK(engine.getUiCellParams(2).triggerNote == 55);
    CHECK(engine.getUiCellParams(3).triggerNote == 60);
    CHECK(engine.getUiCellBuffer(3) == buf2Before);
    CHECK(engine.getUiCellBuffer(2) == nullptr);
    engine.process(bufs.ptrL.data(), bufs.ptrR.data(), kNumBuses, 256);
}

void testKitSerializationRoundtripAndCollectAndSave() {
    namespace fs = ghc::filesystem;
    const fs::path rootTmp = fs::temp_directory_path() / "cellular48_step4_tests";
    std::error_code ec;
    fs::remove_all(rootTmp, ec);

    const fs::path srcDirA = rootTmp / "srcA";
    const fs::path srcDirB = rootTmp / "srcB";
    const fs::path collectDir = rootTmp / "CollectedKit";
    fs::create_directories(srcDirA, ec);
    fs::create_directories(srcDirB, ec);

    // Create source WAV files:
    // - srcA/Kick.wav (220Hz)
    // - srcB/Kick.wav (440Hz — same filename, DIFFERENT content -> must become Kick_01.wav)
    // - srcB/KickDup.wav (identical bytes to srcA/Kick.wav -> must deduplicate via CRC32!)
    auto kickA = makeSineBuffer(512, 44100, 220.0f);
    auto kickB = makeSineBuffer(512, 44100, 440.0f);
    const fs::path pathKickA = srcDirA / "Kick.wav";
    const fs::path pathKickB = srcDirB / "Kick.wav";
    const fs::path pathKickDup = srcDirB / "KickDup.wav";
    CHECK(SampleLoader::saveToWavFloat32(kickA, pathKickA.u8string()));
    CHECK(SampleLoader::saveToWavFloat32(kickB, pathKickB.u8string()));
    fs::copy_file(pathKickA, pathKickDup, fs::copy_options::overwrite_existing, ec);
    CHECK(!ec);

    DrumEngine srcEngine;
    srcEngine.prepare(44100.0);

    // Cell 0: srcA/Kick.wav (Hybrid Membrane)
    CellParams p0 = DrumEngine::makeDefaultCellParams(0);
    p0.mode = CellMode::Hybrid;
    p0.augmentProfile = AugmentProfile::Membrane;
    p0.dynamicDepth = 0.77f;
    p0.outputBus = 2;
    srcEngine.setCellParams(0, p0);
    srcEngine.swapCellSample(0, SampleLoader::loadFromFile(pathKickA.u8string()));

    // Cell 1: srcB/KickDup.wav (identical content to Cell 0 -> dedup!)
    srcEngine.swapCellSample(1, SampleLoader::loadFromFile(pathKickDup.u8string()));

    // Cell 2: srcB/Kick.wav (different content, same filename -> Kick_01.wav)
    CellParams p2 = DrumEngine::makeDefaultCellParams(2);
    p2.mode = CellMode::Hybrid;
    p2.augmentProfile = AugmentProfile::SnareRattler;
    p2.dynamicDepth = 0.62f;
    srcEngine.setCellParams(2, p2);
    srcEngine.swapCellSample(2, SampleLoader::loadFromFile(pathKickB.u8string()));

    // Cell 3: Modified buffer (cropped + reversed -> isBufferModified == true -> float32 WAV export)
    auto loadedForEdit = SampleLoader::loadFromFile(pathKickA.u8string());
    CHECK(loadedForEdit != nullptr);
    auto edited = SampleLoader::reverseBuffer(*SampleLoader::cropBuffer(*loadedForEdit, 0.25f, 0.75f));
    CHECK(edited != nullptr && edited->isBufferModified);
    edited->displayName = "EditedSnare.wav";
    const float expectedEditedFirstSample = edited->left[0];
    srcEngine.swapCellSample(3, std::move(edited));

    // 1) Monolith (.bkitm) roundtrip
    const fs::path monolithPath = rootTmp / "TestKit.bkitm";
    CHECK(KitSerializer::saveKitMonolith(srcEngine, monolithPath.u8string()));

    DrumEngine monoLoaded;
    CHECK(KitSerializer::loadKitMonolith(monoLoaded, monolithPath.u8string()));
    CHECK(monoLoaded.getUiCellParams(0).mode == CellMode::Hybrid);
    CHECK(monoLoaded.getUiCellParams(0).augmentProfile == AugmentProfile::Membrane);
    CHECK(std::fabs(monoLoaded.getUiCellParams(0).dynamicDepth - 0.77f) < 1e-5f);
    CHECK(monoLoaded.getUiCellParams(2).augmentProfile == AugmentProfile::SnareRattler);
    CHECK(monoLoaded.getUiCellBuffer(3) != nullptr);
    CHECK(monoLoaded.getUiCellBuffer(3)->numFrames() == 256);
    CHECK(monoLoaded.getUiCellBuffer(3)->left[0] == expectedEditedFirstSample);

    // 2) Collect & Save ("Save Kit + Samples")
    CHECK(KitSerializer::saveKitCollectAndSave(srcEngine, collectDir.u8string(), "MyKit"));
    const fs::path collectedBkit = collectDir / "MyKit.bkit";
    const fs::path collectedSamplesDir = collectDir / "Samples";
    CHECK(fs::exists(collectedBkit));
    CHECK(fs::exists(collectedSamplesDir));

    // Count files in Samples/: should be exactly 3 (Kick.wav deduped for cells 0&1, Kick_01.wav for cell 2, EditedSnare.wav for cell 3)
    int sampleFileCount = 0;
    for (const auto& entry : fs::directory_iterator(collectedSamplesDir)) {
        if (entry.is_regular_file()) ++sampleFileCount;
    }
    CHECK(sampleFileCount == 3);
    CHECK(fs::exists(collectedSamplesDir / "Kick.wav"));
    CHECK(fs::exists(collectedSamplesDir / "Kick_01.wav"));
    CHECK(fs::exists(collectedSamplesDir / "EditedSnare.wav"));

    // Verify POSIX slashes in JSON
    {
        std::ifstream ifs(collectedBkit.u8string());
        nlohmann::json j;
        ifs >> j;
        for (const auto& c : j["cells"]) {
            const std::string rp = c.value("relativePath", std::string());
            CHECK(rp.find('\\') == std::string::npos);
        }
        // Cells 0 and 1 must share the exact same relativePath (deduped)
        CHECK(j["cells"][0]["relativePath"] == j["cells"][1]["relativePath"]);
        CHECK(j["cells"][2]["relativePath"] == "Samples/Kick_01.wav");
    }

    // Delete original source directories, then reload .bkit -> must still restore all 4 cells from Samples/!
    fs::remove_all(srcDirA, ec);
    fs::remove_all(srcDirB, ec);
    CHECK(!fs::exists(pathKickA));

    DrumEngine collectedReloaded;
    CHECK(KitSerializer::loadKitBkit(collectedReloaded, collectedBkit.u8string()));
    CHECK(collectedReloaded.getUiCellBuffer(0) != nullptr);
    CHECK(collectedReloaded.getUiCellBuffer(1) != nullptr);
    CHECK(collectedReloaded.getUiCellBuffer(2) != nullptr);
    CHECK(collectedReloaded.getUiCellBuffer(3) != nullptr);
    CHECK(collectedReloaded.getUiCellBuffer(3)->left[0] == expectedEditedFirstSample);
    CHECK(collectedReloaded.getUiCellParams(0).mode == CellMode::Hybrid);
    CHECK(std::fabs(collectedReloaded.getUiCellParams(0).dynamicDepth - 0.77f) < 1e-5f);

    // Self-overwrite protection: re-save collectedReloaded into the EXACT same collectDir
    CHECK(KitSerializer::saveKitCollectAndSave(collectedReloaded, collectDir.u8string(), "MyKit"));

    // 3) v1 JSON fallback + missing audio file defense
    const fs::path v1Path = rootTmp / "legacy_v1.bkit";
    {
        nlohmann::json v1;
        v1["cells"] = nlohmann::json::array();
        nlohmann::json c0;
        c0["index"] = 0;
        c0["triggerNote"] = 36;
        c0["gain"] = 0.8f;
        c0["originalPath"] = "/nonexistent/path/missing_kick.wav";
        v1["cells"].push_back(c0);
        std::ofstream ofs(v1Path.u8string());
        ofs << v1.dump(2);
    }
    DrumEngine v1Engine;
    CHECK(KitSerializer::loadKitBkit(v1Engine, v1Path.u8string()));
    CHECK(v1Engine.getUiCellBuffer(0) == nullptr); // Missing file gracefully skipped
    CHECK(v1Engine.getUiCellParams(0).mode == CellMode::Standard); // v1 fallback default
    CHECK(v1Engine.getUiCellParams(0).augmentProfile == AugmentProfile::Membrane);
    CHECK(std::fabs(v1Engine.getUiCellParams(0).dynamicDepth - 0.5f) < 1e-5f);

    fs::remove_all(rootTmp, ec);
}

void testMultiInstanceImGuiContextIsolation() {
    CHECK(ImGui::GetCurrentContext() == nullptr);

    ImGuiContext* ctxA = ImGui::CreateContext();
    ImGuiContext* ctxB = ImGui::CreateContext();
    CHECK(ctxA != nullptr && ctxB != nullptr && ctxA != ctxB);

    ImGui::SetCurrentContext(ctxA);
    CHECK(ImGui::GetCurrentContext() == ctxA);
    Theme::loadFonts(ImGui::GetIO(), 1.0f);
    CHECK(ImGui::GetIO().Fonts->Build());
    CHECK(Theme::fonts().body != nullptr && Theme::fonts().mono != nullptr);
    {
        ScopedImGuiContext guardB(ctxB);
        CHECK(ImGui::GetCurrentContext() == ctxB);
        Theme::loadFonts(ImGui::GetIO(), 2.0f);
        CHECK(ImGui::GetIO().Fonts->Build());
        {
            ScopedImGuiContext guardA(ctxA);
            CHECK(ImGui::GetCurrentContext() == ctxA);
        }
        CHECK(ImGui::GetCurrentContext() == ctxB);
    }
    CHECK(ImGui::GetCurrentContext() == ctxA);

    Theme::unloadFontsForContext(ctxB);
    Theme::unloadFontsForContext(ctxA);
    ImGui::DestroyContext(ctxB);
    ImGui::DestroyContext(ctxA);
    ImGui::SetCurrentContext(nullptr);
    CHECK(ImGui::GetCurrentContext() == nullptr);
}

void testPadDragDropStateMachine() {
    // 1. OS modifier key resolution
    CHECK(MainEditor::resolveDragMode(false, false, false, true)  == PadDragMode::Move);
    CHECK(MainEditor::resolveDragMode(false, true,  false, true)  == PadDragMode::Copy);  // macOS Option+Drag
    CHECK(MainEditor::resolveDragMode(false, false, true,  true)  == PadDragMode::Move);  // macOS Ctrl+Drag is NOT Copy
    CHECK(MainEditor::resolveDragMode(false, false, true,  false) == PadDragMode::Copy);  // Win/Linux Ctrl+Drag
    CHECK(MainEditor::resolveDragMode(false, true,  false, false) == PadDragMode::Move);  // Win/Linux Alt+Drag is NOT Copy
    CHECK(MainEditor::resolveDragMode(true,  false, false, true)  == PadDragMode::Swap);  // Shift+Drag
    CHECK(MainEditor::resolveDragMode(true,  false, false, false) == PadDragMode::Swap);  // Shift+Drag

    DrumEngine engine;
    engine.prepare(44100.0);
    MainEditor editor(engine, nullptr);

    engine.swapCellSample(0, makeSineBuffer(128, 44100, 220.0f).clone());
    engine.swapCellSample(2, makeSineBuffer(128, 44100, 440.0f).clone());

    // 2. Self-drop ignored
    CHECK(editor.handlePadDrop(0, 0, PadDragMode::Move) == DropResult::Ignored);
    CHECK(editor.handlePadDrop(0, 0, PadDragMode::Copy) == DropResult::Ignored);

    // 3. Empty target -> Copy immediately applied
    CHECK(editor.handlePadDrop(0, 1, PadDragMode::Copy) == DropResult::Applied);
    CHECK(engine.getUiCellBuffer(0) != nullptr);
    CHECK(engine.getUiCellBuffer(1) != nullptr);
    CHECK(engine.getUiCellBuffer(0) != engine.getUiCellBuffer(1));

    // 4. Empty target -> Move immediately applied
    CHECK(editor.handlePadDrop(1, 3, PadDragMode::Move) == DropResult::Applied);
    CHECK(engine.getUiCellBuffer(1) == nullptr);
    CHECK(engine.getUiCellBuffer(3) != nullptr);

    // 5. Occupied target -> Swap immediately applied (no modal)
    const SampleBuffer* ptr0 = engine.getUiCellBuffer(0);
    const SampleBuffer* ptr2 = engine.getUiCellBuffer(2);
    CHECK(editor.handlePadDrop(0, 2, PadDragMode::Swap) == DropResult::Applied);
    CHECK(!editor.pendingReplace().active);
    CHECK(engine.getUiCellBuffer(0) == ptr2);
    CHECK(engine.getUiCellBuffer(2) == ptr0);

    // 6. Occupied target -> Move enters ConfirmCellReplace modal; test Cancel then Confirm
    CHECK(editor.handlePadDrop(0, 2, PadDragMode::Move) == DropResult::NeedsConfirmation);
    CHECK(editor.pendingReplace().active);
    editor.cancelPendingReplace();
    CHECK(!editor.pendingReplace().active);
    CHECK(engine.getUiCellBuffer(0) == ptr2); // Unchanged after cancel
    CHECK(engine.getUiCellBuffer(2) == ptr0);

    CHECK(editor.handlePadDrop(0, 2, PadDragMode::Move) == DropResult::NeedsConfirmation);
    CHECK(editor.confirmPendingReplace());
    CHECK(!editor.pendingReplace().active);
    CHECK(engine.getUiCellBuffer(0) == nullptr);
    CHECK(engine.getUiCellBuffer(2) == ptr2);
}

void testSampleFinderHeadless() {
    namespace fs = ghc::filesystem;
    const fs::path tmpDir = fs::temp_directory_path() / "cellular48_step6_finder";
    std::error_code ec;
    fs::remove_all(tmpDir, ec);
    fs::create_directories(tmpDir / "SubFolder", ec);

    // Valid WAV, non-audio TXT, and corrupted WAV
    auto validBuf = makeSineBuffer(512, 44100, 440.0f);
    CHECK(SampleLoader::saveToWavFloat32(validBuf, (tmpDir / "GoodKick.wav").u8string()));
    {
        std::ofstream ofs((tmpDir / "notes.txt").u8string());
        ofs << "not audio";
    }
    {
        std::ofstream ofs((tmpDir / "Corrupt.wav").u8string(), std::ios::binary);
        ofs << "BAD_HEADER_DATA";
    }

    const fs::path cfgJson = tmpDir / "cellular48_config.json";
    UserPrefs prefs(cfgJson.u8string());
    SampleFinder finder(&prefs);
    // Non-existent path defense
    CHECK(!finder.setDirectory((tmpDir / "DoesNotExist").u8string()));

    // Valid directory scan: should include SubFolder, Corrupt.wav, GoodKick.wav — NOT notes.txt!
    CHECK(finder.setDirectory(tmpDir.u8string()));
    const auto& entries = finder.entries();
    CHECK(entries.size() == 3);
    CHECK(entries[0].isDirectory && entries[0].name == "SubFolder");
    CHECK(!entries[1].isDirectory && entries[1].name == "Corrupt.wav");
    CHECK(!entries[2].isDirectory && entries[2].name == "GoodKick.wav");

    // Favorites, lastOpenDir, lastSaveDir, recentSamples & recentKits (max 10 LRU) persistence
    finder.setAuditionVolume(0.9f);
    finder.addFavorite(tmpDir.u8string());
    prefs.setLastSaveDir((tmpDir / "SubFolder").u8string());
    for (int i = 0; i < 14; ++i) {
        prefs.pushRecentSample("/tmp/sample_" + std::to_string(i) + ".wav");
        prefs.pushRecentKit("/tmp/kit_" + std::to_string(i) + ".bkit");
    }
    // Re-push sample_5 -> moves to front without duplicating
    prefs.pushRecentSample("/tmp/sample_5.wav");
    prefs.setUiScale(1.25f);

    CHECK(finder.favorites().size() == 1);
    CHECK(std::fabs(finder.auditionVolume() - 0.9f) < 1e-5f);
    CHECK(std::fabs(prefs.uiScale() - 1.25f) < 1e-5f);
    CHECK(fs::exists(cfgJson));

    // Reload in a brand-new UserPrefs & SampleFinder instance -> must restore lastOpenDir & LRU max 10
    {
        UserPrefs reloadedPrefs(cfgJson.u8string());
        CHECK(reloadedPrefs.favorites().size() == 1);
        CHECK(reloadedPrefs.favorites()[0] == tmpDir.u8string());
        CHECK(std::fabs(reloadedPrefs.auditionVolume() - 0.9f) < 1e-5f);
        CHECK(std::fabs(reloadedPrefs.uiScale() - 1.25f) < 1e-5f);
        CHECK(reloadedPrefs.lastOpenDir() == tmpDir.u8string());
        CHECK(reloadedPrefs.lastSaveDir() == (tmpDir / "SubFolder").u8string());
        CHECK(reloadedPrefs.recentSamples().size() == UserPrefs::kMaxRecentItems);
        CHECK(reloadedPrefs.recentSamples()[0] == "/tmp/sample_5.wav");
        CHECK(reloadedPrefs.recentKits().size() == UserPrefs::kMaxRecentItems);
        CHECK(reloadedPrefs.recentKits()[0] == "/tmp/kit_13.bkit");

        SampleFinder reloadedFinder(&reloadedPrefs);
        CHECK(reloadedFinder.currentDirectory() == tmpDir.u8string());
    }

    DrumEngine engine;
    engine.prepare(44100.0);

    // Corrupted WAV safely returns false without crash
    CHECK(!finder.selectAndAudition(1, engine));

    // GoodKick.wav triggers audition via uiToAudioQueue -> produces audio on Main Bus 0
    CHECK(finder.selectAndAudition(2, engine));
    MultiBusBuffers bufs(512);
    engine.process(bufs.ptrL.data(), bufs.ptrR.data(), kNumBuses, 512);
    CHECK(bufs.busEnergy(0) > 0.5);

    finder.removeFavorite(tmpDir.u8string());
    CHECK(finder.favorites().empty());
    {
        UserPrefs reloadedAfterRemove(cfgJson.u8string());
        CHECK(reloadedAfterRemove.favorites().empty());
    }
    fs::remove_all(tmpDir, ec);
}

void testUiControlsWheelAndReset() {
    // Normal wheel vs Shift+Wheel (10x finer)
    const float vNormal = Theme::applyWheelDelta(0.5f, 0.0f, 1.0f, 1.0f, false);
    const float vFine   = Theme::applyWheelDelta(0.5f, 0.0f, 1.0f, 1.0f, true);
    CHECK(std::fabs((vNormal - 0.5f) - 0.025f) < 1e-5f);
    CHECK(std::fabs((vFine   - 0.5f) - 0.0025f) < 1e-5f);

    // Clamping at boundaries
    CHECK(Theme::applyWheelDelta(1.0f, 0.0f, 1.0f, +5.0f, false) == 1.0f);
    CHECK(Theme::applyWheelDelta(0.0f, 0.0f, 1.0f, -5.0f, false) == 0.0f);

    // Modifier + Click reset checks
    CHECK(Theme::shouldResetToDefault(true, true, true, false));   // Alt/Option + Click
    CHECK(Theme::shouldResetToDefault(true, true, false, true));   // Cmd/Super + Click
    CHECK(!Theme::shouldResetToDefault(true, true, false, false)); // Plain click
    CHECK(!Theme::shouldResetToDefault(false, true, true, false)); // Not hovered
}

void testMpscConcurrentProducers() {
    DrumEngine engine;
    engine.prepare(44100.0);

    std::atomic<bool> done{false};
    std::thread audioThread([&]() {
        MultiBusBuffers bufs(64);
        while (!done.load(std::memory_order_relaxed)) {
            engine.process(bufs.ptrL.data(), bufs.ptrR.data(), kNumBuses, 64);
        }
        // Final drain
        for (int i = 0; i < 16; ++i) {
            engine.process(bufs.ptrL.data(), bufs.ptrR.data(), kNumBuses, 64);
        }
    });

    auto worker = [&](int cellIdx) {
        for (int i = 0; i < 40; ++i) {
            CellParams p = DrumEngine::makeDefaultCellParams(cellIdx);
            p.gain = 0.5f + 0.01f * static_cast<float>(i);
            engine.setCellParams(cellIdx, p);
            engine.swapCellSample(cellIdx, makeSineBuffer(64, 44100, 220.0f).clone());
            engine.reclaimRetiredBuffers();
        }
    };

    std::thread t1(worker, 0);
    std::thread t2(worker, 1);
    t1.join();
    t2.join();

    done.store(true, std::memory_order_relaxed);
    audioThread.join();
    engine.reclaimRetiredBuffers();
    CHECK(engine.getUiCellBuffer(0) != nullptr);
    CHECK(engine.getUiCellBuffer(1) != nullptr);
}

void testSerializerSecurityAndCaseInsensitiveCollect() {
    namespace fs = ghc::filesystem;

    // 1. Path traversal defense
    CHECK(KitSerializer::isSafeRelativePath("Samples/Kick_01.wav"));
    CHECK(!KitSerializer::isSafeRelativePath("../outside.wav"));
    CHECK(!KitSerializer::isSafeRelativePath("Samples/../../etc/passwd"));
    CHECK(!KitSerializer::isSafeRelativePath("/etc/passwd"));
    CHECK(!KitSerializer::isSafeRelativePath("C:\\Windows\\win.ini"));

    // 2. .bkitm v3 CRC32 corruption detection
    DrumEngine eng;
    eng.swapCellSample(0, makeSineBuffer(128, 44100, 300.0f).clone());
    std::vector<uint8_t> bytes;
    CHECK(KitSerializer::serializeStateToBytes(eng, 1.0, 1.0, bytes));
    CHECK(bytes.size() > 24);

    // Flip 1 bit inside payload -> must be rejected by CRC32 check
    bytes[bytes.size() - 10] ^= 0xFFu;
    DrumEngine corruptedTarget;
    double mg = 1.0, hh = 1.0;
    CHECK(!KitSerializer::deserializeStateFromBytes(corruptedTarget, bytes.data(), bytes.size(), mg, hh));

    // 3. Collect & Save case-insensitive filename collision (Kick.wav vs kick.wav)
    const fs::path tmpRoot = fs::temp_directory_path() / "cellular48_p23_case_test";
    std::error_code ec;
    fs::remove_all(tmpRoot, ec);
    fs::create_directories(tmpRoot / "dirA", ec);
    fs::create_directories(tmpRoot / "dirB", ec);

    const fs::path pUpper = tmpRoot / "dirA" / "Kick.wav";
    const fs::path pLower = tmpRoot / "dirB" / "kick.wav";
    CHECK(SampleLoader::saveToWavFloat32(makeSineBuffer(256, 44100, 180.0f), pUpper.u8string()));
    CHECK(SampleLoader::saveToWavFloat32(makeSineBuffer(256, 44100, 540.0f), pLower.u8string()));

    DrumEngine caseEng;
    caseEng.swapCellSample(0, SampleLoader::loadFromFile(pUpper.u8string()));
    caseEng.swapCellSample(1, SampleLoader::loadFromFile(pLower.u8string()));

    const fs::path outDir = tmpRoot / "Collected";
    CHECK(KitSerializer::saveKitCollectAndSave(caseEng, outDir.u8string(), "CaseKit"));

    int fileCount = 0;
    for (const auto& entry : fs::directory_iterator(outDir / "Samples")) {
        if (entry.is_regular_file()) ++fileCount;
    }
    CHECK(fileCount == 2); // Must NOT overwrite each other on case-insensitive macOS/Windows FS!
    fs::remove_all(tmpRoot, ec);
}

void testMasterSectionMetersClipperLimiterAnd48CellStress() {
    // 1. Clipper OFF -> Bit-Exact pass-through; Clipper ON (-1 dB thresh) -> bounds 0 dBFS sine <= -1 dB
    {
        MasterSection ms;
        ms.prepare(44100.0);

        std::vector<float> l(512), r(512);
        for (size_t i = 0; i < 512; ++i) {
            const float s = std::sin(2.0f * kPi * 1000.0f * static_cast<float>(i) / 44100.0f);
            l[i] = s;
            r[i] = s;
        }
        auto origL = l;

        // Clipper OFF & Limiter OFF -> bit-exact
        MasterSectionParams bypass{};
        bypass.clipperEnabled = false;
        bypass.limiterEnabled = false;
        MeterSnapshot snap{};
        ms.process(l.data(), r.data(), 512, bypass, snap);
        for (size_t i = 0; i < 512; ++i) {
            CHECK(l[i] == origL[i]);
        }

        // Clipper ON (Drive 0 dB, Threshold -1.0 dBFS -> ~0.8913)
        MasterSectionParams clipOn{};
        clipOn.clipperEnabled = true;
        clipOn.clipperDriveDb = 0.0f;
        clipOn.clipperThresholdDb = -1.0f;
        clipOn.limiterEnabled = false;
        ms.process(l.data(), r.data(), 512, clipOn, snap);

        const float threshLin = std::pow(10.0f, -1.0f / 20.0f);
        float maxOut = 0.0f;
        for (float v : l) maxOut = std::max(maxOut, std::fabs(v));
        CHECK(maxOut <= threshLin + 1e-4f);
        CHECK(snap.clipMinGainRatio < 0.95f);

        // Stereo-Link check: hot L (1.5) + moderate R (0.4) -> R must be attenuated by the SAME ratio as L!
        std::vector<float> sl(64, 1.5f), sr(64, 0.4f);
        ms.process(sl.data(), sr.data(), 64, clipOn, snap);
        const float ratioL = sl[32] / 1.5f;
        const float ratioR = sr[32] / 0.4f;
        CHECK(std::fabs(ratioL - ratioR) < 1e-5f);
        CHECK(ratioR < 0.8f);
    }

    // 2. Limiter latency reporting (ON = ~1ms / 44 samples @ 44.1kHz, OFF = 0) & -0.3 dBFS hard ceiling
    {
        DrumEngine eng;
        eng.prepare(44100.0);
        CHECK(eng.getMasterLatencySamples() == 44); // Default limiter ON -> 1ms @ 44.1kHz

        MasterSectionParams mp = eng.getUiMasterSectionParams();
        mp.limiterEnabled = false;
        eng.setMasterSectionParams(mp);
        CHECK(eng.getMasterLatencySamples() == 0);

        mp.limiterEnabled = true;
        mp.clipperEnabled = false;
        eng.setMasterSectionParams(mp);
        CHECK(eng.getMasterLatencySamples() == 44);

        // 48-cell simultaneous stress test -> output strictly <= -0.3 dBFS (~0.9661) and finite!
        eng.setSumAllBusesToMain(true);
        for (int c = 0; c < kNumCells; ++c) {
            CellParams cp = DrumEngine::makeDefaultCellParams(c);
            cp.triggerNote = 36; // All 48 cells on note 36!
            cp.outputBus = c % kNumBuses;
            eng.setCellParams(c, cp);
            eng.swapCellSample(c, makeSineBuffer(2048, 44100, 120.0f + 20.0f * c).clone());
        }
        MidiEvent noteOn{};
        noteOn.type = MidiEvent::Type::NoteOn;
        noteOn.data1 = 36;
        noteOn.data2 = 127;
        eng.pushMidiEvent(noteOn);

        MultiBusBuffers bufs(512);
        const float limitCeiling = std::pow(10.0f, -0.3f / 20.0f) + 1e-4f;
        bool limiterFired = false;
        MasterPanel panel;
        for (int blk = 0; blk < 4; ++blk) {
            eng.process(bufs.ptrL.data(), bufs.ptrR.data(), kNumBuses, 512);
            for (uint32_t i = 0; i < 512; ++i) {
                CHECK(std::isfinite(bufs.left[0][i]) && std::isfinite(bufs.right[0][i]));
                CHECK(std::fabs(bufs.left[0][i]) <= limitCeiling);
                CHECK(std::fabs(bufs.right[0][i]) <= limitCeiling);
            }
            MeterSnapshot s{};
            while (eng.popMeterSnapshot(s)) {
                if (s.limiterActive) limiterFired = true;
                panel.ingestSnapshot(s);
            }
        }
        CHECK(limiterFired);
        CHECK(panel.limiterIndicatorActive());
        CHECK(panel.drumLufsMomentary() > -30.0f);
        CHECK(panel.drumLufsShort() > -35.0f);
        CHECK(panel.busPeakDb(0) > -20.0f);
        CHECK(panel.busPeakDb(3) > -20.0f);
    }

    // 3. Meter test: 0 dBFS 1kHz stereo sine -> Peak ~0 dB, RMS ~-3 dB, Drum LUFS Momentary & Short finite & accurate
    {
        MasterSection ms;
        ms.prepare(48000.0);
        MasterSectionParams bypass{};
        bypass.clipperEnabled = false;
        bypass.limiterEnabled = false;

        MasterPanel panel;
        std::vector<float> l(480), r(480);
        uint64_t pos = 0;
        for (int blk = 0; blk < 100; ++blk) { // 1.0 second @ 48kHz
            for (size_t i = 0; i < 480; ++i) {
                const float s = std::sin(2.0f * kPi * 1000.0f * static_cast<float>(pos + i) / 48000.0f);
                l[i] = s;
                r[i] = s;
            }
            MeterSnapshot snap{};
            snap.samplePosition = pos;
            snap.numFrames = 480;
            snap.sampleRate = 48000;
            snap.selectedCellIndex = 0;
            ms.process(l.data(), r.data(), 480, bypass, snap);
            ms.tapSelectedCell(l.data(), r.data(), 480, snap);
            panel.ingestSnapshot(snap);
            pos += 480;
        }
        CHECK(std::fabs(panel.masterPeakDb() - 0.0f) < 0.2f);
        CHECK(std::fabs(panel.masterRmsDb() - (-3.01f)) < 0.3f);
        CHECK(std::fabs(panel.crestFactorDb() - 3.01f) < 0.4f);
        // Stereo 0 dBFS 1kHz sine BS.1770 LUFS is around -0.7 dB (with +0.7dB K-shelf @ 1kHz -> ~0.0 LUFS)
        CHECK(panel.drumLufsMomentary() > -3.0f && panel.drumLufsMomentary() < 3.0f);
        CHECK(panel.drumLufsShort() > -3.0f && panel.drumLufsShort() < 3.0f);
        CHECK(panel.selectedCellPeakDb() > -0.2f);

        // Switching selected cell resets Selected Cell meter immediately!
        MeterSnapshot switchSnap{};
        switchSnap.samplePosition = pos;
        switchSnap.numFrames = 480;
        switchSnap.sampleRate = 48000;
        switchSnap.selectedCellIndex = 5;
        panel.ingestSnapshot(switchSnap);
        CHECK(panel.selectedCellPeakDb() <= -59.0f);
        CHECK(panel.selectedCellLufsMomentary() <= -69.0f);
    }

    // 4. MasterSectionParams serialization roundtrip (.bkitm)
    {
        DrumEngine src;
        MasterSectionParams mp{};
        mp.clipperEnabled = false;
        mp.clipperDriveDb = 4.5f;
        mp.clipperThresholdDb = -2.5f;
        mp.limiterEnabled = false;
        src.setMasterSectionParams(mp);

        std::vector<uint8_t> bytes;
        CHECK(KitSerializer::serializeStateToBytes(src, 1.0, 1.0, bytes));
        DrumEngine dst;
        double mg = 1.0, hh = 1.0;
        CHECK(KitSerializer::deserializeStateFromBytes(dst, bytes.data(), bytes.size(), mg, hh));
        const auto& outMp = dst.getUiMasterSectionParams();
        CHECK(outMp.clipperEnabled == false);
        CHECK(std::fabs(outMp.clipperDriveDb - 4.5f) < 1e-4f);
        CHECK(std::fabs(outMp.clipperThresholdDb - (-2.5f)) < 1e-4f);
        CHECK(outMp.limiterEnabled == false);
    }
}

void testWaveformViewCalculationsAndCrop() {
    // Pixel <-> Norm & Sample Index conversions
    CHECK(std::fabs(WaveformView::pixelToNorm(150.0f, 100.0f, 200.0f) - 0.25f) < 1e-5f);
    CHECK(std::fabs(WaveformView::normToPixel(0.75f, 100.0f, 200.0f) - 250.0f) < 1e-5f);
    CHECK(WaveformView::normToSampleIndex(0.5f, 1000) == 500);

    // Trim clamping guarantees startNorm < endNorm within [0, 1]
    float s = 0.8f, e = 0.3f;
    WaveformView::clampTrimRange(s, e, 0.01f);
    CHECK(s >= 0.0f && e <= 1.0f && s < e);

    // Destructive Crop integration with DrumEngine & SampleLoader::cropBuffer
    DrumEngine engine;
    engine.prepare(44100.0);
    engine.swapCellSample(0, makeSineBuffer(1000, 44100, 220.0f).clone());
    CellParams p = engine.getUiCellParams(0);
    p.startNorm = 0.2f;
    p.endNorm = 0.7f;
    engine.setCellParams(0, p);

    CHECK(WaveformView::applyCropToCell(engine, 0));
    const SampleBuffer* cropped = engine.getUiCellBuffer(0);
    CHECK(cropped != nullptr);
    CHECK(cropped->numFrames() == 500);
    CHECK(cropped->isBufferModified == true);
    CHECK(engine.getUiCellParams(0).startNorm == 0.0f);
    CHECK(engine.getUiCellParams(0).endNorm == 1.0f);
}

void testLayoutWindowSizeTransitions() {
    uint32_t w = 0, h = 0;

    MainEditor::computeWindowSize(false, false, w, h);
    CHECK(w == 1140 && h == 760);

    MainEditor::computeWindowSize(true, false, w, h);
    CHECK(w == 1140 && h == 760);

    MainEditor::computeWindowSize(false, true, w, h);
    CHECK(w == 1140 && h == 760);

    MainEditor::computeWindowSize(true, true, w, h);
    CHECK(w == 1140 && h == 760);

    // UI Zoom scale transitions (unified 1140 x 760 fixed chassis)
    MainEditor::computeWindowSize(false, false, w, h, 0.75f);
    CHECK(w == 855 && h == 570);

    MainEditor::computeWindowSize(false, false, w, h, 1.25f);
    CHECK(w == 1425 && h == 950);

    MainEditor::computeWindowSize(true, false, w, h, 1.50f);
    CHECK(w == 1710 && h == 1140);

    MainEditor::computeWindowSize(false, false, w, h, 2.00f);
    CHECK(w == 2280 && h == 1520);

    // HardwareWidgets formatting helpers
    CHECK(HardwareWidgets::formatPan(0.0f) == "C");
    CHECK(HardwareWidgets::formatPan(-0.32f) == "L32");
    CHECK(HardwareWidgets::formatPan(0.45f) == "R45");
    CHECK(HardwareWidgets::midiNoteName(36) == "C1");

    // Volume Envelope ON/OFF default(OFF), bypass & serialization roundtrip
    DrumEngine eng;
    eng.prepare(44100.0);
    CHECK(eng.getUiCellParams(0).ampEnvEnabled == false);
    auto dcBuf = std::make_unique<SampleBuffer>();
    dcBuf->sampleRate = 44100;
    dcBuf->left.assign(256, 0.5f);
    dcBuf->right.assign(256, 0.5f);
    eng.swapCellSample(0, std::move(dcBuf));

    MasterSectionParams mp = eng.getUiMasterSectionParams();
    mp.clipperEnabled = false;
    mp.limiterEnabled = false; // Zero-latency bit-exact pass-through for sample-0 check
    eng.setMasterSectionParams(mp);

    CellParams p = eng.getUiCellParams(0);
    p.ampEnvEnabled = false;
    p.attackMs = 150.0f; // Would start near 0 if enabled
    p.velToGain = 0.0f;
    p.velToFilter = 0.0f;
    eng.setCellParams(0, p);
    eng.triggerCellFromUi(0, 1.0f);

    MultiBusBuffers bufs(64);
    eng.process(bufs.ptrL.data(), bufs.ptrR.data(), kNumBuses, 64);
    CHECK(std::fabs(bufs.left[0][0] - 0.5f) < 1e-4f); // Bypassed -> instant unity!

    p.ampEnvEnabled = true;
    p.attackMs = 25.0f;
    p.holdMs = 40.0f;
    p.decayMs = 180.0f;
    p.sustain = 0.45f;
    p.releaseMs = 90.0f;
    eng.setCellParams(0, p);
    std::vector<uint8_t> stateBytes;
    CHECK(KitSerializer::serializeStateToBytes(eng, 1.0, 1.0, stateBytes));
    DrumEngine restored;
    double mg = 1.0, hh = 1.0;
    CHECK(KitSerializer::deserializeStateFromBytes(restored, stateBytes.data(), stateBytes.size(), mg, hh));
    CHECK(restored.getUiCellParams(0).ampEnvEnabled == true);
    CHECK(std::fabs(restored.getUiCellParams(0).attackMs - 25.0f) < 1e-4f);
    CHECK(std::fabs(restored.getUiCellParams(0).decayMs - 180.0f) < 1e-4f);
    CHECK(std::fabs(restored.getUiCellParams(0).sustain - 0.45f) < 1e-4f);

    // Plain .bkit non-destructive Crop + Reverse + Envelope ON/OFF roundtrip (original WAV untouched!)
    {
        namespace fs = ghc::filesystem;
        const fs::path tmpDir = fs::temp_directory_path() / "cellular48_bkit_crop_test";
        std::error_code ec;
        fs::remove_all(tmpDir, ec);
        fs::create_directories(tmpDir, ec);
        const fs::path wavPath = tmpDir / "OrigKick.wav";
        const fs::path bkitPath = tmpDir / "CropKit.bkit";
        CHECK(SampleLoader::saveToWavFloat32(makeSineBuffer(1000, 44100, 220.0f), wavPath.u8string()));

        DrumEngine srcBkit;
        srcBkit.prepare(44100.0);
        srcBkit.swapCellSample(0, SampleLoader::loadFromFile(wavPath.u8string()));
        CellParams cp = srcBkit.getUiCellParams(0);
        cp.startNorm = 0.2f;
        cp.endNorm = 0.7f;
        cp.ampEnvEnabled = true;
        cp.forceMono = true;
        cp.attackMs = 15.0f;
        cp.decayMs = 120.0f;
        cp.sustain = 0.35f;
        srcBkit.setCellParams(0, cp);
        CHECK(WaveformView::applyCropToCell(srcBkit, 0));
        CHECK(srcBkit.getUiCellBuffer(0)->numFrames() == 500);

        CHECK(KitSerializer::saveKitBkit(srcBkit, bkitPath.u8string()));

        // Original WAV on disk must still be 1000 frames (untouched!)
        auto diskCheck = SampleLoader::loadFromFile(wavPath.u8string());
        CHECK(diskCheck != nullptr && diskCheck->numFrames() == 1000);

        // Reloading plain .bkit must restore cropped 500 frames, forceMono, & envelope ON/OFF + params!
        DrumEngine dstBkit;
        CHECK(KitSerializer::loadKitBkit(dstBkit, bkitPath.u8string()));
        CHECK(dstBkit.getUiCellBuffer(0) != nullptr);
        CHECK(dstBkit.getUiCellBuffer(0)->numFrames() == 500);
        CHECK(dstBkit.getUiCellParams(0).ampEnvEnabled == true);
        CHECK(dstBkit.getUiCellParams(0).forceMono == true);
        CHECK(std::fabs(dstBkit.getUiCellParams(0).attackMs - 15.0f) < 1e-4f);
        CHECK(std::fabs(dstBkit.getUiCellParams(0).decayMs - 120.0f) < 1e-4f);
        CHECK(std::fabs(dstBkit.getUiCellParams(0).sustain - 0.35f) < 1e-4f);

        // Verify forceMono DSP summing: hard-left stereo (L=1.0, R=0.0) -> L == R == 0.5
        DrumEngine monoEng;
        monoEng.prepare(44100.0);
        MasterSectionParams mOff = monoEng.getUiMasterSectionParams();
        mOff.clipperEnabled = false;
        mOff.limiterEnabled = false;
        monoEng.setMasterSectionParams(mOff);
        auto stereoBuf = std::make_unique<SampleBuffer>();
        stereoBuf->sampleRate = 44100;
        stereoBuf->left.assign(128, 1.0f);
        stereoBuf->right.assign(128, 0.0f);
        monoEng.swapCellSample(0, std::move(stereoBuf));
        CellParams mp0 = monoEng.getUiCellParams(0);
        mp0.forceMono = true;
        mp0.velToGain = 0.0f;
        mp0.velToFilter = 0.0f;
        monoEng.setCellParams(0, mp0);
        monoEng.triggerCellFromUi(0, 1.0f);
        MultiBusBuffers mBufs(64);
        monoEng.process(mBufs.ptrL.data(), mBufs.ptrR.data(), kNumBuses, 64);
        CHECK(std::fabs(mBufs.left[0][0] - 0.5f) < 1e-4f);
        CHECK(std::fabs(mBufs.right[0][0] - 0.5f) < 1e-4f);

        // Verify forceMono roundtrips in .bkitm / CLAP State as well
        std::vector<uint8_t> monoState;
        CHECK(KitSerializer::serializeStateToBytes(monoEng, 1.0, 1.0, monoState));
        DrumEngine monoRestored;
        double mg2 = 1.0, hh2 = 1.0;
        CHECK(KitSerializer::deserializeStateFromBytes(monoRestored, monoState.data(), monoState.size(), mg2, hh2));
        CHECK(monoRestored.getUiCellParams(0).forceMono == true);

        fs::remove_all(tmpDir, ec);
    }
}

void testVelocityToGainCurve() {
    // 1. MIDI 110 reference anchor & perceptual logarithmic (dB) curve math verification
    constexpr float kVel110 = Voice::kReferenceVelocity; // 110 / 127
    CHECK(std::fabs(kVel110 - (110.0f / 127.0f)) < 1e-6f);
    CHECK(Voice::computeVelocityGain(kVel110, 1.0f, -1.0f, false) == 1.0f);
    CHECK(Voice::computeVelocityGain(kVel110, 1.0f,  0.0f, false) == 1.0f);
    CHECK(Voice::computeVelocityGain(kVel110, 1.0f, +1.0f, true)  == 1.0f);
    CHECK(Voice::computeVelocityGain(1.0f,    1.0f,  0.0f, false) == 1.0f); // Standard mode stays 0 dB at 127
    CHECK(Voice::computeVelocityGain(1.0f,    1.0f,  0.0f, true)  >  1.25f); // Hybrid mode accent boost above 110 (+2.5 dB ~ 1.33x)
    CHECK(Voice::computeVelocityGain(0.25f,   0.0f, +1.0f, false) == 1.0f); // velToGain == 0 -> fixed full volume

    const float vHalfRef = kVel110 * 0.5f; // MIDI 55
    const float gSoft = Voice::computeVelocityGain(vHalfRef, 1.0f, -1.0f, false); // convex (louder soft hits)
    const float gMid  = Voice::computeVelocityGain(vHalfRef, 1.0f,  0.0f, false); // natural dB (-21 dB ~ 0.089)
    const float gHard = Voice::computeVelocityGain(vHalfRef, 1.0f, +1.0f, false); // concave (dramatic dynamic accent)
    CHECK(gMid < 0.15f && gMid > 0.05f);
    CHECK(gSoft > gMid);
    CHECK(gMid > gHard);
    CHECK(gHard > 0.0f);

    // Velocity-to-LPF cutoff verification: bypassed at >= MIDI 110, rolls off below 110
    CHECK(Voice::computeVelocityFilterCutoff(kVel110, 0.5f) == 20000.0f);
    CHECK(Voice::computeVelocityFilterCutoff(1.0f,    0.5f) == 20000.0f);
    CHECK(Voice::computeVelocityFilterCutoff(0.3f,    0.0f) == 20000.0f);
    const float cutSoft = Voice::computeVelocityFilterCutoff(0.25f, 0.5f);
    const float cutMid  = Voice::computeVelocityFilterCutoff(0.55f, 0.5f);
    CHECK(cutSoft < cutMid && cutMid < 20000.0f);

    // AugmentDsp neutrality at MIDI 110 vs active accent processing at MIDI 127
    {
        AugmentDsp dsp;
        dsp.prepare(44100.0);
        dsp.trigger(AugmentProfile::Membrane, kVel110, 1.0f, 500.0f, 7u);
        CHECK(dsp.nextPitchRatio() == 1.0f); // Original pitch untouched at MIDI 110
        float l = 0.5f, r = -0.5f;
        dsp.processSample(l, r, 1.0f, 1.0f);
        CHECK(std::fabs(l - 0.5f) < 1e-6f && std::fabs(r - (-0.5f)) < 1e-6f); // Original sample untouched at MIDI 110!

        dsp.trigger(AugmentProfile::Membrane, 1.0f, 1.0f, 500.0f, 7u);
        CHECK(dsp.nextPitchRatio() > 1.2f); // Over-110 accent engages at MIDI 127!
    }

    // 2. End-to-end DrumEngine audio energy ordering & velocity LPF high-end attenuation
    auto renderEnergy = [](float vel, float velToGain, float velCurve, float velToFilter, float freqHz = 330.0f) {
        DrumEngine eng;
        eng.prepare(44100.0);
        MasterSectionParams mp{};
        mp.clipperEnabled = false;
        mp.limiterEnabled = false;
        eng.setMasterSectionParams(mp);
        CellParams p = DrumEngine::makeDefaultCellParams(0);
        p.mode = CellMode::Standard;
        p.velToGain = velToGain;
        p.velCurve = velCurve;
        p.velToFilter = velToFilter;
        eng.setCellParams(0, p);
        eng.swapCellSample(0, makeSineBuffer(512, 44100, freqHz).clone());
        eng.triggerCellFromUi(0, vel);

        MultiBusBuffers bufs(512);
        eng.process(bufs.ptrL.data(), bufs.ptrR.data(), kNumBuses, 512);
        return bufs.busEnergy(0);
    };

    const double eSoft = renderEnergy(0.5f, 1.0f, -1.0f, 0.0f);
    const double eLin  = renderEnergy(0.5f, 1.0f,  0.0f, 0.0f);
    const double eHard = renderEnergy(0.5f, 1.0f, +1.0f, 0.0f);
    const double eFlat = renderEnergy(0.25f, 0.0f, +1.0f, 0.0f);
    const double eFull = renderEnergy(1.0f, 1.0f,  0.0f, 0.0f);

    CHECK(eSoft > eLin);
    CHECK(eLin > eHard);
    CHECK(std::fabs(eFlat - eFull) < 1e-6); // velToGain == 0 & velToFilter == 0 -> exact unity!

    // High-frequency (10 kHz) attenuation when velToFilter > 0 on soft hit (vel = 0.25, velToGain = 0 to isolate filter)
    const double eHighUnfiltered = renderEnergy(0.25f, 0.0f, 0.0f, 0.0f, 10000.0f);
    const double eHighFiltered   = renderEnergy(0.25f, 0.0f, 0.0f, 0.5f, 10000.0f);
    CHECK(eHighFiltered < eHighUnfiltered * 0.7);

    // 3. Serialization roundtrip (.bkitm/CLAP State AND .bkit)
    DrumEngine src;
    CellParams ps = DrumEngine::makeDefaultCellParams(4);
    ps.velToGain = 0.65f;
    ps.velCurve = -0.45f;
    ps.velToFilter = 0.55f;
    src.setCellParams(4, ps);

    std::vector<uint8_t> bytes;
    CHECK(KitSerializer::serializeStateToBytes(src, 1.0, 1.0, bytes));
    DrumEngine dst;
    double mg = 1.0, hh = 1.0;
    CHECK(KitSerializer::deserializeStateFromBytes(dst, bytes.data(), bytes.size(), mg, hh));
    CHECK(std::fabs(dst.getUiCellParams(4).velToGain - 0.65f) < 1e-5f);
    CHECK(std::fabs(dst.getUiCellParams(4).velCurve - (-0.45f)) < 1e-5f);
    CHECK(std::fabs(dst.getUiCellParams(4).velToFilter - 0.55f) < 1e-5f);

    const auto tmpBkit = (ghc::filesystem::temp_directory_path() / "cellular48_vel_params_test.bkit").u8string();
    CHECK(KitSerializer::saveKitBkit(src, tmpBkit));
    DrumEngine dstBkit;
    CHECK(KitSerializer::loadKitBkit(dstBkit, tmpBkit));
    CHECK(std::fabs(dstBkit.getUiCellParams(4).velToGain - 0.65f) < 1e-5f);
    CHECK(std::fabs(dstBkit.getUiCellParams(4).velCurve - (-0.45f)) < 1e-5f);
    CHECK(std::fabs(dstBkit.getUiCellParams(4).velToFilter - 0.55f) < 1e-5f);
    std::error_code ec;
    ghc::filesystem::remove(ghc::filesystem::u8path(tmpBkit), ec);
}

void testMultiOutAuxBusMasterMeter() {
    DrumEngine eng;
    eng.prepare(44100.0);
    eng.setSumAllBusesToMain(false); // Plugin (VST3/CLAP) multi-out mode

    auto buf = std::make_unique<SampleBuffer>();
    buf->sampleRate = 44100;
    buf->left.assign(512, 0.5f);
    buf->right.assign(512, 0.25f);
    eng.swapCellSample(0, std::move(buf));

    CellParams p = eng.getUiCellParams(0);
    p.outputBus = 1; // Bus 2
    p.mode = CellMode::Standard;
    p.gain = 1.0f;
    p.pan = 0.0f;
    eng.setCellParams(0, p);

    eng.triggerCellFromUi(0, 110);

    std::vector<float> busL[kNumBuses];
    std::vector<float> busR[kNumBuses];
    float* ptrL[kNumBuses] = {};
    float* ptrR[kNumBuses] = {};
    for (int b = 0; b < kNumBuses; ++b) {
        busL[b].assign(512, 0.0f);
        busR[b].assign(512, 0.0f);
        ptrL[b] = busL[b].data();
        ptrR[b] = busR[b].data();
    }

    eng.process(ptrL, ptrR, kNumBuses, 512);

    // 1. Bus 0 audio must remain strictly silent (no multi-out bleed)
    float bus0Max = 0.0f;
    float bus1MaxL = 0.0f;
    float bus1MaxR = 0.0f;
    for (int i = 0; i < 512; ++i) {
        bus0Max = std::max(bus0Max, std::max(std::fabs(busL[0][i]), std::fabs(busR[0][i])));
        bus1MaxL = std::max(bus1MaxL, std::fabs(busL[1][i]));
        bus1MaxR = std::max(bus1MaxR, std::fabs(busR[1][i]));
    }
    CHECK(bus0Max < 1e-6f);
    CHECK(bus1MaxL > 0.45f);
    CHECK(bus1MaxR > 0.20f);

    // 2. Master Output meter snapshot must reflect Bus 2 audio (Peak L/R, RMS, LUFS)
    MeterSnapshot snap{};
    CHECK(eng.popMeterSnapshot(snap));
    CHECK(snap.busSamplePeak[0] < 1e-6f);
    CHECK(snap.busSamplePeak[1] > 0.45f);
    CHECK(snap.masterSamplePeak > 0.45f);
    CHECK(snap.masterSamplePeakL > 0.45f);
    CHECK(snap.masterSamplePeakR > 0.20f);
    CHECK(snap.masterSumSquares > 1.0f);
    CHECK(snap.masterKWeightedSumSquares > 0.1f);

    // 3. Master Gain, Clipper Drive & Threshold must also apply to Bus 2 (not just Bus 1)
    eng.setMasterGain(0.5f); // -6 dB
    MasterSectionParams mp{};
    mp.clipperEnabled = true;
    mp.clipperDriveDb = 12.0f;
    mp.clipperThresholdDb = -6.0f; // ~0.501 linear ceiling
    mp.limiterEnabled = true;
    eng.setMasterSectionParams(mp);

    // Re-trigger Bus 2 with a longer buffer so 7ms smoothers settle (~5 tau = 35ms ≈ 1543 samples)
    auto longBuf = std::make_unique<SampleBuffer>();
    longBuf->sampleRate = 44100;
    longBuf->left.assign(2048, 0.5f);
    longBuf->right.assign(2048, 0.25f);
    eng.swapCellSample(0, std::move(longBuf));
    eng.triggerCellFromUi(0, 110);

    MeterSnapshot snap2{};
    float bus1ClippedPeak = 0.0f;
    for (int blk = 0; blk < 4; ++blk) {
        eng.process(ptrL, ptrR, kNumBuses, 512);
        eng.popMeterSnapshot(snap2);
        if (blk == 3) {
            for (int i = 256; i < 512; ++i) {
                bus1ClippedPeak = std::max(bus1ClippedPeak, std::fabs(busL[1][i]));
            }
        }
    }
    // With +12 dB drive and -6 dB threshold (~0.501), clipper must actively engage & limit Bus 2
    CHECK(bus1ClippedPeak <= 0.52f);
    CHECK(snap2.clipMinGainRatio < 0.9f);
}

} // namespace

int main() {
    testSampleLoaderCropReverseAndWavRoundtrip();
    testSvfStabilityAndDenormals();
    testParameterSmoothing();
    testAugmentDspProfilesAndAntiMg();

    // Step 3 tests
    testStandardModeBitExact();
    testLayeringAndMultiBus();
    testChokeGroupAndMetallicCC4();
    testUnloadFadeOutAndReclaimOnce();
    testReclaimQueueOverflowNonBlocking();
    testCopyMoveSwapIntegrity();

    // Step 4 tests
    testKitSerializationRoundtripAndCollectAndSave();

    // Step 5 tests
    testMultiInstanceImGuiContextIsolation();
    testPadDragDropStateMachine();

    // Step 6 tests
    testSampleFinderHeadless();
    testWaveformViewCalculationsAndCrop();
    testLayoutWindowSizeTransitions();

    // Engine & UI expansion tests
    testVelocityToGainCurve();
    testUiControlsWheelAndReset();
    testMpscConcurrentProducers();
    testSerializerSecurityAndCaseInsensitiveCollect();
    testMasterSectionMetersClipperLimiterAnd48CellStress();
    testMultiOutAuxBusMasterMeter();

    if (g_failedTests == 0) {
        std::cout << "[PASS] All Cellular48 tests passed!\n";
        return 0;
    }
    std::cerr << "[FAIL] " << g_failedTests << " assertion(s) failed.\n";
    return 1;
}

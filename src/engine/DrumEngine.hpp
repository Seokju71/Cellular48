#pragma once

#include "MasterSection.hpp"
#include "SampleBuffer.hpp"
#include "SpscQueue.hpp"
#include "Voice.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace cellular48 {

constexpr int kNumCells = 48;
constexpr int kNumVoices = 64;
constexpr int kNumBuses = 8;
constexpr size_t kUiQueueCapacity = 1024;
constexpr size_t kMidiQueueCapacity = 512;
constexpr size_t kReclaimQueueCapacity = 64;
constexpr size_t kMaxRetiredBuffers = 256;

struct MidiEvent {
    enum class Type : uint8_t {
        NoteOn = 0,
        NoteOff,
        ControlChange
    };

    Type type = Type::NoteOn;
    uint8_t channel = 0;
    uint8_t data1 = 0; // note or CC number
    uint8_t data2 = 0; // velocity (0..127) or CC value (0..127)
    float velocityFloat = -1.0f; // optional exact [0..1] velocity (for CLAP note events)
};

struct UiCommand {
    enum class Type : uint8_t {
        SwapSample = 0,
        SetCellParams,
        ResetCell,
        MoveCell,
        SwapCells,
        TriggerCell,
        AuditionBuffer,
        StopAudition,
        SetMasterGain,
        SetHiHatOpenness,
        SetMasterSectionParams
    };

    Type type = Type::SwapSample;
    int cellIndex = 0;
    int targetCellIndex = 0;
    const SampleBuffer* newBuffer = nullptr;
    CellParams params{};
    MasterSectionParams masterParams{};
    float floatVal = 1.0f;
    bool keepTriggerNotes = true;
};

class DrumEngine {
public:
    DrumEngine();
    ~DrumEngine();

    DrumEngine(const DrumEngine&) = delete;
    DrumEngine& operator=(const DrumEngine&) = delete;

    void prepare(double sampleRate) noexcept;
    void ensureScratchCapacity(uint32_t maxFrames);
    void reset() noexcept;
    bool hasMasterTail() const noexcept;

    // -------------------------------------------------------------------------
    // Main / UI Thread API (Lock-free via uiToAudioQueue)
    // -------------------------------------------------------------------------
    static CellParams makeDefaultCellParams(int cellIndex) noexcept;

    bool swapCellSample(int cellIndex, std::unique_ptr<SampleBuffer> newBuffer);
    bool unloadCellSample(int cellIndex);
    bool resetCell(int cellIndex);
    bool setCellParams(int cellIndex, const CellParams& params);

    // Drag & Drop / Context Menu cell operations
    // Copy creates an independent deep clone of SampleBuffer to avoid double-free.
    // Move/Copy preserve destination triggerNote per SPEC 6.2.3.
    bool copyCell(int srcIndex, int dstIndex);
    bool moveCell(int srcIndex, int dstIndex);
    bool swapCells(int cellA, int cellB, bool keepTriggerNotes = true);

    bool triggerCellFromUi(int cellIndex, float velocity = 1.0f);
    bool auditionBuffer(std::unique_ptr<SampleBuffer> buffer, float volume = 0.85f);
    bool stopAudition();

    void setMasterGain(float gain);
    void setHiHatOpenness(float openness);
    void setMasterSectionParams(const MasterSectionParams& params);
    void setSelectedCellForMeter(int cellIndex) noexcept;
    void setSumAllBusesToMain(bool enabled) noexcept;

    // Reclaim retired SampleBuffer pointers returned by audio thread (call on Main/UI thread)
    size_t reclaimRetiredBuffers();

    // Direct read-only UI shadow state (Main thread only)
    const CellParams& getUiCellParams(int cellIndex) const noexcept;
    const SampleBuffer* getUiCellBuffer(int cellIndex) const noexcept;
    float getUiMasterGain() const noexcept { return m_uiMasterGain; }
    float getUiHiHatOpenness() const noexcept { return m_uiHiHatOpenness; }
    const MasterSectionParams& getUiMasterSectionParams() const noexcept { return m_uiMasterParams; }
    uint32_t getMasterLatencySamples() const noexcept;

    // Pop latest audio-thread MeterSnapshot (UI thread consumer)
    bool popMeterSnapshot(MeterSnapshot& out) noexcept { return m_meterQueue.pop(out); }

    // -------------------------------------------------------------------------
    // MIDI Thread API (Standalone CoreMIDI/ALSA/WinMM -> midiToAudioQueue)
    // -------------------------------------------------------------------------
    bool pushMidiEvent(const MidiEvent& ev) noexcept;

    // -------------------------------------------------------------------------
    // Audio Thread API (100% Real-Time Safe, Zero-Allocation, No Locks)
    // -------------------------------------------------------------------------
    void handleMidiEventAudioThread(const MidiEvent& ev) noexcept;
    void setMasterGainDirect(float gain) noexcept { m_audioMasterGain.store(gain, std::memory_order_relaxed); }
    void setHiHatOpennessDirect(float openness) noexcept { m_audioHiHatOpenness.store(openness, std::memory_order_relaxed); }

    // Processes numFrames into up to kNumBuses stereo output buses.
    // Returns true if any voice is still active.
    bool process(float* const* busLeft,
                 float* const* busRight,
                 uint32_t numBuses,
                 uint32_t numFrames) noexcept;

    // Telemetry / Testing accessors
    bool hasActiveVoices() const noexcept;
    uint32_t getActiveVoiceCount() const noexcept;
    float getCellMeterLevel(int cellIndex) const noexcept;
    size_t getReclaimQueueSize() const noexcept { return m_audioToUiReclaimQueue.size(); }
    size_t getPendingRetiredCount() const noexcept { return m_retiredCount.load(std::memory_order_relaxed); }

    // For unit testing reclaim queue overflow behavior
    bool popReclaimedRawForTest(const SampleBuffer*& out) noexcept {
        return m_audioToUiReclaimQueue.pop(out);
    }

private:
    void drainUiQueue() noexcept;
    void drainMidiQueue() noexcept;
    void triggerNoteOnAudioThread(int note, float velocity) noexcept;
    void triggerNoteOffAudioThread(int note) noexcept;
    void triggerCellAudioThread(int cellIndex, float velocity) noexcept;
    Voice* allocateVoice() noexcept;

    void fadeOutVoicesUsingBuffer(const SampleBuffer* buf, float fadeMs = 2.0f) noexcept;
    bool isBufferReferencedByAnyVoice(const SampleBuffer* buf) const noexcept;
    void retireBufferAudioThread(const SampleBuffer* buf) noexcept;
    void flushRetiredBuffersAudioThread() noexcept;

    double m_sampleRate = 44100.0;
    uint64_t m_sampleCounter = 0;
    uint64_t m_voiceAgeCounter = 0;
    uint32_t m_seedCounter = 1;

    // Audio-thread owned state
    std::array<CellParams, kNumCells> m_audioCellParams{};
    std::array<const SampleBuffer*, kNumCells> m_audioCellBuffers{};
    std::array<uint64_t, kNumCells> m_lastTriggerSamplePos{};
    std::array<Voice, kNumVoices> m_voices{};

    // Dedicated audition voice & buffer (Main Bus 0)
    Voice m_auditionVoice{};
    const SampleBuffer* m_auditionBuffer = nullptr;
    CellParams m_auditionParams{};

    std::atomic<float> m_audioMasterGain{1.0f};
    std::atomic<float> m_audioHiHatOpenness{1.0f}; // 1.0 = fully open, 0.0 = tightly closed
    std::array<OnePoleSmoother, kNumBuses> m_masterGainSmoothers{};

    // Per-bus Master Sections (Soft Clipper + 1ms Lookahead Safety Limiter); index 0 also hosts meter taps
    std::array<MasterSection, kNumBuses> m_masterSections{};
    MasterSectionParams m_audioMasterParams{};
    std::atomic<bool> m_limiterEnabledAtomic{true};
    std::atomic<bool> m_sumAllBusesToMain{false};
    std::atomic<int> m_meterSelectedCell{0};
    int m_lastAudioMeterSelectedCell = -1;
    std::vector<float> m_selectedCellScratchL;
    std::vector<float> m_selectedCellScratchR;

    // Fixed-size retired buffer pending list (Audio thread only)
    std::array<const SampleBuffer*, kMaxRetiredBuffers> m_retiredBuffers{};
    size_t m_retiredListCount = 0;
    std::atomic<size_t> m_retiredCount{0};

    // UI telemetry meters (Audio -> UI atomics & lock-free MeterSnapshot queue)
    std::array<std::atomic<float>, kNumCells> m_cellMeters{};
    SpscQueue<MeterSnapshot, 64> m_meterQueue;

    // Main-thread shadow state
    std::array<CellParams, kNumCells> m_uiCellParams{};
    std::array<const SampleBuffer*, kNumCells> m_uiCellBuffers{};
    float m_uiMasterGain = 1.0f;
    float m_uiHiHatOpenness = 1.0f;
    MasterSectionParams m_uiMasterParams{};

    // Producer-side mutex ONLY (Main/UI/State threads). NEVER touched by Audio thread!
    // Makes m_uiToAudioQueue an Audio-Lock-Free MPSC queue safe across GUI + CLAP state::load.
    mutable std::mutex m_uiProducerMutex;

    // Strict 3-Queue Isolation (Audio thread pops/pushes 100% lock-free)
    SpscQueue<UiCommand, kUiQueueCapacity> m_uiToAudioQueue;
    SpscQueue<MidiEvent, kMidiQueueCapacity> m_midiToAudioQueue;
    SpscQueue<const SampleBuffer*, kReclaimQueueCapacity> m_audioToUiReclaimQueue;
};

} // namespace cellular48

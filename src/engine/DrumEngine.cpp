#include "DrumEngine.hpp"

#include "DspUtils.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace cellular48 {

CellParams DrumEngine::makeDefaultCellParams(int cellIndex) noexcept {
    CellParams p{};
    p.triggerNote = std::max(0, std::min(127, 36 + cellIndex));
    p.outputBus = 0;
    p.chokeGroup = 0;
    p.gain = 1.0f;
    p.pan = 0.0f;
    p.tuneSemitones = 0.0f;
    p.startNorm = 0.0f;
    p.endNorm = 1.0f;
    p.attackMs = 0.0f;
    p.holdMs = 0.0f;
    p.decayMs = 0.0f;
    p.sustain = 1.0f;
    p.releaseMs = 20.0f;
    p.oneShot = true;
    p.velToGain = 1.0f;
    p.velCurve = 0.0f;
    p.velToFilter = 0.35f;
    p.mute = false;
    p.solo = false;
    p.mode = CellMode::Standard;
    p.augmentProfile = AugmentProfile::Membrane;
    p.dynamicDepth = 0.5f;
    p.isReversed = false;
    return p;
}

DrumEngine::DrumEngine() {
    for (int i = 0; i < kNumCells; ++i) {
        m_audioCellParams[i] = makeDefaultCellParams(i);
        m_uiCellParams[i] = m_audioCellParams[i];
        m_audioCellBuffers[i] = nullptr;
        m_uiCellBuffers[i] = nullptr;
        m_lastTriggerSamplePos[i] = 0;
        m_cellMeters[i].store(0.0f, std::memory_order_relaxed);
    }
    m_auditionParams = makeDefaultCellParams(0);
    m_auditionParams.gain = 0.85f;
    prepare(44100.0);
}

DrumEngine::~DrumEngine() {
    // Stage 1: Stop/clear all voices before releasing any SampleBuffer memory
    reset();

    // Stage 2: Drain any commands still sitting in uiToAudioQueue so no allocated buffers leak
    UiCommand cmd{};
    while (m_uiToAudioQueue.pop(cmd)) {
        if ((cmd.type == UiCommand::Type::SwapSample || cmd.type == UiCommand::Type::AuditionBuffer) &&
            cmd.newBuffer != nullptr) {
            delete cmd.newBuffer;
        }
    }

    // Stage 3: Drain reclaim queue
    reclaimRetiredBuffers();

    // Stage 4: Free any buffers still held in retired list
    for (size_t i = 0; i < m_retiredListCount; ++i) {
        delete m_retiredBuffers[i];
        m_retiredBuffers[i] = nullptr;
    }
    m_retiredListCount = 0;
    m_retiredCount.store(0, std::memory_order_relaxed);

    // Stage 5: Free active audio cell buffers
    for (int i = 0; i < kNumCells; ++i) {
        delete m_audioCellBuffers[i];
        m_audioCellBuffers[i] = nullptr;
        m_uiCellBuffers[i] = nullptr;
    }

    delete m_auditionBuffer;
    m_auditionBuffer = nullptr;
}

void DrumEngine::prepare(double sampleRate) noexcept {
    m_sampleRate = sampleRate > 1.0 ? sampleRate : 44100.0;
    for (auto& v : m_voices) {
        v.prepare(m_sampleRate);
    }
    m_auditionVoice.prepare(m_sampleRate);
    const float initialMasterGain = m_audioMasterGain.load(std::memory_order_relaxed);
    for (int b = 0; b < kNumBuses; ++b) {
        m_masterSections[b].prepare(m_sampleRate);
        m_masterGainSmoothers[b].prepare(m_sampleRate, 7.0f);
        m_masterGainSmoothers[b].reset(initialMasterGain);
    }
    m_selectedCellScratchL.assign(4096, 0.0f);
    m_selectedCellScratchR.assign(4096, 0.0f);
}

void DrumEngine::ensureScratchCapacity(uint32_t maxFrames) {
    const size_t needed = std::max<size_t>(4096u, static_cast<size_t>(maxFrames));
    if (m_selectedCellScratchL.size() < needed) {
        m_selectedCellScratchL.assign(needed, 0.0f);
        m_selectedCellScratchR.assign(needed, 0.0f);
    }
}

void DrumEngine::reset() noexcept {
    for (auto& v : m_voices) {
        v.reset();
    }
    m_auditionVoice.reset();
    for (auto& ms : m_masterSections) {
        ms.reset();
    }
    for (auto& pos : m_lastTriggerSamplePos) {
        pos = 0;
    }
    for (auto& m : m_cellMeters) {
        m.store(0.0f, std::memory_order_relaxed);
    }
}

// =============================================================================
// Main / UI / State Thread API (Audio-Lock-Free MPSC via m_uiProducerMutex)
// =============================================================================

bool DrumEngine::swapCellSample(int cellIndex, std::unique_ptr<SampleBuffer> newBuffer) {
    if (cellIndex < 0 || cellIndex >= kNumCells) return false;
    std::lock_guard<std::mutex> lock(m_uiProducerMutex);

    // Guard against retired-buffer overflow when GUI is closed (headless CLAP state loads)
    if (m_retiredCount.load(std::memory_order_relaxed) >= kMaxRetiredBuffers - 4) {
        return false;
    }

    const SampleBuffer* rawPtr = newBuffer.get();

    UiCommand cmd{};
    cmd.type = UiCommand::Type::SwapSample;
    cmd.cellIndex = cellIndex;
    cmd.newBuffer = rawPtr;

    if (!m_uiToAudioQueue.push(cmd)) {
        return false; // newBuffer unique_ptr cleanly frees on failure
    }
    newBuffer.release();
    m_uiCellBuffers[cellIndex] = rawPtr;
    return true;
}

bool DrumEngine::unloadCellSample(int cellIndex) {
    return swapCellSample(cellIndex, nullptr);
}

bool DrumEngine::resetCell(int cellIndex) {
    if (cellIndex < 0 || cellIndex >= kNumCells) return false;
    std::lock_guard<std::mutex> lock(m_uiProducerMutex);
    const CellParams def = makeDefaultCellParams(cellIndex);

    UiCommand cmd{};
    cmd.type = UiCommand::Type::ResetCell;
    cmd.cellIndex = cellIndex;
    cmd.params = def;

    if (!m_uiToAudioQueue.push(cmd)) {
        return false;
    }
    m_uiCellParams[cellIndex] = def;
    m_uiCellBuffers[cellIndex] = nullptr;
    return true;
}

bool DrumEngine::setCellParams(int cellIndex, const CellParams& params) {
    if (cellIndex < 0 || cellIndex >= kNumCells) return false;
    std::lock_guard<std::mutex> lock(m_uiProducerMutex);
    UiCommand cmd{};
    cmd.type = UiCommand::Type::SetCellParams;
    cmd.cellIndex = cellIndex;
    cmd.params = params;
    if (!m_uiToAudioQueue.push(cmd)) {
        return false;
    }
    m_uiCellParams[cellIndex] = params;
    return true;
}

bool DrumEngine::copyCell(int srcIndex, int dstIndex) {
    if (srcIndex < 0 || srcIndex >= kNumCells || dstIndex < 0 || dstIndex >= kNumCells) return false;
    if (srcIndex == dstIndex) return true;

    CellParams copiedParams;
    std::unique_ptr<SampleBuffer> clonedBuf;
    {
        std::lock_guard<std::mutex> lock(m_uiProducerMutex);
        // Preserve dst triggerNote per SPEC 6.2.3
        copiedParams = m_uiCellParams[srcIndex];
        copiedParams.triggerNote = m_uiCellParams[dstIndex].triggerNote;
        if (m_uiCellBuffers[srcIndex] != nullptr) {
            clonedBuf = m_uiCellBuffers[srcIndex]->clone();
        }
    }

    if (!setCellParams(dstIndex, copiedParams)) {
        return false;
    }
    return swapCellSample(dstIndex, std::move(clonedBuf));
}

bool DrumEngine::moveCell(int srcIndex, int dstIndex) {
    if (srcIndex < 0 || srcIndex >= kNumCells || dstIndex < 0 || dstIndex >= kNumCells) return false;
    if (srcIndex == dstIndex) return true;
    std::lock_guard<std::mutex> lock(m_uiProducerMutex);

    UiCommand cmd{};
    cmd.type = UiCommand::Type::MoveCell;
    cmd.cellIndex = srcIndex;
    cmd.targetCellIndex = dstIndex;
    cmd.keepTriggerNotes = true;

    if (!m_uiToAudioQueue.push(cmd)) {
        return false;
    }

    // Mirror on UI shadow state (preserving both dst & src triggerNote)
    const int dstNote = m_uiCellParams[dstIndex].triggerNote;
    const int srcNote = m_uiCellParams[srcIndex].triggerNote;

    m_uiCellParams[dstIndex] = m_uiCellParams[srcIndex];
    m_uiCellParams[dstIndex].triggerNote = dstNote;
    m_uiCellBuffers[dstIndex] = m_uiCellBuffers[srcIndex];

    m_uiCellParams[srcIndex] = makeDefaultCellParams(srcIndex);
    m_uiCellParams[srcIndex].triggerNote = srcNote;
    m_uiCellBuffers[srcIndex] = nullptr;
    return true;
}

bool DrumEngine::swapCells(int cellA, int cellB, bool keepTriggerNotes) {
    if (cellA < 0 || cellA >= kNumCells || cellB < 0 || cellB >= kNumCells) return false;
    if (cellA == cellB) return true;
    std::lock_guard<std::mutex> lock(m_uiProducerMutex);

    UiCommand cmd{};
    cmd.type = UiCommand::Type::SwapCells;
    cmd.cellIndex = cellA;
    cmd.targetCellIndex = cellB;
    cmd.keepTriggerNotes = keepTriggerNotes;

    if (!m_uiToAudioQueue.push(cmd)) {
        return false;
    }

    const int noteA = m_uiCellParams[cellA].triggerNote;
    const int noteB = m_uiCellParams[cellB].triggerNote;
    std::swap(m_uiCellParams[cellA], m_uiCellParams[cellB]);
    std::swap(m_uiCellBuffers[cellA], m_uiCellBuffers[cellB]);
    if (keepTriggerNotes) {
        m_uiCellParams[cellA].triggerNote = noteA;
        m_uiCellParams[cellB].triggerNote = noteB;
    }
    return true;
}

bool DrumEngine::triggerCellFromUi(int cellIndex, float velocity) {
    if (cellIndex < 0 || cellIndex >= kNumCells) return false;
    std::lock_guard<std::mutex> lock(m_uiProducerMutex);
    UiCommand cmd{};
    cmd.type = UiCommand::Type::TriggerCell;
    cmd.cellIndex = cellIndex;
    cmd.floatVal = std::max(0.0f, std::min(1.0f, velocity));
    return m_uiToAudioQueue.push(cmd);
}

bool DrumEngine::auditionBuffer(std::unique_ptr<SampleBuffer> buffer, float volume) {
    std::lock_guard<std::mutex> lock(m_uiProducerMutex);
    const SampleBuffer* rawPtr = buffer.get();
    UiCommand cmd{};
    cmd.type = UiCommand::Type::AuditionBuffer;
    cmd.newBuffer = rawPtr;
    cmd.floatVal = std::max(0.0f, std::min(2.0f, volume));
    if (!m_uiToAudioQueue.push(cmd)) {
        return false;
    }
    buffer.release();
    return true;
}

bool DrumEngine::stopAudition() {
    std::lock_guard<std::mutex> lock(m_uiProducerMutex);
    UiCommand cmd{};
    cmd.type = UiCommand::Type::StopAudition;
    return m_uiToAudioQueue.push(cmd);
}

void DrumEngine::setMasterGain(float gain) {
    std::lock_guard<std::mutex> lock(m_uiProducerMutex);
    // Supports -60 dB (0.0) .. +12 dB (~3.981)
    m_uiMasterGain = std::max(0.0f, std::min(4.0f, gain));
    UiCommand cmd{};
    cmd.type = UiCommand::Type::SetMasterGain;
    cmd.floatVal = m_uiMasterGain;
    m_uiToAudioQueue.push(cmd);
}

void DrumEngine::setHiHatOpenness(float openness) {
    std::lock_guard<std::mutex> lock(m_uiProducerMutex);
    m_uiHiHatOpenness = std::max(0.0f, std::min(1.0f, openness));
    UiCommand cmd{};
    cmd.type = UiCommand::Type::SetHiHatOpenness;
    cmd.floatVal = m_uiHiHatOpenness;
    m_uiToAudioQueue.push(cmd);
}

void DrumEngine::setMasterSectionParams(const MasterSectionParams& params) {
    std::lock_guard<std::mutex> lock(m_uiProducerMutex);
    MasterSectionParams clamped = params;
    clamped.clipperDriveDb = std::max(-12.0f, std::min(12.0f, clamped.clipperDriveDb));
    clamped.clipperThresholdDb = std::max(-6.0f, std::min(0.0f, clamped.clipperThresholdDb));
    m_uiMasterParams = clamped;
    m_limiterEnabledAtomic.store(clamped.limiterEnabled, std::memory_order_relaxed);

    UiCommand cmd{};
    cmd.type = UiCommand::Type::SetMasterSectionParams;
    cmd.masterParams = clamped;
    m_uiToAudioQueue.push(cmd);
}

void DrumEngine::setSelectedCellForMeter(int cellIndex) noexcept {
    m_meterSelectedCell.store((cellIndex >= 0 && cellIndex < kNumCells) ? cellIndex : -1,
                              std::memory_order_relaxed);
}

void DrumEngine::setSumAllBusesToMain(bool enabled) noexcept {
    m_sumAllBusesToMain.store(enabled, std::memory_order_relaxed);
}

uint32_t DrumEngine::getMasterLatencySamples() const noexcept {
    return m_masterSections[0].latencySamples(m_limiterEnabledAtomic.load(std::memory_order_relaxed));
}

bool DrumEngine::hasMasterTail() const noexcept {
    for (const auto& ms : m_masterSections) {
        if (!ms.isIdleSilent()) return true;
    }
    return false;
}

size_t DrumEngine::reclaimRetiredBuffers() {
    std::lock_guard<std::mutex> lock(m_uiProducerMutex);
    size_t freed = 0;
    const SampleBuffer* ptr = nullptr;
    while (m_audioToUiReclaimQueue.pop(ptr)) {
        delete ptr;
        ++freed;
    }
    return freed;
}

const CellParams& DrumEngine::getUiCellParams(int cellIndex) const noexcept {
    static const CellParams kDummy{};
    if (cellIndex < 0 || cellIndex >= kNumCells) return kDummy;
    return m_uiCellParams[cellIndex];
}

const SampleBuffer* DrumEngine::getUiCellBuffer(int cellIndex) const noexcept {
    if (cellIndex < 0 || cellIndex >= kNumCells) return nullptr;
    return m_uiCellBuffers[cellIndex];
}

// =============================================================================
// MIDI Thread API
// =============================================================================

bool DrumEngine::pushMidiEvent(const MidiEvent& ev) noexcept {
    return m_midiToAudioQueue.push(ev);
}

// =============================================================================
// Audio Thread Internals (100% Real-Time Safe)
// =============================================================================

void DrumEngine::fadeOutVoicesUsingBuffer(const SampleBuffer* buf, float fadeMs) noexcept {
    if (!buf) return;
    for (auto& v : m_voices) {
        if (v.isActive() && v.buffer() == buf) {
            v.triggerFadeOut(fadeMs);
        }
    }
    if (m_auditionVoice.isActive() && m_auditionVoice.buffer() == buf) {
        m_auditionVoice.triggerFadeOut(fadeMs);
    }
}

bool DrumEngine::isBufferReferencedByAnyVoice(const SampleBuffer* buf) const noexcept {
    if (!buf) return false;
    for (const auto& v : m_voices) {
        if (v.isActive() && v.buffer() == buf) {
            return true;
        }
    }
    if (m_auditionVoice.isActive() && m_auditionVoice.buffer() == buf) {
        return true;
    }
    return false;
}

void DrumEngine::retireBufferAudioThread(const SampleBuffer* buf) noexcept {
    if (!buf) return;
    // Prevent duplicate retirement
    for (size_t i = 0; i < m_retiredListCount; ++i) {
        if (m_retiredBuffers[i] == buf) return;
    }
    if (m_retiredListCount < kMaxRetiredBuffers) {
        m_retiredBuffers[m_retiredListCount++] = buf;
        m_retiredCount.store(m_retiredListCount, std::memory_order_relaxed);
    }
}

void DrumEngine::flushRetiredBuffersAudioThread() noexcept {
    size_t writeIdx = 0;
    for (size_t i = 0; i < m_retiredListCount; ++i) {
        const SampleBuffer* buf = m_retiredBuffers[i];
        if (!isBufferReferencedByAnyVoice(buf)) {
            if (m_audioToUiReclaimQueue.push(buf)) {
                continue; // Successfully reclaimed
            }
            // Queue full: never block! Retain in pending slot for next process() cycle.
        }
        m_retiredBuffers[writeIdx++] = buf;
    }
    m_retiredListCount = writeIdx;
    m_retiredCount.store(m_retiredListCount, std::memory_order_relaxed);
}

void DrumEngine::drainUiQueue() noexcept {
    UiCommand cmd{};
    while (m_uiToAudioQueue.pop(cmd)) {
        switch (cmd.type) {
            case UiCommand::Type::SwapSample: {
                if (cmd.cellIndex >= 0 && cmd.cellIndex < kNumCells) {
                    const SampleBuffer* oldBuf = m_audioCellBuffers[cmd.cellIndex];
                    m_audioCellBuffers[cmd.cellIndex] = cmd.newBuffer;
                    if (oldBuf && oldBuf != cmd.newBuffer) {
                        fadeOutVoicesUsingBuffer(oldBuf, 2.0f);
                        retireBufferAudioThread(oldBuf);
                    }
                }
                break;
            }
            case UiCommand::Type::SetCellParams: {
                if (cmd.cellIndex >= 0 && cmd.cellIndex < kNumCells) {
                    m_audioCellParams[cmd.cellIndex] = cmd.params;
                }
                break;
            }
            case UiCommand::Type::ResetCell: {
                if (cmd.cellIndex >= 0 && cmd.cellIndex < kNumCells) {
                    const SampleBuffer* oldBuf = m_audioCellBuffers[cmd.cellIndex];
                    m_audioCellBuffers[cmd.cellIndex] = nullptr;
                    m_audioCellParams[cmd.cellIndex] = cmd.params;
                    if (oldBuf) {
                        fadeOutVoicesUsingBuffer(oldBuf, 2.0f);
                        retireBufferAudioThread(oldBuf);
                    }
                }
                break;
            }
            case UiCommand::Type::MoveCell: {
                const int src = cmd.cellIndex;
                const int dst = cmd.targetCellIndex;
                if (src >= 0 && src < kNumCells && dst >= 0 && dst < kNumCells && src != dst) {
                    const SampleBuffer* oldDstBuf = m_audioCellBuffers[dst];
                    const int dstNote = m_audioCellParams[dst].triggerNote;
                    const int srcNote = m_audioCellParams[src].triggerNote;

                    m_audioCellBuffers[dst] = m_audioCellBuffers[src];
                    m_audioCellParams[dst] = m_audioCellParams[src];
                    if (cmd.keepTriggerNotes) {
                        m_audioCellParams[dst].triggerNote = dstNote;
                    }

                    m_audioCellBuffers[src] = nullptr;
                    m_audioCellParams[src] = makeDefaultCellParams(src);
                    if (cmd.keepTriggerNotes) {
                        m_audioCellParams[src].triggerNote = srcNote;
                    }

                    if (oldDstBuf && oldDstBuf != m_audioCellBuffers[dst]) {
                        fadeOutVoicesUsingBuffer(oldDstBuf, 2.0f);
                        retireBufferAudioThread(oldDstBuf);
                    }
                }
                break;
            }
            case UiCommand::Type::SwapCells: {
                const int a = cmd.cellIndex;
                const int b = cmd.targetCellIndex;
                if (a >= 0 && a < kNumCells && b >= 0 && b < kNumCells && a != b) {
                    const int noteA = m_audioCellParams[a].triggerNote;
                    const int noteB = m_audioCellParams[b].triggerNote;
                    std::swap(m_audioCellBuffers[a], m_audioCellBuffers[b]);
                    std::swap(m_audioCellParams[a], m_audioCellParams[b]);
                    if (cmd.keepTriggerNotes) {
                        m_audioCellParams[a].triggerNote = noteA;
                        m_audioCellParams[b].triggerNote = noteB;
                    }
                }
                break;
            }
            case UiCommand::Type::TriggerCell: {
                triggerCellAudioThread(cmd.cellIndex, cmd.floatVal);
                break;
            }
            case UiCommand::Type::AuditionBuffer: {
                const SampleBuffer* oldAud = m_auditionBuffer;
                m_auditionBuffer = cmd.newBuffer;
                if (oldAud && oldAud != m_auditionBuffer) {
                    fadeOutVoicesUsingBuffer(oldAud, 2.0f);
                    retireBufferAudioThread(oldAud);
                }
                if (m_auditionBuffer) {
                    m_auditionParams.gain = cmd.floatVal;
                    m_auditionParams.outputBus = 0;
                    m_auditionParams.mode = CellMode::Standard;
                    m_auditionVoice.start(-1, m_auditionBuffer, m_auditionParams, 1.0f, 1000.0f, ++m_seedCounter, 1.0f, ++m_voiceAgeCounter);
                }
                break;
            }
            case UiCommand::Type::StopAudition: {
                m_auditionVoice.triggerFadeOut(2.0f);
                break;
            }
            case UiCommand::Type::SetMasterGain: {
                m_audioMasterGain.store(cmd.floatVal, std::memory_order_relaxed);
                break;
            }
            case UiCommand::Type::SetHiHatOpenness: {
                m_audioHiHatOpenness.store(cmd.floatVal, std::memory_order_relaxed);
                break;
            }
            case UiCommand::Type::SetMasterSectionParams: {
                const bool prevLimiter = m_audioMasterParams.limiterEnabled;
                m_audioMasterParams = cmd.masterParams;
                m_limiterEnabledAtomic.store(cmd.masterParams.limiterEnabled, std::memory_order_relaxed);
                if (prevLimiter != cmd.masterParams.limiterEnabled) {
                    for (auto& ms : m_masterSections) {
        ms.reset();
    }
                }
                break;
            }
        }
    }
}

void DrumEngine::drainMidiQueue() noexcept {
    MidiEvent ev{};
    while (m_midiToAudioQueue.pop(ev)) {
        handleMidiEventAudioThread(ev);
    }
}

void DrumEngine::handleMidiEventAudioThread(const MidiEvent& ev) noexcept {
    switch (ev.type) {
        case MidiEvent::Type::NoteOn: {
            const float vel = (ev.velocityFloat >= 0.0f)
                                  ? ev.velocityFloat
                                  : (static_cast<float>(ev.data2) / 127.0f);
            if (vel <= 0.0f) {
                triggerNoteOffAudioThread(static_cast<int>(ev.data1));
            } else {
                triggerNoteOnAudioThread(static_cast<int>(ev.data1), vel);
            }
            break;
        }
        case MidiEvent::Type::NoteOff: {
            triggerNoteOffAudioThread(static_cast<int>(ev.data1));
            break;
        }
        case MidiEvent::Type::ControlChange: {
            if (ev.data1 == 4) {
                // MIDI CC4 Hi-Hat Pedal: 0 = fully open (1.0), 127 = tightly closed (0.0)
                m_audioHiHatOpenness.store(1.0f - (static_cast<float>(ev.data2) / 127.0f), std::memory_order_relaxed);
            }
            break;
        }
    }
}

void DrumEngine::triggerNoteOnAudioThread(int note, float velocity) noexcept {
    // 1:N layering: trigger ALL cells matching triggerNote
    for (int i = 0; i < kNumCells; ++i) {
        if (m_audioCellParams[i].triggerNote == note && m_audioCellBuffers[i] != nullptr) {
            triggerCellAudioThread(i, velocity);
        }
    }
}

void DrumEngine::triggerNoteOffAudioThread(int note) noexcept {
    for (auto& v : m_voices) {
        if (v.isActive() && v.cellIndex() >= 0 && v.cellIndex() < kNumCells) {
            if (m_audioCellParams[v.cellIndex()].triggerNote == note) {
                v.noteOff();
            }
        }
    }
}

void DrumEngine::triggerCellAudioThread(int cellIndex, float velocity) noexcept {
    if (cellIndex < 0 || cellIndex >= kNumCells) return;
    const SampleBuffer* buf = m_audioCellBuffers[cellIndex];
    if (!buf || buf->empty()) return;

    const CellParams& params = m_audioCellParams[cellIndex];

    // Choke Group handling: fade out any active voices in the same non-zero choke group (2ms)
    if (params.chokeGroup > 0) {
        for (auto& v : m_voices) {
            if (v.isActive() && v.chokeGroup() == params.chokeGroup) {
                v.triggerFadeOut(2.0f);
            }
        }
    }

    // Calculate deltaTimeMs since last trigger on this cell (Anti-Machine-Gun)
    float deltaTimeMs = 1000.0f;
    if (m_lastTriggerSamplePos[cellIndex] > 0 && m_sampleCounter >= m_lastTriggerSamplePos[cellIndex]) {
        const uint64_t diffSamples = m_sampleCounter - m_lastTriggerSamplePos[cellIndex];
        deltaTimeMs = static_cast<float>(static_cast<double>(diffSamples) * 1000.0 / m_sampleRate);
    }
    m_lastTriggerSamplePos[cellIndex] = m_sampleCounter;

    Voice* voice = allocateVoice();
    if (!voice) return;

    const uint32_t seed = (++m_seedCounter) ^ static_cast<uint32_t>(m_sampleCounter & 0xFFFFFFFFu);
    voice->start(cellIndex, buf, params, velocity, deltaTimeMs, seed,
                 m_audioHiHatOpenness.load(std::memory_order_relaxed), ++m_voiceAgeCounter);
    m_cellMeters[cellIndex].store(velocity, std::memory_order_relaxed);
}

Voice* DrumEngine::allocateVoice() noexcept {
    Voice* oldest = nullptr;
    for (auto& v : m_voices) {
        if (!v.isActive()) {
            return &v;
        }
        if (!oldest || v.age() < oldest->age()) {
            oldest = &v;
        }
    }
    return oldest;
}

bool DrumEngine::process(float* const* busLeft,
                         float* const* busRight,
                         uint32_t numBuses,
                         uint32_t numFrames) noexcept {
    ScopedNoDenormals noDenormals;

    drainUiQueue();
    drainMidiQueue();

    // Clear output buses
    const uint32_t activeBuses = std::min<uint32_t>(numBuses, static_cast<uint32_t>(kNumBuses));
    for (uint32_t b = 0; b < activeBuses; ++b) {
        if (busLeft && busLeft[b]) std::memset(busLeft[b], 0, numFrames * sizeof(float));
        if (busRight && busRight[b]) std::memset(busRight[b], 0, numFrames * sizeof(float));
    }

    // Check if any cell has Solo enabled
    bool anySolo = false;
    for (int i = 0; i < kNumCells; ++i) {
        if (m_audioCellParams[i].solo) {
            anySolo = true;
            break;
        }
    }

    const float masterGain = m_audioMasterGain.load(std::memory_order_relaxed);
    const float hiHatOpen = m_audioHiHatOpenness.load(std::memory_order_relaxed);
    const int selCell = m_meterSelectedCell.load(std::memory_order_relaxed);
    if (selCell != m_lastAudioMeterSelectedCell) {
        m_lastAudioMeterSelectedCell = selCell;
        m_masterSections[0].resetSelectedCellMeter();
    }

    const uint32_t tapFrames = std::min<uint32_t>(
        numFrames, static_cast<uint32_t>(m_selectedCellScratchL.size()));
    bool selectedCellHadAudio = false;
    if (selCell >= 0 && tapFrames > 0) {
        std::memset(m_selectedCellScratchL.data(), 0, tapFrames * sizeof(float));
        std::memset(m_selectedCellScratchR.data(), 0, tapFrames * sizeof(float));
    }

    bool anyActive = false;
    for (auto& v : m_voices) {
        if (!v.isActive()) continue;
        anyActive = true;

        const int cellIdx = v.cellIndex();
        if (cellIdx < 0 || cellIdx >= kNumCells) continue;
        const CellParams& params = m_audioCellParams[cellIdx];

        const bool silenced = params.mute || (anySolo && !params.solo);
        const uint32_t bus = static_cast<uint32_t>(std::max(0, std::min(kNumBuses - 1, v.outputBus())));

        if (!silenced && bus < activeBuses && busLeft && busRight && busLeft[bus] && busRight[bus]) {
            if (cellIdx == selCell && numFrames <= tapFrames) {
                // Render once into selected-cell scratch, then sum into destination bus (zero extra DSP)
                float cellTmpL[256];
                float cellTmpR[256];
                uint32_t offset = 0;
                while (offset < numFrames && v.isActive()) {
                    const uint32_t chunk = std::min<uint32_t>(numFrames - offset, 256u);
                    std::memset(cellTmpL, 0, chunk * sizeof(float));
                    std::memset(cellTmpR, 0, chunk * sizeof(float));
                    v.renderAdd(cellTmpL, cellTmpR, chunk, params, hiHatOpen, 1.0f);
                    for (uint32_t i = 0; i < chunk; ++i) {
                        m_selectedCellScratchL[offset + i] += cellTmpL[i];
                        m_selectedCellScratchR[offset + i] += cellTmpR[i];
                        busLeft[bus][offset + i] += cellTmpL[i];
                        busRight[bus][offset + i] += cellTmpR[i];
                    }
                    offset += chunk;
                }
                selectedCellHadAudio = true;
            } else {
                v.renderAdd(busLeft[bus], busRight[bus], numFrames, params, hiHatOpen, 1.0f);
            }
        } else {
            // Still advance voice state even if muted or bus unconnected
            float dummyL[256];
            float dummyR[256];
            uint32_t remaining = numFrames;
            while (remaining > 0 && v.isActive()) {
                const uint32_t chunk = std::min<uint32_t>(remaining, 256u);
                std::memset(dummyL, 0, chunk * sizeof(float));
                std::memset(dummyR, 0, chunk * sizeof(float));
                v.renderAdd(dummyL, dummyR, chunk, params, hiHatOpen, 0.0f);
                remaining -= chunk;
            }
        }
    }

    // Render audition voice to Main Bus (bus 0)
    if (m_auditionVoice.isActive()) {
        anyActive = true;
        if (activeBuses > 0 && busLeft && busRight && busLeft[0] && busRight[0]) {
            m_auditionVoice.renderAdd(busLeft[0], busRight[0], numFrames, m_auditionParams, 1.0f, 1.0f);
        }
    }

    // Measure pre-master per-bus peaks (Bus 1..8)
    MeterSnapshot snapshot{};
    snapshot.samplePosition = m_sampleCounter;
    snapshot.numFrames = numFrames;
    snapshot.sampleRate = static_cast<uint32_t>(m_sampleRate);
    snapshot.selectedCellIndex = selCell;

    bool hasAuxBusAudio = false;
    for (uint32_t b = 0; b < activeBuses; ++b) {
        if (!busLeft || !busRight || !busLeft[b] || !busRight[b]) continue;
        float bPeak = 0.0f;
        for (uint32_t i = 0; i < numFrames; ++i) {
            const float p = std::max(std::fabs(busLeft[b][i]), std::fabs(busRight[b][i]));
            if (p > bPeak) bPeak = p;
        }
        snapshot.busSamplePeak[b] = bPeak;
        if (b >= 1 && (bPeak > 1e-12f || !m_masterSections[b].isIdleSilent())) {
            hasAuxBusAudio = true;
        }
    }

    const bool sumAllToMain = m_sumAllBusesToMain.load(std::memory_order_relaxed);

    // Standalone mode: sum Bus 1..7 into Main Bus 0 before Master Gain -> Clipper -> Limiter
    if (sumAllToMain &&
        activeBuses > 1 && busLeft && busRight && busLeft[0] && busRight[0]) {
        for (uint32_t b = 1; b < activeBuses; ++b) {
            if (!busLeft[b] || !busRight[b]) continue;
            for (uint32_t i = 0; i < numFrames; ++i) {
                busLeft[0][i] += busLeft[b][i];
                busRight[0][i] += busRight[b][i];
            }
        }
    }

    // In multi-out plugin mode (VST3/CLAP), apply Master Gain -> Soft Clipper -> Safety Limiter
    // independently to every active output bus (Bus 1..8) so Bus 2..8 share the exact same master
    // dynamics & 1ms lookahead latency alignment while staying audio-isolated, and combine all
    // post-master buses into the Master Output meter tap.
    const bool needMultiBusMeterMix = (!sumAllToMain && hasAuxBusAudio);

    if (sumAllToMain) {
        // Standalone: single master section on summed Bus 0
        if (activeBuses > 0 && busLeft && busRight && busLeft[0] && busRight[0]) {
            m_masterGainSmoothers[0].setTarget(masterGain);
            const bool isUnityMaster = (masterGain == 1.0f && m_masterGainSmoothers[0].current() == 1.0f);
            if (!isUnityMaster) {
                for (uint32_t i = 0; i < numFrames; ++i) {
                    const float g = m_masterGainSmoothers[0].process();
                    busLeft[0][i] *= g;
                    busRight[0][i] *= g;
                }
            }
            m_masterSections[0].process(busLeft[0], busRight[0], numFrames, m_audioMasterParams, snapshot, true);
        }
    } else {
        // Multi-out plugin mode: process every active bus through its own MasterSection
        float combinedClipRatio = 1.0f;
        bool combinedLimiterActive = false;

        for (uint32_t b = 0; b < activeBuses; ++b) {
            if (!busLeft || !busRight || !busLeft[b] || !busRight[b]) continue;

            const bool busHasActivity = (snapshot.busSamplePeak[b] > 1e-12f) || !m_masterSections[b].isIdleSilent();
            m_masterGainSmoothers[b].setTarget(masterGain);
            if (!busHasActivity) {
                m_masterGainSmoothers[b].reset(masterGain);
                if (b == 0 && !needMultiBusMeterMix) {
                    m_masterSections[0].process(busLeft[0], busRight[0], numFrames, m_audioMasterParams, snapshot, true);
                }
                continue;
            }

            const bool isUnityMaster = (masterGain == 1.0f && m_masterGainSmoothers[b].current() == 1.0f);
            if (!isUnityMaster) {
                for (uint32_t i = 0; i < numFrames; ++i) {
                    const float g = m_masterGainSmoothers[b].process();
                    busLeft[b][i] *= g;
                    busRight[b][i] *= g;
                }
            }

            if (b == 0) {
                m_masterSections[0].process(busLeft[0], busRight[0], numFrames, m_audioMasterParams, snapshot, !needMultiBusMeterMix);
                combinedClipRatio = std::min(combinedClipRatio, snapshot.clipMinGainRatio);
                combinedLimiterActive = combinedLimiterActive || snapshot.limiterActive;
            } else {
                MeterSnapshot auxSnap{};
                m_masterSections[b].process(busLeft[b], busRight[b], numFrames, m_audioMasterParams, auxSnap, false);
                combinedClipRatio = std::min(combinedClipRatio, auxSnap.clipMinGainRatio);
                combinedLimiterActive = combinedLimiterActive || auxSnap.limiterActive;
            }
        }

        snapshot.clipMinGainRatio = combinedClipRatio;
        snapshot.limiterActive = combinedLimiterActive;

        if (needMultiBusMeterMix && busLeft && busRight) {
            snapshot.masterSamplePeak = 0.0f;
            snapshot.masterSamplePeakL = 0.0f;
            snapshot.masterSamplePeakR = 0.0f;
            snapshot.masterSumSquares = 0.0f;
            snapshot.masterKWeightedSumSquares = 0.0f;

            float mixL[256];
            float mixR[256];
            uint32_t offset = 0;
            while (offset < numFrames) {
                const uint32_t chunk = std::min<uint32_t>(numFrames - offset, 256u);
                if (activeBuses > 0 && busLeft[0] && busRight[0]) {
                    std::memcpy(mixL, busLeft[0] + offset, chunk * sizeof(float));
                    std::memcpy(mixR, busRight[0] + offset, chunk * sizeof(float));
                } else {
                    std::memset(mixL, 0, chunk * sizeof(float));
                    std::memset(mixR, 0, chunk * sizeof(float));
                }
                for (uint32_t b = 1; b < activeBuses; ++b) {
                    if (!busLeft[b] || !busRight[b]) continue;
                    if (snapshot.busSamplePeak[b] <= 1e-12f && m_masterSections[b].isIdleSilent()) continue;
                    for (uint32_t i = 0; i < chunk; ++i) {
                        mixL[i] += busLeft[b][offset + i];
                        mixR[i] += busRight[b][offset + i];
                    }
                }
                m_masterSections[0].tapMasterMeter(mixL, mixR, chunk, snapshot);
                offset += chunk;
            }
        }
    }

    if (selectedCellHadAudio && tapFrames > 0) {
        m_masterSections[0].tapSelectedCell(m_selectedCellScratchL.data(),
                                            m_selectedCellScratchR.data(),
                                            tapFrames,
                                            snapshot);
    }

    // Push MeterSnapshot to UI thread (non-blocking)
    m_meterQueue.push(snapshot);

    // Decay UI pad meters
    const float meterDecay = static_cast<float>(std::exp(-static_cast<double>(numFrames) / (0.12 * m_sampleRate)));
    for (int i = 0; i < kNumCells; ++i) {
        const float cur = m_cellMeters[i].load(std::memory_order_relaxed);
        if (cur > 0.001f) {
            m_cellMeters[i].store(cur * meterDecay, std::memory_order_relaxed);
        } else if (cur > 0.0f) {
            m_cellMeters[i].store(0.0f, std::memory_order_relaxed);
        }
    }

    m_sampleCounter += numFrames;

    // 4-Stage Reclaim Protocol: check if retired buffers have zero referencing voices
    flushRetiredBuffersAudioThread();

    return anyActive;
}

bool DrumEngine::hasActiveVoices() const noexcept {
    if (m_auditionVoice.isActive()) return true;
    for (const auto& v : m_voices) {
        if (v.isActive()) return true;
    }
    return false;
}

uint32_t DrumEngine::getActiveVoiceCount() const noexcept {
    uint32_t count = m_auditionVoice.isActive() ? 1u : 0u;
    for (const auto& v : m_voices) {
        if (v.isActive()) ++count;
    }
    return count;
}

float DrumEngine::getCellMeterLevel(int cellIndex) const noexcept {
    if (cellIndex < 0 || cellIndex >= kNumCells) return 0.0f;
    return m_cellMeters[cellIndex].load(std::memory_order_relaxed);
}

} // namespace cellular48

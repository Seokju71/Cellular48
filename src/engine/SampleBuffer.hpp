#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace cellular48 {

struct SampleBuffer {
    std::vector<float> left;
    std::vector<float> right;
    uint32_t sampleRate = 44100;
    uint32_t originalChannels = 2;
    std::string sourcePath;
    std::string displayName;
    bool isBufferModified = false;
    float cropStartNorm = 0.0f; // Cumulative crop window relative to original source file (for .bkit reload)
    float cropEndNorm = 1.0f;

    size_t numFrames() const noexcept {
        return left.size();
    }

    bool empty() const noexcept {
        return left.empty();
    }

    std::unique_ptr<SampleBuffer> clone() const {
        auto copy = std::make_unique<SampleBuffer>();
        copy->left = left;
        copy->right = right;
        copy->sampleRate = sampleRate;
        copy->originalChannels = originalChannels;
        copy->sourcePath = sourcePath;
        copy->displayName = displayName;
        copy->isBufferModified = isBufferModified;
        copy->cropStartNorm = cropStartNorm;
        copy->cropEndNorm = cropEndNorm;
        return copy;
    }
};

} // namespace cellular48

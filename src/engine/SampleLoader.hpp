#pragma once

#include "SampleBuffer.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace cellular48 {

class SampleLoader {
public:
    static std::unique_ptr<SampleBuffer> loadFromFile(const std::string& filePath);
    static std::unique_ptr<SampleBuffer> loadFromMemory(const uint8_t* data,
                                                        size_t sizeBytes,
                                                        const std::string& displayName = "");

    static bool saveToWavFloat32(const SampleBuffer& buffer, const std::string& filePath);

    static std::unique_ptr<SampleBuffer> cropBuffer(const SampleBuffer& src,
                                                    float startNorm,
                                                    float endNorm);

    static std::unique_ptr<SampleBuffer> reverseBuffer(const SampleBuffer& src);

    static bool isSupportedAudioExtension(const std::string& filePath);
};

} // namespace cellular48

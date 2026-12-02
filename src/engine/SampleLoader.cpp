#include "SampleLoader.hpp"

#define DR_WAV_IMPLEMENTATION
#include <dr_wav.h>

#define DR_FLAC_IMPLEMENTATION
#include <dr_flac.h>

#include <ghc/filesystem.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

namespace cellular48 {

namespace {

std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::unique_ptr<SampleBuffer> deinterleaveToBuffer(const float* interleaved,
                                                   uint64_t totalFrames,
                                                   uint32_t channels,
                                                   uint32_t sampleRate,
                                                   const std::string& sourcePath,
                                                   const std::string& displayName) {
    if (!interleaved || totalFrames == 0 || channels == 0) {
        return nullptr;
    }

    auto buf = std::make_unique<SampleBuffer>();
    buf->sampleRate = sampleRate > 0 ? sampleRate : 44100;
    buf->originalChannels = channels;
    buf->sourcePath = sourcePath;
    buf->displayName = displayName;
    buf->isBufferModified = false;

    const size_t frames = static_cast<size_t>(totalFrames);
    buf->left.resize(frames);
    buf->right.resize(frames);

    if (channels == 1) {
        for (size_t i = 0; i < frames; ++i) {
            const float s = interleaved[i];
            buf->left[i] = s;
            buf->right[i] = s;
        }
    } else {
        for (size_t i = 0; i < frames; ++i) {
            buf->left[i] = interleaved[i * channels + 0];
            buf->right[i] = interleaved[i * channels + 1];
        }
    }

    return buf;
}

} // namespace

bool SampleLoader::isSupportedAudioExtension(const std::string& filePath) {
    const auto ext = toLower(ghc::filesystem::u8path(filePath).extension().u8string());
    return ext == ".wav" || ext == ".flac";
}

std::unique_ptr<SampleBuffer> SampleLoader::loadFromFile(const std::string& filePath) {
    if (filePath.empty()) return nullptr;

    std::error_code ec;
    const auto path = ghc::filesystem::u8path(filePath);
    if (!ghc::filesystem::exists(path, ec) || !ghc::filesystem::is_regular_file(path, ec)) {
        return nullptr;
    }

    const std::string ext = toLower(path.extension().u8string());
    const std::string displayName = path.filename().u8string();

    if (ext == ".wav") {
        unsigned int channels = 0;
        unsigned int sampleRate = 0;
        drwav_uint64 totalFrames = 0;
        float* pcm = drwav_open_file_and_read_pcm_frames_f32(
            filePath.c_str(), &channels, &sampleRate, &totalFrames, nullptr);
        if (!pcm) return nullptr;

        auto buf = deinterleaveToBuffer(pcm, totalFrames, channels, sampleRate, filePath, displayName);
        drwav_free(pcm, nullptr);
        return buf;
    }

    if (ext == ".flac") {
        unsigned int channels = 0;
        unsigned int sampleRate = 0;
        drflac_uint64 totalFrames = 0;
        float* pcm = drflac_open_file_and_read_pcm_frames_f32(
            filePath.c_str(), &channels, &sampleRate, &totalFrames, nullptr);
        if (!pcm) return nullptr;

        auto buf = deinterleaveToBuffer(pcm, totalFrames, channels, sampleRate, filePath, displayName);
        drflac_free(pcm, nullptr);
        return buf;
    }

    return nullptr;
}

std::unique_ptr<SampleBuffer> SampleLoader::loadFromMemory(const uint8_t* data,
                                                           size_t sizeBytes,
                                                           const std::string& displayName) {
    if (!data || sizeBytes < 4) return nullptr;

    // Detect FLAC magic ("fLaC") vs WAV ("RIFF")
    if (std::memcmp(data, "fLaC", 4) == 0) {
        unsigned int channels = 0;
        unsigned int sampleRate = 0;
        drflac_uint64 totalFrames = 0;
        float* pcm = drflac_open_memory_and_read_pcm_frames_f32(
            data, sizeBytes, &channels, &sampleRate, &totalFrames, nullptr);
        if (!pcm) return nullptr;

        auto buf = deinterleaveToBuffer(pcm, totalFrames, channels, sampleRate, "", displayName);
        drflac_free(pcm, nullptr);
        return buf;
    }

    unsigned int channels = 0;
    unsigned int sampleRate = 0;
    drwav_uint64 totalFrames = 0;
    float* pcm = drwav_open_memory_and_read_pcm_frames_f32(
        data, sizeBytes, &channels, &sampleRate, &totalFrames, nullptr);
    if (!pcm) return nullptr;

    auto buf = deinterleaveToBuffer(pcm, totalFrames, channels, sampleRate, "", displayName);
    drwav_free(pcm, nullptr);
    return buf;
}

bool SampleLoader::saveToWavFloat32(const SampleBuffer& buffer, const std::string& filePath) {
    if (buffer.empty() || filePath.empty()) return false;

    const uint32_t channels = (buffer.originalChannels == 1) ? 1u : 2u;
    const size_t frames = buffer.numFrames();

    drwav_data_format format{};
    format.container = drwav_container_riff;
    format.format = DR_WAVE_FORMAT_IEEE_FLOAT;
    format.channels = channels;
    format.sampleRate = buffer.sampleRate > 0 ? buffer.sampleRate : 44100;
    format.bitsPerSample = 32;

    drwav wav{};
    if (!drwav_init_file_write(&wav, filePath.c_str(), &format, nullptr)) {
        return false;
    }

    std::vector<float> interleaved(frames * channels);
    if (channels == 1) {
        std::copy(buffer.left.begin(), buffer.left.end(), interleaved.begin());
    } else {
        for (size_t i = 0; i < frames; ++i) {
            interleaved[i * 2 + 0] = buffer.left[i];
            interleaved[i * 2 + 1] = buffer.right[i];
        }
    }

    const drwav_uint64 written = drwav_write_pcm_frames(&wav, frames, interleaved.data());
    drwav_uninit(&wav);
    return written == frames;
}

std::unique_ptr<SampleBuffer> SampleLoader::cropBuffer(const SampleBuffer& src,
                                                       float startNorm,
                                                       float endNorm) {
    if (src.empty()) return nullptr;
    if (!std::isfinite(startNorm) || !std::isfinite(endNorm)) return nullptr;

    // Reject inverted or zero-length bounds
    if (startNorm >= endNorm) return nullptr;

    const float clampedStart = std::max(0.0f, std::min(1.0f, startNorm));
    const float clampedEnd = std::max(0.0f, std::min(1.0f, endNorm));
    if (clampedStart >= clampedEnd) return nullptr;

    const size_t total = src.numFrames();
    const size_t startIdx = static_cast<size_t>(std::floor(clampedStart * static_cast<float>(total)));
    size_t endIdx = static_cast<size_t>(std::ceil(clampedEnd * static_cast<float>(total)));
    if (endIdx > total) endIdx = total;
    if (startIdx >= endIdx) return nullptr;

    const size_t newFrames = endIdx - startIdx;
    auto dst = std::make_unique<SampleBuffer>();
    dst->sampleRate = src.sampleRate;
    dst->originalChannels = src.originalChannels;
    dst->sourcePath = src.sourcePath;
    dst->displayName = src.displayName;
    const float srcSpan = std::max(0.0f, src.cropEndNorm - src.cropStartNorm);
    dst->isBufferModified = true;
    dst->cropStartNorm = std::max(0.0f, std::min(1.0f, src.cropStartNorm + clampedStart * srcSpan));
    dst->cropEndNorm = std::max(dst->cropStartNorm, std::min(1.0f, src.cropStartNorm + clampedEnd * srcSpan));

    dst->left.assign(src.left.begin() + static_cast<ptrdiff_t>(startIdx),
                     src.left.begin() + static_cast<ptrdiff_t>(endIdx));
    dst->right.assign(src.right.begin() + static_cast<ptrdiff_t>(startIdx),
                      src.right.begin() + static_cast<ptrdiff_t>(endIdx));
    (void)newFrames;
    return dst;
}

std::unique_ptr<SampleBuffer> SampleLoader::reverseBuffer(const SampleBuffer& src) {
    if (src.empty()) return nullptr;

    auto dst = src.clone();
    std::reverse(dst->left.begin(), dst->left.end());
    std::reverse(dst->right.begin(), dst->right.end());
    dst->isBufferModified = true;
    return dst;
}

} // namespace cellular48

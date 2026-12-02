#pragma once

#include "engine/DrumEngine.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace cellular48 {

class KitSerializer {
public:
    // 1. Folder-Reference Preset (.bkit)
    static bool saveKitBkit(const DrumEngine& engine, const std::string& bkitPath);
    static bool loadKitBkit(DrumEngine& engine, const std::string& bkitPath);

    // 2. Collect & Save ("Save Kit + Samples")
    // Creates <targetDir>/<kitName>.bkit and <targetDir>/Samples/
    static bool saveKitCollectAndSave(const DrumEngine& engine,
                                      const std::string& targetDir,
                                      const std::string& kitName);

    // 3. Uncompressed Monolith (.bkitm)
    static bool saveKitMonolith(const DrumEngine& engine, const std::string& bkitmPath);
    static bool loadKitMonolith(DrumEngine& engine, const std::string& bkitmPath);

    // 4. CLAP State (in-memory deterministic monolith stream)
    static bool serializeStateToBytes(const DrumEngine& engine,
                                      double masterGain,
                                      double hiHatOpenness,
                                      std::vector<uint8_t>& outBytes);

    static bool deserializeStateFromBytes(DrumEngine& engine,
                                          const uint8_t* data,
                                          size_t size,
                                          double& outMasterGain,
                                          double& outHiHatOpenness);

    // Utilities
    static std::string normalizePosixPath(const std::string& path);
    static bool isSafeRelativePath(const std::string& relPath);
    static uint32_t computeCrc32(const uint8_t* data, size_t size) noexcept;
    static uint64_t computeFnv1a64(const uint8_t* data, size_t size) noexcept;
};

} // namespace cellular48

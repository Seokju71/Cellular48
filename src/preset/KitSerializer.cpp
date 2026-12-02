#include "KitSerializer.hpp"

#include "engine/SampleLoader.hpp"

#include <ghc/filesystem.hpp>
#include <json.hpp>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <map>
#include <sstream>

namespace cellular48 {

namespace fs = ghc::filesystem;
using json = nlohmann::json;

namespace {

constexpr char kMonolithMagic[4] = {'C', '4', '8', 'M'};
constexpr uint32_t kMonolithVersion = 3; // v3 adds trailing CRC32 integrity checksum (v2 still readable)
constexpr uint32_t kMaxSampleFrames = 48000u * 60u * 10u; // 10 minutes @ 48kHz sanity cap

std::string toLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string modeToString(CellMode m) {
    return (m == CellMode::Hybrid) ? "Hybrid" : "Standard";
}

CellMode stringToMode(const std::string& s) {
    return (s == "Hybrid") ? CellMode::Hybrid : CellMode::Standard;
}

std::string profileToString(AugmentProfile p) {
    return augmentProfileName(p);
}

AugmentProfile stringToProfile(const std::string& s) {
    if (s == "SnareRattler") return AugmentProfile::SnareRattler;
    if (s == "Metallic") return AugmentProfile::Metallic;
    if (s == "Rigid") return AugmentProfile::Rigid;
    return AugmentProfile::Membrane;
}

json masterSectionToJson(const MasterSectionParams& mp) {
    json j;
    j["clipperEnabled"] = mp.clipperEnabled;
    j["clipperDriveDb"] = mp.clipperDriveDb;
    j["clipperThresholdDb"] = mp.clipperThresholdDb;
    j["limiterEnabled"] = mp.limiterEnabled;
    return j;
}

MasterSectionParams jsonToMasterSection(const json& root) {
    MasterSectionParams mp{};
    if (!root.is_object() || !root.contains("masterSection") || !root["masterSection"].is_object()) {
        return mp;
    }
    const auto& j = root["masterSection"];
    mp.clipperEnabled = j.value("clipperEnabled", mp.clipperEnabled);
    mp.clipperDriveDb = std::max(-12.0f, std::min(12.0f, j.value("clipperDriveDb", mp.clipperDriveDb)));
    mp.clipperThresholdDb = std::max(-6.0f, std::min(0.0f, j.value("clipperThresholdDb", mp.clipperThresholdDb)));
    mp.limiterEnabled = j.value("limiterEnabled", mp.limiterEnabled);
    return mp;
}

json cellParamsToJson(int index,
                      const CellParams& p,
                      const std::string& relativePath,
                      const std::string& originalPath,
                      const std::string& displayName,
                      bool isBufferModified,
                      float cropStartNorm = 0.0f,
                      float cropEndNorm = 1.0f,
                      bool bufferBakedInFile = false) {
    json j;
    j["index"] = index;
    j["triggerNote"] = p.triggerNote;
    j["outputBus"] = p.outputBus;
    j["chokeGroup"] = p.chokeGroup;
    j["gain"] = p.gain;
    j["pan"] = p.pan;
    j["tuneSemitones"] = p.tuneSemitones;
    j["startNorm"] = p.startNorm;
    j["endNorm"] = p.endNorm;
    j["ampEnvEnabled"] = p.ampEnvEnabled;
    j["attackMs"] = p.attackMs;
    j["holdMs"] = p.holdMs;
    j["decayMs"] = p.decayMs;
    j["sustain"] = p.sustain;
    j["releaseMs"] = p.releaseMs;
    j["oneShot"] = p.oneShot;
    j["velToGain"] = p.velToGain;
    j["velCurve"] = p.velCurve;
    j["velToFilter"] = p.velToFilter;
    j["mute"] = p.mute;
    j["solo"] = p.solo;
    j["isReversed"] = p.isReversed;
    j["forceMono"] = p.forceMono;
    // v2 fields
    j["mode"] = modeToString(p.mode);
    j["augmentProfile"] = profileToString(p.augmentProfile);
    j["dynamicDepth"] = p.dynamicDepth;
    // Sample metadata & non-destructive crop tracking for .bkit reload
    j["relativePath"] = KitSerializer::normalizePosixPath(relativePath);
    j["originalPath"] = KitSerializer::normalizePosixPath(originalPath);
    j["displayName"] = displayName;
    j["isBufferModified"] = isBufferModified;
    j["cropStartNorm"] = cropStartNorm;
    j["cropEndNorm"] = cropEndNorm;
    j["bufferBakedInFile"] = bufferBakedInFile;
    return j;
}

CellParams jsonToCellParams(int index, const json& j) {
    CellParams p = DrumEngine::makeDefaultCellParams(index);
    if (!j.is_object()) return p;

    p.triggerNote = j.value("triggerNote", p.triggerNote);
    p.outputBus = std::max(0, std::min(kNumBuses - 1, j.value("outputBus", p.outputBus)));
    p.chokeGroup = std::max(0, std::min(8, j.value("chokeGroup", p.chokeGroup)));
    p.gain = j.value("gain", p.gain);
    p.pan = j.value("pan", p.pan);
    p.tuneSemitones = j.value("tuneSemitones", p.tuneSemitones);
    p.startNorm = j.value("startNorm", p.startNorm);
    p.endNorm = j.value("endNorm", p.endNorm);
    p.ampEnvEnabled = j.value("ampEnvEnabled", p.ampEnvEnabled);
    p.attackMs = j.value("attackMs", p.attackMs);
    p.holdMs = j.value("holdMs", p.holdMs);
    p.decayMs = j.value("decayMs", p.decayMs);
    p.sustain = j.value("sustain", p.sustain);
    p.releaseMs = j.value("releaseMs", p.releaseMs);
    p.oneShot = j.value("oneShot", p.oneShot);
    p.velToGain = std::max(0.0f, std::min(1.0f, j.value("velToGain", p.velToGain)));
    p.velCurve = std::max(-1.0f, std::min(1.0f, j.value("velCurve", p.velCurve)));
    p.velToFilter = std::max(0.0f, std::min(1.0f, j.value("velToFilter", p.velToFilter)));
    p.mute = j.value("mute", p.mute);
    p.solo = j.value("solo", p.solo);
    p.isReversed = j.value("isReversed", p.isReversed);
    p.forceMono = j.value("forceMono", p.forceMono);

    // v2 fields with v1 fallback defaults
    p.mode = stringToMode(j.value("mode", std::string("Standard")));
    p.augmentProfile = stringToProfile(j.value("augmentProfile", std::string("Membrane")));
    p.dynamicDepth = std::max(0.0f, std::min(1.0f, j.value("dynamicDepth", 0.5f)));
    return p;
}

struct ContentFingerprint {
    uint64_t sizeBytes = 0;
    uint32_t crc32 = 0;
    uint64_t fnv1a64 = 0;

    bool operator==(const ContentFingerprint& o) const noexcept {
        return sizeBytes == o.sizeBytes && crc32 == o.crc32 && fnv1a64 == o.fnv1a64;
    }
    bool operator<(const ContentFingerprint& o) const noexcept {
        if (sizeBytes != o.sizeBytes) return sizeBytes < o.sizeBytes;
        if (crc32 != o.crc32) return crc32 < o.crc32;
        return fnv1a64 < o.fnv1a64;
    }
};

bool computeFileFingerprint(const fs::path& filePath, ContentFingerprint& out) {
    std::ifstream ifs(filePath.u8string(), std::ios::binary);
    if (!ifs) return false;
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    out.sizeBytes = static_cast<uint64_t>(data.size());
    out.crc32 = KitSerializer::computeCrc32(data.data(), data.size());
    out.fnv1a64 = KitSerializer::computeFnv1a64(data.data(), data.size());
    return true;
}

ContentFingerprint computeBufferFingerprint(const SampleBuffer& buf) {
    const auto* lPtr = reinterpret_cast<const uint8_t*>(buf.left.data());
    const auto* rPtr = reinterpret_cast<const uint8_t*>(buf.right.data());
    const size_t lBytes = buf.left.size() * sizeof(float);
    const size_t rBytes = buf.right.size() * sizeof(float);

    ContentFingerprint fp{};
    fp.sizeBytes = static_cast<uint64_t>(lBytes + rBytes);
    fp.crc32 = KitSerializer::computeCrc32(lPtr, lBytes) ^
               (KitSerializer::computeCrc32(rPtr, rBytes) * 2654435761u);
    fp.fnv1a64 = KitSerializer::computeFnv1a64(lPtr, lBytes) ^
                 (KitSerializer::computeFnv1a64(rPtr, rBytes) * 1099511628211ULL);
    return fp;
}

void appendU32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

bool readU32(const uint8_t* data, size_t size, size_t& offset, uint32_t& out) {
    if (offset + 4 > size) return false;
    out = static_cast<uint32_t>(data[offset]) |
          (static_cast<uint32_t>(data[offset + 1]) << 8) |
          (static_cast<uint32_t>(data[offset + 2]) << 16) |
          (static_cast<uint32_t>(data[offset + 3]) << 24);
    offset += 4;
    return true;
}

std::string sanitizeFilename(const std::string& name, const std::string& fallbackStem) {
    std::string result = name;
    if (result.empty()) result = fallbackStem + ".wav";
    for (char& c : result) {
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
            c = '_';
        }
    }
    return result;
}

} // namespace

std::string KitSerializer::normalizePosixPath(const std::string& path) {
    std::string out = path;
    std::replace(out.begin(), out.end(), '\\', '/');
    return out;
}

bool KitSerializer::isSafeRelativePath(const std::string& relPath) {
    if (relPath.empty()) return false;
    const std::string norm = normalizePosixPath(relPath);
    if (norm[0] == '/' || (norm.size() >= 2 && norm[1] == ':')) {
        return false; // Reject absolute paths (POSIX or Windows drive)
    }
    const fs::path p = fs::u8path(norm);
    if (p.is_absolute()) return false;
    for (const auto& part : p) {
        if (part == "..") {
            return false; // Reject parent-directory traversal
        }
    }
    return true;
}

uint32_t KitSerializer::computeCrc32(const uint8_t* data, size_t size) noexcept {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            const uint32_t mask = -(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

uint64_t KitSerializer::computeFnv1a64(const uint8_t* data, size_t size) noexcept {
    uint64_t hash = 14695981039346656037ULL;
    for (size_t i = 0; i < size; ++i) {
        hash ^= static_cast<uint64_t>(data[i]);
        hash *= 1099511628211ULL;
    }
    return hash;
}

// =============================================================================
// 1. Folder Reference (.bkit)
// =============================================================================

bool KitSerializer::saveKitBkit(const DrumEngine& engine, const std::string& bkitPath) {
    if (bkitPath.empty()) return false;

    const fs::path outPath = fs::u8path(bkitPath);
    const fs::path baseDir = outPath.parent_path();

    json root;
    root["schemaVersion"] = 2;
    root["format"] = "bkit";
    root["masterGain"] = engine.getUiMasterGain();
    root["hiHatOpenness"] = engine.getUiHiHatOpenness();
    root["masterSection"] = masterSectionToJson(engine.getUiMasterSectionParams());

    json cellsJson = json::array();
    for (int i = 0; i < kNumCells; ++i) {
        const auto& params = engine.getUiCellParams(i);
        const auto* buf = engine.getUiCellBuffer(i);
        std::string origPath;
        std::string relPath;
        std::string dispName;
        bool modified = false;

        if (buf) {
            origPath = buf->sourcePath;
            dispName = buf->displayName;
            modified = buf->isBufferModified;
            if (!origPath.empty() && !baseDir.empty()) {
                std::error_code ec;
                const fs::path rel = fs::relative(fs::u8path(origPath), baseDir, ec);
                if (!ec && !rel.empty()) {
                    relPath = rel.u8string();
                }
            }
        }
        cellsJson.push_back(cellParamsToJson(
            i, params, relPath, origPath, dispName, modified,
            buf ? buf->cropStartNorm : 0.0f,
            buf ? buf->cropEndNorm : 1.0f,
            false));
    }
    root["cells"] = std::move(cellsJson);

    std::error_code ec;
    if (!baseDir.empty()) {
        fs::create_directories(baseDir, ec);
    }

    std::ofstream ofs(bkitPath, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs << root.dump(2);
    return ofs.good();
}

bool KitSerializer::loadKitBkit(DrumEngine& engine, const std::string& bkitPath) {
    if (bkitPath.empty()) return false;

    std::ifstream ifs(bkitPath, std::ios::binary);
    if (!ifs) return false;

    json root;
    try {
        ifs >> root;
    } catch (...) {
        return false;
    }

    if (!root.is_object() || !root.contains("cells") || !root["cells"].is_array()) {
        return false;
    }

    engine.setMasterGain(root.value("masterGain", 1.0f));
    engine.setHiHatOpenness(root.value("hiHatOpenness", 1.0f));
    engine.setMasterSectionParams(jsonToMasterSection(root));

    const fs::path baseDir = fs::u8path(bkitPath).parent_path();

    // Reset all cells first
    for (int i = 0; i < kNumCells; ++i) {
        engine.resetCell(i);
    }

    for (const auto& cellObj : root["cells"]) {
        if (!cellObj.is_object()) continue;
        const int idx = cellObj.value("index", -1);
        if (idx < 0 || idx >= kNumCells) continue;

        const CellParams params = jsonToCellParams(idx, cellObj);
        engine.setCellParams(idx, params);

        const std::string relPath = cellObj.value("relativePath", std::string());
        const std::string origPath = cellObj.value("originalPath", std::string());

        std::unique_ptr<SampleBuffer> loaded;
        // Priority 1: relativePath resolved against .bkit parent directory (guarded against "../" traversal)
        if (isSafeRelativePath(relPath)) {
            const fs::path candidate = baseDir / fs::u8path(normalizePosixPath(relPath));
            std::error_code ec;
            if (fs::exists(candidate, ec) && fs::is_regular_file(candidate, ec)) {
                loaded = SampleLoader::loadFromFile(candidate.u8string());
            }
        }
        // Priority 2: fallback to originalPath
        if (!loaded && !origPath.empty()) {
            const fs::path candidate = fs::u8path(origPath);
            std::error_code ec;
            if (fs::exists(candidate, ec) && fs::is_regular_file(candidate, ec)) {
                loaded = SampleLoader::loadFromFile(candidate.u8string());
            }
        }

        if (loaded) {
            const std::string dispName = cellObj.value("displayName", std::string());
            if (!dispName.empty()) loaded->displayName = dispName;
            const bool bakedInFile = cellObj.value("bufferBakedInFile", false);
            const float cropS = std::max(0.0f, std::min(1.0f, cellObj.value("cropStartNorm", 0.0f)));
            const float cropE = std::max(0.0f, std::min(1.0f, cellObj.value("cropEndNorm", 1.0f)));

            // If loading from an unmodified original disk file (.bkit reference), replay saved Crop & Reverse in RAM
            if (!bakedInFile) {
                if ((cropS > 1e-4f || cropE < 0.9999f) && cropE > cropS + 1e-4f) {
                    if (auto cropped = SampleLoader::cropBuffer(*loaded, cropS, cropE)) {
                        loaded = std::move(cropped);
                    }
                }
                if (params.isReversed) {
                    if (auto rev = SampleLoader::reverseBuffer(*loaded)) {
                        loaded = std::move(rev);
                    }
                }
            } else {
                loaded->cropStartNorm = cropS;
                loaded->cropEndNorm = cropE;
            }

            loaded->isBufferModified = cellObj.value("isBufferModified", loaded->isBufferModified);
            engine.swapCellSample(idx, std::move(loaded));
        }
    }

    return true;
}

// =============================================================================
// 2. Collect & Save ("Save Kit + Samples")
// =============================================================================

bool KitSerializer::saveKitCollectAndSave(const DrumEngine& engine,
                                          const std::string& targetDir,
                                          const std::string& kitName) {
    if (targetDir.empty() || kitName.empty()) return false;

    const fs::path rootDir = fs::u8path(targetDir);
    const fs::path samplesDir = rootDir / "Samples";
    const fs::path bkitPath = rootDir / (kitName + ".bkit");

    std::error_code ec;
    fs::create_directories(samplesDir, ec);
    if (ec) return false;

    // Deduplication map: (sizeBytes, crc32, fnv1a64) -> relativePath ("Samples/<filename>")
    using ContentKey = ContentFingerprint;
    std::map<ContentKey, std::string> contentToRelPath;
    // Also map canonical source path -> relativePath for fast dedup
    std::map<std::string, std::string> sourcePathToRelPath;
    // Track allocated filenames in Samples/ using lowercase key (case-insensitive FS safety for macOS/Win)
    std::map<std::string, ContentKey> allocatedFilenameKeyLower;

    auto allocateUniqueFilename = [&](const std::string& desiredFilename,
                                      const ContentKey& key) -> std::string {
        const fs::path p = fs::u8path(desiredFilename);
        const std::string stem = p.stem().u8string().empty() ? "Sample" : p.stem().u8string();
        const std::string ext = p.extension().u8string().empty() ? ".wav" : p.extension().u8string();

        std::string candidate = stem + ext;
        std::string lowerCand = toLowerAscii(candidate);
        auto it = allocatedFilenameKeyLower.find(lowerCand);
        if (it == allocatedFilenameKeyLower.end() || it->second == key) {
            allocatedFilenameKeyLower[lowerCand] = key;
            return candidate;
        }

        // Collision with different content -> <stem>_01<ext>, <stem>_02<ext>, ...
        for (int n = 1; n < 10000; ++n) {
            std::ostringstream oss;
            oss << stem << "_" << std::setw(2) << std::setfill('0') << n << ext;
            candidate = oss.str();
            lowerCand = toLowerAscii(candidate);
            auto it2 = allocatedFilenameKeyLower.find(lowerCand);
            if (it2 == allocatedFilenameKeyLower.end() || it2->second == key) {
                allocatedFilenameKeyLower[lowerCand] = key;
                return candidate;
            }
        }
        return candidate;
    };

    json root;
    root["schemaVersion"] = 2;
    root["format"] = "bkit";
    root["masterGain"] = engine.getUiMasterGain();
    root["hiHatOpenness"] = engine.getUiHiHatOpenness();
    root["masterSection"] = masterSectionToJson(engine.getUiMasterSectionParams());

    json cellsJson = json::array();
    for (int i = 0; i < kNumCells; ++i) {
        const auto& params = engine.getUiCellParams(i);
        const auto* buf = engine.getUiCellBuffer(i);

        std::string relPath;
        std::string origPath;
        std::string dispName;
        bool modified = false;

        if (buf && !buf->empty()) {
            origPath = buf->sourcePath;
            dispName = buf->displayName;
            modified = buf->isBufferModified;

            const fs::path srcFsPath = fs::u8path(origPath);
            std::error_code existsEc;
            const bool hasDiskSource = !origPath.empty() &&
                                       fs::exists(srcFsPath, existsEc) &&
                                       fs::is_regular_file(srcFsPath, existsEc);

            if (modified || !hasDiskSource) {
                // Export modified (or memory-only) buffer as lossless 32-bit float WAV
                const ContentKey key = computeBufferFingerprint(*buf);

                auto dedupIt = contentToRelPath.find(key);
                if (dedupIt != contentToRelPath.end()) {
                    relPath = dedupIt->second;
                } else {
                    std::string baseName = sanitizeFilename(
                        dispName.empty() ? ("Cell_" + std::to_string(i + 1) + ".wav") : dispName,
                        "Cell_" + std::to_string(i + 1));
                    fs::path bp = fs::u8path(baseName);
                    baseName = bp.stem().u8string() + ".wav";

                    const std::string uniqueName = allocateUniqueFilename(baseName, key);
                    const fs::path dstPath = samplesDir / fs::u8path(uniqueName);
                    if (!SampleLoader::saveToWavFloat32(*buf, dstPath.u8string())) {
                        return false;
                    }
                    relPath = normalizePosixPath("Samples/" + uniqueName);
                    contentToRelPath[key] = relPath;
                }
            } else {
                // Unmodified disk file: deduplicate by sourcePath or (size + CRC32 + FNV-1a 64)
                const std::string normSrc = normalizePosixPath(origPath);
                auto pathIt = sourcePathToRelPath.find(normSrc);
                if (pathIt != sourcePathToRelPath.end()) {
                    relPath = pathIt->second;
                } else {
                    ContentKey key{};
                    if (!computeFileFingerprint(srcFsPath, key)) {
                        return false;
                    }
                    auto dedupIt = contentToRelPath.find(key);
                    if (dedupIt != contentToRelPath.end()) {
                        relPath = dedupIt->second;
                        sourcePathToRelPath[normSrc] = relPath;
                    } else {
                        const std::string baseName = sanitizeFilename(
                            srcFsPath.filename().u8string(),
                            "Cell_" + std::to_string(i + 1));
                        const std::string uniqueName = allocateUniqueFilename(baseName, key);
                        const fs::path dstPath = samplesDir / fs::u8path(uniqueName);

                        // Self-overwrite protection (SPEC 5.2)
                        std::error_code eqEc;
                        const bool isSameFile = fs::exists(dstPath, eqEc) &&
                                                fs::equivalent(srcFsPath, dstPath, eqEc);
                        if (!isSameFile) {
                            std::error_code copyEc;
                            fs::copy_file(srcFsPath, dstPath, fs::copy_options::overwrite_existing, copyEc);
                            if (copyEc) return false;
                        }

                        relPath = normalizePosixPath("Samples/" + uniqueName);
                        contentToRelPath[key] = relPath;
                        sourcePathToRelPath[normSrc] = relPath;
                    }
                }
            }
        }

        cellsJson.push_back(cellParamsToJson(
            i, params, relPath, origPath, dispName, modified,
            buf ? buf->cropStartNorm : 0.0f,
            buf ? buf->cropEndNorm : 1.0f,
            modified));
    }

    root["cells"] = std::move(cellsJson);

    std::ofstream ofs(bkitPath.u8string(), std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs << root.dump(2);
    return ofs.good();
}

// =============================================================================
// 3. Uncompressed Monolith (.bkitm) & 4. CLAP State Bytes
// =============================================================================

bool KitSerializer::serializeStateToBytes(const DrumEngine& engine,
                                          double masterGain,
                                          double hiHatOpenness,
                                          std::vector<uint8_t>& outBytes) {
    outBytes.clear();

    json root;
    root["schemaVersion"] = 2;
    root["format"] = "bkitm";
    root["masterGain"] = masterGain;
    root["hiHatOpenness"] = hiHatOpenness;
    root["masterSection"] = masterSectionToJson(engine.getUiMasterSectionParams());

    json cellsJson = json::array();
    uint32_t sampleCount = 0;
    for (int i = 0; i < kNumCells; ++i) {
        const auto& params = engine.getUiCellParams(i);
        const auto* buf = engine.getUiCellBuffer(i);
        if (buf && !buf->empty()) {
            ++sampleCount;
        }
        cellsJson.push_back(cellParamsToJson(
            i, params,
            "",
            buf ? buf->sourcePath : "",
            buf ? buf->displayName : "",
            buf ? buf->isBufferModified : false));
    }
    root["cells"] = std::move(cellsJson);

    const std::string jsonStr = root.dump();

    // Header
    outBytes.insert(outBytes.end(), kMonolithMagic, kMonolithMagic + 4);
    appendU32(outBytes, kMonolithVersion);
    appendU32(outBytes, static_cast<uint32_t>(jsonStr.size()));
    outBytes.insert(outBytes.end(), jsonStr.begin(), jsonStr.end());
    appendU32(outBytes, sampleCount);

    // Embedded PCM buffers
    for (int i = 0; i < kNumCells; ++i) {
        const auto* buf = engine.getUiCellBuffer(i);
        if (!buf || buf->empty()) continue;

        appendU32(outBytes, static_cast<uint32_t>(i));
        appendU32(outBytes, buf->sampleRate);
        appendU32(outBytes, buf->originalChannels);
        appendU32(outBytes, static_cast<uint32_t>(buf->numFrames()));
        outBytes.push_back(buf->isBufferModified ? 1u : 0u);

        appendU32(outBytes, static_cast<uint32_t>(buf->displayName.size()));
        outBytes.insert(outBytes.end(), buf->displayName.begin(), buf->displayName.end());

        appendU32(outBytes, static_cast<uint32_t>(buf->sourcePath.size()));
        outBytes.insert(outBytes.end(), buf->sourcePath.begin(), buf->sourcePath.end());

        const size_t byteLen = buf->numFrames() * sizeof(float);
        const auto* lPtr = reinterpret_cast<const uint8_t*>(buf->left.data());
        const auto* rPtr = reinterpret_cast<const uint8_t*>(buf->right.data());
        outBytes.insert(outBytes.end(), lPtr, lPtr + byteLen);
        outBytes.insert(outBytes.end(), rPtr, rPtr + byteLen);
    }

    // v3 Integrity Trailer: 32-bit CRC over entire preceding payload
    const uint32_t payloadCrc = computeCrc32(outBytes.data(), outBytes.size());
    appendU32(outBytes, payloadCrc);

    return true;
}

bool KitSerializer::deserializeStateFromBytes(DrumEngine& engine,
                                              const uint8_t* data,
                                              size_t size,
                                              double& outMasterGain,
                                              double& outHiHatOpenness) {
    if (!data || size < 16) return false;
    if (std::memcmp(data, kMonolithMagic, 4) != 0) return false;

    size_t offset = 4;
    uint32_t version = 0;
    uint32_t jsonLen = 0;
    if (!readU32(data, size, offset, version)) return false;
    if (version == 0 || version > kMonolithVersion) return false;

    // v3+: verify trailing CRC32 checksum before parsing or allocating anything
    size_t payloadSize = size;
    if (version >= 3) {
        if (size < 20) return false;
        payloadSize = size - 4;
        size_t crcOff = payloadSize;
        uint32_t expectedCrc = 0;
        if (!readU32(data, size, crcOff, expectedCrc)) return false;
        const uint32_t actualCrc = computeCrc32(data, payloadSize);
        if (actualCrc != expectedCrc) return false;
    }

    if (!readU32(data, payloadSize, offset, jsonLen)) return false;
    if (offset + jsonLen > payloadSize) return false;

    json root;
    try {
        root = json::parse(data + offset, data + offset + jsonLen);
    } catch (...) {
        return false;
    }
    offset += jsonLen;

    if (!root.is_object() || !root.contains("cells") || !root["cells"].is_array()) {
        return false;
    }

    uint32_t sampleCount = 0;
    if (!readU32(data, payloadSize, offset, sampleCount)) return false;
    if (sampleCount > static_cast<uint32_t>(kNumCells)) return false;

    // Decode all embedded buffers on the Main Thread first before touching engine
    struct DecodedSample {
        int cellIndex = -1;
        std::unique_ptr<SampleBuffer> buffer;
    };
    std::vector<DecodedSample> decodedSamples;
    decodedSamples.reserve(sampleCount);

    for (uint32_t s = 0; s < sampleCount; ++s) {
        uint32_t cellIdx = 0, sr = 44100, origCh = 2, numFrames = 0;
        if (!readU32(data, payloadSize, offset, cellIdx)) return false;
        if (!readU32(data, payloadSize, offset, sr)) return false;
        if (!readU32(data, payloadSize, offset, origCh)) return false;
        if (!readU32(data, payloadSize, offset, numFrames)) return false;
        if (cellIdx >= static_cast<uint32_t>(kNumCells)) return false;
        if (numFrames > kMaxSampleFrames) return false; // Prevent malicious OOM allocation
        if (offset + 1 > payloadSize) return false;
        const bool isMod = (data[offset++] != 0);

        uint32_t nameLen = 0;
        if (!readU32(data, payloadSize, offset, nameLen) || offset + nameLen > payloadSize) return false;
        std::string dispName(reinterpret_cast<const char*>(data + offset), nameLen);
        offset += nameLen;

        uint32_t pathLen = 0;
        if (!readU32(data, payloadSize, offset, pathLen) || offset + pathLen > payloadSize) return false;
        std::string srcPath(reinterpret_cast<const char*>(data + offset), pathLen);
        offset += pathLen;

        const size_t byteLen = static_cast<size_t>(numFrames) * sizeof(float);
        if (byteLen > payloadSize - offset || byteLen > (payloadSize - offset) - byteLen) return false;

        auto buf = std::make_unique<SampleBuffer>();
        buf->sampleRate = sr > 0 ? sr : 44100;
        buf->originalChannels = origCh > 0 ? origCh : 2;
        buf->isBufferModified = isMod;
        buf->displayName = std::move(dispName);
        buf->sourcePath = std::move(srcPath);
        buf->left.resize(numFrames);
        buf->right.resize(numFrames);
        std::memcpy(buf->left.data(), data + offset, byteLen);
        offset += byteLen;
        std::memcpy(buf->right.data(), data + offset, byteLen);
        offset += byteLen;

        decodedSamples.push_back({static_cast<int>(cellIdx), std::move(buf)});
    }

    // Apply atomically to DrumEngine via Main-Thread -> uiToAudioQueue
    outMasterGain = std::max(0.0, std::min(4.0, root.value("masterGain", 1.0)));
    outHiHatOpenness = std::max(0.0, std::min(1.0, root.value("hiHatOpenness", 1.0)));
    engine.setMasterGain(static_cast<float>(outMasterGain));
    engine.setHiHatOpenness(static_cast<float>(outHiHatOpenness));
    engine.setMasterSectionParams(jsonToMasterSection(root));

    for (int i = 0; i < kNumCells; ++i) {
        engine.resetCell(i);
    }

    for (const auto& cellObj : root["cells"]) {
        if (!cellObj.is_object()) continue;
        const int idx = cellObj.value("index", -1);
        if (idx < 0 || idx >= kNumCells) continue;
        engine.setCellParams(idx, jsonToCellParams(idx, cellObj));
    }

    for (auto& ds : decodedSamples) {
        engine.swapCellSample(ds.cellIndex, std::move(ds.buffer));
    }

    return true;
}

bool KitSerializer::saveKitMonolith(const DrumEngine& engine, const std::string& bkitmPath) {
    if (bkitmPath.empty()) return false;
    std::vector<uint8_t> bytes;
    if (!serializeStateToBytes(engine, engine.getUiMasterGain(), engine.getUiHiHatOpenness(), bytes)) {
        return false;
    }

    const fs::path outPath = fs::u8path(bkitmPath);
    if (!outPath.parent_path().empty()) {
        std::error_code ec;
        fs::create_directories(outPath.parent_path(), ec);
    }

    std::ofstream ofs(bkitmPath, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return ofs.good();
}

bool KitSerializer::loadKitMonolith(DrumEngine& engine, const std::string& bkitmPath) {
    if (bkitmPath.empty()) return false;
    std::ifstream ifs(bkitmPath, std::ios::binary);
    if (!ifs) return false;
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    double mg = 1.0, hh = 1.0;
    return deserializeStateFromBytes(engine, bytes.data(), bytes.size(), mg, hh);
}

} // namespace cellular48

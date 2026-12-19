#include "UserPrefs.hpp"

#include <ghc/filesystem.hpp>
#include <json.hpp>

#include <algorithm>
#include <fstream>

#if defined(__APPLE__) || defined(__linux__)
#include <dlfcn.h>
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace cellular48 {

namespace fs = ghc::filesystem;

namespace {

fs::path resolveExecutableDirectory() {
    std::error_code ec;
#if defined(__APPLE__) || defined(__linux__)
    Dl_info info{};
    if (dladdr(reinterpret_cast<const void*>(&resolveExecutableDirectory), &info) != 0 && info.dli_fname) {
        fs::path binPath = fs::canonical(fs::u8path(info.dli_fname), ec);
        if (ec || binPath.empty()) {
            binPath = fs::u8path(info.dli_fname);
        }
        fs::path dir = binPath.parent_path();
        if (dir.filename() == "MacOS" && dir.parent_path().filename() == "Contents") {
            const fs::path bundleParent = dir.parent_path().parent_path().parent_path();
            if (!bundleParent.empty()) {
                return bundleParent;
            }
        }
        if (!dir.empty()) return dir;
    }
#elif defined(_WIN32)
    char buf[MAX_PATH] = {};
    HMODULE hm = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(&resolveExecutableDirectory), &hm)) {
        if (GetModuleFileNameA(hm, buf, MAX_PATH) > 0) {
            return fs::u8path(buf).parent_path();
        }
    }
#endif
    return fs::current_path(ec);
}

} // namespace

std::string UserPrefs::defaultConfigPath() {
    const fs::path exeDir = resolveExecutableDirectory();
    if (!exeDir.empty()) {
        return (exeDir / "cellular48_config.json").u8string();
    }
    return "cellular48_config.json";
}

UserPrefs& UserPrefs::shared() {
    static UserPrefs instance;
    return instance;
}

UserPrefs::UserPrefs(const std::string& configJsonPath)
    : m_configPath(configJsonPath.empty() ? defaultConfigPath() : configJsonPath) {
    load();
}

void UserPrefs::pushLruUnlocked(std::vector<std::string>& list, const std::string& item) {
    if (item.empty()) return;
    list.erase(std::remove(list.begin(), list.end(), item), list.end());
    list.insert(list.begin(), item);
    if (list.size() > kMaxRecentItems) {
        list.resize(kMaxRecentItems);
    }
}

bool UserPrefs::load() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_favorites.clear();
    m_recentSamples.clear();
    m_recentKits.clear();
    m_lastOpenDir.clear();
    m_lastSaveDir.clear();
    m_auditionVolume = 0.85f;
    m_uiScale = 1.0f;

    if (m_configPath.empty()) return false;
    std::ifstream ifs(m_configPath, std::ios::binary);
    if (!ifs) return false;

    try {
        nlohmann::json j;
        ifs >> j;
        if (!j.is_object()) return false;

        auto loadStringArray = [](const nlohmann::json& obj, const char* key,
                                  std::vector<std::string>& dst, size_t maxCount) {
            if (!obj.contains(key) || !obj[key].is_array()) return;
            for (const auto& item : obj[key]) {
                if (!item.is_string()) continue;
                const std::string s = item.get<std::string>();
                if (s.empty()) continue;
                if (std::find(dst.begin(), dst.end(), s) == dst.end()) {
                    dst.push_back(s);
                    if (maxCount > 0 && dst.size() >= maxCount) break;
                }
            }
        };

        loadStringArray(j, "favorites", m_favorites, 0);
        loadStringArray(j, "recentSamples", m_recentSamples, kMaxRecentItems);
        loadStringArray(j, "recentKits", m_recentKits, kMaxRecentItems);

        if (j.contains("auditionVolume") && j["auditionVolume"].is_number()) {
            m_auditionVolume = std::max(0.0f, std::min(2.0f, j["auditionVolume"].get<float>()));
        }
        if (j.contains("uiScale") && j["uiScale"].is_number()) {
            m_uiScale = std::max(0.5f, std::min(2.0f, j["uiScale"].get<float>()));
        }
        if (j.contains("lastOpenDir") && j["lastOpenDir"].is_string()) {
            m_lastOpenDir = j["lastOpenDir"].get<std::string>();
        }
        if (j.contains("lastSaveDir") && j["lastSaveDir"].is_string()) {
            m_lastSaveDir = j["lastSaveDir"].get<std::string>();
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool UserPrefs::save() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return saveUnlocked();
}

bool UserPrefs::saveUnlocked() const {
    if (m_configPath.empty()) return false;
    const fs::path p = fs::u8path(m_configPath);
    if (!p.parent_path().empty()) {
        std::error_code ec;
        fs::create_directories(p.parent_path(), ec);
    }

    nlohmann::json j;
    j["version"] = 2;
    j["favorites"] = m_favorites;
    j["auditionVolume"] = m_auditionVolume;
    j["uiScale"] = m_uiScale;
    j["lastOpenDir"] = m_lastOpenDir;
    j["lastSaveDir"] = m_lastSaveDir;
    j["recentSamples"] = m_recentSamples;
    j["recentKits"] = m_recentKits;

    std::ofstream ofs(m_configPath, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs << j.dump(2);
    return ofs.good();
}

std::vector<std::string> UserPrefs::favorites() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_favorites;
}

void UserPrefs::addFavorite(const std::string& dirPath) {
    if (dirPath.empty()) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    if (std::find(m_favorites.begin(), m_favorites.end(), dirPath) == m_favorites.end()) {
        m_favorites.push_back(dirPath);
        saveUnlocked();
    }
}

void UserPrefs::removeFavorite(const std::string& dirPath) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto prev = m_favorites.size();
    m_favorites.erase(std::remove(m_favorites.begin(), m_favorites.end(), dirPath), m_favorites.end());
    if (m_favorites.size() != prev) {
        saveUnlocked();
    }
}

float UserPrefs::auditionVolume() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_auditionVolume;
}

void UserPrefs::setAuditionVolume(float vol) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const float clamped = std::max(0.0f, std::min(2.0f, vol));
    if (clamped != m_auditionVolume) {
        m_auditionVolume = clamped;
        saveUnlocked();
    }
}

float UserPrefs::uiScale() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_uiScale;
}

void UserPrefs::setUiScale(float scale) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const float clamped = std::max(0.5f, std::min(2.0f, scale));
    if (clamped != m_uiScale) {
        m_uiScale = clamped;
        saveUnlocked();
    }
}

std::string UserPrefs::lastOpenDir() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_lastOpenDir;
}

void UserPrefs::setLastOpenDir(const std::string& dirPath) {
    if (dirPath.empty()) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_lastOpenDir != dirPath) {
        m_lastOpenDir = dirPath;
        saveUnlocked();
    }
}

std::string UserPrefs::lastSaveDir() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_lastSaveDir;
}

void UserPrefs::setLastSaveDir(const std::string& dirPath) {
    if (dirPath.empty()) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_lastSaveDir != dirPath) {
        m_lastSaveDir = dirPath;
        saveUnlocked();
    }
}

std::vector<std::string> UserPrefs::recentSamples() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_recentSamples;
}

void UserPrefs::pushRecentSample(const std::string& filePath) {
    if (filePath.empty()) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    pushLruUnlocked(m_recentSamples, filePath);
    saveUnlocked();
}

void UserPrefs::clearRecentSamples() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_recentSamples.empty()) {
        m_recentSamples.clear();
        saveUnlocked();
    }
}

std::vector<std::string> UserPrefs::recentKits() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_recentKits;
}

void UserPrefs::pushRecentKit(const std::string& filePath) {
    if (filePath.empty()) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    pushLruUnlocked(m_recentKits, filePath);
    saveUnlocked();
}

void UserPrefs::clearRecentKits() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_recentKits.empty()) {
        m_recentKits.clear();
        saveUnlocked();
    }
}

} // namespace cellular48

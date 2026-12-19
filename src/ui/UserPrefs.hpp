#pragma once

#include <cstddef>
#include <mutex>
#include <string>
#include <vector>

namespace cellular48 {

// Thread-safe (UI/Main-thread) persistent user preferences & recent history.
// Stored as cellular48_config.json in the executable / bundle directory.
class UserPrefs {
public:
    static constexpr size_t kMaxRecentItems = 10;

    explicit UserPrefs(const std::string& configJsonPath = "");

    static UserPrefs& shared();
    static std::string defaultConfigPath();

    const std::string& configFilePath() const noexcept { return m_configPath; }

    bool load();
    bool save() const;

    // Favorites
    std::vector<std::string> favorites() const;
    void addFavorite(const std::string& dirPath);
    void removeFavorite(const std::string& dirPath);

    // Audition volume
    float auditionVolume() const;
    void setAuditionVolume(float vol);

    // UI Zoom scale (e.g. 0.75, 0.90, 1.00, 1.25, 1.50, 2.00)
    float uiScale() const;
    void setUiScale(float scale);

    // Last opened / saved directories
    std::string lastOpenDir() const;
    void setLastOpenDir(const std::string& dirPath);

    std::string lastSaveDir() const;
    void setLastSaveDir(const std::string& dirPath);

    // Recent samples (LRU, max 10)
    std::vector<std::string> recentSamples() const;
    void pushRecentSample(const std::string& filePath);
    void clearRecentSamples();

    // Recent kits (LRU, max 10)
    std::vector<std::string> recentKits() const;
    void pushRecentKit(const std::string& filePath);
    void clearRecentKits();

private:
    bool saveUnlocked() const;
    static void pushLruUnlocked(std::vector<std::string>& list, const std::string& item);

    mutable std::mutex m_mutex;
    std::string m_configPath;
    std::vector<std::string> m_favorites;
    float m_auditionVolume = 0.85f;
    float m_uiScale = 1.0f;
    std::string m_lastOpenDir;
    std::string m_lastSaveDir;
    std::vector<std::string> m_recentSamples;
    std::vector<std::string> m_recentKits;
};

} // namespace cellular48

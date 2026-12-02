#pragma once

#include "UserPrefs.hpp"
#include "engine/DrumEngine.hpp"
#include "platform/PlatformWindow.hpp"

#include <string>
#include <vector>

namespace cellular48 {

class SampleFinder {
public:
    struct Entry {
        std::string name;
        std::string fullPath;
        bool isDirectory = false;
    };

    explicit SampleFinder(UserPrefs* prefs = nullptr);

    bool setDirectory(const std::string& dirPath);
    bool navigateUp();

    const std::string& currentDirectory() const noexcept { return m_currentDir; }
    const std::vector<Entry>& entries() const noexcept { return m_entries; }

    // Selects entry and triggers instant audition via DrumEngine::auditionBuffer (Main Bus 0)
    bool selectAndAudition(int entryIndex, DrumEngine& engine);
    int selectedIndex() const noexcept { return m_selectedIndex; }

    // Favorites management (delegated to UserPrefs -> cellular48_config.json)
    void addFavorite(const std::string& dirPath);
    void removeFavorite(const std::string& dirPath);
    std::vector<std::string> favorites() const;

    // Audition volume inside SampleFinder
    float auditionVolume() const;
    void setAuditionVolume(float vol);

    // Renders collapsible ImGui browser panel
    void render(DrumEngine& engine, int targetCellIndex, PlatformWindow* window);

private:
    void scanCurrentDirectory();
    UserPrefs& prefs() const noexcept { return m_prefs ? *m_prefs : UserPrefs::shared(); }

    UserPrefs* m_prefs = nullptr;
    std::string m_currentDir;
    std::vector<Entry> m_entries;
    int m_selectedIndex = -1;
};

} // namespace cellular48

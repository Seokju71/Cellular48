#include <ghc/filesystem.hpp>

namespace cellular48 {

const char* getCoreVersion() noexcept {
    return "2.2.0";
}

bool pathExists(const char* path) {
    if (!path || !*path) return false;
    std::error_code ec;
    return ghc::filesystem::exists(ghc::filesystem::u8path(path), ec);
}

} // namespace cellular48

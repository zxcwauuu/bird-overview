#include "WorkspaceLabels.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <numbers>
#include <sstream>
#include <string_view>
#include <unordered_set>
#include <utility>

#include <cairo/cairo.h>
#include <pango/pangocairo.h>
#include <librsvg/rsvg.h>

#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowMetadata.hpp>
#include <hyprland/src/render/Renderer.hpp>

namespace fs = std::filesystem;

namespace {

struct SDesktopAppInfo {
    std::string name;
    std::string icon;
    bool        noDisplay = false;
};

struct SAppEntry {
    std::string key;
    std::string displayName;
    std::string iconPath;
    int         count = 1;
};

using TCairoSurfacePtr = std::shared_ptr<cairo_surface_t>;

std::string toLower(std::string s) {
    std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string trim(const std::string& s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return {};
    const auto last = s.find_last_not_of(" \t\r\n");
    return s.substr(first, last - first + 1);
}

std::vector<std::string> split(const std::string& s, char delim) {
    std::vector<std::string> out;
    std::stringstream        ss(s);
    std::string              item;
    while (std::getline(ss, item, delim)) {
        item = trim(item);
        if (!item.empty())
            out.push_back(std::move(item));
    }
    return out;
}

std::string envOr(const char* name, const std::string& fallback) {
    const char* val = std::getenv(name);
    return (val && *val) ? std::string(val) : fallback;
}

std::string homeDir() {
    return envOr("HOME", "");
}

void addUniquePath(std::vector<fs::path>& paths, const fs::path& path) {
    if (path.empty() || std::ranges::find(paths, path) != paths.end())
        return;
    paths.push_back(path);
}

std::string xdgDataHome() {
    const auto home = homeDir();
    return envOr("XDG_DATA_HOME", home.empty() ? "" : home + "/.local/share");
}

std::vector<fs::path> xdgSystemDataDirs() {
    std::vector<fs::path> dirs;
    for (const auto& dir : split(envOr("XDG_DATA_DIRS", "/usr/local/share:/usr/share"), ':'))
        addUniquePath(dirs, dir);
    return dirs;
}

std::string stripKnownIconExt(const std::string& name) {
    const auto low = toLower(name);
    for (const std::string_view ext : {".svg", ".png", ".xpm"}) {
        if (low.size() > ext.size() && low.compare(low.size() - ext.size(), ext.size(), ext) == 0)
            return name.substr(0, name.size() - ext.size());
    }
    return name;
}

std::string extractExecBasename(const std::string& execLine) {
    static const std::unordered_set<std::string_view> kWrapperBinaries = {
        "env",        "flatpak", "uwsm",     "sh",     "bash",   "dash",
        "zsh",        "python",  "python3",  "electron", "node", "java",
        "gtk-launch", "gio",     "xdg-open", "nohup",  "setsid", "dbus-launch",
    };

    auto s = trim(execLine);
    if (s.empty())
        return {};

    std::istringstream iss(s);
    std::string        token;
    while (iss >> token) {
        if (!token.empty() && (token.front() == '"' || token.front() == '\'')) {
            const char quote = token.front();
            token.erase(token.begin());
            if (!token.empty() && token.back() == quote)
                token.pop_back();
        }
        if (token.empty() || token.find('=') != std::string::npos)
            continue;

        const auto base = toLower(fs::path(token).filename().string());
        if (base.empty())
            continue;
        if (base == "env")
            continue;
        if (kWrapperBinaries.contains(base))
            return {};
        return base;
    }
    return {};
}

int infoScore(const SDesktopAppInfo& info) {
    int score = 0;
    if (!info.noDisplay)
        score += 4;
    if (!info.icon.empty())
        score += 2;
    if (!info.name.empty())
        score += 1;
    return score;
}

void insertBest(std::unordered_map<std::string, SDesktopAppInfo>& map, const std::string& key, const SDesktopAppInfo& info) {
    if (key.empty())
        return;
    auto it = map.find(key);
    if (it == map.end() || infoScore(info) > infoScore(it->second))
        map[key] = info;
}

int iconCandidateScore(const fs::path& p, size_t themeOrder) {
    const auto s   = toLower(p.string());
    const auto ext = toLower(p.extension().string());

    int score = 10000 - static_cast<int>(themeOrder) * 100;
    const bool isSymbolic = (s.find("symbolic") != std::string::npos);

    if (ext == ".svg" && !isSymbolic)
        score += 500;
    else if (ext == ".png")
        score += 400;
    else if (ext == ".svg" && isSymbolic)
        score += 100;

    if (s.find("/apps/") != std::string::npos)
        score += 80;
    if (s.find("scalable") != std::string::npos)
        score += 60;
    else if (s.find("128") != std::string::npos || s.find("64") != std::string::npos || s.find("48") != std::string::npos)
        score += 50;
    else if (s.find("256") != std::string::npos || s.find("512") != std::string::npos || s.find("192") != std::string::npos)
        score += 40;
    else if (s.find("32") != std::string::npos)
        score += 30;

    return score;
}

class CAppResolver {
  public:
    static CAppResolver& instance() {
        static CAppResolver inst;
        return inst;
    }

    SDesktopAppInfo resolveApp(const std::string& appID, const std::string& initialAppID) {
        ensureDesktopIndex();

        auto tryLookup = [&](const std::string& id) -> const SDesktopAppInfo* {
            if (id.empty())
                return nullptr;

            std::string low = toLower(id);
            if (low.size() > 8 && low.ends_with(".desktop"))
                low.resize(low.size() - 8);

            if (auto it = m_byWMClass.find(low); it != m_byWMClass.end())
                return &it->second;
            if (auto it = m_byDesktopId.find(low); it != m_byDesktopId.end())
                return &it->second;
            if (auto it = m_byExecBase.find(low); it != m_byExecBase.end())
                return &it->second;

            // Reverse-DNS last segment (e.g. org.mozilla.firefox -> firefox)
            const auto dot = low.rfind('.');
            if (dot != std::string::npos && dot + 1 < low.size()) {
                const auto tail = low.substr(dot + 1);
                if (auto it = m_byWMClass.find(tail); it != m_byWMClass.end())
                    return &it->second;
                if (auto it = m_byDesktopId.find(tail); it != m_byDesktopId.end())
                    return &it->second;
                if (auto it = m_byExecBase.find(tail); it != m_byExecBase.end())
                    return &it->second;
            }
            return nullptr;
        };

        if (const auto* info = tryLookup(appID))
            return *info;
        if (const auto* info = tryLookup(initialAppID))
            return *info;

        const std::string fallback = !appID.empty() ? appID : initialAppID;
        return SDesktopAppInfo{.name = fallback, .icon = toLower(fallback)};
    }

    std::string resolveIconPath(const std::string& iconName) {
        if (iconName.empty())
            return {};

        if (auto it = m_iconPathCache.find(iconName); it != m_iconPathCache.end())
            return it->second;

        ensureIconThemes();

        std::string resolved = findIconPathImpl(iconName);
        if (resolved.empty()) {
            const auto stripped = stripKnownIconExt(iconName);
            if (stripped != iconName)
                resolved = findIconPathImpl(stripped);
        }
        if (resolved.empty()) {
            const auto low = toLower(stripKnownIconExt(iconName));
            if (low != iconName)
                resolved = findIconPathImpl(low);
            if (resolved.empty())
                resolved = findIconInFallbackIndex(low);
        }

        m_iconPathCache.emplace(iconName, resolved);
        return resolved;
    }

    TCairoSurfacePtr loadIconSurface(const std::string& iconPath, int sizePx) {
        if (iconPath.empty() || sizePx <= 0)
            return nullptr;

        const std::string cacheKey = iconPath + "#" + std::to_string(sizePx);
        if (auto it = m_iconSurfaceCache.find(cacheKey); it != m_iconSurfaceCache.end())
            return it->second;

        TCairoSurfacePtr result;
        const auto       ext = toLower(fs::path(iconPath).extension().string());

        if (ext == ".svg") {
            result = loadSvg(iconPath, sizePx);
        } else if (ext == ".png") {
            result = loadPng(iconPath, sizePx);
        }

        m_iconSurfaceCache.emplace(cacheKey, result);
        return result;
    }

    void clearCache() {
        m_desktopIndexed     = false;
        m_iconThemesLoaded   = false;
        m_fallbackIndexBuilt = false;
        m_byWMClass.clear();
        m_byDesktopId.clear();
        m_byExecBase.clear();
        m_iconThemeDirs.clear();
        m_pixmapDirs.clear();
        m_iconPathCache.clear();
        m_fallbackIconIndex.clear();
        m_iconSurfaceCache.clear();
    }

  private:
    bool                                              m_desktopIndexed      = false;
    bool                                              m_iconThemesLoaded    = false;
    bool                                              m_fallbackIndexBuilt  = false;
    std::unordered_map<std::string, SDesktopAppInfo>  m_byWMClass;
    std::unordered_map<std::string, SDesktopAppInfo>  m_byDesktopId;
    std::unordered_map<std::string, SDesktopAppInfo>  m_byExecBase;
    std::vector<fs::path>                             m_iconThemeDirs;
    std::vector<fs::path>                             m_pixmapDirs;
    std::unordered_map<std::string, std::string>      m_iconPathCache;
    std::unordered_map<std::string, std::pair<std::string, int>> m_fallbackIconIndex;
    std::unordered_map<std::string, TCairoSurfacePtr> m_iconSurfaceCache;

    void ensureDesktopIndex() {
        if (m_desktopIndexed)
            return;
        m_desktopIndexed = true;

        std::vector<fs::path> appDirs;
        const auto            home     = homeDir();
        const auto            dataHome = xdgDataHome();

        if (!dataHome.empty())
            addUniquePath(appDirs, fs::path(dataHome) / "applications");

        if (!home.empty())
            addUniquePath(appDirs, fs::path(home) / ".local/share/flatpak/exports/share/applications");

        for (const auto& dir : xdgSystemDataDirs())
            addUniquePath(appDirs, dir / "applications");

        addUniquePath(appDirs, "/usr/local/share/applications");
        addUniquePath(appDirs, "/usr/share/applications");
        addUniquePath(appDirs, "/var/lib/flatpak/exports/share/applications");

        for (const auto& dir : appDirs) {
            std::error_code dirEc;
            if (!fs::exists(dir, dirEc) || !fs::is_directory(dir, dirEc))
                continue;

            std::error_code iterEc;
            for (auto it = fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, iterEc);
                 !iterEc && it != fs::recursive_directory_iterator(); it.increment(iterEc)) {
                std::error_code fileEc;
                if (!it->is_regular_file(fileEc))
                    continue;
                if (it->path().extension() != ".desktop")
                    continue;

                parseDesktopFile(it->path());
            }
        }
    }

    void parseDesktopFile(const fs::path& filePath) {
        std::ifstream in(filePath);
        if (!in.is_open())
            return;

        bool        inDesktopEntry = false;
        bool        hidden         = false;
        bool        noDisplay      = false;
        std::string type;
        std::string name;
        std::string icon;
        std::string wmClass;
        std::string execLine;
        std::string line;

        while (std::getline(in, line)) {
            line = trim(line);
            if (line.empty() || line[0] == '#')
                continue;
            if (line.front() == '[' && line.back() == ']') {
                inDesktopEntry = (line == "[Desktop Entry]");
                continue;
            }
            if (!inDesktopEntry)
                continue;

            const auto eq = line.find('=');
            if (eq == std::string::npos)
                continue;

            const auto key = trim(line.substr(0, eq));
            const auto val = trim(line.substr(eq + 1));

            if (key == "Name" && name.empty())
                name = val;
            else if (key == "Icon" && icon.empty())
                icon = val;
            else if (key == "StartupWMClass" && wmClass.empty())
                wmClass = val;
            else if (key == "Exec" && execLine.empty())
                execLine = val;
            else if (key == "Type" && type.empty())
                type = val;
            else if (key == "Hidden")
                hidden = (toLower(val) == "true");
            else if (key == "NoDisplay")
                noDisplay = (toLower(val) == "true");
        }

        if (name.empty() || hidden)
            return;
        if (!type.empty() && type != "Application")
            return;

        const SDesktopAppInfo info{.name = name, .icon = icon, .noDisplay = noDisplay};
        const auto            stem = toLower(filePath.stem().string());
        insertBest(m_byDesktopId, stem, info);
        insertBest(m_byWMClass, toLower(wmClass), info);
        insertBest(m_byExecBase, extractExecBasename(execLine), info);
    }

    std::vector<std::string> readConfiguredIconThemes() {
        std::vector<std::string> themes;
        const auto               home      = homeDir();
        const auto               configDir = envOr("XDG_CONFIG_HOME", home.empty() ? "" : home + "/.config");
        if (configDir.empty())
            return themes;

        auto readIniKey = [&](const char* relPath, const char* section, const char* keyName) {
            std::ifstream in(fs::path(configDir) / relPath);
            if (!in.is_open())
                return;

            bool        inSection = (section == nullptr);
            std::string line;
            while (std::getline(in, line)) {
                line = trim(line);
                if (line.empty() || line[0] == '#' || line[0] == ';')
                    continue;
                if (line.front() == '[' && line.back() == ']') {
                    if (section)
                        inSection = (line == section);
                    continue;
                }
                if (!inSection)
                    continue;

                const auto eq = line.find('=');
                if (eq == std::string::npos)
                    continue;
                if (trim(line.substr(0, eq)) == keyName) {
                    auto val = trim(line.substr(eq + 1));
                    if (val.size() >= 2 && ((val.front() == '"' && val.back() == '"') || (val.front() == '\'' && val.back() == '\'')))
                        val = trim(val.substr(1, val.size() - 2));
                    if (!val.empty()) {
                        themes.push_back(std::move(val));
                        return;
                    }
                }
            }
        };

        readIniKey("gtk-3.0/settings.ini", nullptr, "gtk-icon-theme-name");
        readIniKey("gtk-4.0/settings.ini", nullptr, "gtk-icon-theme-name");
        readIniKey("kdeglobals", "[Icons]", "Theme");
        readIniKey("qt6ct/qt6ct.conf", "[Appearance]", "icon_theme");
        readIniKey("qt5ct/qt5ct.conf", "[Appearance]", "icon_theme");
        return themes;
    }

    std::vector<std::string> readThemeInherits(const fs::path& themeDir) {
        std::ifstream in(themeDir / "index.theme");
        if (!in.is_open())
            return {};

        std::string line;
        while (std::getline(in, line)) {
            line = trim(line);
            if (line.rfind("Inherits=", 0) == 0)
                return split(line.substr(9), ',');
        }
        return {};
    }

    void ensureIconThemes() {
        if (m_iconThemesLoaded)
            return;
        m_iconThemesLoaded = true;

        const auto            home     = homeDir();
        const auto            dataHome = xdgDataHome();
        std::vector<fs::path> iconRoots;

        if (!home.empty())
            addUniquePath(iconRoots, fs::path(home) / ".icons");
        if (!dataHome.empty()) {
            addUniquePath(iconRoots, fs::path(dataHome) / "icons");
            addUniquePath(m_pixmapDirs, fs::path(dataHome) / "pixmaps");
        }
        if (!home.empty()) {
            addUniquePath(iconRoots, fs::path(home) / ".local/share/icons");
            addUniquePath(iconRoots, fs::path(home) / ".local/share/flatpak/exports/share/icons");
        }

        // $XDG_DATA_DIRS (NixOS profiles, custom prefixes, ...).
        for (const auto& dir : xdgSystemDataDirs()) {
            addUniquePath(iconRoots, dir / "icons");
            addUniquePath(m_pixmapDirs, dir / "pixmaps");
        }

        addUniquePath(iconRoots, "/usr/local/share/icons");
        addUniquePath(iconRoots, "/usr/share/icons");
        addUniquePath(iconRoots, "/var/lib/flatpak/exports/share/icons");
        addUniquePath(m_pixmapDirs, "/usr/local/share/pixmaps");
        addUniquePath(m_pixmapDirs, "/usr/share/pixmaps");

        std::vector<std::string>        queue = readConfiguredIconThemes();
        queue.emplace_back("breeze-dark");
        queue.emplace_back("breeze");
        queue.emplace_back("Adwaita");
        queue.emplace_back("hicolor");

        std::unordered_set<std::string> visited;

        for (size_t i = 0; i < queue.size(); ++i) {
            const auto themeName = queue[i];
            if (themeName.empty() || !visited.insert(themeName).second)
                continue;

            for (const auto& root : iconRoots) {
                std::error_code ec;
                const auto      dir = root / themeName;
                if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec))
                    continue;

                addUniquePath(m_iconThemeDirs, dir);
                for (const auto& parent : readThemeInherits(dir)) {
                    if (!visited.contains(parent))
                        queue.push_back(parent);
                }
            }
        }
    }

    std::string findIconPathImpl(const std::string& iconName) {
        if (iconName.empty())
            return {};

        std::error_code ec;
        if (iconName.front() == '/' && fs::is_regular_file(iconName, ec))
            return iconName;

        static const std::vector<std::string> subdirs = {
            "scalable/apps",
            "apps/scalable",
            "48x48/apps",
            "64x64/apps",
            "128x128/apps",
            "256x256/apps",
            "512x512/apps",
            "192x192/apps",
            "96x96/apps",
            "32x32/apps",
            "24x24/apps",
            "22x22/apps",
            "16x16/apps",
            "apps/48",
            "apps/64",
            "apps/128",
            "apps/256",
            "apps/32",
            "apps/24",
            "apps/22",
            "apps/16",
            "scalable/categories",
            "scalable/places",
            "scalable/devices",
            "scalable/preferences",
            "scalable/status",
            "scalable/mimetypes",
            "scalable/actions",
            "48x48/categories",
            "48x48/places",
            "48x48/devices",
            "48x48/status",
            "categories/48",
            "categories/32",
            "places/48",
            "places/32",
            "devices/48",
            "devices/32",
            "preferences/32",
            "preferences/48",
            "status/48",
            "status/32",
            "actions/32",
            "symbolic/apps",
            "symbolic/categories",
            "symbolic/places",
            "symbolic/devices",
            "symbolic/status",
        };

        for (const auto& themeDir : m_iconThemeDirs) {
            for (const auto& sub : subdirs) {
                const auto base = themeDir / sub;
                if (!fs::is_directory(base, ec))
                    continue;

                for (const char* ext : {".svg", ".png"}) {
                    const auto candidate = base / (iconName + ext);
                    if (fs::is_regular_file(candidate, ec))
                        return candidate.string();
                }
            }
        }

        for (const auto& pixmaps : m_pixmapDirs) {
            if (!fs::is_directory(pixmaps, ec))
                continue;

            for (const char* ext : {".svg", ".png", ""}) {
                const auto candidate = pixmaps / (iconName + ext);
                if (fs::is_regular_file(candidate, ec))
                    return candidate.string();
            }
        }

        return {};
    }

    void ensureFallbackIconIndex() {
        if (m_fallbackIndexBuilt)
            return;
        m_fallbackIndexBuilt = true;

        static const std::vector<std::string> fallbackSubdirs = {
            "scalable/apps",
            "apps/scalable",
            "48x48/apps",
            "64x64/apps",
            "128x128/apps",
            "256x256/apps",
            "512x512/apps",
            "192x192/apps",
            "96x96/apps",
            "32x32/apps",
            "24x24/apps",
            "22x22/apps",
            "16x16/apps",
            "apps/48",
            "apps/64",
            "apps/128",
            "apps/256",
            "apps/32",
            "apps/24",
            "apps/22",
            "apps/16",
            "scalable/categories",
            "scalable/places",
            "scalable/devices",
            "scalable/status",
            "48x48/categories",
            "48x48/places",
            "48x48/devices",
            "48x48/status",
            "categories/48",
            "categories/32",
            "places/48",
            "places/32",
            "devices/48",
            "devices/32",
            "status/48",
            "status/32",
            "symbolic/apps",
            "symbolic/categories",
            "symbolic/places",
            "symbolic/devices",
            "symbolic/status",
        };

        auto indexFlatDir = [&](const fs::path& dir, size_t themeOrder) {
            std::error_code dirEc;
            if (!fs::is_directory(dir, dirEc))
                return;

            std::error_code iterEc;
            for (auto it = fs::directory_iterator(dir, fs::directory_options::skip_permission_denied, iterEc);
                 !iterEc && it != fs::directory_iterator(); it.increment(iterEc)) {
                std::error_code fileEc;
                if (!it->is_regular_file(fileEc))
                    continue;

                const auto ext = toLower(it->path().extension().string());
                if (ext != ".svg" && ext != ".png")
                    continue;

                const auto stem  = toLower(it->path().stem().string());
                const int  score = iconCandidateScore(it->path(), themeOrder);

                auto found = m_fallbackIconIndex.find(stem);
                if (found == m_fallbackIconIndex.end() || score > found->second.second)
                    m_fallbackIconIndex[stem] = {it->path().string(), score};
            }
        };

        for (size_t i = 0; i < m_iconThemeDirs.size(); ++i) {
            for (const auto& sub : fallbackSubdirs)
                indexFlatDir(m_iconThemeDirs[i] / sub, i);
        }

        for (const auto& pixmaps : m_pixmapDirs)
            indexFlatDir(pixmaps, m_iconThemeDirs.size());
    }

    std::string findIconInFallbackIndex(const std::string& lowerIconName) {
        if (lowerIconName.empty())
            return {};

        ensureFallbackIconIndex();
        if (auto it = m_fallbackIconIndex.find(lowerIconName); it != m_fallbackIconIndex.end())
            return it->second.first;
        return {};
    }

    TCairoSurfacePtr loadSvg(const std::string& path, int sizePx) {
        GError*     error  = nullptr;
        RsvgHandle* handle = rsvg_handle_new_from_file(path.c_str(), &error);
        if (!handle) {
            if (error)
                g_error_free(error);
            return nullptr;
        }

        cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, sizePx, sizePx);
        cairo_t*         cr   = cairo_create(surf);

        RsvgRectangle  viewport{0.0, 0.0, static_cast<double>(sizePx), static_cast<double>(sizePx)};
        const gboolean ok = rsvg_handle_render_document(handle, cr, &viewport, &error);
        if (error)
            g_error_free(error);

        cairo_destroy(cr);
        g_object_unref(handle);

        if (!ok) {
            cairo_surface_destroy(surf);
            return nullptr;
        }

        cairo_surface_flush(surf);
        return TCairoSurfacePtr(surf, cairo_surface_destroy);
    }

    TCairoSurfacePtr loadPng(const std::string& path, int sizePx) {
        cairo_surface_t* raw = cairo_image_surface_create_from_png(path.c_str());
        if (!raw || cairo_surface_status(raw) != CAIRO_STATUS_SUCCESS) {
            if (raw)
                cairo_surface_destroy(raw);
            return nullptr;
        }

        const int w = cairo_image_surface_get_width(raw);
        const int h = cairo_image_surface_get_height(raw);
        if (w <= 0 || h <= 0) {
            cairo_surface_destroy(raw);
            return nullptr;
        }

        cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, sizePx, sizePx);
        cairo_t*         cr   = cairo_create(surf);

        const double scale = std::min(static_cast<double>(sizePx) / w, static_cast<double>(sizePx) / h);
        const double ox    = (sizePx - w * scale) * 0.5;
        const double oy    = (sizePx - h * scale) * 0.5;

        cairo_translate(cr, ox, oy);
        cairo_scale(cr, scale, scale);
        cairo_set_source_surface(cr, raw, 0.0, 0.0);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
        cairo_paint(cr);

        cairo_destroy(cr);
        cairo_surface_destroy(raw);
        cairo_surface_flush(surf);

        return TCairoSurfacePtr(surf, cairo_surface_destroy);
    }
};

struct SMeasuredItem {
    TCairoSurfacePtr icon;
    std::string      text;
    int              textWidth  = 0;
    int              textHeight = 0;
    int              totalWidth = 0;
};

void drawTextWithShadow(cairo_t* cr, PangoLayout* layout, double x, double y, double shadowOffset, double r, double g, double b, double a) {
    cairo_move_to(cr, x + shadowOffset, y + shadowOffset);
    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.72 * a);
    pango_cairo_show_layout(cr, layout);

    cairo_move_to(cr, x, y);
    cairo_set_source_rgba(cr, r, g, b, a);
    pango_cairo_show_layout(cr, layout);
}

} // namespace

void CWorkspaceLabels::clear() {
    m_textureCache.clear();
    m_floorBadgeCache.clear();
}

void CWorkspaceLabels::clearResolverCache() {
    CAppResolver::instance().clearCache();
}

SP<Render::ITexture> CWorkspaceLabels::getFloorBadgeTexture(int floor, float monitorScale) {
    if (floor < 1)
        return nullptr;

    const float       scale    = std::max(0.5F, monitorScale);
    const std::string text     = "F" + std::to_string(floor);
    const std::string cacheKey = text + "@" + std::to_string(static_cast<int>(std::round(scale * 100.F)));

    if (auto it = m_floorBadgeCache.find(cacheKey); it != m_floorBadgeCache.end())
        return it->second;

    const int    padX         = std::max(7, static_cast<int>(std::round(9.0 * scale)));
    const int    padY         = std::max(3, static_cast<int>(std::round(4.0 * scale)));
    const double borderWidth  = std::max(1.0, std::round(1.0 * scale));
    const double shadowOffset = std::max(1.0, std::round(1.0 * scale));
    const double fontSizePx   = 17.5 * scale;

    cairo_surface_t* measureSurf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t*         measureCr   = cairo_create(measureSurf);
    PangoLayout*     layout      = pango_cairo_create_layout(measureCr);

    PangoFontDescription* fontDesc = pango_font_description_from_string("Sans");
    pango_font_description_set_weight(fontDesc, PANGO_WEIGHT_MEDIUM);
    pango_font_description_set_absolute_size(fontDesc, fontSizePx * PANGO_SCALE);
    pango_layout_set_font_description(layout, fontDesc);
    pango_layout_set_text(layout, text.c_str(), static_cast<int>(text.size()));

    int tw = 0, th = 0;
    pango_layout_get_pixel_size(layout, &tw, &th);

    g_object_unref(layout);
    cairo_destroy(measureCr);
    cairo_surface_destroy(measureSurf);

    const int surfW = std::max(1, tw + padX * 2);
    const int surfH = std::max(1, th + padY * 2);

    cairo_surface_t* surf       = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, surfW, surfH);
    cairo_t*         cr         = cairo_create(surf);
    PangoLayout*     drawLayout = pango_cairo_create_layout(cr);
    pango_layout_set_font_description(drawLayout, fontDesc);
    pango_layout_set_text(drawLayout, text.c_str(), static_cast<int>(text.size()));

    const double inset  = borderWidth * 0.5;
    const double rx     = inset;
    const double ry     = inset;
    const double rw     = std::max(1.0, surfW - borderWidth);
    const double rh     = std::max(1.0, surfH - borderWidth);
    const double radius = std::min({rh * 0.5, rw * 0.5, 9.0 * scale});

    cairo_new_sub_path(cr);
    cairo_arc(cr, rx + rw - radius, ry + radius, radius, -std::numbers::pi * 0.5, 0.0);
    cairo_arc(cr, rx + rw - radius, ry + rh - radius, radius, 0.0, std::numbers::pi * 0.5);
    cairo_arc(cr, rx + radius, ry + rh - radius, radius, std::numbers::pi * 0.5, std::numbers::pi);
    cairo_arc(cr, rx + radius, ry + radius, radius, std::numbers::pi, std::numbers::pi * 1.5);
    cairo_close_path(cr);

    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.52);
    cairo_fill_preserve(cr);

    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.16);
    cairo_set_line_width(cr, borderWidth);
    cairo_stroke(cr);

    const double textX = (surfW - tw) * 0.5;
    const double textY = (surfH - th) * 0.5;
    drawTextWithShadow(cr, drawLayout, textX, textY, shadowOffset, 1.0, 1.0, 1.0, 0.90);

    pango_font_description_free(fontDesc);
    g_object_unref(drawLayout);
    cairo_destroy(cr);
    cairo_surface_flush(surf);

    SP<Render::ITexture> tex = g_pHyprRenderer->createTexture(surf);
    cairo_surface_destroy(surf);

    m_floorBadgeCache.emplace(cacheKey, tex);
    return tex;
}

SP<Render::ITexture> CWorkspaceLabels::getLabelTexture(const std::vector<PHLWINDOW>& windows, float maxWidth, float monitorScale) {
    if (windows.empty())
        return nullptr;

    const float scale    = std::max(0.5F, monitorScale);
    auto&       resolver = CAppResolver::instance();

    std::vector<SAppEntry>                  entries;
    std::unordered_map<std::string, size_t> indexByKey;

    for (const auto& win : windows) {
        if (!win)
            continue;

        const auto& appID        = win->metadata().appID();
        const auto& initialAppID = win->metadata().initialAppID();
        const auto  rawKey       = !appID.empty() ? appID : (!initialAppID.empty() ? initialAppID : win->metadata().title());
        if (rawKey.empty())
            continue;

        const auto key = toLower(rawKey);
        if (auto it = indexByKey.find(key); it != indexByKey.end()) {
            entries[it->second].count++;
            continue;
        }

        const auto appInfo  = resolver.resolveApp(appID, initialAppID);
        const auto iconPath = resolver.resolveIconPath(appInfo.icon);

        indexByKey.emplace(key, entries.size());
        entries.push_back(SAppEntry{
            .key         = key,
            .displayName = appInfo.name.empty() ? rawKey : appInfo.name,
            .iconPath    = iconPath,
            .count       = 1,
        });
    }

    if (entries.empty())
        return nullptr;

    const int maxWidthPx = std::max(120, static_cast<int>(std::floor(maxWidth)));
    // Bucket width by 16px to avoid rebuilding textures on minor animation jitter
    const int widthBucket = (maxWidthPx / 16) * 16;

    std::string cacheKey = std::to_string(widthBucket) + "@" + std::to_string(static_cast<int>(std::round(scale * 100.F))) + "|";
    for (const auto& entry : entries) {
        cacheKey += entry.key;
        cacheKey += ':';
        cacheKey += std::to_string(entry.count);
        cacheKey += ';';
    }

    if (auto it = m_textureCache.find(cacheKey); it != m_textureCache.end())
        return it->second;

    const int    iconSize     = std::max(21, static_cast<int>(std::round(30.0 * scale)));
    const int    iconTextGap  = std::max(6, static_cast<int>(std::round(9.0 * scale)));
    const int    sepPad       = std::max(9, static_cast<int>(std::round(13.5 * scale)));
    const int    pad          = std::max(3, static_cast<int>(std::round(4.5 * scale)));
    const double shadowOffset = std::max(1.0, std::round(1.5 * scale));
    const double fontSizePx   = 23.25 * scale;

    // Measurement context
    cairo_surface_t* measureSurf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t*         measureCr   = cairo_create(measureSurf);
    PangoLayout*     layout      = pango_cairo_create_layout(measureCr);

    PangoFontDescription* fontDesc = pango_font_description_from_string("Sans");
    pango_font_description_set_weight(fontDesc, PANGO_WEIGHT_MEDIUM);
    pango_font_description_set_absolute_size(fontDesc, fontSizePx * PANGO_SCALE);
    pango_layout_set_font_description(layout, fontDesc);

    auto measureText = [&](const std::string& text) -> std::pair<int, int> {
        pango_layout_set_text(layout, text.c_str(), static_cast<int>(text.size()));
        int w = 0, h = 0;
        pango_layout_get_pixel_size(layout, &w, &h);
        return {w, h};
    };

    const auto [plusW, plusH]         = measureText("+");
    const auto [ellipsisW, ellipsisH] = measureText("…");
    const int sepWidth                = sepPad * 2 + plusW;
    const int ellipsisSegmentWidth    = sepWidth + ellipsisW;

    std::vector<SMeasuredItem> items;
    items.reserve(entries.size());
    int contentHeight = std::max(iconSize, plusH);

    for (const auto& entry : entries) {
        std::string label = entry.displayName;
        if (entry.count > 1)
            label += " ×" + std::to_string(entry.count);

        const auto [tw, th] = measureText(label);
        auto      iconSurf  = resolver.loadIconSurface(entry.iconPath, iconSize);
        const int itemW     = (iconSurf ? iconSize + iconTextGap : 0) + tw;
        contentHeight       = std::max(contentHeight, th);

        items.push_back(SMeasuredItem{
            .icon       = std::move(iconSurf),
            .text       = std::move(label),
            .textWidth  = tw,
            .textHeight = th,
            .totalWidth = itemW,
        });
    }

    // Fit items within maxWidthPx
    const int shadowPad       = static_cast<int>(std::ceil(shadowOffset));
    const int maxContentWidth = std::max(1, maxWidthPx - pad * 2 - shadowPad);
    size_t    visibleCount    = 0;
    int       usedWidth       = 0;
    bool      truncated       = false;
    int       item0MaxTextPx  = -1;

    for (size_t i = 0; i < items.size(); ++i) {
        const int  needed             = (i > 0 ? sepWidth : 0) + items[i].totalWidth;
        const bool hasMore            = (i + 1 < items.size());
        const int  reserveForEllipsis = hasMore ? ellipsisSegmentWidth : 0;

        if (i > 0 && usedWidth + needed + reserveForEllipsis > maxContentWidth) {
            truncated = true;
            break;
        }

        usedWidth += needed;
        visibleCount++;
    }

    if (visibleCount == 1) {
        const int iconW  = items[0].icon ? (iconSize + iconTextGap) : 0;
        const int budget = maxContentWidth - (truncated ? ellipsisSegmentWidth : 0);
        if (items[0].totalWidth > budget) {
            if (truncated && budget - iconW < ellipsisW) {
                truncated      = false;
                item0MaxTextPx = std::max(1, maxContentWidth - iconW);
            } else {
                item0MaxTextPx = std::max(1, budget - iconW);
            }

            pango_layout_set_width(layout, item0MaxTextPx * PANGO_SCALE);
            pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
            const auto [ew, eh] = measureText(items[0].text);
            pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
            pango_layout_set_width(layout, -1);

            items[0].textWidth  = std::min(ew, item0MaxTextPx);
            items[0].textHeight = eh;
            items[0].totalWidth = iconW + items[0].textWidth;
            contentHeight       = std::max(contentHeight, eh);
            usedWidth           = items[0].totalWidth;
        }
    }

    if (truncated)
        usedWidth += ellipsisSegmentWidth;

    const int surfW = std::min(maxWidthPx, usedWidth + pad * 2 + shadowPad);
    const int surfH = contentHeight + pad * 2 + shadowPad;

    g_object_unref(layout);
    cairo_destroy(measureCr);
    cairo_surface_destroy(measureSurf);

    // Render final ARGB32 transparent surface
    cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, surfW, surfH);
    cairo_t*         cr   = cairo_create(surf);

    PangoLayout* drawLayout = pango_cairo_create_layout(cr);
    pango_layout_set_font_description(drawLayout, fontDesc);

    double x = pad;
    for (size_t i = 0; i < visibleCount; ++i) {
        if (i > 0) {
            x += sepPad;
            pango_layout_set_text(drawLayout, "+", 1);
            const double py = pad + (contentHeight - plusH) * 0.5;
            drawTextWithShadow(cr, drawLayout, x, py, shadowOffset, 1.0, 1.0, 1.0, 0.55);
            x += plusW + sepPad;
        }

        const auto& item = items[i];
        if (item.icon) {
            const double iy = pad + (contentHeight - iconSize) * 0.5;
            cairo_save(cr);
            cairo_set_source_surface(cr, item.icon.get(), std::round(x), std::round(iy));
            cairo_paint(cr);
            cairo_restore(cr);
            x += iconSize + iconTextGap;
        }

        if (i == 0 && item0MaxTextPx > 0) {
            pango_layout_set_width(drawLayout, item0MaxTextPx * PANGO_SCALE);
            pango_layout_set_ellipsize(drawLayout, PANGO_ELLIPSIZE_END);
        }

        pango_layout_set_text(drawLayout, item.text.c_str(), static_cast<int>(item.text.size()));
        const double ty = pad + (contentHeight - item.textHeight) * 0.5;
        drawTextWithShadow(cr, drawLayout, x, ty, shadowOffset, 1.0, 1.0, 1.0, 0.96);

        if (i == 0 && item0MaxTextPx > 0) {
            pango_layout_set_ellipsize(drawLayout, PANGO_ELLIPSIZE_NONE);
            pango_layout_set_width(drawLayout, -1);
        }

        x += item.textWidth;
    }

    if (truncated) {
        x += sepPad;
        pango_layout_set_text(drawLayout, "+", 1);
        const double py = pad + (contentHeight - plusH) * 0.5;
        drawTextWithShadow(cr, drawLayout, x, py, shadowOffset, 1.0, 1.0, 1.0, 0.55);
        x += plusW + sepPad;

        pango_layout_set_text(drawLayout, "…", -1);
        const double ey = pad + (contentHeight - ellipsisH) * 0.5;
        drawTextWithShadow(cr, drawLayout, x, ey, shadowOffset, 1.0, 1.0, 1.0, 0.8);
    }

    pango_font_description_free(fontDesc);
    g_object_unref(drawLayout);
    cairo_destroy(cr);
    cairo_surface_flush(surf);

    SP<Render::ITexture> tex = g_pHyprRenderer->createTexture(surf);
    cairo_surface_destroy(surf);

    m_textureCache.emplace(cacheKey, tex);
    return tex;
}

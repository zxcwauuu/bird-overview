#include "WorkspaceLabels.hpp"
#include "WorkspaceLabelsCore.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <numbers>
#include <sstream>
#include <string_view>
#include <sys/eventfd.h>
#include <unistd.h>
#include <unordered_set>
#include <utility>

#include <cairo/cairo.h>
#include <pango/pangocairo.h>
#include <librsvg/rsvg.h>
#include <wayland-server.h>

#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowMetadata.hpp>
#include <hyprland/src/render/Renderer.hpp>

namespace fs = std::filesystem;

namespace {

constexpr size_t kIconPathCacheMaxEntries    = 1024;
constexpr size_t kIconPathCacheMaxBytes      = 1 * 1024 * 1024;
constexpr size_t kIconSurfaceCacheMaxEntries = 512;
constexpr size_t kIconSurfaceCacheMaxBytes   = 8 * 1024 * 1024;
constexpr size_t kMaxDesktopIndexEntries     = 8192;
constexpr size_t kMaxIconIndexEntries        = 32768;
constexpr size_t kMaxVerifiedAbsIcons        = 4096;

struct SDesktopAppInfo {
    std::string name;
    std::string icon;
    bool        noDisplay = false;
};

struct SIconCandidate {
    std::string path;
    int64_t     score = 0;
};

struct SIndexConfig {
    std::string           home;
    std::string           dataHome;
    std::vector<fs::path> systemDataDirs;
    std::string           configDir;
};

struct SResolverIndex {
    std::unordered_map<std::string, SDesktopAppInfo> byWMClass;
    std::unordered_map<std::string, SDesktopAppInfo> byDesktopId;
    std::unordered_map<std::string, SDesktopAppInfo> byExecBase;
    std::unordered_map<std::string, SIconCandidate>  iconByName;
    std::unordered_map<std::string, SIconCandidate>  iconByLowerName;
    std::unordered_set<std::string>                  verifiedAbsIcons;
};

using TCairoSurfacePtr = std::shared_ptr<cairo_surface_t>;

struct SAppEntry {
    std::string      key;
    std::string      displayName;
    TCairoSurfacePtr iconSurface;
    int              count = 1;
};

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

void insertBest(std::unordered_map<std::string, SDesktopAppInfo>& map, const std::string& key, const SDesktopAppInfo& info, size_t maxEntries) {
    if (key.empty())
        return;
    auto it = map.find(key);
    if (it != map.end()) {
        if (infoScore(info) > infoScore(it->second))
            it->second = info;
        return;
    }
    if (map.size() < maxEntries)
        map.emplace(key, info);
}

void insertBestIcon(std::unordered_map<std::string, SIconCandidate>& map, const std::string& key, const std::string& path, int64_t score, size_t maxEntries) {
    if (key.empty())
        return;
    auto it = map.find(key);
    if (it != map.end()) {
        if (score > it->second.score)
            it->second = SIconCandidate{.path = path, .score = score};
        return;
    }
    if (map.size() < maxEntries)
        map.emplace(key, SIconCandidate{.path = path, .score = score});
}

SIndexConfig captureIndexConfig() {
    const auto home = homeDir();
    return SIndexConfig{
        .home           = home,
        .dataHome       = xdgDataHome(),
        .systemDataDirs = xdgSystemDataDirs(),
        .configDir      = envOr("XDG_CONFIG_HOME", home.empty() ? "" : home + "/.config"),
    };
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

SDecodedIcon surfaceToDecodedIcon(cairo_surface_t* surf, int width, int height) {
    SDecodedIcon out;
    if (!surf || width <= 0 || height <= 0 || cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS)
        return out;

    cairo_surface_flush(surf);
    const unsigned char* data   = cairo_image_surface_get_data(surf);
    const int            stride = cairo_image_surface_get_stride(surf);
    if (!data || stride <= 0)
        return out;

    const size_t byteCount = static_cast<size_t>(stride) * static_cast<size_t>(height);
    out.width              = width;
    out.height             = height;
    out.stride             = stride;
    out.pixels.assign(data, data + byteCount);
    out.ok = true;
    return out;
}

SDecodedIcon decodeSvgToBuffer(const std::string& path, int sizePx) {
    GError*     error  = nullptr;
    RsvgHandle* handle = rsvg_handle_new_from_file(path.c_str(), &error);
    if (!handle) {
        if (error)
            g_error_free(error);
        return {};
    }

    cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, sizePx, sizePx);
    cairo_t*         cr   = cairo_create(surf);

    RsvgRectangle  viewport{0.0, 0.0, static_cast<double>(sizePx), static_cast<double>(sizePx)};
    const gboolean ok = rsvg_handle_render_document(handle, cr, &viewport, &error);
    if (error)
        g_error_free(error);

    cairo_destroy(cr);
    g_object_unref(handle);

    SDecodedIcon decoded;
    if (ok)
        decoded = surfaceToDecodedIcon(surf, sizePx, sizePx);

    cairo_surface_destroy(surf);
    return decoded;
}

SDecodedIcon decodePngToBuffer(const std::string& path, int sizePx) {
    cairo_surface_t* raw = cairo_image_surface_create_from_png(path.c_str());
    if (!raw || cairo_surface_status(raw) != CAIRO_STATUS_SUCCESS) {
        if (raw)
            cairo_surface_destroy(raw);
        return {};
    }

    const int w = cairo_image_surface_get_width(raw);
    const int h = cairo_image_surface_get_height(raw);
    if (w <= 0 || h <= 0) {
        cairo_surface_destroy(raw);
        return {};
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

    SDecodedIcon decoded = surfaceToDecodedIcon(surf, sizePx, sizePx);
    cairo_surface_destroy(surf);
    return decoded;
}

SDecodedIcon decodeIconToBuffer(const std::string& path, int sizePx) {
    if (path.empty() || sizePx <= 0)
        return {};

    const auto ext = toLower(fs::path(path).extension().string());
    if (ext == ".svg")
        return decodeSvgToBuffer(path, sizePx);
    if (ext == ".png")
        return decodePngToBuffer(path, sizePx);
    return {};
}

class CAppResolver {
  public:
    using TCore = CWorkspaceLabelsCore<SResolverIndex>;

    static CAppResolver& instance() {
        static CAppResolver inst;
        return inst;
    }

    CAppResolver()
        : m_core(
              [this](uint64_t targetGen, const TCore::TShouldAbortFn& shouldAbort) {
                  SIndexConfig cfg;
                  {
                      std::lock_guard<std::mutex> lock(m_cfgMutex);
                      cfg = m_pendingConfig;
                  }
                  return std::make_shared<const SResolverIndex>(buildIndex(cfg, targetGen, shouldAbort));
              },
              [](const std::string& path, int sizePx) { return decodeIconToBuffer(path, sizePx); }) {}

    ~CAppResolver() {
        shutdown();
    }

    // Must be called strictly on the render thread.
    // Lazily starts background indexing, drains decoded icons, and syncs render-thread caches.
    uint64_t syncRenderCaches() {
        if (m_core.isDirty()) {
            auto cfg = captureIndexConfig();
            {
                std::lock_guard<std::mutex> lock(m_cfgMutex);
                m_pendingConfig = std::move(cfg);
            }
        }

        auto sync = m_core.syncRenderCaches();
        if (sync.clearCaches) {
            m_iconPathCache.clear();
            m_iconSurfaceCache.clear();
        }
        if (sync.indexChanged)
            m_cachedIndex = std::move(sync.index);

        for (const auto& decoded : sync.readyIcons)
            storeDecodedIcon(decoded);

        return sync.generation;
    }

    // Must be called strictly on the render thread after syncRenderCaches().
    SDesktopAppInfo resolveApp(const std::string& appID, const std::string& initialAppID) const {
        const std::string fallback = !appID.empty() ? appID : initialAppID;
        if (!m_cachedIndex)
            return SDesktopAppInfo{.name = fallback, .icon = ""};

        const auto& idx = *m_cachedIndex;

        auto tryLookup = [&](const std::string& id) -> const SDesktopAppInfo* {
            if (id.empty())
                return nullptr;

            std::string low = toLower(id);
            if (low.size() > 8 && low.ends_with(".desktop"))
                low.resize(low.size() - 8);

            if (auto it = idx.byWMClass.find(low); it != idx.byWMClass.end())
                return &it->second;
            if (auto it = idx.byDesktopId.find(low); it != idx.byDesktopId.end())
                return &it->second;
            if (auto it = idx.byExecBase.find(low); it != idx.byExecBase.end())
                return &it->second;

            // Reverse-DNS last segment (e.g. org.mozilla.firefox -> firefox)
            const auto dot = low.rfind('.');
            if (dot != std::string::npos && dot + 1 < low.size()) {
                const auto tail = low.substr(dot + 1);
                if (auto it = idx.byWMClass.find(tail); it != idx.byWMClass.end())
                    return &it->second;
                if (auto it = idx.byDesktopId.find(tail); it != idx.byDesktopId.end())
                    return &it->second;
                if (auto it = idx.byExecBase.find(tail); it != idx.byExecBase.end())
                    return &it->second;
            }
            return nullptr;
        };

        if (const auto* info = tryLookup(appID))
            return *info;
        if (const auto* info = tryLookup(initialAppID))
            return *info;

        return SDesktopAppInfo{.name = fallback, .icon = toLower(fallback)};
    }

    // Must be called strictly on the render thread after syncRenderCaches().
    std::string resolveIconPath(const std::string& iconName) {
        if (iconName.empty() || !m_cachedIndex)
            return {};

        if (const auto* cached = m_iconPathCache.find(iconName))
            return *cached;

        std::string resolved = findIconPathInIndex(*m_cachedIndex, iconName);
        if (resolved.empty()) {
            const auto stripped = stripKnownIconExt(iconName);
            if (stripped != iconName)
                resolved = findIconPathInIndex(*m_cachedIndex, stripped);
        }
        if (resolved.empty()) {
            const auto low = toLower(stripKnownIconExt(iconName));
            if (low != iconName)
                resolved = findIconPathInIndex(*m_cachedIndex, low);
            if (resolved.empty()) {
                if (auto it = m_cachedIndex->iconByLowerName.find(low); it != m_cachedIndex->iconByLowerName.end())
                    resolved = it->second.path;
            }
        }

        const size_t entryBytes = iconName.size() + resolved.size() + 64;
        m_iconPathCache.put(iconName, resolved, entryBytes);
        return resolved;
    }

    // Must be called strictly on the render thread.
    // Returns cached icon surface (or nullptr if negative-cached or pending decode).
    TCairoSurfacePtr requestIconSurface(const std::string& iconPath, int sizePx) {
        if (iconPath.empty() || sizePx <= 0)
            return nullptr;

        const std::string cacheKey = TCore::iconCacheKey(iconPath, sizePx);
        if (const auto* cached = m_iconSurfaceCache.find(cacheKey))
            return *cached;

        m_core.enqueueIconDecode(iconPath, sizePx);
        return nullptr;
    }

    void attachEventLoop(std::function<void()> onAssetsUpdated) {
        m_core.resetForRestart();

        wl_event_loop* loop = (g_pCompositor && g_pCompositor->m_wlEventLoop) ? g_pCompositor->m_wlEventLoop : nullptr;

        if (!onAssetsUpdated || !loop) {
            detachEventSource();
            m_onAssetsUpdated = nullptr;
            if (!m_core.isWorkerRunning()) {
                m_core.setOnAssetsReady(nullptr);
                const int fd = m_notifyFd.exchange(-1, std::memory_order_acq_rel);
                if (fd >= 0)
                    ::close(fd);
            }
            return;
        }

        // Same loop already attached: update callback in-place to avoid replacing the fd
        // while the background worker might be running.
        if (m_eventSource && m_attachedLoop == loop && m_notifyFd.load(std::memory_order_acquire) >= 0) {
            m_onAssetsUpdated = std::move(onAssetsUpdated);
            return;
        }

        detachEventSource();
        m_onAssetsUpdated = std::move(onAssetsUpdated);

        int  fd        = m_notifyFd.load(std::memory_order_acquire);
        bool createdFd = false;
        if (fd < 0) {
            fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
            if (fd < 0) {
                m_onAssetsUpdated = nullptr;
                return;
            }
            createdFd = true;
        }

        wl_event_source* src = wl_event_loop_add_fd(loop, fd, WL_EVENT_READABLE, &CAppResolver::onEventFdReadable, this);
        if (!src) {
            if (createdFd)
                ::close(fd);
            m_onAssetsUpdated = nullptr;
            return;
        }

        if (createdFd)
            m_notifyFd.store(fd, std::memory_order_release);

        m_eventSource  = src;
        m_attachedLoop = loop;
        m_core.setOnAssetsReady([this] { signalEventFd(); });
    }

    void clearCache() {
        m_core.clearCache();
    }

    bool consumeIndexUpdated() {
        return m_core.consumeAssetsUpdated();
    }

    uint64_t indexGeneration() const {
        return m_core.indexGeneration();
    }

    void shutdown() {
        detachEventSource();
        m_onAssetsUpdated = nullptr;
        m_core.shutdown();
        m_core.setOnAssetsReady(nullptr);
        const int fd = m_notifyFd.exchange(-1, std::memory_order_acq_rel);
        if (fd >= 0)
            ::close(fd);
        m_iconSurfaceCache.clear();
        m_iconPathCache.clear();
        m_cachedIndex.reset();
    }

  private:
    std::mutex            m_cfgMutex;
    SIndexConfig          m_pendingConfig;
    TCore                 m_core;
    std::atomic<int>      m_notifyFd{-1};
    wl_event_loop*        m_attachedLoop = nullptr;
    wl_event_source*      m_eventSource  = nullptr;
    std::function<void()> m_onAssetsUpdated;

    void detachEventSource() {
        if (m_eventSource) {
            if (g_pCompositor && g_pCompositor->m_wlEventLoop == m_attachedLoop)
                wl_event_source_remove(m_eventSource);
            m_eventSource  = nullptr;
            m_attachedLoop = nullptr;
        }
    }

    void signalEventFd() const {
        const int fd = m_notifyFd.load(std::memory_order_acquire);
        if (fd < 0)
            return;

        const uint64_t one = 1;
        while (true) {
            const ssize_t rc = ::write(fd, &one, sizeof(one));
            if (rc == static_cast<ssize_t>(sizeof(one)))
                return;
            if (rc < 0 && errno == EINTR)
                continue;
            return;
        }
    }

    static int onEventFdReadable(int fd, uint32_t /*mask*/, void* data) {
        uint64_t count = 0;
        while (true) {
            const ssize_t rc = ::read(fd, &count, sizeof(count));
            if (rc > 0)
                continue;
            if (rc < 0 && errno == EINTR)
                continue;
            break;
        }

        auto* self = static_cast<CAppResolver*>(data);
        if (!self)
            return 0;

        auto cb = self->m_onAssetsUpdated;
        if (!cb)
            return 0;

        if (!self->consumeIndexUpdated())
            return 0;

        try {
            cb();
        } catch (...) {
        }
        return 0;
    }

    // Render-thread-only caches (ensures Cairo surfaces are created/destroyed only on render thread).
    std::shared_ptr<const SResolverIndex>    m_cachedIndex;
    CLruCache<std::string, std::string>      m_iconPathCache{kIconPathCacheMaxEntries, kIconPathCacheMaxBytes};
    CLruCache<std::string, TCairoSurfacePtr> m_iconSurfaceCache{kIconSurfaceCacheMaxEntries, kIconSurfaceCacheMaxBytes};

    void storeDecodedIcon(const SDecodedIcon& decoded) {
        if (!decoded.ok || decoded.width <= 0 || decoded.height <= 0 || decoded.stride <= 0 ||
            decoded.pixels.size() < static_cast<size_t>(decoded.stride) * static_cast<size_t>(decoded.height)) {
            m_iconSurfaceCache.put(decoded.key, nullptr, decoded.key.size() + 64);
            return;
        }

        cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, decoded.width, decoded.height);
        if (!surf || cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
            if (surf)
                cairo_surface_destroy(surf);
            m_iconSurfaceCache.put(decoded.key, nullptr, decoded.key.size() + 64);
            return;
        }

        unsigned char* dst       = cairo_image_surface_get_data(surf);
        const int      dstStride = cairo_image_surface_get_stride(surf);
        if (!dst || dstStride <= 0) {
            cairo_surface_destroy(surf);
            m_iconSurfaceCache.put(decoded.key, nullptr, decoded.key.size() + 64);
            return;
        }

        const int copyBytes = std::min(dstStride, decoded.stride);
        for (int y = 0; y < decoded.height; ++y) {
            std::memcpy(dst + static_cast<size_t>(y) * static_cast<size_t>(dstStride),
                        decoded.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(decoded.stride),
                        static_cast<size_t>(copyBytes));
        }
        cairo_surface_mark_dirty(surf);

        const size_t entryBytes = static_cast<size_t>(dstStride) * static_cast<size_t>(decoded.height);
        m_iconSurfaceCache.put(decoded.key, TCairoSurfacePtr(surf, cairo_surface_destroy), entryBytes);
    }

    SResolverIndex buildIndex(const SIndexConfig& cfg, const uint64_t /*targetGen*/, const TCore::TShouldAbortFn& shouldAbort) const {
        SResolverIndex index;

        buildDesktopIndex(index, cfg, shouldAbort);
        if (shouldAbort())
            return index;

        std::vector<fs::path> iconThemeDirs;
        std::vector<fs::path> pixmapDirs;
        collectIconThemes(cfg, iconThemeDirs, pixmapDirs, shouldAbort);
        if (shouldAbort())
            return index;

        buildIconIndex(index, iconThemeDirs, pixmapDirs, shouldAbort);
        return index;
    }

    void buildDesktopIndex(SResolverIndex& index, const SIndexConfig& cfg, const TCore::TShouldAbortFn& shouldAbort) const {
        std::vector<fs::path> appDirs;

        if (!cfg.dataHome.empty())
            addUniquePath(appDirs, fs::path(cfg.dataHome) / "applications");

        if (!cfg.home.empty())
            addUniquePath(appDirs, fs::path(cfg.home) / ".local/share/flatpak/exports/share/applications");

        for (const auto& dir : cfg.systemDataDirs)
            addUniquePath(appDirs, dir / "applications");

        addUniquePath(appDirs, "/usr/local/share/applications");
        addUniquePath(appDirs, "/usr/share/applications");
        addUniquePath(appDirs, "/var/lib/flatpak/exports/share/applications");

        for (const auto& dir : appDirs) {
            if (shouldAbort())
                return;

            std::error_code dirEc;
            if (!fs::exists(dir, dirEc) || !fs::is_directory(dir, dirEc))
                continue;

            std::error_code iterEc;
            for (auto it = fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, iterEc);
                 !iterEc && it != fs::recursive_directory_iterator(); it.increment(iterEc)) {
                if (shouldAbort())
                    return;

                std::error_code fileEc;
                if (!it->is_regular_file(fileEc))
                    continue;
                if (it->path().extension() != ".desktop")
                    continue;

                parseDesktopFile(index, it->path());
            }
        }
    }

    void parseDesktopFile(SResolverIndex& index, const fs::path& filePath) const {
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

        if (!icon.empty() && icon.front() == '/' && index.verifiedAbsIcons.size() < kMaxVerifiedAbsIcons) {
            std::error_code ec;
            if (fs::is_regular_file(icon, ec))
                index.verifiedAbsIcons.insert(icon);
        }

        const SDesktopAppInfo info{.name = name, .icon = icon, .noDisplay = noDisplay};
        const auto            stem = toLower(filePath.stem().string());
        insertBest(index.byDesktopId, stem, info, kMaxDesktopIndexEntries);
        insertBest(index.byWMClass, toLower(wmClass), info, kMaxDesktopIndexEntries);
        insertBest(index.byExecBase, extractExecBasename(execLine), info, kMaxDesktopIndexEntries);
    }

    std::vector<std::string> readConfiguredIconThemes(const SIndexConfig& cfg) const {
        std::vector<std::string> themes;
        if (cfg.configDir.empty())
            return themes;

        auto readIniKey = [&](const char* relPath, const char* section, const char* keyName) {
            std::ifstream in(fs::path(cfg.configDir) / relPath);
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

    std::vector<std::string> readThemeInherits(const fs::path& themeDir) const {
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

    void collectIconThemes(const SIndexConfig& cfg, std::vector<fs::path>& iconThemeDirs, std::vector<fs::path>& pixmapDirs, const TCore::TShouldAbortFn& shouldAbort) const {
        std::vector<fs::path> iconRoots;

        if (!cfg.home.empty())
            addUniquePath(iconRoots, fs::path(cfg.home) / ".icons");
        if (!cfg.dataHome.empty()) {
            addUniquePath(iconRoots, fs::path(cfg.dataHome) / "icons");
            addUniquePath(pixmapDirs, fs::path(cfg.dataHome) / "pixmaps");
        }
        if (!cfg.home.empty()) {
            addUniquePath(iconRoots, fs::path(cfg.home) / ".local/share/icons");
            addUniquePath(iconRoots, fs::path(cfg.home) / ".local/share/flatpak/exports/share/icons");
        }

        // $XDG_DATA_DIRS (NixOS profiles, custom prefixes, ...).
        for (const auto& dir : cfg.systemDataDirs) {
            addUniquePath(iconRoots, dir / "icons");
            addUniquePath(pixmapDirs, dir / "pixmaps");
        }

        addUniquePath(iconRoots, "/usr/local/share/icons");
        addUniquePath(iconRoots, "/usr/share/icons");
        addUniquePath(iconRoots, "/var/lib/flatpak/exports/share/icons");
        addUniquePath(pixmapDirs, "/usr/local/share/pixmaps");
        addUniquePath(pixmapDirs, "/usr/share/pixmaps");

        std::vector<std::string> queue = readConfiguredIconThemes(cfg);
        queue.emplace_back("breeze-dark");
        queue.emplace_back("breeze");
        queue.emplace_back("Adwaita");
        queue.emplace_back("hicolor");

        std::unordered_set<std::string> visited;

        for (size_t i = 0; i < queue.size(); ++i) {
            if (shouldAbort())
                return;

            const auto themeName = queue[i];
            if (themeName.empty() || !visited.insert(themeName).second)
                continue;

            for (const auto& root : iconRoots) {
                if (shouldAbort())
                    return;

                std::error_code ec;
                const auto      dir = root / themeName;
                if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec))
                    continue;

                addUniquePath(iconThemeDirs, dir);
                for (const auto& parent : readThemeInherits(dir)) {
                    if (!visited.contains(parent))
                        queue.push_back(parent);
                }
            }
        }
    }

    static std::string findIconPathInIndex(const SResolverIndex& index, const std::string& iconName) {
        if (iconName.empty())
            return {};

        if (iconName.front() == '/')
            return index.verifiedAbsIcons.contains(iconName) ? iconName : std::string{};

        if (auto it = index.iconByName.find(iconName); it != index.iconByName.end())
            return it->second.path;

        return {};
    }

    void buildIconIndex(SResolverIndex& index, const std::vector<fs::path>& iconThemeDirs, const std::vector<fs::path>& pixmapDirs, const TCore::TShouldAbortFn& shouldAbort) const {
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

        auto indexFlatDir = [&](const fs::path& dir, size_t themeOrder, size_t subOrder, bool allowNoExt) {
            if (shouldAbort())
                return;

            std::error_code dirEc;
            if (!fs::is_directory(dir, dirEc))
                return;

            std::error_code iterEc;
            for (auto it = fs::directory_iterator(dir, fs::directory_options::skip_permission_denied, iterEc);
                 !iterEc && it != fs::directory_iterator(); it.increment(iterEc)) {
                if (shouldAbort())
                    return;

                std::error_code fileEc;
                if (!it->is_regular_file(fileEc))
                    continue;

                const auto ext = toLower(it->path().extension().string());
                int64_t    extScore = 0;
                if (ext == ".svg")
                    extScore = 3;
                else if (ext == ".png")
                    extScore = 2;
                else if (allowNoExt && ext.empty())
                    extScore = 1;
                else
                    continue;

                const auto    fullPath   = it->path().string();
                const auto    exactStem  = it->path().stem().string();
                const auto    lowerStem  = toLower(exactStem);
                const int64_t exactScore = (1000000LL - static_cast<int64_t>(themeOrder)) * 100000LL +
                                           (1000LL - static_cast<int64_t>(subOrder)) * 10LL + extScore;
                const int64_t lowerScore = static_cast<int64_t>(iconCandidateScore(it->path(), themeOrder));

                insertBestIcon(index.iconByName, exactStem, fullPath, exactScore, kMaxIconIndexEntries);
                insertBestIcon(index.iconByLowerName, lowerStem, fullPath, lowerScore, kMaxIconIndexEntries);
            }
        };

        for (size_t i = 0; i < iconThemeDirs.size(); ++i) {
            for (size_t j = 0; j < subdirs.size(); ++j) {
                if (shouldAbort())
                    return;
                indexFlatDir(iconThemeDirs[i] / subdirs[j], i, j, false);
            }
        }

        const size_t pixmapThemeOrder = iconThemeDirs.size();
        for (size_t i = 0; i < pixmapDirs.size(); ++i) {
            if (shouldAbort())
                return;
            indexFlatDir(pixmapDirs[i], pixmapThemeOrder, i, true);
        }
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

void CWorkspaceLabels::attachEventLoop(std::function<void()> onAssetsUpdated) {
    CAppResolver::instance().attachEventLoop(std::move(onAssetsUpdated));
}

void CWorkspaceLabels::clearResolverCache() {
    CAppResolver::instance().clearCache();
}

bool CWorkspaceLabels::consumeIndexUpdated() {
    return CAppResolver::instance().consumeIndexUpdated();
}

uint64_t CWorkspaceLabels::indexGeneration() {
    return CAppResolver::instance().indexGeneration();
}

void CWorkspaceLabels::shutdown() {
    CAppResolver::instance().shutdown();
}

SP<Render::ITexture> CWorkspaceLabels::getFloorBadgeTexture(int floor, float monitorScale) {
    if (floor < 1)
        return nullptr;

    const float       scale    = std::max(0.5F, monitorScale);
    const std::string text     = "F" + std::to_string(floor);
    const std::string cacheKey = text + "@" + std::to_string(static_cast<int>(std::round(scale * 100.F)));

    if (const auto* cached = m_floorBadgeCache.find(cacheKey))
        return *cached;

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

    const size_t entryBytes = tex ? static_cast<size_t>(surfW) * static_cast<size_t>(surfH) * 4 : (cacheKey.size() + 64);
    m_floorBadgeCache.put(cacheKey, tex, entryBytes);
    return tex;
}

SP<Render::ITexture> CWorkspaceLabels::getLabelTexture(const std::vector<PHLWINDOW>& windows, float maxWidth, float monitorScale) {
    if (windows.empty())
        return nullptr;

    const float    scale      = std::max(0.5F, monitorScale);
    auto&          resolver   = CAppResolver::instance();
    const uint64_t currentGen = resolver.syncRenderCaches();

    if (m_cachedIndexGen != currentGen) {
        m_textureCache.clear();
        m_cachedIndexGen = currentGen;
    }

    const int iconSize = std::max(21, static_cast<int>(std::round(30.0 * scale)));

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
        auto       iconSurf = resolver.requestIconSurface(iconPath, iconSize);

        indexByKey.emplace(key, entries.size());
        entries.push_back(SAppEntry{
            .key         = key,
            .displayName = appInfo.name.empty() ? rawKey : appInfo.name,
            .iconSurface = std::move(iconSurf),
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
        cacheKey += ':';
        cacheKey += entry.iconSurface ? '1' : '0';
        cacheKey += ';';
    }

    if (const auto* cached = m_textureCache.find(cacheKey))
        return *cached;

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
        auto      iconSurf  = entry.iconSurface;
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

    const size_t entryBytes = tex ? static_cast<size_t>(surfW) * static_cast<size_t>(surfH) * 4 : (cacheKey.size() + 64);
    m_textureCache.put(cacheKey, tex, entryBytes);
    return tex;
}

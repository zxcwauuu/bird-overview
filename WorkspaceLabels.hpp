#pragma once

#include "LruCache.hpp"
#include "globals.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <hyprland/src/desktop/DesktopTypes.hpp>
#include <hyprland/src/render/Texture.hpp>
#include <string>
#include <vector>

class CWorkspaceLabels {
  public:
    static constexpr size_t kLabelTextureCacheMaxEntries = 256;
    static constexpr size_t kLabelTextureCacheMaxBytes   = 16 * 1024 * 1024;
    static constexpr size_t kFloorBadgeCacheMaxEntries   = 64;
    static constexpr size_t kFloorBadgeCacheMaxBytes     = 1 * 1024 * 1024;

    SP<Render::ITexture> getLabelTexture(const std::vector<PHLWINDOW>& windows, float maxWidth, float monitorScale);
    SP<Render::ITexture> getFloorBadgeTexture(int floor, float monitorScale);
    void                 clear();

    static void     attachEventLoop(std::function<void()> onAssetsUpdated);
    static void     clearResolverCache();
    static bool     consumeIndexUpdated();
    static uint64_t indexGeneration();
    static void     shutdown();

  private:
    uint64_t                                m_cachedIndexGen = 0;
    CLruCache<std::string, SP<Render::ITexture>> m_textureCache{kLabelTextureCacheMaxEntries, kLabelTextureCacheMaxBytes};
    CLruCache<std::string, SP<Render::ITexture>> m_floorBadgeCache{kFloorBadgeCacheMaxEntries, kFloorBadgeCacheMaxBytes};
};

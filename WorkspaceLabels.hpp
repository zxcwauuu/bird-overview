#pragma once

#include "globals.hpp"
#include <hyprland/src/desktop/DesktopTypes.hpp>
#include <hyprland/src/render/Texture.hpp>
#include <string>
#include <unordered_map>
#include <vector>

class CWorkspaceLabels {
  public:
    SP<Render::ITexture> getLabelTexture(const std::vector<PHLWINDOW>& windows, float maxWidth, float monitorScale);
    SP<Render::ITexture> getFloorBadgeTexture(int floor, float monitorScale);
    void                 clear();
    static void          clearResolverCache();

  private:
    std::unordered_map<std::string, SP<Render::ITexture>> m_textureCache;
    std::unordered_map<std::string, SP<Render::ITexture>> m_floorBadgeCache;
};

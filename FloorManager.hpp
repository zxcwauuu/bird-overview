#pragma once

#include <cstdint>
#include <string>

#include <hyprland/src/desktop/DesktopTypes.hpp>
#include <hyprland/src/plugins/PluginAPI.hpp>

namespace ScrollOverview::Floors {

struct SFloorCoord {
    int floor = 1;
    int slot  = 1;
};

void            init();
void            shutdown();

SFloorCoord     coordForWorkspace(const PHLWORKSPACE& ws, int stride);
int64_t         workspaceIdFor(int floor, int slot, int stride);
int             rememberedSlot(PHLMONITOR monitor, int floor, int stride);
void            rememberWorkspace(const PHLWORKSPACE& ws);

SDispatchResult dispatchFloor(std::string arg);
SDispatchResult dispatchMoveToFloor(std::string arg);
SDispatchResult dispatchWorkspace(std::string arg);
SDispatchResult dispatchMoveToWorkspace(std::string arg);

}

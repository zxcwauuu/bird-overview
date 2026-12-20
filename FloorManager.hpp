#pragma once

#include "FloorMath.hpp"

#include <string>

#include <hyprland/src/desktop/DesktopTypes.hpp>
#include <hyprland/src/plugins/PluginAPI.hpp>

namespace ScrollOverview::Floors {

void            init();
void            shutdown();

SFloorCoord     coordForWorkspace(const PHLWORKSPACE& ws, int stride);
int             rememberedSlot(PHLMONITOR monitor, int floor, int stride);
void            rememberWorkspace(const PHLWORKSPACE& ws);

SDispatchResult dispatchFloor(std::string arg);
SDispatchResult dispatchMoveToFloor(std::string arg);
SDispatchResult dispatchWorkspace(std::string arg);
SDispatchResult dispatchMoveToWorkspace(std::string arg);

}

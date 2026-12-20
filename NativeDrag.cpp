#include "NativeDrag.hpp"
#include "HyprlandCompat.hpp"

void finishNativeDragAdoption(Layout::Supplementary::CDragStateController* dragController) {
    ScrollOverview::Compat::clearNativeDragMode(dragController);
}

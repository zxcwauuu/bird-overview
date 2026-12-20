#include "IOverview.hpp"
#include "OverviewSessions.hpp"

#include <algorithm>

#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/output/Monitor.hpp>

static ScrollOverview::Sessions::COverviewSessionRegistry<SP<IOverview>, WP<IOverview>> g_sessions;

const std::vector<SP<IOverview>>& scrollOverviews() {
    return g_sessions.overviews();
}

SP<IOverview> scrollOverviewForMonitor(PHLMONITOR monitor) {
    if (!monitor)
        return {};

    const auto& overviews = g_sessions.overviews();
    const auto  IT        = std::ranges::find_if(overviews, [&monitor](const auto& overview) {
        return overview && overview->pMonitor.lock() == monitor;
    });
    return IT == overviews.end() ? SP<IOverview>{} : *IT;
}

SP<IOverview> scrollOverviewAt(const Vector2D& point) {
    const auto& overviews = g_sessions.overviews();
    const auto  IT        = std::ranges::find_if(overviews, [&point](const auto& overview) {
        const auto monitor = overview ? overview->pMonitor.lock() : PHLMONITOR{};
        return monitor && monitor->logicalBox().containsPoint(point);
    });
    return IT == overviews.end() ? SP<IOverview>{} : *IT;
}

SP<IOverview> activeScrollOverview() {
    if (const auto monitor = Desktop::focusState()->monitor()) {
        if (const auto overview = scrollOverviewForMonitor(monitor))
            return overview;
    }

    if (g_sessions.contains(g_pScrollOverview))
        return g_pScrollOverview;

    const auto& overviews = g_sessions.overviews();
    return overviews.empty() ? SP<IOverview>{} : overviews.front();
}

void closeAll() {
    g_sessions.closeAll([](const SP<IOverview>& overview) { overview->close(); });
}

void registerScrollOverview(const SP<IOverview>& overview) {
    if (g_sessions.registerOverview(overview))
        g_pScrollOverview = overview;
}

void unregisterScrollOverview(IOverview* overview) {
    if (!overview)
        return;

    // Destruction can report damage and re-enter the registry through hooks.
    // Keep the overview alive until both the registry and context are updated.
    const auto REMOVED = g_sessions.unregisterOverview(overview);
    if (!REMOVED)
        return;

    g_pScrollOverview = activeScrollOverview();
}

void clearScrollOverviews() {
    auto overviews = g_sessions.clearAll();
    g_pScrollOverview.reset();
    overviews.clear();
}

void markCrossMonitorDragSession(IOverview* source, const SP<IOverview>& destination) {
    g_sessions.markCrossMonitorDragSession(source, destination);
}

bool closeCrossMonitorDragSession() {
    return g_sessions.closeCrossMonitorDragSession([](const SP<IOverview>& overview) { overview->close(); });
}

void removeFromCrossMonitorDragSession(IOverview* overview) {
    g_sessions.removeFromCrossMonitorDragSession(overview);
}

void addToAltTabSession(IOverview* overview) {
    g_sessions.addToAltTabSession(overview);
}

void removeFromAltTabSession(IOverview* overview) {
    g_sessions.removeFromAltTabSession(overview);
}

bool closeAltTabSession() {
    return g_sessions.closeAltTabSession([](const SP<IOverview>& overview) {
        overview->setAltTabMode(false);
        overview->close();
    });
}

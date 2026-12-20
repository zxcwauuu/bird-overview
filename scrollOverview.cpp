#include "OverviewInternal.hpp"

CScrollOverview*             g_pointerGrabOverview = nullptr;

bool                         g_finishingAdoptedNativeDrag    = false;

std::unordered_set<uint32_t> g_topLayerPointerButtons;

PHLWINDOWREF                 g_pseudoFocusedWindow;

Time::steady_tp              g_pseudoFocusUntil = {};

std::optional<uint32_t>       g_pendingMouseAxisBindTimeMs;

static void restoreActiveWorkspaceVisibility() {
    for (const auto& monitor : State::monitorState()->monitors()) {
        if (!monitor)
            continue;

        for (const auto& workspace : {monitor->m_activeWorkspace, monitor->m_activeSpecialWorkspace}) {
            if (!workspace)
                continue;

            workspace->setVisible(true);
            workspace->m_alpha->setValueAndWarp(1.F);
            workspace->m_renderOffset->setValueAndWarp(Vector2D{});
        }

        g_pHyprRenderer->damageMonitor(monitor);
    }
}

void removeOverview(IOverview* overview_) {
    auto* overview = dynamic_cast<CScrollOverview*>(overview_);
    if (!overview || !overview->closing || !overview->closeRemovalPending)
        return;

    overview->closeRemovalPending = false;
    overview->scale->setCallbackOnEnd({});
    if (overview->closeRemovalIdle) {
        wl_event_source_remove(overview->closeRemovalIdle);
        overview->closeRemovalIdle = nullptr;
    }
    overview->releaseInputListeners();

    const auto PMONITOR = overview->pMonitor.lock();
    unregisterScrollOverview(overview);
    if (scrollOverviews().empty())
        disableScrollOverviewHooks();

    if (PMONITOR) {
        PMONITOR->recheckSolitary();
        g_pHyprRenderer->damageMonitor(PMONITOR);
    }
}

// Removing the overview destroys it, so it is done from an idle source, once
// the caller has unwound. The caller may still be using the overview: the
// animation manager calls scale's onUpdate() right after its end callback.
void CScrollOverview::scheduleCloseRemoval() {
    if (closeRemovalIdle)
        return;

    closeRemovalIdle = wl_event_loop_add_idle(
        g_pCompositor->m_wlEventLoop,
        [](void* data) {
            auto* const overview = sc<CScrollOverview*>(data);
            overview->closeRemovalIdle = nullptr;
            if (overview->closing && overview->closeRemovalPending && !overview->dragCancelledAwaitingRelease)
                removeOverview(overview);
        },
        this);
}

CScrollOverview::~CScrollOverview() {
    if (closeRemovalIdle)
        wl_event_source_remove(closeRemovalIdle);
    cancelWindowDrag();
    if (g_pointerGrabOverview == this)
        g_pointerGrabOverview = nullptr;
    transferSharedStateOwnership();
    restoreSubmapIfActive();
    if (const auto OPENGL = g_pHyprRenderer ? g_pHyprRenderer->glBackend() : WP<Render::GL::CHyprOpenGLImpl>{})
        OPENGL->makeEGLCurrent();
    if (realtimePreviewTimer) {
        wl_event_source_remove(realtimePreviewTimer);
        realtimePreviewTimer = nullptr;
    }
    if (backdropBlurFB)
        backdropBlurFB->release();
    backdropBlurFB.reset();
    workspaceLabels.clear();
    const auto MONITOR = pMonitor.lock();
    const auto WORKSPACE = MONITOR ? MONITOR->m_activeWorkspace : PHLWORKSPACE{};
    emitFullscreenVisibilityState(getOverviewFullscreenVisibilityWindow(WORKSPACE, Desktop::focusState()->window()), false);
    restoreWorkspaceAnimationOverrides();
    restoreInputConfigOverrides();
    restoreForcedSurfaceVisibility();
    restoreForcedWindowVisibility();
    restoreForcedLayerVisibility();
    images.clear(); // otherwise we get a vram leak
    if (scrollOverviews().empty()) {
        restoreActiveWorkspaceVisibility();
        Pointer::Cursor::overrideController->unsetOverride(Pointer::Cursor::CURSOR_OVERRIDE_SPECIAL_ACTION);
    }
    if (const auto MONITOR = pMonitor.lock())
        MONITOR->m_blurFBDirty = true;
}

void CScrollOverview::rebuildWorkspaceImages() {
    const auto selectedWorkspace = closeOnWindow ? closeOnWindow->m_workspace : startedOn;
    const auto selectedWindow    = closeOnWindow;
    const auto viewportWorkspace = viewportCurrentWorkspace < images.size() ? images[viewportCurrentWorkspace]->pWorkspace : startedOn;
    const auto REMOVEDWORKSPACE  = pendingRemovedWorkspace.lock();

    images.clear();
    floorRows.clear();

    for (const auto& w : State::workspaceState()->workspaces()) {
        const auto WORKSPACE = w.lock();
        if (!valid(WORKSPACE) || WORKSPACE->m_monitor != pMonitor || WORKSPACE->type() == Workspace::eWorkspaceType::SPECIAL)
            continue;

        if (WORKSPACE == REMOVEDWORKSPACE)
            continue;

        images.emplace_back(makeShared<SWorkspaceImage>(WORKSPACE));
    }

    // Named workspaces have no numeric ID. Keep them before numbered workspaces,
    // order them by their address, and compare numbered IDs numerically (2 < 10).
    std::sort(images.begin(), images.end(), [](const auto& a, const auto& b) {
        const auto AID = a->pWorkspace->numberedID();
        const auto BID = b->pWorkspace->numberedID();
        if (AID && BID)
            return *AID < *BID;
        if (AID.has_value() != BID.has_value())
            return !AID.has_value();
        return a->pWorkspace->addressableName() < b->pWorkspace->addressableName();
    });

    if (images.empty()) {
        viewportCurrentWorkspace = 0;
        closeOnWindow.reset();
        return;
    }

    const auto MONITOR = pMonitor.lock();
    const int  STRIDE  = ScrollOverview::Config::getFloorsStride(MONITOR);
    for (size_t i = 0; i < images.size(); ++i) {
        const auto coord = ScrollOverview::Floors::coordForWorkspace(images[i]->pWorkspace, STRIDE);
        images[i]->floor = coord.floor;

        if (!floorRows.empty() && floorRows.back().floor == coord.floor) {
            auto& row           = floorRows.back();
            images[i]->floorRow = sc<int>(floorRows.size() - 1);
            images[i]->floorCol = sc<int>(row.imageIndices.size());
            row.imageIndices.push_back(i);
            continue;
        }

        auto existingIt = std::ranges::find_if(floorRows, [&](const SFloorRow& r) { return r.floor == coord.floor; });
        if (existingIt != floorRows.end()) {
            const int rowIdx    = sc<int>(std::distance(floorRows.begin(), existingIt));
            images[i]->floorRow = rowIdx;
            images[i]->floorCol = sc<int>(existingIt->imageIndices.size());
            existingIt->imageIndices.push_back(i);
            continue;
        }

        floorRows.push_back(SFloorRow{.floor = coord.floor, .imageIndices = {i}, .anchorCol = 0});
        images[i]->floorRow = sc<int>(floorRows.size() - 1);
        images[i]->floorCol = 0;
    }

    const size_t activeIdx = activeWorkspaceIndex();
    for (size_t r = 0; r < floorRows.size(); ++r) {
        auto& row = floorRows[r];
        if (row.imageIndices.empty())
            continue;

        if (activeIdx < images.size() && images[activeIdx] && images[activeIdx]->floorRow == sc<int>(r)) {
            row.anchorCol = sc<size_t>(std::max(0, images[activeIdx]->floorCol));
            continue;
        }

        const int targetSlot = ScrollOverview::Floors::rememberedSlot(MONITOR, row.floor, STRIDE);
        size_t    bestCol    = 0;
        int       bestDist   = std::numeric_limits<int>::max();

        for (size_t col = 0; col < row.imageIndices.size(); ++col) {
            const auto& wsImg = images[row.imageIndices[col]];
            if (!wsImg || !wsImg->pWorkspace)
                continue;
            const auto coord = ScrollOverview::Floors::coordForWorkspace(wsImg->pWorkspace, STRIDE);
            const int  dist  = std::abs(coord.slot - targetSlot);
            if (dist < bestDist) {
                bestDist = dist;
                bestCol  = col;
                if (dist == 0)
                    break;
            }
        }

        row.anchorCol = bestCol;
    }

    viewportCurrentWorkspace = 0;
    for (size_t i = 0; i < images.size(); ++i) {
        if (images[i]->pWorkspace == viewportWorkspace) {
            viewportCurrentWorkspace = i;
            break;
        }
    }
    if (images[viewportCurrentWorkspace]->pWorkspace != viewportWorkspace) {
        for (size_t i = 0; i < images.size(); ++i) {
            if (images[i]->pWorkspace == selectedWorkspace) {
                viewportCurrentWorkspace = i;
                break;
            }
        }
    }

    closeOnWindow = selectedWindow;
}

void CScrollOverview::forceSurfaceVisibility(SP<CWLSurfaceResource> surface) {
    if (!surface)
        return;

    const auto HLSURFACE = Desktop::View::CWLSurface::fromResource(surface);
    if (!HLSURFACE)
        return;

    for (auto& entry : forcedSurfaceVisibility) {
        if (entry.surface.lock() == surface) {
            HLSURFACE->m_visibleRegion = {};
            return;
        }
    }

    forcedSurfaceVisibility.push_back({surface, HLSURFACE->m_visibleRegion});
    HLSURFACE->m_visibleRegion = {};
}

void CScrollOverview::forceWindowSurfaceVisibility(PHLWINDOW window) {
    if (!window || !window->wlSurface() || !window->wlSurface()->resource())
        return;

    window->wlSurface()->resource()->breadthfirst([this](SP<CWLSurfaceResource> surface, const Vector2D&, void*) { forceSurfaceVisibility(surface); }, nullptr);

    if (window->backend().isX11() || !window->popupHead())
        return;

    window->popupHead()->breadthfirst([this](SP<Desktop::View::CPopup> popup, void*) {
        if (!popup || !popup->mapped() || !popup->wlSurface() || !popup->wlSurface()->resource())
            return;

        popup->wlSurface()->resource()->breadthfirst([this](SP<CWLSurfaceResource> surface, const Vector2D&, void*) { forceSurfaceVisibility(surface); }, nullptr);
    }, nullptr);
}

void CScrollOverview::forceWindowVisible(PHLWINDOW window) {
    if (!window)
        return;

    constexpr auto FULLSCREENALPHA = Desktop::View::WINDOW_ALPHA_FULLSCREEN;

    for (auto& entry : forcedWindowVisibility) {
        if (entry.window == window) {
            window->setHidden(false);
            window->presentation().alpha(FULLSCREENALPHA)->setValueAndWarp(1.F);
            return;
        }
    }

    auto& entry                  = forcedWindowVisibility.emplace_back();
    entry.window                 = window;
    entry.hidden                 = window->isHidden();

    window->setHidden(false);
    window->presentation().alpha(FULLSCREENALPHA)->setValueAndWarp(1.F);
}

void CScrollOverview::forceLayersAboveFullscreen() {
    if (!pMonitor)
        return;

    for (const auto LAYER : {ZWLR_LAYER_SHELL_V1_LAYER_TOP, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY}) {
        for (const auto& ls : pMonitor->m_layerSurfaceLayers[LAYER]) {
            if (!ls)
                continue;

            bool known = false;
            for (auto& entry : forcedLayerVisibility) {
                if (entry.layer == ls) {
                    known = true;
                    break;
                }
            }

			auto& lsAlpha = ls->alpha()[Desktop::View::LS_ALPHA_FADE];
            if (!known)
                forcedLayerVisibility.push_back({ls, bool(ls->m_flags & Desktop::View::LAYER_FLAG_ABOVE_FULLSCREEN), lsAlpha->value()});

            ls->m_flags |= Desktop::View::LAYER_FLAG_ABOVE_FULLSCREEN;

            if (lsAlpha->value() != 1.F || lsAlpha->goal() != 1.F || lsAlpha->isBeingAnimated())
                lsAlpha->setValueAndWarp(1.F);
        }
    }
}

void CScrollOverview::restoreForcedSurfaceVisibility() {
    for (auto& entry : forcedSurfaceVisibility) {
        const auto SURFACE = entry.surface.lock();
        if (!SURFACE)
            continue;

        const auto HLSURFACE = Desktop::View::CWLSurface::fromResource(SURFACE);
        if (!HLSURFACE)
            continue;

        HLSURFACE->m_visibleRegion = entry.visibleRegion;
    }

    forcedSurfaceVisibility.clear();
}

void CScrollOverview::restoreForcedWindowVisibility() {
    std::vector<SP<Desktop::View::CGroup>> groupsToRefresh;

    for (auto& entry : forcedWindowVisibility) {
        const auto WINDOW = entry.window.lock();
        if (!WINDOW)
            continue;

        constexpr auto FULLSCREENALPHA = Desktop::View::WINDOW_ALPHA_FULLSCREEN;
        WINDOW->updateFullscreenInputState();
        *WINDOW->presentation().alpha(FULLSCREENALPHA) = WINDOW->isBlockedByFullscreen() ? 0.F : 1.F;

        if (WINDOW->grouping().group()) {
            if (std::ranges::find(groupsToRefresh, WINDOW->grouping().group()) == groupsToRefresh.end())
                groupsToRefresh.emplace_back(WINDOW->grouping().group());
            continue;
        }

        WINDOW->setHidden(entry.hidden);
    }

    for (const auto& group : groupsToRefresh) {
        if (group)
            ScrollOverview::Compat::updateGroupWindowVisibility(group.get());
    }

    forcedWindowVisibility.clear();
}

void CScrollOverview::restoreForcedLayerVisibility() {
    for (auto& entry : forcedLayerVisibility) {
        if (!entry.layer)
            continue;

        if (entry.aboveFullscreen)
            entry.layer->m_flags |= Desktop::View::LAYER_FLAG_ABOVE_FULLSCREEN;
        else
            entry.layer->m_flags &= ~Desktop::View::LAYER_FLAG_ABOVE_FULLSCREEN;

		auto& entryLsAlpha = entry.layer->alpha()[Desktop::View::LS_ALPHA_FADE];
        const auto MONITOR = entry.layer->m_monitor.lock();
        if (!MONITOR) {
            entryLsAlpha->setValueAndWarp(entry.alpha);
            continue;
        }

        const bool fullscreen = Fullscreen::controller()->hasFullscreen(MONITOR);
        const bool visible    = !fullscreen || entry.layer->m_layer >= ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY || (entry.layer->m_flags & Desktop::View::LAYER_FLAG_ABOVE_FULLSCREEN);
        entryLsAlpha->setValueAndWarp(visible ? 1.F : 0.F);
    }

    forcedLayerVisibility.clear();
}

void CScrollOverview::applyWorkspaceAnimationOverrides() {
    if (!sharedStateOwner || workspaceAnimationsOverridden)
        return;

    savedWorkspaceAnimationConfigs.clear();

    for (const std::string name : {"workspaces", "workspacesIn", "workspacesOut"}) {
        const auto CONFIG = Config::animationTree()->getAnimationPropertyConfig(name);
        if (!CONFIG)
            continue;

        auto& saved   = savedWorkspaceAnimationConfigs.emplace_back();
        saved.name    = name;
        saved.config  = *CONFIG;
    }

    for (const auto& saved : savedWorkspaceAnimationConfigs)
        Config::animationTree()->setConfigForNode(saved.name, false, 1.F, "default", "");

    workspaceAnimationsOverridden = true;
}

void CScrollOverview::restoreWorkspaceAnimationOverrides() {
    if (!workspaceAnimationsOverridden)
        return;

    const auto propagateAnimationValues = [](const SP<Hyprutils::Animation::SAnimationPropertyConfig>& parent, auto&& self) -> void {
        if (!parent)
            return;

        for (const auto& [name, animation] : Config::animationTree()->getAnimationConfig()) {
            if (!animation || animation->overridden || animation->pParentAnimation != parent)
                continue;

            animation->pValues = parent->pValues;
            self(animation, self);
        }
    };

    for (const auto& saved : savedWorkspaceAnimationConfigs) {
        const auto CONFIG = Config::animationTree()->getAnimationPropertyConfig(saved.name);
        if (!CONFIG)
            continue;

        *CONFIG = saved.config;
        propagateAnimationValues(CONFIG, propagateAnimationValues);
    }

    savedWorkspaceAnimationConfigs.clear();
    workspaceAnimationsOverridden = false;
}

void CScrollOverview::forceWorkspaceAlphaVisible() {
    for (const auto& workspace : State::workspaceState()->workspaces()) {
        if (!workspace || !workspace->m_alpha)
            continue;

        workspace->m_alpha->setValueAndWarp(1.F);
        *workspace->m_alpha = 1.F;
    }
}

void CScrollOverview::forceWorkspaceWindowsDecoRecalc(const PHLWORKSPACE& workspace) {
    if (!workspace)
        return;

    const auto workspaceImage = std::ranges::find_if(images, [&workspace](const auto& image) { return image && image->pWorkspace == workspace; });
    if (workspaceImage == images.end())
        return;

    for (const auto& windowRef : (*workspaceImage)->windows)
        OverviewWindow::forceDecoRecalc(windowRef.lock());
}

void CScrollOverview::applyInputConfigOverrides() {
    if (!sharedStateOwner || inputConfigOverridden)
        return;

    previousNoWarps                    = ScrollOverview::Config::getValue<int>("cursor:no_warps");
    previousWarpOnChangeWorkspace      = ScrollOverview::Config::getValue<int>("cursor:warp_on_change_workspace");
    previousWarpOnToggleSpecial        = ScrollOverview::Config::getValue<int>("cursor:warp_on_toggle_special");
    previousWarpBackAfterNonMouseInput = ScrollOverview::Config::getValue<int>("cursor:warp_back_after_non_mouse_input");
    previousFollowMouse                = ScrollOverview::Config::getValue<int>("input:follow_mouse");
    inputConfigOverridden = true;

    ScrollOverview::Config::setValue("cursor:no_warps", 1);
    ScrollOverview::Config::setValue("cursor:warp_on_change_workspace", 0);
    ScrollOverview::Config::setValue("cursor:warp_on_toggle_special", 0);
    ScrollOverview::Config::setValue("cursor:warp_back_after_non_mouse_input", 0);
    ScrollOverview::Config::setValue("input:follow_mouse", 0);
}

void CScrollOverview::restoreInputConfigOverrides() {
    if (!inputConfigOverridden)
        return;

    ScrollOverview::Config::setValue("cursor:no_warps", previousNoWarps);
    ScrollOverview::Config::setValue("cursor:warp_on_change_workspace", previousWarpOnChangeWorkspace);
    ScrollOverview::Config::setValue("cursor:warp_on_toggle_special", previousWarpOnToggleSpecial);
    ScrollOverview::Config::setValue("cursor:warp_back_after_non_mouse_input", previousWarpBackAfterNonMouseInput);
    ScrollOverview::Config::setValue("input:follow_mouse", previousFollowMouse);

    inputConfigOverridden = false;
}

void CScrollOverview::transferSharedStateOwnership() {
    if (!sharedStateOwner)
        return;

    CScrollOverview* successor = nullptr;
    for (const auto& overview : scrollOverviews()) {
        auto* candidate = overview ? dynamic_cast<CScrollOverview*>(overview.get()) : nullptr;
        if (candidate && candidate != this && !candidate->closing) {
            successor = candidate;
            break;
        }
    }

    if (!successor)
        return;

    successor->sharedStateOwner = true;

    successor->savedWorkspaceAnimationConfigs = std::move(savedWorkspaceAnimationConfigs);
    successor->workspaceAnimationsOverridden  = workspaceAnimationsOverridden;
    savedWorkspaceAnimationConfigs.clear();
    workspaceAnimationsOverridden = false;

    successor->previousNoWarps                    = previousNoWarps;
    successor->previousWarpOnChangeWorkspace      = previousWarpOnChangeWorkspace;
    successor->previousWarpOnToggleSpecial        = previousWarpOnToggleSpecial;
    successor->previousWarpBackAfterNonMouseInput = previousWarpBackAfterNonMouseInput;
    successor->previousFollowMouse                = previousFollowMouse;
    successor->inputConfigOverridden              = inputConfigOverridden;
    inputConfigOverridden = false;

    successor->usesSubmapKeybinds   = usesSubmapKeybinds;
    successor->submapActive         = submapActive;
    successor->submapName           = submapName;
    successor->previousSubmapName   = std::move(previousSubmapName);
    if (successor->usesSubmapKeybinds)
        successor->keyboardKeyHook.reset();
    usesSubmapKeybinds = false;
    submapActive       = false;
    sharedStateOwner   = false;
}

void CScrollOverview::emitFullscreenVisibilityState(PHLWINDOW window, bool hideFullscreen) {
    if (emittingFullscreenVisibilityState)
        return;

    emittingFullscreenVisibilityState = true;
    auto resetEmittingFullscreenVisibilityState = Hyprutils::Utils::CScopeGuard([this] { emittingFullscreenVisibilityState = false; });

    window = getOverviewWindowToShow(window);

    if (!validMapped(window) || !window->m_workspace || window->m_monitor != pMonitor) {
        IPC::Socket2::sock()->postEvent(IPC::Socket2::SEvent{.event = "fullscreen", .data = "0"});
        return;
    }

    if (!hideFullscreen || !Fullscreen::controller()->isFullscreen(window)) {
        Event::bus()->m_events.window.fullscreen.emit(window);

        IPC::Socket2::sock()->postEvent(IPC::Socket2::SEvent{.event = "fullscreen", .data = Fullscreen::controller()->isFullscreen(window) ? "1" : "0"});

        return;
    }

    const auto SAVEDMODES = Fullscreen::controller()->getFullscreenModes(window);

    Fullscreen::controller()->setFullscreenMode(window, Fullscreen::FSMODE_NONE, Fullscreen::FSMODE_NONE);

    Event::bus()->m_events.window.fullscreen.emit(window);

    IPC::Socket2::sock()->postEvent(IPC::Socket2::SEvent{.event = "fullscreen", .data = "0"});

    Fullscreen::controller()->setFullscreenMode(window, SAVEDMODES.internal, SAVEDMODES.client);
}

void CScrollOverview::redrawAll(bool forcelowres) {
    rebuildWorkspaceImages();
    seedRememberedSelections();

    for (const auto& img : images) {
        img->windows.clear();
        img->overflowLeft   = 0.F;
        img->overflowRight  = 0.F;
        img->overflowTop    = 0.F;
        img->overflowBottom = 0.F;
    }
    pinnedFloatingWindows.clear();

    std::unordered_map<std::string, SP<SWorkspaceImage>> imagesByWorkspace;
    imagesByWorkspace.reserve(images.size());

    for (const auto& img : images) {
        if (img && img->pWorkspace)
            imagesByWorkspace.emplace(Workspace::selector(*img->pWorkspace), img);
    }

    std::vector<PHLWINDOW> addedWindows;
    addedWindows.reserve(Desktop::windowState()->windows().size());

    std::vector<PHLWINDOW> addedPinnedFloatingWindows;
    addedPinnedFloatingWindows.reserve(Desktop::windowState()->windows().size());

    const auto addOverviewWindow = [&](const PHLWINDOW& window) {
        const auto overviewWindow = getOverviewWindowToShow(window);
        if (!shouldShowOverviewWindow(overviewWindow) || !overviewWindow->m_workspace)
            return;

        if (std::ranges::find(addedWindows, overviewWindow) != addedWindows.end())
            return;

        const auto imageIt = imagesByWorkspace.find(Workspace::selector(*overviewWindow->m_workspace));
        if (imageIt == imagesByWorkspace.end())
            return;

        addedWindows.emplace_back(overviewWindow);
        imageIt->second->windows.emplace_back(overviewWindow);
    };

    const auto addPinnedFloatingWindow = [&](const PHLWINDOW& window) {
        const auto overviewWindow = getOverviewWindowToShow(window);
        if (!shouldShowPinnedFloatingOverviewWindow(overviewWindow))
            return;

        if (std::ranges::find(addedPinnedFloatingWindows, overviewWindow) != addedPinnedFloatingWindows.end())
            return;

        addedPinnedFloatingWindows.emplace_back(overviewWindow);
        pinnedFloatingWindows.emplace_back(overviewWindow);
    };

    for (const auto& window : Desktop::windowState()->windows()) {
        if (getOverviewWindowToShow(window) != window)
            continue;

        addOverviewWindow(window);
        addPinnedFloatingWindow(window);
    }

    for (const auto& window : Desktop::windowState()->windows()) {
        if (getOverviewWindowToShow(window) == window)
            continue;

        addOverviewWindow(window);
        addPinnedFloatingWindow(window);
    }

    updateWorkspaceOverflow();
}

void CScrollOverview::close() {
    close(ECloseMode::COMMIT_SELECTION);
}

void CScrollOverview::dismissTransient() {
    if (closing && !closeRemovalPending) {
        setClosing(false);
        closeApplied = false;
    }

    close(ECloseMode::PRESERVE_MONITOR_STATE);
}

void CScrollOverview::close(ECloseMode mode) {
    m_isSwiping = false;
    swipe       = false;
    m_swipeSnapshot.reset();
    if (closeApplied)
        return;
    setAltTabMode(false);
    closeApplied = true;

    const bool PRESERVEMONITORSTATE = mode == ECloseMode::PRESERVE_MONITOR_STATE;
    const bool ACTIVATESELECTION    = !PRESERVEMONITORSTATE && activeScrollOverview().get() == this;
    const auto MONITOR              = pMonitor.lock();
    // DPMS/output replacement may leave an overview referring to a monitor
    // that no longer exists. Retire it without touching workspace state.
    if (!MONITOR) {
        closing = true;
        closeRemovalPending = true;
        scheduleCloseRemoval();
        return;
    }
    const auto SELECTEDWORKSPACE    = PRESERVEMONITORSTATE ?
        (MONITOR ? MONITOR->m_activeWorkspace : PHLWORKSPACE{}) :
        (viewportCurrentWorkspace < images.size() && images[viewportCurrentWorkspace] ? images[viewportCurrentWorkspace]->pWorkspace : PHLWORKSPACE{});

    if (PRESERVEMONITORSTATE) {
        closeOnWindow.reset();
        focusSyncedFromWorkspaceKey.clear();
        startedOn                  = SELECTEDWORKSPACE;
        viewportCurrentWorkspace   = activeWorkspaceIndex();
        viewOffset->setValueAndWarp(Vector2D{});
    }

    setClosing(true);

    const auto finishClose = [&](const PHLWORKSPACE& finalWorkspace, const PHLWINDOW& finalWindow) {
        emitFullscreenVisibilityState(getOverviewFullscreenVisibilityWindow(finalWorkspace, finalWindow), false);

        *scale = 1.F;

        if (!ScrollOverview::Config::getValue<int>("animations:enabled")) {
            forceWorkspaceWindowsDecoRecalc(finalWorkspace ? finalWorkspace : pMonitor->m_activeWorkspace);
            damage();
        }

        closeRemovalPending = true;
        scale->setCallbackOnEnd([this](auto) {
            if (ScrollOverview::Swipe::shouldScheduleImmediateCloseRemoval(false, dragCancelledAwaitingRelease))
                scheduleCloseRemoval();
        });
        if (ScrollOverview::Swipe::shouldScheduleImmediateCloseRemoval(scale->isBeingAnimated(), dragCancelledAwaitingRelease))
            scheduleCloseRemoval();
    };

    if (!PRESERVEMONITORSTATE && !closeOnWindow && (!SELECTEDWORKSPACE || SELECTEDWORKSPACE == pMonitor->m_activeWorkspace)) {
        const auto FOCUSEDWINDOW = getOverviewWindowToShow(Desktop::focusState()->window());
        if (!SELECTEDWORKSPACE || (FOCUSEDWINDOW && FOCUSEDWINDOW->m_workspace == SELECTEDWORKSPACE))
            closeOnWindow = FOCUSEDWINDOW;
    }

    closeOnWindow = getOverviewWindowToShow(closeOnWindow.lock());

    if (closeOnWindow && !focusSyncedFromWorkspaceKey.empty()) {
        const auto FINALWORKSPACE = closeOnWindow->m_workspace;
        size_t     sourceIdx      = images.size();
        size_t     targetIdx      = images.size();

        for (size_t workspaceIdx = 0; workspaceIdx < images.size(); ++workspaceIdx) {
            if (!images[workspaceIdx] || !images[workspaceIdx]->pWorkspace)
                continue;

            if (Workspace::selector(*images[workspaceIdx]->pWorkspace) == focusSyncedFromWorkspaceKey)
                sourceIdx = workspaceIdx;
            if (images[workspaceIdx]->pWorkspace == FINALWORKSPACE)
                targetIdx = workspaceIdx;
        }

        if (sourceIdx < images.size() && targetIdx < images.size()) {
            if (FINALWORKSPACE != pMonitor->m_activeWorkspace)
                changeOverviewWorkspace(pMonitor.lock(), FINALWORKSPACE);

            if (ACTIVATESELECTION)
                Desktop::focusState()->fullWindowFocus(closeOnWindow.lock(), Desktop::FOCUS_REASON_DESKTOP_STATE_CHANGE);

            startedOn                = FINALWORKSPACE;
            viewportCurrentWorkspace = targetIdx;

            const auto FINALPITCH = getWorkspaceLogicalPitch2D(pMonitor.lock(), 1.F);
            viewOffset->setValueAndWarp(-workspaceOverviewLogicalOffset(targetIdx, sourceIdx, FINALPITCH));
            *viewOffset = Vector2D{};

            focusSyncedFromWorkspaceKey.clear();

            const auto FINALWINDOW = getOverviewWindowToShow(closeOnWindow.lock());
            finishClose(FINALWORKSPACE, FINALWINDOW);
            return;
        }
    }

    if (!closeOnWindow) {
        const auto ACTIVEIDX  = activeWorkspaceIndex();
        const auto FINALPITCH = getWorkspaceLogicalPitch2D(pMonitor.lock(), 1.F);
        *viewOffset           = Vector2D{};

        for (size_t workspaceIdx = 0; workspaceIdx < images.size(); ++workspaceIdx) {
            if (!images[workspaceIdx] || images[workspaceIdx]->pWorkspace != SELECTEDWORKSPACE)
                continue;

            *viewOffset = workspaceOverviewLogicalOffset(workspaceIdx, ACTIVEIDX, FINALPITCH);
            break;
        }

        if (SELECTEDWORKSPACE && SELECTEDWORKSPACE != pMonitor->m_activeWorkspace)
            changeOverviewWorkspace(pMonitor.lock(), SELECTEDWORKSPACE);
    } else if (closeOnWindow == Desktop::focusState()->window() && closeOnWindow->m_workspace == pMonitor->m_activeWorkspace) {
        if (!focusSyncedFromWorkspaceKey.empty()) {
            const auto ACTIVEIDX  = activeWorkspaceIndex();
            const auto FINALPITCH = getWorkspaceLogicalPitch2D(pMonitor.lock(), 1.F);

            for (size_t workspaceIdx = 0; workspaceIdx < images.size(); ++workspaceIdx) {
                if (!images[workspaceIdx] || !images[workspaceIdx]->pWorkspace || Workspace::selector(*images[workspaceIdx]->pWorkspace) != focusSyncedFromWorkspaceKey)
                    continue;

                viewOffset->setValueAndWarp(workspaceOverviewLogicalOffset(workspaceIdx, ACTIVEIDX, FINALPITCH));
                break;
            }
        }

        *viewOffset = Vector2D{};
    } else {

        if (closeOnWindow->m_workspace != pMonitor->m_activeWorkspace)
            changeOverviewWorkspace(pMonitor.lock(), closeOnWindow->m_workspace);

        if (ACTIVATESELECTION)
            Desktop::focusState()->fullWindowFocus(closeOnWindow.lock(), Desktop::FOCUS_REASON_DESKTOP_STATE_CHANGE);

        const auto ACTIVEIDX      = activeWorkspaceIndex();
        const auto FINALPITCH     = getWorkspaceLogicalPitch2D(pMonitor.lock(), 1.F);
        bool       found          = false;
        const auto selectedWindow = getOverviewWindowToShow(closeOnWindow.lock());
        for (size_t workspaceIdx = 0; workspaceIdx < images.size(); ++workspaceIdx) {
            const auto& wimg = images[workspaceIdx];
            for (const auto& windowRef : wimg->windows) {
                const auto window = getOverviewWindowToShow(windowRef.lock());
                if (window == selectedWindow && window) {
                    *viewOffset = workspaceOverviewLogicalOffset(workspaceIdx, ACTIVEIDX, FINALPITCH);
                    found       = true;
                    break;
                }
            }
            if (found)
                break;
        }
    }

    focusSyncedFromWorkspaceKey.clear();

    const auto FINALWINDOW    = getOverviewWindowToShow(closeOnWindow.lock());
    const auto FINALWORKSPACE = FINALWINDOW ? FINALWINDOW->m_workspace : SELECTEDWORKSPACE;
    finishClose(FINALWORKSPACE, FINALWINDOW);
}

bool CScrollOverview::isClosing() const {
    return closing;
}

void CScrollOverview::reopen() {
    if (!closing)
        return;

    m_isSwiping = false;
    swipe       = false;
    m_swipeSnapshot.reset();

    scale->setCallbackOnEnd({});
    if (closeRemovalIdle) {
        wl_event_source_remove(closeRemovalIdle);
        closeRemovalIdle = nullptr;
    }
    closeApplied        = false;
    closeRemovalPending = false;
    setClosing(false);

    // When all monitors were closing, the shared state may still belong to a
    // closing instance. Let it hand ownership to an open overview again.
    for (const auto& overview : scrollOverviews()) {
        auto* owner = overview ? dynamic_cast<CScrollOverview*>(overview.get()) : nullptr;
        if (owner && owner->sharedStateOwner && owner->closing) {
            owner->transferSharedStateOwnership();
            break;
        }
    }

    submapName         = ScrollOverview::Config::getSubmapName();
    usesSubmapKeybinds = hasOverviewSubmap(submapName);
    if (usesSubmapKeybinds)
        keyboardKeyHook.reset();
    activateSubmapIfConfigured();
    emitFullscreenVisibilityState(Desktop::focusState()->window(), true);
    *viewOffset = Vector2D{};
    *scale      = ScrollOverview::Config::getScale(pMonitor.lock());
    damage();
}

void CScrollOverview::onPreRender() {
    if (pMonitor)
        pMonitor->m_solitaryClient.reset();

    forceLayersAboveFullscreen();
    updateWorkspaceOverflow();

    if (workspaceInsertTransition.active && !workspaceInsertProgress->isBeingAnimated() && !workspaceInsertFadeProgress->isBeingAnimated())
        workspaceInsertTransition.active = false;

    if (closing)
        return;

    if (pMonitor && pMonitor->m_activeWorkspace && pMonitor->m_activeWorkspace != startedOn) {
        rebuildPending = false;
        markBlurDirty();
        onWorkspaceChange();
        focusSyncedFromWorkspaceKey.clear();
        emitFullscreenVisibilityState(Desktop::focusState()->window(), true);
        return;
    }

    focusSyncedFromWorkspaceKey.clear();

    if (rebuildPending) {
        rebuildPending = false;
        markBlurDirty();
        redrawAll();
        syncSelectionToViewport();
        damage();
        return;
    }
}

void CScrollOverview::onWorkspaceChange() {
    if (!pMonitor || !pMonitor->m_activeWorkspace)
        return;

    const auto previousActiveIdx = activeWorkspaceIndex();
    const auto previousStartedOn = startedOn;

    // consume any pending gesture-driven settle (set by finishWorkspaceScrollFollow)
    const bool     GESTURESETTLE       = trackpadGestureSettlePending;
    const Vector2D GESTURESETTLEOFFSET = trackpadGestureSettleOffset;
    trackpadGestureSettlePending       = false;

    std::vector<std::string>                  previousWorkspaceKeys;
    previousWorkspaceKeys.reserve(images.size());
    std::unordered_map<std::string, Vector2D> previousWorkspaceOffsets;
    const Vector2D                            PREVIOUSLOGICALPITCH = getWorkspaceLogicalPitch2D(pMonitor.lock(), scale->value());
    for (size_t i = 0; i < images.size(); ++i) {
        const auto& image = images[i];
        if (!image || !image->pWorkspace)
            continue;

        previousWorkspaceKeys.push_back(Workspace::selector(*image->pWorkspace));
        previousWorkspaceOffsets.emplace(Workspace::selector(*image->pWorkspace), workspaceOverviewLogicalOffset(i, previousActiveIdx, PREVIOUSLOGICALPITCH));
    }

    const auto NEWWORKSPACE              = pMonitor->m_activeWorkspace;
    const auto NEWWORKSPACEKEY           = Workspace::selector(*NEWWORKSPACE);
    const bool INSERTEDWORKSPACE         = std::find(previousWorkspaceKeys.begin(), previousWorkspaceKeys.end(), NEWWORKSPACEKEY) == previousWorkspaceKeys.end();
    const auto REQUESTEDREMOVEDWORKSPACE = pendingRemovedWorkspace.lock();
    const bool SHOULDREMOVEPREVIOUSWORKSPACE = previousStartedOn && previousStartedOn != NEWWORKSPACE && previousStartedOn->type() == Workspace::eWorkspaceType::NORMAL &&
        !sc<Workspace::CRegularWorkspace*>(previousStartedOn.get())->isPersistent() && previousStartedOn->getWindowCount() == 0;
    const auto REMOVEDWORKSPACE = REQUESTEDREMOVEDWORKSPACE ? REQUESTEDREMOVEDWORKSPACE : SHOULDREMOVEPREVIOUSWORKSPACE ? previousStartedOn : PHLWORKSPACE{};

    pendingRemovedWorkspace = REMOVEDWORKSPACE;

    startedOn = NEWWORKSPACE;
    redrawAll();
    viewportCurrentWorkspace = activeWorkspaceIndex();

    const bool REMOVEDPREVIOUSWORKSPACE =
        REMOVEDWORKSPACE &&
        std::find_if(images.begin(), images.end(), [REMOVEDWORKSPACE](const auto& image) { return image && image->pWorkspace == REMOVEDWORKSPACE; }) == images.end();

    const Vector2D NEWLOGICALPITCH = getWorkspaceLogicalPitch2D(pMonitor.lock(), scale->value());

    if (INSERTEDWORKSPACE || REMOVEDPREVIOUSWORKSPACE) {
        workspaceInsertTransition.active                      = true;
        workspaceInsertTransition.transitionWorkspaceKey      = INSERTEDWORKSPACE ? NEWWORKSPACEKEY : Workspace::selector(*REMOVEDWORKSPACE);
        workspaceInsertTransition.transitionFadeIn            = INSERTEDWORKSPACE;
        workspaceInsertFadeProgress->setConfig(INSERTEDWORKSPACE ? workspaceInsertFadeConfig : workspaceRemoveFadeConfig);
        workspaceInsertTransition.oldRelativeOffsets.clear();
        workspaceInsertTransition.newRelativeOffsets.clear();
        workspaceInsertTransition.transitionOldRelativeOffset = {};

        for (size_t i = 0; i < previousWorkspaceKeys.size(); ++i) {
            const Vector2D OFFSET = previousWorkspaceOffsets.contains(previousWorkspaceKeys[i]) ? previousWorkspaceOffsets.at(previousWorkspaceKeys[i]) : Vector2D{};
            workspaceInsertTransition.oldRelativeOffsets.emplace(previousWorkspaceKeys[i], OFFSET);
            if (REMOVEDPREVIOUSWORKSPACE && previousWorkspaceKeys[i] == Workspace::selector(*REMOVEDWORKSPACE))
                workspaceInsertTransition.transitionOldRelativeOffset = OFFSET;
        }

        for (size_t i = 0; i < images.size(); ++i) {
            if (!images[i] || !images[i]->pWorkspace)
                continue;

            workspaceInsertTransition.newRelativeOffsets.emplace(Workspace::selector(*images[i]->pWorkspace),
                                                                 workspaceOverviewLogicalOffset(i, viewportCurrentWorkspace, NEWLOGICALPITCH));
        }

        workspaceInsertProgress->setValueAndWarp(0.F);
        workspaceInsertFadeProgress->setValueAndWarp(0.F);
        *workspaceInsertProgress     = 1.F;
        *workspaceInsertFadeProgress = 1.F;
        viewOffset->setValueAndWarp(Vector2D{});
        *viewOffset = Vector2D{};
    } else {
        const Vector2D POLD = previousWorkspaceOffsets.contains(NEWWORKSPACEKEY) ? previousWorkspaceOffsets.at(NEWWORKSPACEKEY) : Vector2D{};
        bool           reanchored = false;
        std::unordered_map<std::string, Vector2D> newWorkspaceOffsets;
        if (isFloorsMode()) {
            newWorkspaceOffsets.reserve(images.size());
            for (size_t i = 0; i < images.size(); ++i) {
                if (!images[i] || !images[i]->pWorkspace)
                    continue;
                const auto     key       = Workspace::selector(*images[i]->pWorkspace);
                const Vector2D newOffset = workspaceOverviewLogicalOffset(i, viewportCurrentWorkspace, NEWLOGICALPITCH);
                newWorkspaceOffsets.emplace(key, newOffset);
                if (const auto oldIt = previousWorkspaceOffsets.find(key); oldIt != previousWorkspaceOffsets.end()) {
                    const Vector2D expected = oldIt->second - POLD;
                    if (std::abs(expected.x - newOffset.x) > 0.5 || std::abs(expected.y - newOffset.y) > 0.5)
                        reanchored = true;
                }
            }
        }

        if (reanchored) {
            const Vector2D DRAGOFFSET                             = GESTURESETTLE ? (GESTURESETTLEOFFSET + POLD) : Vector2D{};
            workspaceInsertTransition.active                      = true;
            workspaceInsertTransition.transitionWorkspaceKey.clear();
            workspaceInsertTransition.transitionFadeIn            = true;
            workspaceInsertFadeProgress->setConfig(workspaceInsertFadeConfig);
            workspaceInsertTransition.oldRelativeOffsets.clear();
            workspaceInsertTransition.newRelativeOffsets          = std::move(newWorkspaceOffsets);
            workspaceInsertTransition.transitionOldRelativeOffset = {};

            for (const auto& [key, oldOffset] : previousWorkspaceOffsets)
                workspaceInsertTransition.oldRelativeOffsets.emplace(key, oldOffset - DRAGOFFSET);

            workspaceInsertProgress->setValueAndWarp(0.F);
            workspaceInsertFadeProgress->setValueAndWarp(1.F);
            *workspaceInsertProgress = 1.F;
            viewOffset->setValueAndWarp(Vector2D{});
            *viewOffset = Vector2D{};
        } else {
            workspaceInsertTransition.active                      = false;
            workspaceInsertTransition.transitionWorkspaceKey.clear();
            workspaceInsertTransition.transitionFadeIn            = true;
            workspaceInsertFadeProgress->setConfig(workspaceInsertFadeConfig);
            workspaceInsertTransition.oldRelativeOffsets.clear();
            workspaceInsertTransition.newRelativeOffsets.clear();
            workspaceInsertTransition.transitionOldRelativeOffset = {};
            workspaceInsertProgress->setValueAndWarp(1.F);
            workspaceInsertFadeProgress->setValueAndWarp(1.F);
            if (GESTURESETTLE) // a trackpad follow committed this change: settle from the drag position, not a full pitch
                viewOffset->setValueAndWarp(GESTURESETTLEOFFSET);
            else if (isFloorsMode())
                viewOffset->setValueAndWarp(-POLD);
            else
                viewOffset->setValueAndWarp(workspaceOverviewLogicalOffset(previousActiveIdx, viewportCurrentWorkspace, NEWLOGICALPITCH));
            *viewOffset = Vector2D{};
        }
    }

    syncSelectionToViewport();
    markBlurDirty();
    damage();
}

void CScrollOverview::setClosing(bool closing_) {
    closing = closing_;
    if (closing) {
        setAltTabMode(false);
        removeFromCrossMonitorDragSession(this);
        cancelWindowDrag();
        transferSharedStateOwnership();
        inputFramePending = false;
        if (scrollingPanPointerDown)
            endScrollingPan();
        releaseTopLayerPointerButtons(Time::millis(Time::steadyNow()));
        restoreSubmapIfActive();
    } else
        applyWorkspaceAnimationOverrides();
}

CScrollOverview::CScrollOverview(PHLWORKSPACE startedOn_, bool swipe_, PHLMONITOR monitor_) : startedOn(startedOn_), swipe(swipe_) {
    const auto          PMONITOR = monitor_ ? monitor_ : (startedOn_ && startedOn_->m_monitor ? startedOn_->m_monitor.lock() : Desktop::focusState()->monitor());
    pMonitor                     = PMONITOR;
    layout                       = ScrollOverview::Config::getLayout(pMonitor.lock());
    if (layout == ScrollOverview::Config::ELayout::AUTO)
        layout = PMONITOR && PMONITOR->logicalBox().height > PMONITOR->logicalBox().width ? ScrollOverview::Config::ELayout::HORIZONTAL : ScrollOverview::Config::ELayout::VERTICAL;
    sharedStateOwner             = scrollOverviews().empty();
    submapName                   = ScrollOverview::Config::getSubmapName();
    usesSubmapKeybinds           = hasOverviewSubmap(submapName);

    applyWorkspaceAnimationOverrides();
    if (sharedStateOwner)
        forceWorkspaceAlphaVisible();
    applyInputConfigOverrides();
    g_pInputManager->unconstrainMouse();
    realtimePreviewTimer = wl_event_loop_add_timer(g_pCompositor->m_wlEventLoop, realtimePreviewTimerCallback, this);
    scheduleMinimumPreviewFrame();

    const auto WINDOWSMOVECONFIG = Config::animationTree()->getAnimationPropertyConfig("windowsMove");
    const auto WINDOWSMOVEVALUES = WINDOWSMOVECONFIG && WINDOWSMOVECONFIG->pValues ? WINDOWSMOVECONFIG->pValues.lock() : WINDOWSMOVECONFIG;
    if (!Animation::mgr()->bezierExists(OVERVIEW_INSERT_FADE_BEZIER))
        Animation::mgr()->addBezierWithName(OVERVIEW_INSERT_FADE_BEZIER, Vector2D{0.5, 0.0}, Vector2D{0.5, 0.0});
    if (!Animation::mgr()->bezierExists(OVERVIEW_REMOVE_FADE_BEZIER))
        Animation::mgr()->addBezierWithName(OVERVIEW_REMOVE_FADE_BEZIER, Vector2D{0.5, 1.0}, Vector2D{0.5, 1.0});

    workspaceInsertFadeConfig                  = makeShared<Hyprutils::Animation::SAnimationPropertyConfig>();
    workspaceInsertFadeConfig->overridden      = true;
    workspaceInsertFadeConfig->internalBezier  = OVERVIEW_INSERT_FADE_BEZIER;
    workspaceInsertFadeConfig->internalSpeed   = WINDOWSMOVEVALUES ? WINDOWSMOVEVALUES->internalSpeed * 1.2F : 12.F;
    workspaceInsertFadeConfig->internalEnabled = WINDOWSMOVEVALUES ? WINDOWSMOVEVALUES->internalEnabled : 1;
    workspaceInsertFadeConfig->internalStyle   = WINDOWSMOVEVALUES ? WINDOWSMOVEVALUES->internalStyle : "";
    workspaceInsertFadeConfig->pValues         = workspaceInsertFadeConfig;

    workspaceRemoveFadeConfig                  = makeShared<Hyprutils::Animation::SAnimationPropertyConfig>();
    workspaceRemoveFadeConfig->overridden      = true;
    workspaceRemoveFadeConfig->internalBezier  = OVERVIEW_REMOVE_FADE_BEZIER;
    workspaceRemoveFadeConfig->internalSpeed   = WINDOWSMOVEVALUES ? WINDOWSMOVEVALUES->internalSpeed : 10.F;
    workspaceRemoveFadeConfig->internalEnabled = WINDOWSMOVEVALUES ? WINDOWSMOVEVALUES->internalEnabled : 1;
    workspaceRemoveFadeConfig->internalStyle   = WINDOWSMOVEVALUES ? WINDOWSMOVEVALUES->internalStyle : "";
    workspaceRemoveFadeConfig->pValues         = workspaceRemoveFadeConfig;

    Animation::mgr()->createAnimation(1.F, scale, WINDOWSMOVECONFIG, AVARDAMAGE_NONE);
    Animation::mgr()->createAnimation({}, viewOffset, WINDOWSMOVECONFIG, AVARDAMAGE_NONE);
    Animation::mgr()->createAnimation(1.F, workspaceInsertProgress, WINDOWSMOVECONFIG, AVARDAMAGE_NONE);
    Animation::mgr()->createAnimation(1.F, workspaceInsertFadeProgress, workspaceInsertFadeConfig, AVARDAMAGE_NONE);

    scale->setUpdateCallback([this](auto) { damage(); });
    viewOffset->setUpdateCallback([this](auto) { damage(); });
    workspaceInsertProgress->setUpdateCallback([this](auto) { damage(); });
    workspaceInsertFadeProgress->setUpdateCallback([this](auto) { damage(); });

    if (!swipe)
        *scale = ScrollOverview::Config::getScale(pMonitor.lock());

    const auto initialFullscreenWindow =
        PMONITOR && PMONITOR->m_activeWorkspace ? getOverviewWindowToShow(Fullscreen::controller()->getFullscreenWindow(PMONITOR->m_activeWorkspace)) : PHLWINDOW{};
    emitFullscreenVisibilityState(initialFullscreenWindow ? initialFullscreenWindow : Desktop::focusState()->window(), true);

    lastMousePosLocal = getOverviewMousePosLocal(pMonitor.lock());

    setupLifecycleListeners();
    setupInputListeners();

    Pointer::Cursor::overrideController->setOverride("left_ptr", Pointer::Cursor::CURSOR_OVERRIDE_SPECIAL_ACTION);

    redrawAll();

    rememberSelection(Desktop::focusState()->window());
    viewportCurrentWorkspace = activeWorkspaceIndex();
    syncSelectionToViewport();
}

void CScrollOverview::setupLifecycleListeners() {
    auto onWindowOpen = [this](PHLWINDOW) {
        if (closing)
            return;

        rebuildPending = true;
        damage();
    };

    auto onWindowClose = [this](PHLWINDOW window) {
        if (closing)
            return;

        if (dragActiveWindow && getOverviewWindowToShow(window) == getOverviewWindowToShow(dragActiveWindow.lock()))
            cancelWindowDrag();

        rebuildPending = true;
        damage();
    };

    auto onWindowMove = [this](PHLWINDOW, PHLWORKSPACE) {
        if (closing)
            return;

        rebuildPending = true;
        damage();
    };

    auto onWindowActive = [this](PHLWINDOW window, Desktop::eFocusReason) {
        if (closing)
            return;

        g_pInputManager->unconstrainMouse();

        const auto overviewWindow = getOverviewWindowToShow(window);
        const auto fullscreenWindow = overviewWindow && overviewWindow->m_workspace ? getOverviewWindowToShow(Fullscreen::controller()->getFullscreenWindow(overviewWindow->m_workspace)) : PHLWINDOW{};

        if (shouldShowOverviewWindow(fullscreenWindow) && fullscreenWindow->m_workspace == overviewWindow->m_workspace && overviewWindow->isFloating())
            emitFullscreenVisibilityState(fullscreenWindow, true);
        else
            emitFullscreenVisibilityState(overviewWindow, true);

        if (shouldShowOverviewWindow(overviewWindow) && overviewWindow->m_monitor == pMonitor) {
            rebuildPending = true;
            closeOnWindow  = overviewWindow;
            rememberSelection(overviewWindow);

            for (size_t i = 0; i < images.size(); ++i) {
                if (images[i]->pWorkspace == overviewWindow->m_workspace) {
                    viewportCurrentWorkspace = i;
                    break;
                }
            }
        }

        damage();
    };

    auto onWindowFullscreen = [this](PHLWINDOW window) {
        if (closing || emittingFullscreenVisibilityState)
            return;

        window = getOverviewWindowToShow(window);
        if (!window || window->m_monitor != pMonitor || !Fullscreen::controller()->isFullscreen(window))
            return;

        emitFullscreenVisibilityState(window, true);
    };

    auto onWorkspaceLifecycle = [this](auto) {
        if (closing)
            return;

        rebuildPending = true;
        damage();
    };

    windowOpenHook       = Event::bus()->m_events.window.open.listen(onWindowOpen);
    windowCloseHook      = Event::bus()->m_events.window.close.listen(onWindowClose);
    windowMoveHook       = Event::bus()->m_events.window.moveToWorkspace.listen(onWindowMove);
    windowActiveHook     = Event::bus()->m_events.window.active.listen(onWindowActive);
    windowFullscreenHook = Event::bus()->m_events.window.fullscreen.listen(onWindowFullscreen);
    workspaceCreatedHook = Event::bus()->m_events.workspace.createdLate.listen(onWorkspaceLifecycle);
    workspaceRemovedHook = Event::bus()->m_events.workspace.removed.listen(onWorkspaceLifecycle);
}

#include "OverviewInternal.hpp"

bool consumeOverviewMouseAxisBind(uint32_t lastInputTimeMs) {
    if (!g_pendingMouseAxisBindTimeMs)
        return false;

    const auto AXISTIMEMS = *g_pendingMouseAxisBindTimeMs;
    g_pendingMouseAxisBindTimeMs.reset();
    return static_cast<int32_t>(AXISTIMEMS - lastInputTimeMs) >= 0;
}

static xkb_keysym_t getOverviewKeysym(const IKeyboard::SKeyEvent& event) {
    const auto PKEYBOARD = g_pSeatManager->m_keyboard.lock();

    if (!PKEYBOARD)
        return XKB_KEY_NoSymbol;

    xkb_state* const STATE = PKEYBOARD->m_resolveBindsBySym && PKEYBOARD->m_xkbSymState ? PKEYBOARD->m_xkbSymState : PKEYBOARD->m_xkbState;

    if (!STATE)
        return XKB_KEY_NoSymbol;

    return xkb_state_key_get_one_sym(STATE, event.keycode + 8);
}

static bool hasApplicableScrollKeybind(const IPointer::SAxisEvent& event) {
    if (!Keybinds::mgr() || !g_pInputManager || event.source != WL_POINTER_AXIS_SOURCE_WHEEL || event.delta == 0.0)
        return false;

    std::string key;
    if (event.axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
        key = event.delta > 0 ? "mouse_down" : "mouse_up";
    else if (event.axis == WL_POINTER_AXIS_HORIZONTAL_SCROLL)
        key = event.delta < 0 ? "mouse_left" : "mouse_right";
    else
        return false;

    const auto MODS   = g_pInputManager->getModsFromAllKBs();
    const auto SUBMAP = Keybinds::mgr()->currentSubmap();
    return std::ranges::any_of(Keybinds::mgr()->registry().binds(), [&](const auto& keybind) {
        return keybind && keybind->enabled() && !ScrollOverview::Compat::isKeybindShadowed(keybind) && std::ranges::contains(keybind->keyNames(), key) &&
            (keybind->modifierMask() == MODS || keybind->hasFlag(Keybinds::BIND_FLAG_IGNORE_MODS)) &&
            (keybind->metadata().submap == SUBMAP || keybind->hasFlag(Keybinds::BIND_FLAG_SUBMAP_UNIVERSAL));
    });
}

static bool scrollKeybindIsThrottled() {
    if (!Keybinds::mgr())
        return false;

    return ScrollOverview::Compat::scrollBindElapsedMs() < ScrollOverview::Config::getValue<int>("binds:scroll_event_delay");
}

void CScrollOverview::setupInputListeners() {
    mouseMoveHook = Event::bus()->m_events.input.mouse.move.listen([this](Vector2D pos, Event::SCallbackInfo& info) { onMouseMove(pos, info); });
    touchMoveHook = Event::bus()->m_events.input.touch.motion.listen([this](ITouch::SMotionEvent event, Event::SCallbackInfo& info) { onTouchMove(event, info); });
    mouseAxisHook = Event::bus()->m_events.input.mouse.axis.listen([this](IPointer::SAxisEvent e, Event::SCallbackInfo& info) { onMouseAxis(e, info); });

    mouseButtonHook = Event::bus()->m_events.input.mouse.button.listen([this](IPointer::SButtonEvent event, Event::SCallbackInfo& info) { onMouseButton(event, info); });
    touchDownHook   = Event::bus()->m_events.input.touch.down.listen([this](ITouch::SDownEvent, Event::SCallbackInfo& info) { onCursorSelect(info); });

    activateSubmapIfConfigured();
    if (!usesSubmapKeybinds)
        keyboardKeyHook = Event::bus()->m_events.input.keyboard.key.listen([this](IKeyboard::SKeyEvent event, Event::SCallbackInfo& info) { onKeyboardKey(event, info); });

    altTabKeyboardKeyHook = Event::bus()->m_events.input.keyboard.key.listen([this](IKeyboard::SKeyEvent event, Event::SCallbackInfo& info) { onAltTabKeyboardKey(event, info); });
    dragKeyboardKeyHook   = Event::bus()->m_events.input.keyboard.key.listen([this](IKeyboard::SKeyEvent event, Event::SCallbackInfo& info) { onDragKeyboardKey(event, info); });
}

void CScrollOverview::onMouseMove(Vector2D, Event::SCallbackInfo& info) {
    if (info.cancelled)
        return;

    // A pending native drag still needs Hyprland's motion processing to
    // reach its threshold. Do not swallow it when it enters an overview.
    if (!g_pointerGrabOverview && g_layoutManager && g_layoutManager->dragController()->target())
        return;

    const auto INPUTOVERVIEW = scrollOverviewAt(g_pInputManager->getMouseCoordsInternal());

    if (closing || m_isSwiping || (g_pointerGrabOverview && g_pointerGrabOverview != this) || (!g_pointerGrabOverview && INPUTOVERVIEW.get() != this))
        return;

    if (dragCancelledAwaitingRelease) {
        info.cancelled = true;
        return;
    }

    const bool     LEFT_HANDED           = ScrollOverview::Config::getLeftHanded(pMonitor.lock());
    const uint32_t MAIN_BUTTON           = LEFT_HANDED ? BTN_RIGHT : BTN_LEFT;
    const bool     INVERT_DRAG_MODE      = ScrollOverview::Config::getDragMode(pMonitor.lock()) == 1;
    const uint32_t SECONDARY_DRAG_BUTTON = BTN_MIDDLE;
    const float    DRAGTHRESHOLD         = ScrollOverview::Config::getDragThreshold(pMonitor.lock()) * (pMonitor ? pMonitor->m_scale : 1.F);
    const float    DRAGTHRESHOLDSQ       = std::pow(DRAGTHRESHOLD, 2);

    lastMousePosLocal = getOverviewMousePosLocal(pMonitor.lock());

    const auto beginScrollingPanAtPoint = [&](const Vector2D& point) {
        auto WORKSPACE = workspaceAtOverviewPoint(point);
        if (!WORKSPACE) {
            const auto WINDOW = windowAtOverviewPoint(point);
            if (WINDOW)
                WORKSPACE = WINDOW->m_workspace;
        }

        if (!isWorkspaceScrolling(WORKSPACE))
            return false;

        beginScrollingPan(WORKSPACE);
        scrollingPanLastMouseLocal = point;
        updateScrollingPan();
        return true;
    };

    if (!dragPendingPrimary && !resizePointerDown && !scrollingPanPointerDown && !dragActiveWindow && !resizeActiveWindow && isPointerOnTopLayer(pMonitor.lock())) {
        submapMouseClickPending = false;
        submapMouseClickButton  = 0;
        return;
    }

    info.cancelled = true;
    requestInputFrame();

    if (submapMouseClickPending) {
        const bool DRAGTHRESHOLDREACHED = dragStartMouseLocal.distanceSq(lastMousePosLocal) > DRAGTHRESHOLDSQ;

        if (submapMouseClickButton == MAIN_BUTTON && !dragActiveWindow && !scrollingPanPointerDown && DRAGTHRESHOLDREACHED) {
            submapMouseClickPending = false;
            submapMouseClickButton  = 0;

            if (!INVERT_DRAG_MODE)
                beginWindowDrag(windowAtOverviewPoint(dragStartMouseLocal));
            else
                beginScrollingPanAtPoint(dragStartMouseLocal);
        }

        if (submapMouseClickButton == SECONDARY_DRAG_BUTTON && !INVERT_DRAG_MODE && !scrollingPanPointerDown && DRAGTHRESHOLDREACHED) {
            if (beginScrollingPanAtPoint(dragStartMouseLocal)) {
                submapMouseClickPending = false;
                submapMouseClickButton  = 0;
            }
        }

        if (submapMouseClickButton == SECONDARY_DRAG_BUTTON && INVERT_DRAG_MODE && !dragActiveWindow && DRAGTHRESHOLDREACHED) {
            submapMouseClickPending = false;
            submapMouseClickButton  = 0;
            beginWindowDrag(windowAtOverviewPoint(dragStartMouseLocal));
        }
    }

    if (dragPendingPrimary) {
        if (!dragActiveWindow && !scrollingPanPointerDown && dragStartMouseLocal.distanceSq(lastMousePosLocal) > DRAGTHRESHOLDSQ) {
            if (!INVERT_DRAG_MODE) {
                beginWindowDrag(windowAtOverviewPoint(dragStartMouseLocal));
            } else
                beginScrollingPanAtPoint(dragStartMouseLocal);
        }
    }

    if (dragActiveWindow)
        updateWindowDrag();

    if (resizePointerDown && resizePendingWindow) {
        if (!resizeActiveWindow && resizeStartMouseLocal.distanceSq(lastMousePosLocal) > DRAGTHRESHOLDSQ)
            beginWindowResize();

        if (resizeActiveWindow)
            updateWindowResize();
    }

    if (scrollingPanPointerDown)
        updateScrollingPan();

    //  highlightHoverDebug();
}

void CScrollOverview::onTouchMove(ITouch::SMotionEvent, Event::SCallbackInfo& info) {
    if (closing || m_isSwiping || scrollOverviewAt(g_pInputManager->getMouseCoordsInternal()).get() != this)
        return;

    info.cancelled    = true;
    lastMousePosLocal = getOverviewMousePosLocal(pMonitor.lock());
    requestInputFrame();
}

void CScrollOverview::onMouseButton(IPointer::SButtonEvent event, Event::SCallbackInfo& info) {
    if (info.cancelled)
        return;

    // Extra buttons have no built-in overview action. Let Hyprland handle
    // their bindings, including press/release and other bind flags.
    if (event.button != BTN_LEFT && event.button != BTN_RIGHT && event.button != BTN_MIDDLE)
        return;

    // If a native drag was not adopted, Hyprland must receive its release.
    if (!g_pointerGrabOverview && g_layoutManager && g_layoutManager->dragController()->target())
        return;

    const bool FORWARDEDTOPLAYERRELEASE =
        event.state == WL_POINTER_BUTTON_STATE_RELEASED && g_topLayerPointerButtons.contains(event.button);
    const bool ADOPTEDNATIVEDRAGRELEASE = dragAdoptedFromNative && g_pointerGrabOverview == this && event.state == WL_POINTER_BUTTON_STATE_RELEASED;
    const bool CANCELLEDGRABRELEASE = closing && dragCancelledAwaitingRelease && g_pointerGrabOverview == this && event.state == WL_POINTER_BUTTON_STATE_RELEASED;
    const bool SWIPEGRABRELEASE = m_isSwiping && g_pointerGrabOverview == this && event.state == WL_POINTER_BUTTON_STATE_RELEASED;
    const auto INPUTOVERVIEW = scrollOverviewAt(g_pInputManager->getMouseCoordsInternal());
    if ((closing && !CANCELLEDGRABRELEASE) || (m_isSwiping && !FORWARDEDTOPLAYERRELEASE && !SWIPEGRABRELEASE) || (g_pointerGrabOverview && g_pointerGrabOverview != this) ||
        (!g_pointerGrabOverview && INPUTOVERVIEW.get() != this && !FORWARDEDTOPLAYERRELEASE))
        return;

    if (dragCancelledAwaitingRelease && event.state != WL_POINTER_BUTTON_STATE_RELEASED) {
        info.cancelled = true;
        return;
    }

    const bool RELEASESPOINTERGRAB = event.state == WL_POINTER_BUTTON_STATE_RELEASED;
    auto       releasePointerGrab  = Hyprutils::Utils::CScopeGuard([this, RELEASESPOINTERGRAB] {
        if (RELEASESPOINTERGRAB && g_pointerGrabOverview == this) {
            if (dragCancelledAwaitingRelease && closing && closeRemovalPending && !scale->isBeingAnimated())
                scheduleCloseRemoval();

            dragCancelledAwaitingRelease = false;
            dragAdoptedFromNative        = false;
            g_pointerGrabOverview        = nullptr;
        }
    });

    if (SWIPEGRABRELEASE && !FORWARDEDTOPLAYERRELEASE) {
        if (scrollingPanPointerDown)
            endScrollingPan();
        cancelWindowDrag();
        clearDragPending();
        if (resizePointerDown || resizeActiveWindow || resizePendingWindow) {
            resizePointerDown = false;
            resizePendingWindow.reset();
            resizeActiveWindow.reset();
            resizeOriginalBox    = CBox{};
            resizeLastMouseLocal = Vector2D{};
            resizeCorner         = Layout::CORNER_NONE;
        }
        submapMouseClickPending = false;
        submapMouseClickButton  = 0;
        info.cancelled          = true;
        return;
    }

    if (ADOPTEDNATIVEDRAGRELEASE) {
        if (dragActiveWindow)
            endWindowDrag();
        return;
    }

    const bool POINTERONTOPLAYER =
        !dragPendingPrimary && !resizePointerDown && !scrollingPanPointerDown && !dragActiveWindow && !resizeActiveWindow && isPointerOnTopLayer(pMonitor.lock());

    if (dragCancelledAwaitingRelease) {
        info.cancelled = true;
        return;
    }

    if (FORWARDEDTOPLAYERRELEASE ||
        (event.state == WL_POINTER_BUTTON_STATE_PRESSED && POINTERONTOPLAYER && usesSubmapKeybinds && isOverviewSubmapActive(submapName))) {
        submapMouseClickPending = false;
        submapMouseClickButton  = 0;

        info.cancelled = true;
        if (event.state == WL_POINTER_BUTTON_STATE_PRESSED)
            g_topLayerPointerButtons.emplace(event.button);
        else
            g_topLayerPointerButtons.erase(event.button);

        g_pSeatManager->sendPointerButton(event.timeMs, event.button, event.state);
        g_pSeatManager->sendPointerFrame();
        return;
    }

    if (POINTERONTOPLAYER) {
        submapMouseClickPending = false;
        submapMouseClickButton  = 0;
        return;
    }

    if (event.state == WL_POINTER_BUTTON_STATE_PRESSED)
        g_pointerGrabOverview = this;

    info.cancelled = true;
    Config::Actions::state()->m_lastMouseCode = event.button;
    Config::Actions::state()->m_lastCode      = 0;
    Config::Actions::state()->m_timeLastMs    = event.timeMs;
    // Without releasing buttons, mouse-triggered overview consumes release
    // events
    // before they reach Hyprland's input manager, leaving it stuck thinking
    // buttons are still pressed, which locks focus.
    releaseTopLayerPointerButtons(event.timeMs);
    g_pInputManager->releaseAllMouseButtons();

    const bool     LEFT_HANDED        = ScrollOverview::Config::getLeftHanded(pMonitor.lock());
    const uint32_t MAIN_BUTTON        = LEFT_HANDED ? BTN_RIGHT : BTN_LEFT;
    const uint32_t RESIZE_BUTTON      = LEFT_HANDED ? BTN_LEFT : BTN_RIGHT;
    const bool     INVERT_DRAG_MODE   = ScrollOverview::Config::getDragMode(pMonitor.lock()) == 1;
    const uint32_t SECONDARY_DRAG_BUTTON = BTN_MIDDLE;
    const auto     clearSubmapMouseClickPending = [&]() {
        submapMouseClickPending = false;
        submapMouseClickButton  = 0;
    };
    const auto     beginSubmapMouseClickPending = [&](uint32_t button) {
        if (!usesSubmapKeybinds || !isOverviewSubmapActive(submapName))
            return false;

        submapMouseClickPending = true;
        submapMouseClickButton  = button;
        dragStartMouseLocal     = lastMousePosLocal;
        return true;
    };
    const auto     shouldRunDefaultClickAction = [&](uint32_t button) {
        if (submapMouseClickPending && submapMouseClickButton == button) {
            clearSubmapMouseClickPending();
            dispatchSubmapMouseClick(button);
            return false;
        }

        return !usesSubmapKeybinds || !isOverviewSubmapActive(submapName);
    };
    const auto     performClickAction = [&](uint32_t button) {
        if (!shouldRunDefaultClickAction(button))
            return;

        selectHoveredWorkspace();
        selectWindowAtOverviewCursor(true);
        closeAll();
    };
    const auto     finishWindowDragOrClick = [&](uint32_t button, bool allowClick) {
        const float CLICK_MAX_DRAG_DISTANCE = 10.F * (pMonitor ? pMonitor->m_scale : 1.F);

        if (dragActiveWindow) {
            if (dragStartMouseLocal.distanceSq(lastMousePosLocal) < CLICK_MAX_DRAG_DISTANCE * CLICK_MAX_DRAG_DISTANCE) {
                finishWindowDragSession();

                if (allowClick)
                    performClickAction(button);
                else
                    clearSubmapMouseClickPending();

                return;
            }

            endWindowDrag();
            clearSubmapMouseClickPending();
            return;
        }

        clearDragPending();

        if (allowClick)
            performClickAction(button);
        else
            clearSubmapMouseClickPending();
    };
    const auto     workspaceAtPanPoint = [&](const Vector2D& point) {
        auto WORKSPACE = workspaceAtOverviewPoint(point);
        if (WORKSPACE)
            return WORKSPACE;

        const auto WINDOW = windowAtOverviewPoint(point);
        return WINDOW ? WINDOW->m_workspace : PHLWORKSPACE{};
    };

    if (event.button == MAIN_BUTTON) {
        lastMousePosLocal = getOverviewMousePosLocal(pMonitor.lock());

        if (event.state == WL_POINTER_BUTTON_STATE_PRESSED) {
            if (beginSubmapMouseClickPending(event.button))
                return;

            dragPendingPrimary  = true;
            dragStartMouseLocal = lastMousePosLocal;
            return;
        }

        const bool WASPANNING = scrollingPanPointerDown;
        if (scrollingPanPointerDown)
            endScrollingPan();

        finishWindowDragOrClick(event.button, !WASPANNING);
        return;
    }

    if (event.button == SECONDARY_DRAG_BUTTON && !INVERT_DRAG_MODE) {
        lastMousePosLocal = getOverviewMousePosLocal(pMonitor.lock());

        if (event.state == WL_POINTER_BUTTON_STATE_PRESSED) {
            if (beginSubmapMouseClickPending(event.button))
                return;

            const auto WORKSPACE = workspaceAtPanPoint(lastMousePosLocal);

            if (!isWorkspaceScrolling(WORKSPACE)) {
                scrollingPanPointerDown = false;
                return;
            }

            beginScrollingPan(WORKSPACE);
            return;
        }

        if (submapMouseClickPending && submapMouseClickButton == event.button) {
            const bool WASPANNING = scrollingPanPointerDown;
            if (scrollingPanPointerDown)
                endScrollingPan();

            if (!WASPANNING)
                shouldRunDefaultClickAction(event.button);
            else
                clearSubmapMouseClickPending();

            return;
        }

        if (scrollingPanPointerDown)
            endScrollingPan();
        return;
    }

    if (event.button == RESIZE_BUTTON) {
        lastMousePosLocal = getOverviewMousePosLocal(pMonitor.lock());

        if (event.state == WL_POINTER_BUTTON_STATE_PRESSED) {
            beginSubmapMouseClickPending(event.button);

            size_t resizeWorkspace = 0;
            const auto window      = windowAtOverviewCursor(&resizeWorkspace);
            if (!shouldShowOverviewWindow(window) || shouldShowPinnedFloatingOverviewWindow(window)) {
                resizePointerDown = false;
                resizePendingWindow.reset();
                return;
            }

            const auto MONITOR = pMonitor.lock();
            if (!MONITOR)
                return;

            const auto WORKSPACEOFFSET =
                workspaceOverviewOffset(resizeWorkspace, activeWorkspaceIndex(), getWorkspaceRenderedPitch2D(MONITOR, scale->value()));
            const auto WINDOWBOX = getOverviewWindowBox(window, MONITOR, scale->value(), viewOffset->value(), WORKSPACEOFFSET);

            resizePointerDown    = true;
            resizeStartMouseLocal = lastMousePosLocal;
            resizePendingWindow   = window;
            resizeWorkspaceIdx    = resizeWorkspace;
            resizeCorner          = Layout::cornerFromBox(WINDOWBOX, lastMousePosLocal);
            return;
        }

        if (resizeActiveWindow) {
            endWindowResize();
            clearSubmapMouseClickPending();
            return;
        }

        resizePointerDown = false;
        resizePendingWindow.reset();

        shouldRunDefaultClickAction(event.button);
        return;
    }

    if (event.button != SECONDARY_DRAG_BUTTON || !INVERT_DRAG_MODE)
        return;

    lastMousePosLocal = getOverviewMousePosLocal(pMonitor.lock());

    if (event.state == WL_POINTER_BUTTON_STATE_PRESSED) {
        if (beginSubmapMouseClickPending(event.button))
            return;

        dragStartMouseLocal = lastMousePosLocal;
        beginWindowDrag(windowAtOverviewCursor());
        return;
    }

    finishWindowDragOrClick(event.button, true);
}

void CScrollOverview::onCursorSelect(Event::SCallbackInfo& info) {
    if (closing || m_isSwiping || scrollOverviewAt(g_pInputManager->getMouseCoordsInternal()).get() != this)
        return;

    if (isPointerOnTopLayer(pMonitor.lock()))
        return;

    info.cancelled = true;

    selectWindowAtOverviewCursor(true);

    closeAll();
}

void CScrollOverview::onMouseAxis(IPointer::SAxisEvent e, Event::SCallbackInfo& info) {
    if (info.cancelled || closing || m_isSwiping || scrollOverviewAt(g_pInputManager->getMouseCoordsInternal()).get() != this)
        return;

    if (usesSubmapKeybinds && isOverviewSubmapActive(submapName) && hasApplicableScrollKeybind(e)) {
        if (scrollKeybindIsThrottled()) {
            g_pendingMouseAxisBindTimeMs.reset();
            info.cancelled = true;
        } else
            g_pendingMouseAxisBindTimeMs = e.timeMs;
        return;
    }

    info.cancelled = true;

    if (isFloorsMode()) {
        const bool CTRLHELD        = g_pInputManager && (g_pInputManager->getModsFromAllKBs() & Input::HL_MODIFIER_CTRL) != Input::HL_MODIFIER_NONE;
        const bool SCROLLINGCOLUMN = CTRLHELD && !images.empty() && viewportCurrentWorkspace < images.size() && images[viewportCurrentWorkspace] &&
            isWorkspaceScrolling(images[viewportCurrentWorkspace]->pWorkspace);

        // mouse wheel: discrete stepping, throttled by scroll_event_delay so one notch is one step
        if (e.source == WL_POINTER_AXIS_SOURCE_WHEEL) {
            if (e.delta == 0.0)
                return;
            trackpadScrollAccum        = {};
            trackpadWorkspaceFollowing = false;
            trackpadTapeFollowing      = false;
            if (!scrollStepAllowed(e.timeMs))
                return;

            if (SCROLLINGCOLUMN) {
                moveScrollingColumnSelection(e.delta > 0);
                return;
            }

            const bool ISHORIZONTAL = e.axis == WL_POINTER_AXIS_HORIZONTAL_SCROLL;
            const bool SHIFTHELD    = g_pInputManager && (g_pInputManager->getModsFromAllKBs() & Input::HL_MODIFIER_SHIFT) != Input::HL_MODIFIER_NONE;
            if (ISHORIZONTAL || SHIFTHELD)
                moveViewportHorizontal(e.delta > 0);
            else
                moveViewportFloor(e.delta > 0);

            return;
        }

        if (images.empty() || viewportCurrentWorkspace >= images.size())
            return;

        if (SCROLLINGCOLUMN || (trackpadTapeFollowing && e.delta == 0.0 && images[viewportCurrentWorkspace] &&
                                isWorkspaceScrolling(images[viewportCurrentWorkspace]->pWorkspace))) {
            trackpadSwipeLayout(images[viewportCurrentWorkspace]->pWorkspace, e.delta);
            return;
        }

        const Vector2D DELTA2D = e.axis == WL_POINTER_AXIS_HORIZONTAL_SCROLL ? Vector2D{e.delta, 0.0} : Vector2D{0.0, e.delta};
        trackpadSwipeWorkspace(DELTA2D, e.delta == 0.0);
        return;
    }

    const auto ACTION = e.axis == WL_POINTER_AXIS_HORIZONTAL_SCROLL ? ScrollOverview::Config::getHorizontalScrollAction(layout, pMonitor.lock()) :
                                                                      ScrollOverview::Config::getVerticalScrollAction(layout, pMonitor.lock());

    // mouse wheel: discrete stepping, throttled by scroll_event_delay so one notch is one step
    if (e.source == WL_POINTER_AXIS_SOURCE_WHEEL) {
        if (e.delta == 0.0)
            return;
        trackpadScrollAccum        = {};
        trackpadWorkspaceFollowing = false;
        trackpadTapeFollowing      = false;
        if (!scrollStepAllowed(e.timeMs))
            return;

        if (ACTION == ScrollOverview::Config::EScrollAction::WORKSPACE)
            moveViewportWorkspace(e.delta > 0);
        else
            moveScrollingColumnSelection(e.delta > 0);

        return;
    }

    if (images.empty() || viewportCurrentWorkspace >= images.size())
        return;

    // scroll workspace or layout with 1:1 animation (snaping on release)
    if (ACTION == ScrollOverview::Config::EScrollAction::WORKSPACE)
        trackpadSwipeWorkspace(axisOffsetVector(sc<float>(e.delta), layout), e.delta == 0.0);
    else
        trackpadSwipeLayout(images[viewportCurrentWorkspace]->pWorkspace, e.delta);
}

void CScrollOverview::onKeyboardKey(IKeyboard::SKeyEvent event, Event::SCallbackInfo& info) {
    if (closing || m_isSwiping || event.state != WL_KEYBOARD_KEY_STATE_PRESSED)
        return;

    const auto KEYSYM = getOverviewKeysym(event);
    if (activeScrollOverview().get() != this || isTopLayerFocused(pMonitor.lock()))
        return;
    const auto IGNOREDMODS = Input::HL_MODIFIER_CAPS | Input::HL_MODIFIER_MOD2;
    const auto MODS = sc<Input::ModifierMask>(sc<uint8_t>(g_pInputManager->getModsFromAllKBs()) & ~sc<uint8_t>(IGNOREDMODS));

    if ((KEYSYM == XKB_KEY_Return || KEYSYM == XKB_KEY_KP_Enter || KEYSYM == XKB_KEY_Left || KEYSYM == XKB_KEY_KP_Left || KEYSYM == XKB_KEY_Right ||
         KEYSYM == XKB_KEY_KP_Right || KEYSYM == XKB_KEY_Up || KEYSYM == XKB_KEY_KP_Up || KEYSYM == XKB_KEY_Down || KEYSYM == XKB_KEY_KP_Down) &&
        MODS != Input::HL_MODIFIER_NONE)
        return;

    switch (KEYSYM) {
        case XKB_KEY_Left:
        case XKB_KEY_KP_Left:
            moveSelection("left");
            break;
        case XKB_KEY_Right:
        case XKB_KEY_KP_Right:
            moveSelection("right");
            break;
        case XKB_KEY_Up:
        case XKB_KEY_KP_Up:
            moveSelection("up");
            break;
        case XKB_KEY_Down:
        case XKB_KEY_KP_Down:
            moveSelection("down");
            break;
        case XKB_KEY_Return:
        case XKB_KEY_KP_Enter:
        case XKB_KEY_Escape: closeAll(); break;
        default: return;
    }

    info.cancelled = true;
}

void CScrollOverview::onAltTabKeyboardKey(IKeyboard::SKeyEvent event, Event::SCallbackInfo&) {
    if (closing || m_isSwiping || !altTabMode || event.state != WL_KEYBOARD_KEY_STATE_RELEASED)
        return;

    const auto KEYSYM          = getOverviewKeysym(event);
    bool       releasedHoldMod = false;
    if (altTabHoldMod == Input::HL_MODIFIER_META) {
        releasedHoldMod = KEYSYM == XKB_KEY_Super_L || KEYSYM == XKB_KEY_Super_R ||
            event.keycode == KEY_LEFTMETA || event.keycode == KEY_RIGHTMETA;
    } else if (altTabHoldMod == Input::HL_MODIFIER_CTRL) {
        releasedHoldMod = KEYSYM == XKB_KEY_Control_L || KEYSYM == XKB_KEY_Control_R ||
            event.keycode == KEY_LEFTCTRL || event.keycode == KEY_RIGHTCTRL;
    } else {
        releasedHoldMod = KEYSYM == XKB_KEY_Alt_L || KEYSYM == XKB_KEY_Alt_R ||
            event.keycode == KEY_LEFTALT || (event.keycode == KEY_RIGHTALT && KEYSYM != XKB_KEY_ISO_Level3_Shift);
    }

    if (releasedHoldMod) {
        if (!closeAltTabSession()) {
            setAltTabMode(false);
            close();
        }
    }
}

void CScrollOverview::onDragKeyboardKey(IKeyboard::SKeyEvent event, Event::SCallbackInfo& info) {
    if (closing || m_isSwiping || !dragActiveWindow || event.state != WL_KEYBOARD_KEY_STATE_PRESSED || getOverviewKeysym(event) != XKB_KEY_Escape)
        return;

    info.cancelled = true;
    cancelWindowDrag();
}

bool CScrollOverview::scrollStepAllowed(uint32_t timeMs) {
    const uint32_t DELAY = sc<uint32_t>(ScrollOverview::Config::getScrollEventDelay(pMonitor.lock()));

    // throttle discrete scroll steps so a single notch / a burst of high-res events only steps once
    if (lastScrollStepTimeMs != 0 && timeMs >= lastScrollStepTimeMs && timeMs - lastScrollStepTimeMs < DELAY)
        return false;

    lastScrollStepTimeMs = timeMs;
    return true;
}

void CScrollOverview::trackpadSwipeLayout(const PHLWORKSPACE target, const double delta) {
    const float SCALE = std::max<float>(scale->value(), 0.01F);
    const auto ALGO = overviewScrollingAlgorithmForWorkspace(target);

    if (!ALGO) {
        return;
    }

    // fingers lifted — snap to the nearest column
    if (delta == 0.0) {
        if (trackpadTapeFollowing) {
            trackpadTapeFollowing = false;
            ALGO->snapToGrid();
            focusMostVisibleScrollingWindow(target);
            damage();
        }
        return;
    }

    trackpadTapeFollowing = true;
    ALGO->moveTape(sc<float>(-1 * delta * ScrollOverview::Config::getTouchpadScrollFactor(pMonitor.lock()) / SCALE));
    damage();
}

void CScrollOverview::trackpadSwipeWorkspace(const Vector2D& delta, bool stop) {
    const auto MONITOR = pMonitor.lock();
    if (!MONITOR)
        return;

    // fingers lifted — snap to the nearest workspace
    if (stop) {
        finishWorkspaceScrollFollow();
        return;
    }

    const float SCALE = std::max<float>(scale->value(), 0.01F);

    trackpadWorkspaceFollowing = true;
    trackpadScrollAccum += delta * ScrollOverview::Config::getTouchpadScrollFactor(pMonitor.lock());

    viewOffset->setValueAndWarp(trackpadWorkspaceScrollOffset(MONITOR, SCALE));
    damage();
}

Vector2D CScrollOverview::trackpadWorkspaceScrollOffset(PHLMONITOR monitor, float renderScale) {
    const float    RENDEREDLOGICALUNIT = renderScale * std::max<float>(monitor->m_scale, 0.01F);
    const Vector2D LOGICALPITCH        = getWorkspaceLogicalPitch2D(monitor, renderScale);

    Vector2D offset    = trackpadScrollAccum * (1.0 / RENDEREDLOGICALUNIT);
    Vector2D minOffset = {};
    Vector2D maxOffset = {};

    for (size_t i = 0; i < images.size(); ++i) {
        if (!images[i] || !images[i]->pWorkspace)
            continue;

        const Vector2D WORKSPACEOFFSET = workspaceOverviewLogicalOffset(i, viewportCurrentWorkspace, LOGICALPITCH);
        minOffset.x                    = std::min(minOffset.x, WORKSPACEOFFSET.x);
        minOffset.y                    = std::min(minOffset.y, WORKSPACEOFFSET.y);
        maxOffset.x                    = std::max(maxOffset.x, WORKSPACEOFFSET.x);
        maxOffset.y                    = std::max(maxOffset.y, WORKSPACEOFFSET.y);
    }

    offset.x            = std::clamp(offset.x, minOffset.x, maxOffset.x);
    offset.y            = std::clamp(offset.y, minOffset.y, maxOffset.y);
    trackpadScrollAccum = offset * RENDEREDLOGICALUNIT;

    return offset;
}

void CScrollOverview::finishWorkspaceScrollFollow() {
    if (!trackpadWorkspaceFollowing)
        return;

    const auto MONITOR = pMonitor.lock();
    if (!MONITOR) {
        trackpadWorkspaceFollowing = false;
        trackpadScrollAccum        = {};
        return;
    }

    trackpadWorkspaceFollowing = false;
    trackpadScrollAccum        = {};

    const float    SCALE          = std::max<float>(scale->value(), 0.01F);
    const Vector2D LOGICALPITCH   = getWorkspaceLogicalPitch2D(MONITOR, SCALE);
    const Vector2D RENDEREDPITCH  = getWorkspaceRenderedPitch2D(MONITOR, SCALE);
    const size_t   ACTIVEIDX      = activeWorkspaceIndex();
    const Vector2D VIEWPORTCENTER = (MONITOR->m_size * MONITOR->m_scale) * 0.5;

    size_t targetIdx    = viewportCurrentWorkspace;
    double bestDistance = std::numeric_limits<double>::max();

    for (size_t i = 0; i < images.size(); ++i) {
        if (!images[i] || !images[i]->pWorkspace)
            continue;

        const auto   WORKSPACEBOX = getOverviewWorkspaceBox(MONITOR, SCALE, viewOffset->value(), workspaceOverviewOffset(i, ACTIVEIDX, RENDEREDPITCH));
        const double DISTANCE     = isFloorsMode() ? WORKSPACEBOX.middle().distanceSq(VIEWPORTCENTER) :
                                                     std::abs(axisValue(WORKSPACEBOX.middle(), layout) - axisValue(VIEWPORTCENTER, layout));
        if (DISTANCE < bestDistance) {
            bestDistance = DISTANCE;
            targetIdx    = i;
        }
    }

    if (targetIdx == viewportCurrentWorkspace) {
        *viewOffset = Vector2D{};
        return;
    }

    const Vector2D OFFSET       = viewOffset->value();
    const Vector2D TARGETOFFSET = workspaceOverviewLogicalOffset(targetIdx, viewportCurrentWorkspace, LOGICALPITCH);

    trackpadGestureSettleOffset  = OFFSET - TARGETOFFSET;
    trackpadGestureSettlePending = true;

    const size_t BEFORE = viewportCurrentWorkspace;
    if (isFloorsMode()) {
        selectViewportWorkspaceIndex(targetIdx);
    } else {
        const bool   NEXT  = targetIdx > viewportCurrentWorkspace;
        const size_t STEPS = sc<size_t>(std::abs(sc<long>(targetIdx) - sc<long>(viewportCurrentWorkspace)));
        for (size_t i = 0; i < STEPS; ++i)
            moveViewportWorkspace(NEXT);
    }

    if (viewportCurrentWorkspace == BEFORE) {
        trackpadGestureSettlePending = false;
        *viewOffset                  = Vector2D{};
    }
}

void CScrollOverview::releaseInputListeners() {
    if (scrollingPanPointerDown)
        endScrollingPan();
    releaseTopLayerPointerButtons(Time::millis(Time::steadyNow()));
    cancelWindowDrag();
    clearDragPending();
    submapMouseClickPending = false;
    submapMouseClickButton  = 0;

    mouseMoveHook.reset();
    touchMoveHook.reset();
    mouseAxisHook.reset();
    mouseButtonHook.reset();
    touchDownHook.reset();
    keyboardKeyHook.reset();
    altTabKeyboardKeyHook.reset();
    dragKeyboardKeyHook.reset();
}

void CScrollOverview::activateSubmapIfConfigured() {
    if (!sharedStateOwner || !usesSubmapKeybinds || !Keybinds::mgr())
        return;

    previousSubmapName = Keybinds::mgr()->currentSubmap();

    const auto RESULT = Config::Actions::setSubmap(submapName);
    if (!RESULT) {
        usesSubmapKeybinds = false;
        return;
    }

    submapActive = true;
}

void CScrollOverview::restoreSubmapIfActive() {
    if (!submapActive || !Keybinds::mgr())
        return;

    const auto CURRENT = Keybinds::mgr()->currentSubmap();
    if (CURRENT == submapName) {
        (void)Config::Actions::setSubmap(previousSubmapName.empty() ? "reset" : previousSubmapName);
    }

    submapActive = false;
}

bool CScrollOverview::dispatchSubmapMouseClick(uint32_t button) {
    if (!usesSubmapKeybinds || !isOverviewSubmapActive(submapName) || !Keybinds::mgr() || !g_pInputManager)
        return false;

    const auto KEYNAME = "mouse:" + std::to_string(button);
    const auto MODS    = g_pInputManager->getModsFromAllKBs();
    const auto BINDS   = Keybinds::mgr()->registry().binds();

    const auto KEYBIND = std::ranges::find_if(BINDS, [&](const auto& keybind) {
        return keybind && keybind->enabled() && keybind->metadata().submap == submapName &&
            std::ranges::contains(keybind->keyNames(), KEYNAME) &&
            (keybind->modifierMask() == MODS || keybind->hasFlag(Keybinds::BIND_FLAG_IGNORE_MODS));
    });

    if (KEYBIND == BINDS.end())
        return false;

    // Keep the callback alive if it removes its own binding.
    const auto BIND = *KEYBIND;

    auto&      actionState          = *Config::Actions::state();
    const int PREVIOUSPASSPRESSED   = actionState.m_passPressed;
    const int PREVIOUSDEPTH         = actionState.m_bindInvocationDepth;
    const uint32_t PREVIOUSCODE     = actionState.m_lastCode;
    const uint32_t PREVIOUSMOUSECODE = actionState.m_lastMouseCode;
    actionState.m_passPressed        = 0;
    actionState.m_bindInvocationDepth++;
    actionState.m_lastCode      = 0;
    actionState.m_lastMouseCode = button;
    auto restoreActionState = Hyprutils::Utils::CScopeGuard([&actionState, PREVIOUSPASSPRESSED, PREVIOUSDEPTH, PREVIOUSCODE, PREVIOUSMOUSECODE] {
        actionState.m_passPressed         = PREVIOUSPASSPRESSED;
        actionState.m_bindInvocationDepth = PREVIOUSDEPTH;
        actionState.m_lastCode            = PREVIOUSCODE;
        actionState.m_lastMouseCode       = PREVIOUSMOUSECODE;
    });

    const auto RESULT = BIND->invoke();
    return RESULT.success;
}

void CScrollOverview::beginSwipe(bool createdByGesture) {
    if (scrollingPanPointerDown)
        endScrollingPan();
    cancelWindowDrag();
    clearDragPending();
    if (resizePointerDown || resizeActiveWindow || resizePendingWindow) {
        resizePointerDown = false;
        resizePendingWindow.reset();
        resizeActiveWindow.reset();
        resizeOriginalBox    = CBox{};
        resizeLastMouseLocal = Vector2D{};
        resizeCorner         = Layout::CORNER_NONE;
    }
    submapMouseClickPending = false;
    submapMouseClickButton  = 0;

    const auto MONITOR     = pMonitor.lock();
    const bool WAS_CLOSING = closing;
    const auto SWIPE_STATE = ScrollOverview::Swipe::beginSwipeTransition(createdByGesture, WAS_CLOSING);

    SSwipeSnapshot snap;
    snap.state                              = SWIPE_STATE;
    snap.initialScale                       = scale->value();
    snap.initialScaleGoal                   = scale->goal();
    snap.initialViewOffset                  = viewOffset->value();
    snap.initialViewOffsetGoal              = viewOffset->goal();
    snap.initialViewportWorkspace           = viewportCurrentWorkspace;
    snap.initialStartedOn                   = startedOn;
    snap.initialActiveWorkspace             = MONITOR ? MONITOR->m_activeWorkspace : PHLWORKSPACE{};
    snap.initialCloseOnWindow               = closeOnWindow;
    snap.initialFocusSyncedFromWorkspaceKey = focusSyncedFromWorkspaceKey;
    snap.initialAltTabMode                  = altTabMode;
    snap.initialAltTabHoldMod               = altTabHoldMod;

    m_swipeSnapshot = std::move(snap);
    m_isSwiping     = SWIPE_STATE.isSwiping;
    swipe           = SWIPE_STATE.isSwiping;

    if (SWIPE_STATE.cancelPendingCloseRemoval) {
        scale->setCallbackOnEnd({});
        if (closeRemovalIdle) {
            wl_event_source_remove(closeRemovalIdle);
            closeRemovalIdle = nullptr;
        }
        closeApplied        = false;
        closeRemovalPending = false;
        setClosing(false);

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
    }
}

void CScrollOverview::resetSwipe() {
    m_isSwiping = false;
    swipe       = false;
    m_swipeSnapshot.reset();
    if (closing) {
        close();
        return;
    }

    (*scale) = ScrollOverview::Config::getScale(pMonitor.lock());
}

void CScrollOverview::onSwipeUpdate(double delta) {
    const bool CLOSING_SWIPE = m_swipeSnapshot ? m_swipeSnapshot->state.swipeClosing : closing;
    const auto NEW_SCALE = ScrollOverview::Swipe::computeSwipeScale(
        delta, ScrollOverview::Config::getGestureDistance(pMonitor.lock()), ScrollOverview::Config::getScale(pMonitor.lock()), CLOSING_SWIPE, closeApplied);
    if (!NEW_SCALE)
        return;

    m_isSwiping = true;
    scale->setValueAndWarp(*NEW_SCALE);
}

void CScrollOverview::onSwipeEnd() {
    m_isSwiping      = false;
    swipe            = false;
    const auto snap  = std::exchange(m_swipeSnapshot, std::nullopt);
    const auto state = snap ? std::optional{snap->state} : std::nullopt;

    if (ScrollOverview::Swipe::finishSwipeTransition(state, closing) == ScrollOverview::Swipe::ESwipeEndAction::CommitClose) {
        selectHoveredWorkspace();
        close();
        return;
    }

    *viewOffset = Vector2D{};
    *scale      = ScrollOverview::Config::getScale(pMonitor.lock());
    damage();
}

void CScrollOverview::onSwipeCancel() {
    m_isSwiping       = false;
    swipe             = false;
    const auto snap   = std::exchange(m_swipeSnapshot, std::nullopt);
    const auto action = ScrollOverview::Swipe::cancelSwipeTransition(snap ? std::optional{snap->state} : std::nullopt);
    if (action == ScrollOverview::Swipe::ESwipeCancelAction::None)
        return;

    if (action == ScrollOverview::Swipe::ESwipeCancelAction::DismissTransient) {
        dismissTransient();
        return;
    }

    viewportCurrentWorkspace    = images.empty() ? 0 : std::min(snap->initialViewportWorkspace, images.size() - 1);
    closeOnWindow               = snap->initialCloseOnWindow;
    focusSyncedFromWorkspaceKey = snap->initialFocusSyncedFromWorkspaceKey;
    if (const auto INITIAL_STARTED = snap->initialStartedOn.lock())
        startedOn = INITIAL_STARTED;

    if (const auto MONITOR = pMonitor.lock()) {
        if (const auto INITIAL_WS = snap->initialActiveWorkspace.lock(); INITIAL_WS && MONITOR->m_activeWorkspace != INITIAL_WS)
            changeOverviewWorkspace(MONITOR, INITIAL_WS);
    }

    if (action == ScrollOverview::Swipe::ESwipeCancelAction::RestoreClosing) {
        dismissTransient();
        return;
    }

    altTabMode    = snap->initialAltTabMode;
    altTabHoldMod = snap->initialAltTabHoldMod;
    if (altTabMode)
        addToAltTabSession(this);
    else
        removeFromAltTabSession(this);

    *scale      = snap->initialScaleGoal;
    *viewOffset = snap->initialViewOffsetGoal;
    damage();
}

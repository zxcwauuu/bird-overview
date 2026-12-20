// Pre-include standard library headers before isolating Hyprland private access.
#include <algorithm>
#include <any>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <format>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#define private public
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/view/Group.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/keybinds/Manager.hpp>
#include <hyprland/src/layout/algorithm/tiled/scrolling/ScrollingAlgorithm.hpp>
#include <hyprland/src/layout/supplementary/DragController.hpp>
#include <hyprland/src/render/decorations/AnimatedDecorationGradient.hpp>
#include <hyprland/src/render/decorations/CHyprBorderDecoration.hpp>
#include <hyprland/src/render/decorations/CHyprDropShadowDecoration.hpp>
#include <hyprland/src/render/decorations/CHyprGroupBarDecoration.hpp>
#include <hyprland/src/render/decorations/CHyprInnerGlowDecoration.hpp>
#include <hyprland/src/render/pass/Pass.hpp>
#undef private

#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/pass/SurfacePassElement.hpp>

#include "HyprlandCompat.hpp"
#include "globals.hpp"

namespace {

    void failNotif(const std::string& reason) {
        HyprlandAPI::addNotification(SCROLLOVERVIEW_HANDLE, "[scrolloverview] Failure in initialization: " + reason, CHyprColor{1.0, 0.2, 0.2, 1.0}, 5000);
    }

    struct SRendererProtectedAccess : Render::IHyprRenderer {
        static constexpr auto kRenderWindow     = &SRendererProtectedAccess::renderWindow;
        static constexpr auto kRenderLayer      = &SRendererProtectedAccess::renderLayer;
        static constexpr auto kRenderBackground = &SRendererProtectedAccess::renderBackground;
    };

    struct SAnimatedVariableProtectedAccess : Hyprutils::Animation::CBaseAnimatedVariable {
        static constexpr auto kIsBeingAnimated = &SAnimatedVariableProtectedAccess::m_bIsBeingAnimated;
    };

} // namespace

namespace ScrollOverview::Compat {

    void* findOptionalFn(const std::string& name, std::string_view demangledNeedle) {
        try {
            const auto FNS = HyprlandAPI::findFunctionsByName(SCROLLOVERVIEW_HANDLE, name);
            std::vector<SFunctionMatch> matches;
            matches.reserve(FNS.size());
            for (const auto& fn : FNS) {
                if (fn.demangled.find(demangledNeedle) != std::string::npos)
                    matches.emplace_back(fn);
            }

            return matches.size() == 1 ? matches.front().address : nullptr;
        } catch (...) {
            return nullptr;
        }
    }

    void* findFnOrThrow(const std::string& name, std::initializer_list<std::string_view> demangledNeedles) {
        auto fns = HyprlandAPI::findFunctionsByName(SCROLLOVERVIEW_HANDLE, name);
        if (fns.empty()) {
            failNotif(std::format("no fns for hook {}", name));
            throw std::runtime_error(std::format("[scrolloverview] No fns for hook {}", name));
        }

        if (demangledNeedles.size() == 0 || (demangledNeedles.size() == 1 && demangledNeedles.begin()->empty()))
            return fns[0].address;

        std::vector<SFunctionMatch> matches;
        matches.reserve(fns.size());
        for (const auto& fn : fns) {
            for (const auto& needle : demangledNeedles) {
                if (needle.empty() || fn.demangled.find(needle) != std::string::npos) {
                    matches.push_back(fn);
                    break;
                }
            }
        }

        if (matches.empty()) {
            failNotif(std::format("no matching overload for hook {}", name));
            throw std::runtime_error(std::format("[scrolloverview] No matching overload for hook {}", name));
        }

        if (matches.size() > 1) {
            failNotif(std::format("ambiguous overload for hook {} ({} matches)", name, matches.size()));
            throw std::runtime_error(std::format("[scrolloverview] Ambiguous overload for hook {}", name));
        }

        return matches[0].address;
    }

    SP<Layout::Tiled::SScrollingData> scrollingData(Layout::Tiled::CScrollingAlgorithm* algo) {
        return algo ? algo->m_scrollingData : nullptr;
    }

    void focusScrollingTarget(Layout::Tiled::CScrollingAlgorithm* algo, SP<Layout::ITarget> target) {
        if (algo)
            algo->focusTargetUpdate(std::move(target));
    }

    void clearNativeDragMode(Layout::Supplementary::CDragStateController* dragController) {
        if (dragController)
            dragController->m_dragMode = MBIND_INVALID;
    }

    void updateGroupWindowVisibility(Desktop::View::CGroup* group) {
        if (group)
            group->updateWindowVisibility();
    }

    bool isKeybindShadowed(const Keybinds::PBind& bind) {
        return Keybinds::mgr() && Keybinds::mgr()->m_shadowed.contains(bind);
    }

    float scrollBindElapsedMs() {
        return Keybinds::mgr() ? Keybinds::mgr()->m_scrollTimer.getMillis() : 0.F;
    }

    void renderWindow(Render::IHyprRenderer& renderer, Render::CRenderContext& ctx, PHLWINDOW window, PHLMONITOR monitor,
                      const Render::SWindowRenderPresentation& presentation, const Time::steady_tp& now, bool force, Render::eRenderPassMode mode,
                      bool ignorePosition, bool standalone) {
        (renderer.*SRendererProtectedAccess::kRenderWindow)(ctx, std::move(window), std::move(monitor), presentation, now, force, mode, ignorePosition, standalone);
    }

    void renderLayer(Render::IHyprRenderer& renderer, Render::CRenderContext& ctx, PHLLS layer, PHLMONITOR monitor, const Time::steady_tp& now,
                     bool popups, bool lockscreen, bool workspaceScene) {
        (renderer.*SRendererProtectedAccess::kRenderLayer)(ctx, std::move(layer), std::move(monitor), now, popups, lockscreen, workspaceScene);
    }

    void renderBackground(Render::IHyprRenderer& renderer, Render::CRenderContext& ctx, PHLMONITOR monitor) {
        (renderer.*SRendererProtectedAccess::kRenderBackground)(ctx, std::move(monitor));
    }

    bool isAnimatedVariableRunning(const Hyprutils::Animation::CBaseAnimatedVariable* variable) {
        return variable ? variable->*SAnimatedVariableProtectedAccess::kIsBeingAnimated : false;
    }

    void setAnimatedVariableRunning(Hyprutils::Animation::CBaseAnimatedVariable* variable, bool animated) {
        if (variable)
            variable->*SAnimatedVariableProtectedAccess::kIsBeingAnimated = animated;
    }

    SFocusSnapshot saveFocusSilent(const Desktop::CFocusState& focusState) {
        return {
            .window  = focusState.m_focusWindow,
            .surface = focusState.m_focusSurface,
        };
    }

    void setFocusSilent(Desktop::CFocusState& focusState, const PHLWINDOWREF& window, const WP<CWLSurfaceResource>& surface) {
        focusState.m_focusWindow  = window;
        focusState.m_focusSurface = surface;
    }

    void restoreFocusSilent(Desktop::CFocusState& focusState, const SFocusSnapshot& snapshot) {
        focusState.m_focusWindow  = snapshot.window;
        focusState.m_focusSurface = snapshot.surface;
    }

    float& dimPercentValue(Desktop::View::CWindowPresentation& presentation) {
        return presentation.m_dimPercent->value();
    }

    CAnimatedDecorationGradient* decorationGradient(CHyprBorderDecoration* decoration) {
        return decoration ? &decoration->m_gradient : nullptr;
    }

    CAnimatedDecorationGradient* decorationGradient(CHyprDropShadowDecoration* decoration) {
        return decoration ? &decoration->m_gradient : nullptr;
    }

    CAnimatedDecorationGradient* decorationGradient(CHyprInnerGlowDecoration* decoration) {
        return decoration ? &decoration->m_gradient : nullptr;
    }

    SGradientSnapshot saveGradientColors(const CAnimatedDecorationGradient& gradient) {
        return {
            .current  = gradient.m_current,
            .previous = gradient.m_previous,
        };
    }

    void setGradientColors(CAnimatedDecorationGradient& gradient, const ::Config::CGradientValueData& value) {
        gradient.m_current  = value;
        gradient.m_previous = value;
    }

    void restoreGradientColors(CAnimatedDecorationGradient& gradient, const SGradientSnapshot& snapshot) {
        gradient.m_current  = snapshot.current;
        gradient.m_previous = snapshot.previous;
    }

    CBox& groupBarAssignedBox(CHyprGroupBarDecoration& groupBar) {
        return groupBar.m_assignedBox;
    }

    size_t renderPassElementCount(const Render::CRenderPass& pass) {
        return pass.m_passElements.size();
    }

    void forEachSurfacePassElement(Render::CRenderPass& pass, size_t firstElement, const std::function<void(CSurfacePassElement&)>& fn) {
        auto& passElements = pass.m_passElements;
        for (size_t i = firstElement; i < passElements.size(); ++i) {
            const auto& passElement = passElements[i];
            if (!passElement.element)
                continue;

            auto* surfacePassElement = dc<CSurfacePassElement*>(passElement.element.get());
            if (!surfacePassElement)
                continue;

            fn(*surfacePassElement);
        }
    }

    void raiseWindowPopupsInPass(Render::CRenderPass& pass, size_t firstElement, const PHLWINDOW& window) {
        if (!window)
            return;

        auto& passElements = pass.m_passElements;
        if (firstElement >= passElements.size())
            return;

        std::stable_partition(passElements.begin() + firstElement, passElements.end(), [&window](const auto& passElement) {
            if (!passElement.element)
                return true;

            const auto* surfacePassElement = dc<const CSurfacePassElement*>(passElement.element.get());
            return !surfacePassElement || surfacePassElement->m_data.pWindow != window || !surfacePassElement->m_data.popup;
        });
    }

} // namespace ScrollOverview::Compat

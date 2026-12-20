#pragma once

#include <cstddef>
#include <functional>
#include <initializer_list>
#include <string>
#include <string_view>

#include <hyprland/src/config/shared/complex/ComplexDataTypes.hpp>
#include <hyprland/src/desktop/DesktopTypes.hpp>
#include <hyprland/src/helpers/time/Time.hpp>
#include <hyprland/src/keybinds/Registry.hpp>
#include <hyprland/src/render/WindowRenderPresentation.hpp>
#include <hyprland/src/render/types.hpp>

class CAnimatedDecorationGradient;
class CHyprBorderDecoration;
class CHyprDropShadowDecoration;
class CHyprGroupBarDecoration;
class CHyprInnerGlowDecoration;
class CSurfacePassElement;
class CWLSurfaceResource;

namespace Hyprutils::Animation {
    class CBaseAnimatedVariable;
}

namespace Desktop {
    class CFocusState;
}

namespace Desktop::View {
    class CGroup;
    class CWindowPresentation;
}

namespace Layout {
    class ITarget;
}

namespace Layout::Supplementary {
    class CDragStateController;
}

namespace Layout::Tiled {
    class CScrollingAlgorithm;
    struct SScrollingData;
}

namespace Render {
    class CRenderContext;
    class CRenderPass;
    class IHyprRenderer;
}

namespace ScrollOverview::Compat {

    // Symbol lookup
    void* findOptionalFn(const std::string& name, std::string_view demangledNeedle);
    void* findFnOrThrow(const std::string& name, std::initializer_list<std::string_view> demangledNeedles);

    // Scrolling layout
    SP<Layout::Tiled::SScrollingData> scrollingData(Layout::Tiled::CScrollingAlgorithm* algo);
    void                              focusScrollingTarget(Layout::Tiled::CScrollingAlgorithm* algo, SP<Layout::ITarget> target);

    // Native drag / groups / keybinds
    void  clearNativeDragMode(Layout::Supplementary::CDragStateController* dragController);
    void  updateGroupWindowVisibility(Desktop::View::CGroup* group);
    bool  isKeybindShadowed(const Keybinds::PBind& bind);
    float scrollBindElapsedMs();

    // Protected renderer and animation access (standard C++ derived member pointers)
    void renderWindow(Render::IHyprRenderer& renderer, Render::CRenderContext& ctx, PHLWINDOW window, PHLMONITOR monitor,
                      const Render::SWindowRenderPresentation& presentation, const Time::steady_tp& now, bool force, Render::eRenderPassMode mode,
                      bool ignorePosition = false, bool standalone = false);
    void renderLayer(Render::IHyprRenderer& renderer, Render::CRenderContext& ctx, PHLLS layer, PHLMONITOR monitor, const Time::steady_tp& now,
                     bool popups = false, bool lockscreen = false, bool workspaceScene = false);
    void renderBackground(Render::IHyprRenderer& renderer, Render::CRenderContext& ctx, PHLMONITOR monitor);

    bool isAnimatedVariableRunning(const Hyprutils::Animation::CBaseAnimatedVariable* variable);
    void setAnimatedVariableRunning(Hyprutils::Animation::CBaseAnimatedVariable* variable, bool animated);

    // Silent pseudo-focus save / set / restore
    struct SFocusSnapshot {
        PHLWINDOWREF           window;
        WP<CWLSurfaceResource> surface;
    };

    SFocusSnapshot saveFocusSilent(const Desktop::CFocusState& focusState);
    void           setFocusSilent(Desktop::CFocusState& focusState, const PHLWINDOWREF& window, const WP<CWLSurfaceResource>& surface);
    void           restoreFocusSilent(Desktop::CFocusState& focusState, const SFocusSnapshot& snapshot);

    // Window presentation dim percent
    float& dimPercentValue(Desktop::View::CWindowPresentation& presentation);

    // Decorations & animated gradients
    CAnimatedDecorationGradient* decorationGradient(CHyprBorderDecoration* decoration);
    CAnimatedDecorationGradient* decorationGradient(CHyprDropShadowDecoration* decoration);
    CAnimatedDecorationGradient* decorationGradient(CHyprInnerGlowDecoration* decoration);

    struct SGradientSnapshot {
        ::Config::CGradientValueData current;
        ::Config::CGradientValueData previous;
    };

    SGradientSnapshot saveGradientColors(const CAnimatedDecorationGradient& gradient);
    void              setGradientColors(CAnimatedDecorationGradient& gradient, const ::Config::CGradientValueData& value);
    void              restoreGradientColors(CAnimatedDecorationGradient& gradient, const SGradientSnapshot& snapshot);

    CBox& groupBarAssignedBox(CHyprGroupBarDecoration& groupBar);

    // Render pass inspection and popup ordering
    size_t renderPassElementCount(const Render::CRenderPass& pass);
    void   forEachSurfacePassElement(Render::CRenderPass& pass, size_t firstElement, const std::function<void(CSurfacePassElement&)>& fn);
    void   raiseWindowPopupsInPass(Render::CRenderPass& pass, size_t firstElement, const PHLWINDOW& window);

} // namespace ScrollOverview::Compat

#include "OverviewInternal.hpp"

static bool surfaceTreeHasFrameCallbacks(SP<CWLSurfaceResource> surface) {
    if (!surface)
        return false;

    bool hasCallbacks = false;
    surface->breadthfirst(
        [&hasCallbacks](SP<CWLSurfaceResource> child, const Vector2D&, void*) {
            if (!child || child->m_current.callbacks.empty())
                return;

            hasCallbacks = true;
        },
        nullptr);

    return hasCallbacks;
}

static void surfaceTreePresent(SP<CWLSurfaceResource> surface, PHLMONITOR monitor, const Time::steady_tp& now) {
    if (!surface)
        return;

    std::pair<PHLMONITOR, Time::steady_tp> data = {monitor, now};
    surface->breadthfirst([](SP<CWLSurfaceResource> child, const Vector2D&, void* data) {
        if (!child)
            return;

        const auto [MONITOR, NOW] = *sc<std::pair<PHLMONITOR, Time::steady_tp>*>(data);
        child->presentFeedback(NOW, MONITOR, false);
    }, &data);
}

static bool windowHasOverviewAnimation(const PHLWINDOW& window) {
    if (!window)
        return false;

    return window->positionAnimation()->isBeingAnimated() || window->sizeAnimation()->isBeingAnimated() || window->alpha().isBeingAnimated();
}

static bool layerHasOverviewAnimation(const PHLLS& layer) {
    if (!Desktop::View::validMapped(layer))
        return false;

    return layer->positionAnimation()->isBeingAnimated() || layer->sizeAnimation()->isBeingAnimated() || layer->alpha().isBeingAnimated();
}

static CBox getPinnedFloatingOverviewWindowBox(PHLMONITOR monitor, const PHLWINDOW& window, float targetOverviewScale, float animationProgress, float* renderScale) {
    if (!monitor || !window) {
        if (renderScale)
            *renderScale = 1.F;
        return {};
    }

    const auto MONITORSCALE = monitor->m_scale;
    const auto WINDOWSIZE   = window->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT) * MONITORSCALE;
    if (WINDOWSIZE.x <= 0 || WINDOWSIZE.y <= 0) {
        if (renderScale)
            *renderScale = 1.F;
        return {};
    }

    const CBox WINDOWBOX = {(window->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT) - monitor->m_position) * MONITORSCALE, WINDOWSIZE};
    const auto MONITORW  = sc<float>(monitor->m_size.x * MONITORSCALE);
    const auto MONITORH  = sc<float>(monitor->m_size.y * MONITORSCALE);

    const std::array<CBox, 4> QUADRANTS = {
        CBox{0.F, 0.F, MONITORW / 2.F, MONITORH / 2.F},
        CBox{MONITORW / 2.F, 0.F, MONITORW / 2.F, MONITORH / 2.F},
        CBox{0.F, MONITORH / 2.F, MONITORW / 2.F, MONITORH / 2.F},
        CBox{MONITORW / 2.F, MONITORH / 2.F, MONITORW / 2.F, MONITORH / 2.F},
    };

    size_t bestQuadrant = 0;
    double bestArea     = -1.0;
    for (size_t i = 0; i < QUADRANTS.size(); ++i) {
        const auto AREA = overviewBoxIntersectionArea(WINDOWBOX, QUADRANTS[i]);
        if (AREA <= bestArea)
            continue;

        bestQuadrant = i;
        bestArea     = AREA;
    }

    const bool RIGHT  = bestQuadrant == 1 || bestQuadrant == 3;
    const bool BOTTOM = bestQuadrant == 2 || bestQuadrant == 3;

    const auto FULLBOX = monitor->logicalBox();
    const auto WORKBOX = monitor->logicalBoxMinusReserved();

    const float RESERVEDLEFT   = std::max(0.F, sc<float>(WORKBOX.x - FULLBOX.x)) * MONITORSCALE;
    const float RESERVEDTOP    = std::max(0.F, sc<float>(WORKBOX.y - FULLBOX.y)) * MONITORSCALE;
    const float RESERVEDRIGHT  = std::max(0.F, sc<float>((FULLBOX.x + FULLBOX.width) - (WORKBOX.x + WORKBOX.width))) * MONITORSCALE;
    const float RESERVEDBOTTOM = std::max(0.F, sc<float>((FULLBOX.y + FULLBOX.height) - (WORKBOX.y + WORKBOX.height))) * MONITORSCALE;

    const auto WORKSPACEGAP       = sc<float>(ScrollOverview::Config::getWorkspaceGap(monitor)) * MONITORSCALE;
    const auto RESERVEDWIDTH      = RIGHT ? RESERVEDRIGHT : RESERVEDLEFT;
    const auto CALCULATEDWIDTH    = std::max(1.F, sc<float>((MONITORW - MONITORW * targetOverviewScale) / 2.F - 2.F * WORKSPACEGAP - RESERVEDWIDTH));
    const auto CALCULATEDSCALE    = CALCULATEDWIDTH / sc<float>(WINDOWSIZE.x);
    const auto WINDOWRENDERSCALE  = std::min(1.F, std::max(CALCULATEDSCALE, targetOverviewScale));
    const auto PROGRESS           = std::clamp(animationProgress, 0.F, 1.F);
    const auto CURRENTRENDERSCALE = 1.F + (WINDOWRENDERSCALE - 1.F) * PROGRESS;
    const auto TARGETWIDTH       = sc<float>(WINDOWSIZE.x) * CURRENTRENDERSCALE;
    const auto TARGETHEIGHT      = sc<float>(WINDOWSIZE.y) * CURRENTRENDERSCALE;

    if (renderScale)
        *renderScale = CURRENTRENDERSCALE;

    const float X = RIGHT ? MONITORW - TARGETWIDTH - WORKSPACEGAP - RESERVEDRIGHT : WORKSPACEGAP + RESERVEDLEFT;
    const float Y = BOTTOM ? MONITORH - TARGETHEIGHT - WORKSPACEGAP - RESERVEDBOTTOM : WORKSPACEGAP + RESERVEDTOP;

    CBox box = {{X, Y}, {TARGETWIDTH, TARGETHEIGHT}};

    box.x = WINDOWBOX.x + (box.x - WINDOWBOX.x) * PROGRESS;
    box.y = WINDOWBOX.y + (box.y - WINDOWBOX.y) * PROGRESS;
    box.round();

    return box;
}

static std::chrono::milliseconds getOverviewIdleFrameInterval() {
    const int fps = std::clamp<int>(ScrollOverview::Config::getValue<int>("misc:render_unfocused_fps"), 1, 240);
    return std::chrono::milliseconds(std::max(1, 1000 / fps));
}

static constexpr std::chrono::milliseconds OVERVIEW_WINDOW_FRAME_INTERVAL = std::chrono::milliseconds(33);

struct SOverviewShadowConfig {
    bool       enabled     = false;
    int        range       = 0;
    int        renderPower = 1;
    Config::CGradientValueData color;
};

static SOverviewShadowConfig getOverviewShadowConfig(PHLMONITOR monitor) {
    const auto enabled     = ScrollOverview::Config::getShadowEnabled(monitor);
    const auto range       = ScrollOverview::Config::getShadowRange(monitor);
    const auto renderPower = ScrollOverview::Config::getShadowRenderPower(monitor);
    const auto color       = ScrollOverview::Config::getShadowColor(monitor);

    const auto globalRange       = ScrollOverview::Config::getValue<int>("decoration:shadow:range");
    const auto globalRenderPower = ScrollOverview::Config::getValue<int>("decoration:shadow:render_power");
    const auto globalColor       = ScrollOverview::Config::getValue<::Config::CGradientValueData>("decoration:shadow:color");

    Config::CGradientValueData shadowColor;
    if (color && !color->m_colors.empty())
        shadowColor = *color;
    else if (!globalColor.m_colors.empty())
        shadowColor = globalColor;

    return {
        .enabled      = !!enabled,
        .range        = std::max(0, range >= 0 ? range : globalRange),
        .renderPower  = std::clamp(renderPower >= 0 ? renderPower : globalRenderPower, 1, 4),
        .color        = shadowColor,
    };
}

static void renderOverviewWorkspaceShadow(PHLMONITOR monitor, const CBox& workspaceBox, float overviewScale, float alpha = 1.F) {
    if (!monitor)
        return;

    // Fade the card's shadow continuously between the desktop and overview,
    // including when a gesture reverses before reaching either endpoint.
    const auto progress = std::clamp((1.F - overviewScale) / (1.F - ScrollOverview::Config::getScale(monitor)), 0.F, 1.F);
    alpha *= progress * progress * (3.F - 2.F * progress);

    const auto SHADOW = getOverviewShadowConfig(monitor);
    const bool HASVISIBLECOLOR = std::ranges::any_of(SHADOW.color.m_colors, [](const CHyprColor& color) { return color.a > 0.F; });
    if (!SHADOW.enabled || SHADOW.range <= 0 || !HASVISIBLECOLOR || alpha <= 0.F)
        return;

    const int RANGE = sc<int>(std::round(SHADOW.range * monitor->m_scale * overviewScale));
    if (RANGE <= 0)
        return;

    auto baseBox = workspaceBox.copy().round();
    if (baseBox.width < 1 || baseBox.height < 1)
        return;

    Render::IHyprRenderer::currentPass(g_pHyprRenderer->context()).add(makeUnique<COverviewShadowPassElement>(COverviewShadowPassElement::SData{
        .monitor       = monitor,
        .fullBox       = baseBox.copy().expand(RANGE).round(),
        .cutoutBox     = baseBox,
        .rounding      = 0,
        .roundingPower = 2.F,
        .range         = RANGE,
        .renderPower   = SHADOW.renderPower,
        .color         = SHADOW.color,
        .alpha         = alpha,
        .ignoreWindow  = false,
    }));
}

// A layer surface is a wallpaper candidate when it covers the whole monitor and reserves no exclusive zone.
// Everything else on the BACKGROUND and BOTTOM layers is a widget and is drawn per card.
// Layer geometry comes from m_geometry (the arrangeLayersForMonitor() result), not logicalBox(). logicalBox()
// returns nullopt for surfaces with no input region or zero alpha, which would hide a valid wallpaper.
static bool layerSurfaceCoversMonitor(const PHLLS& ls, PHLMONITOR monitor) {
    // m_geometry is in global layout coordinates, so compare against the monitor's position, not the origin.
    const CBox& GEOM = ls->m_geometry;
    constexpr double EPSILON = 0.5;
    return std::abs(GEOM.x - monitor->m_position.x) < EPSILON && std::abs(GEOM.y - monitor->m_position.y) < EPSILON && GEOM.w + EPSILON >= monitor->m_size.x &&
        GEOM.h + EPSILON >= monitor->m_size.y;
}

static int32_t layerSurfaceExclusiveZone(const PHLLS& ls) {
    const auto RESOURCE = ls->m_layerSurface.lock();
    return RESOURCE ? RESOURCE->m_current.exclusive : 0;
}

static bool wallpaperDebugEnabled() {
    static const bool ENABLED = [] {
        const char* value = std::getenv("SCROLLOVERVIEW_DEBUG_WALLPAPER");
        return value && *value && std::string_view{value} != "0";
    }();
    return ENABLED;
}

static std::unordered_map<std::string, std::string> s_lastWallpaperDebugLog;

static void logWallpaperDetection(PHLMONITOR monitor, const std::vector<PHLLS>& wallpapers) {
    const auto describe = [](const PHLLS& ls) {
        const CBox& BOX  = ls->m_geometry;
        const auto  GEOM = std::format("{:.0f},{:.0f} {:.0f}x{:.0f}", BOX.x, BOX.y, BOX.w, BOX.h);
        return std::format("'{}' layer={} geom={} exclusive={}", ls->m_namespace, ls->m_layer, GEOM, layerSurfaceExclusiveZone(ls));
    };

    std::string summary = "wallpapers:";
    for (const auto& ls : wallpapers)
        summary += std::format(" [{}]", describe(ls));

    summary += " widgets:";
    for (const auto LAYER : {ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND, ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM}) {
        for (const auto& ref : monitor->m_layerSurfaceLayers[LAYER]) {
            const auto ls = ref.lock();
            if (!Desktop::View::validMapped(ls) || std::find(wallpapers.begin(), wallpapers.end(), ls) != wallpapers.end())
                continue;
            summary += std::format(" [{}]", describe(ls));
        }
    }

    auto& last = s_lastWallpaperDebugLog[monitor->m_name];
    if (last == summary)
        return;

    last = summary;
    std::fprintf(stderr, "[scrolloverview] monitor %s %s\n", monitor->m_name.c_str(), summary.c_str());
}

static std::vector<PHLLS> detectWallpaperSurfaces(PHLMONITOR monitor) {
    std::vector<PHLLS> wallpapers;
    if (!monitor)
        return wallpapers;

    const auto LAYERCFG      = ScrollOverview::Config::getWallpaperLayer(monitor);
    const bool SCANBACKGROUND = LAYERCFG != ScrollOverview::Config::EWallpaperLayer::BOTTOM;
    const bool SCANBOTTOM     = LAYERCFG != ScrollOverview::Config::EWallpaperLayer::BACKGROUND;

    for (const auto LAYER : {ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND, ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM}) {
        if ((LAYER == ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND && !SCANBACKGROUND) || (LAYER == ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM && !SCANBOTTOM))
            continue;

        for (const auto& ref : monitor->m_layerSurfaceLayers[LAYER]) {
            const auto ls = ref.lock();
            if (!Desktop::View::validMapped(ls) || !layerSurfaceCoversMonitor(ls, monitor) || layerSurfaceExclusiveZone(ls) > 0)
                continue;

            wallpapers.emplace_back(ls);
        }
    }

    if (wallpaperDebugEnabled())
        logWallpaperDetection(monitor, wallpapers);

    return wallpapers;
}

static bool isWallpaperSurface(const PHLLS& ls, PHLMONITOR monitor) {
    const auto WALLPAPERS = detectWallpaperSurfaces(monitor);
    return std::find(WALLPAPERS.begin(), WALLPAPERS.end(), ls) != WALLPAPERS.end();
}

// Widgets are every mapped BACKGROUND or BOTTOM surface that is not part of the wallpaper stack.
static std::vector<PHLLS> collectOverviewWidgets(PHLMONITOR monitor) {
    std::vector<PHLLS> widgets;
    if (!monitor)
        return widgets;

    const auto WALLPAPERS = detectWallpaperSurfaces(monitor);
    for (const auto LAYER : {ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND, ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM}) {
        for (const auto& ref : monitor->m_layerSurfaceLayers[LAYER]) {
            const auto ls = ref.lock();
            if (!Desktop::View::validMapped(ls) || std::find(WALLPAPERS.begin(), WALLPAPERS.end(), ls) != WALLPAPERS.end())
                continue;

            widgets.emplace_back(ls);
        }
    }

    return widgets;
}

static void renderOverviewSurfaces(PHLMONITOR monitor, const std::vector<PHLLS>& surfaces, const CBox& workspaceBox, float renderScale, const Time::steady_tp& now,
                                   float alpha = 1.F) {
    if (!monitor)
        return;

    // Hyprland culls earlier pass elements under an opaque surface using its unscaled opaque region.
    // A full-monitor surface would hide anything queued before it (the wallpaper or the global pass), so flush first.
    OverviewRender::flushPass(g_pHyprRenderer->context(), monitor);

    bool pushedRenderHints = false;
    const bool MODULATEALPHA = alpha < 0.999F;

    for (auto const& LAYER : surfaces) {
        if (!Desktop::View::validMapped(LAYER))
            continue;

        if (!pushedRenderHints) {
            Render::SRenderModifData modif;
            modif.modifs.emplace_back(Render::SRenderModifData::RMOD_TYPE_SCALE, renderScale);
            modif.modifs.emplace_back(Render::SRenderModifData::RMOD_TYPE_TRANSLATE, workspaceBox.pos());

            Render::IHyprRenderer::currentPass(g_pHyprRenderer->context()).add(makeUnique<CRendererHintsPassElement>(CRendererHintsPassElement::SData{.renderModif = modif}));
            pushedRenderHints = true;
        }

		auto& lsAlpha = LAYER->alpha()[Desktop::View::LS_ALPHA_FADE];
        float previousAlpha = 1.F;
        if (MODULATEALPHA && lsAlpha->value()) {
			previousAlpha = lsAlpha->value();
			lsAlpha->setValueAndWarp(previousAlpha * std::clamp(alpha, 0.F, 1.F));
		}

        ScrollOverview::Compat::renderLayer(*g_pHyprRenderer, g_pHyprRenderer->context(), LAYER, monitor, now);

        if (MODULATEALPHA && lsAlpha->value())
			lsAlpha->setValueAndWarp(previousAlpha);
    }

    if (pushedRenderHints)
        Render::IHyprRenderer::currentPass(g_pHyprRenderer->context()).add(makeUnique<CRendererHintsPassElement>(CRendererHintsPassElement::SData{.renderModif = Render::SRenderModifData{}}));

    OverviewRender::flushPass(g_pHyprRenderer->context(), monitor);
}

void CScrollOverview::renderWallpaperLayers(PHLMONITOR monitor, const CBox& workspaceBox, float renderScale, const Time::steady_tp& now, float alpha) {
    if (!monitor)
        return;

    renderOverviewSurfaces(monitor, detectWallpaperSurfaces(monitor), workspaceBox, renderScale, now, alpha);
}

void CScrollOverview::renderWidgetLayers(PHLMONITOR monitor, const CBox& workspaceBox, float renderScale, const Time::steady_tp& now, float alpha) {
    if (!monitor)
        return;

    renderOverviewSurfaces(monitor, collectOverviewWidgets(monitor), workspaceBox, renderScale, now, alpha);
}

void CScrollOverview::renderGlobalWallpaper(Render::CRenderContext& ctx, PHLMONITOR monitor, const Time::steady_tp& now) {
    if (!monitor)
        return;

    ScrollOverview::Compat::renderBackground(*g_pHyprRenderer, ctx, monitor);

    for (auto const& ls : detectWallpaperSurfaces(monitor)) {
        ScrollOverview::Compat::renderLayer(*g_pHyprRenderer, ctx, ls, monitor, now);
    }
}

void CScrollOverview::updateBackdropBlurCache(PHLMONITOR monitor, int wallpaperMode, const Time::steady_tp& now) {
    if (!monitor || wallpaperMode == 1 || !ScrollOverview::Config::getBlur(pMonitor.lock()))
        return;

    // The cache holds the wallpaper stack, so it must rebuild when the mode or the detected surfaces (or their layers) change.
    std::vector<std::pair<const void*, uint32_t>> wallpaperStack;
    for (const auto& ls : detectWallpaperSurfaces(monitor))
        wallpaperStack.emplace_back(ls.get(), ls->m_layer);

    if (lastBackdropWallpaperMode != wallpaperMode || lastBackdropWallpaperStack != wallpaperStack) {
        backdropBlurDirty           = true;
        lastBackdropWallpaperMode   = wallpaperMode;
        lastBackdropWallpaperStack  = std::move(wallpaperStack);
    }

    auto&      monitorContext = g_pHyprRenderer->context();
    if (!monitorContext.m_data.currentFB)
        return;

    const auto FBSIZE     = monitor->m_transformedSize;
    const auto RENDERSIZE = monitor->m_transformedSize;
    const auto FBFORMAT  = monitorContext.m_data.currentFB->m_drmFormat;
    const auto DESC      = NColorManagement::getDefaultImageDescription();
    if (!backdropBlurFB)
        backdropBlurFB = g_pHyprRenderer->createFB("scrolloverview_backdrop_blur");

    if (!backdropBlurFB || !backdropBlurFB->isAllocated() || backdropBlurFB->m_size != FBSIZE || backdropBlurFB->m_drmFormat != FBFORMAT) {
        if (backdropBlurFB)
            backdropBlurFB->release();
        if (!backdropBlurFB || !backdropBlurFB->alloc(sc<int>(FBSIZE.x), sc<int>(FBSIZE.y), FBFORMAT))
            return;
        backdropBlurDirty = true;
    }

    if (backdropBlurFB->imageDescription() != DESC)
        backdropBlurDirty = true;

    if (!backdropBlurDirty)
        return;

    // Cache the wallpaper and blur before monitor HDR mapping. Reusing an HDR work-buffer
    // texture skips CM when compositing it, copying HDR values into the SDR mirror as well.
    // An explicit SDR scene also keeps the blur provider's scratch buffers in this space.
    backdropBlurFB->setImageDescription(DESC);
    auto resources = makeShared<Render::CSceneResources>(nullptr, Render::SSceneBufferDescription{.format = FBFORMAT, .imageDescription = DESC});
    Render::CRenderContext cacheContext;
    if (!cacheContext.begin(resources))
        return;

    cacheContext.m_data                 = monitorContext.m_data;
    cacheContext.m_data.mainFB          = backdropBlurFB;
    cacheContext.m_data.outFB           = backdropBlurFB;
    cacheContext.m_data.renderModif     = {};
    cacheContext.m_data.clipBox         = {};
    cacheContext.m_data.currentWindow.reset();
    cacheContext.m_data.surface.reset();
    cacheContext.m_mode                 = Render::RENDER_MODE_TO_BUFFER_READ_ONLY;
    cacheContext.m_blockSurfaceFeedback = true;

    // Keep source buffers alive until the enclosing monitor frame has finished using them.
    auto transferBufferUses = Hyprutils::Utils::CScopeGuard([&] {
        for (auto& buffer : cacheContext.m_usedAsyncBuffers)
            monitorContext.m_usedAsyncBuffers.emplace_back(std::move(buffer));
        cacheContext.m_usedAsyncBuffers.clear();
    });

    const CRegion fullDamage{CBox{0, 0, RENDERSIZE.x, RENDERSIZE.y}};

    {
        auto bindBackdrop = g_pHyprRenderer->bindTempFB(cacheContext, backdropBlurFB);
        g_pHyprRenderer->draw(cacheContext, CClearPassElement::SClearData{CHyprColor{0.F, 0.F, 0.F, 1.F}}, fullDamage);
        renderGlobalWallpaper(cacheContext, monitor, now);
        OverviewRender::flushPass(cacheContext, monitor);
    }

    auto         blurDamage = fullDamage;
    SP<Render::ITexture> BLURREDTEX;
    {
        auto bindBackdrop = g_pHyprRenderer->bindTempFB(cacheContext, backdropBlurFB);
        const auto blurredFB = g_pHyprRenderer->blurMainFramebuffer(cacheContext, 1.F, blurDamage);
        BLURREDTEX = blurredFB ? blurredFB->getTexture() : nullptr;
    }
    if (!BLURREDTEX || !BLURREDTEX->m_size.x || !BLURREDTEX->m_size.y)
        return;

    {
        auto bindBackdrop = g_pHyprRenderer->bindTempFB(cacheContext, backdropBlurFB);
        g_pHyprRenderer->draw(cacheContext, CClearPassElement::SClearData{CHyprColor{0.F, 0.F, 0.F, 0.F}}, fullDamage);

        g_pHyprRenderer->draw(cacheContext,
            CTexPassElement::SRenderData{
                .tex    = BLURREDTEX,
                .box    = CBox{0, 0, RENDERSIZE.x, RENDERSIZE.y},
                .damage = fullDamage,
            },
            fullDamage);
    }

    backdropBlurDirty = false;
}

void CScrollOverview::renderBackdropBlurCache(PHLMONITOR monitor) {
    if (!monitor || !backdropBlurFB || !backdropBlurFB->isAllocated() || !backdropBlurFB->getTexture())
        return;

    const auto TEX = backdropBlurFB->getTexture();
    const CRegion fullDamage{CBox{0, 0, monitor->m_transformedSize.x, monitor->m_transformedSize.y}};

    g_pHyprRenderer->draw(g_pHyprRenderer->context(), 
        CTexPassElement::SRenderData{
            .tex    = TEX,
            .box    = CBox{0, 0, monitor->m_transformedSize.x, monitor->m_transformedSize.y},
            .a      = 1.F,
            .damage = fullDamage,
        },
        fullDamage);
}

void CScrollOverview::renderWorkspaceBackground(PHLMONITOR monitor, size_t workspaceIdx, size_t activeIdx, const Vector2D& pitch2D, float renderScale, int wallpaperMode,
                                                const Time::steady_tp& now) {
    const auto& workspaceImage = images[workspaceIdx];
    if (!workspaceImage || !workspaceImage->pWorkspace)
        return;

    const auto WORKSPACEOFFSET = workspaceOverviewOffset(workspaceIdx, activeIdx, pitch2D);
    const auto WORKSPACEBOX    = getOverviewWorkspaceBox(monitor, renderScale, viewOffset->value(), WORKSPACEOFFSET);
    const auto WORKSPACEALPHA  = workspaceOverviewAlpha(workspaceIdx);

    if (!overviewBoxIntersectsMonitor(WORKSPACEBOX, monitor))
        return;

    const auto workspace         = workspaceImage->pWorkspace;
    const bool WASVISIBLE        = workspace->visible();
    const bool WASFORCERENDERING = workspace->m_forceRendering;
    workspace->setVisible(true);
    workspace->m_forceRendering  = true;

    auto restoreWorkspaceState = Hyprutils::Utils::CScopeGuard([workspace, WASVISIBLE, WASFORCERENDERING] {
        workspace->setVisible(WASVISIBLE);
        workspace->m_forceRendering = WASFORCERENDERING;
    });

    renderOverviewWorkspaceShadow(monitor, WORKSPACEBOX, renderScale, WORKSPACEALPHA);

    if (ScrollOverview::Config::getBlur(pMonitor.lock()) && wallpaperMode != 1 && WORKSPACEALPHA > 0.001F)
        OverviewRender::queueBlur(g_pHyprRenderer->context(), WORKSPACEBOX, 0, 2.F, WORKSPACEALPHA, false);

    if (wallpaperMode != 0 && WORKSPACEALPHA > 0.001F)
        renderWallpaperLayers(monitor, WORKSPACEBOX, renderScale, now, WORKSPACEALPHA);

    if (WORKSPACEALPHA >= 0.999F)
        renderWidgetLayers(monitor, WORKSPACEBOX, renderScale, now);
}

void CScrollOverview::renderWorkspaceLive(PHLMONITOR monitor, size_t workspaceIdx, size_t activeIdx, const Vector2D& pitch2D, float renderScale, int wallpaperMode, const Time::steady_tp& now) {
    const auto& workspaceImage = images[workspaceIdx];
    if (!workspaceImage || !workspaceImage->pWorkspace)
        return;

    const auto WORKSPACEOFFSET = workspaceOverviewOffset(workspaceIdx, activeIdx, pitch2D);
    const auto WORKSPACEBOX    = getOverviewWorkspaceBox(monitor, renderScale, viewOffset->value(), WORKSPACEOFFSET);
    const auto VISIBLEBOX      = workspaceOverviewVisibleBox(workspaceIdx, WORKSPACEBOX, renderScale, monitor);

    if (!overviewBoxIntersectsMonitor(VISIBLEBOX, monitor))
        return;

    const auto workspace         = workspaceImage->pWorkspace;
    const bool WASVISIBLE        = workspace->visible();
    const bool WASFORCERENDERING = workspace->m_forceRendering;
    workspace->setVisible(true);
    workspace->m_forceRendering  = true;

    auto       restoreWorkspaceState = Hyprutils::Utils::CScopeGuard([workspace, WASVISIBLE, WASFORCERENDERING] {
        workspace->setVisible(WASVISIBLE);
        workspace->m_forceRendering = WASFORCERENDERING;
    });

    const auto renderOverviewWindow = [&](const PHLWINDOW& window) {
        if (!shouldShowOverviewWindow(window))
            return;
        if (dragActiveWindow && window == getOverviewWindowToShow(dragActiveWindow.lock()))
            return;

        const auto windowBox = getOverviewWindowBox(window, monitor, renderScale, viewOffset->value(), WORKSPACEOFFSET, true, false);
        if (!overviewBoxIntersectsMonitor(windowBox, monitor))
            return;

        renderWindowLive(monitor, window, windowBox, renderScale, now, &WORKSPACEBOX);
    };

    const auto fullscreenWindow = getOverviewWindowToShow(Fullscreen::controller()->getFullscreenWindow(workspace));
    const bool scrollingLayout   = isWorkspaceScrolling(workspace);
    const bool hasFullscreenPath = shouldShowOverviewWindow(fullscreenWindow) && fullscreenWindow->m_workspace == workspace;
    const auto renderDropIndicator = [&] {
        if (hasRunningWorkspaceAnimation())
            return;

        auto*      dragContext = g_pointerGrabOverview && g_pointerGrabOverview->dragActiveWindow ? g_pointerGrabOverview : this;
        const auto DRAGGED     = getOverviewWindowToShow(dragContext->dragActiveWindow.lock());
        if (!DRAGGED)
            return;

        if (!isOverviewPointerOnMonitor(monitor))
            return;

        size_t     dropWorkspaceIdx = 0;
        const auto DROPWORKSPACE    = workspaceAtOverviewDropPoint(lastMousePosLocal, &dropWorkspaceIdx, DRAGGED);
        if (DROPWORKSPACE != workspace || dropWorkspaceIdx != workspaceIdx)
            return;

        const auto ANCHOR       = dropAnchorAtOverviewCursorOnWorkspace(workspaceIdx, DRAGGED, dragContext);
        const auto WORKSPACEBOX = getOverviewWorkspaceBox(monitor, renderScale, viewOffset->value(), WORKSPACEOFFSET);

        CDropIndicator::renderDropIndicator({
            .monitor               = monitor,
            .workspace             = workspace,
            .workspaceUsableBox    = getOverviewWorkspaceUsableBox(workspace, monitor, renderScale, viewOffset->value(), WORKSPACEOFFSET),
            .anchor                = ANCHOR,
            .renderScale           = renderScale,
            .workspaceFullyVisible = overviewBoxFullyVisibleOnMonitor(WORKSPACEBOX, monitor),
            .floating              = DRAGGED->isFloating(),
            .layout                = layout,
        });
    };

    if (!scrollingLayout && hasFullscreenPath) {
        renderOverviewWindow(fullscreenWindow);
        OverviewRender::flushPass(g_pHyprRenderer->context(), monitor);
        for (const auto& windowRef : workspaceImage->windows) {
            const auto window = getOverviewWindowToShow(windowRef.lock());
            if (!shouldShowOverviewWindow(window) || !window->isFloating() || window == fullscreenWindow)
                continue;

            renderOverviewWindow(window);
        }
        renderDropIndicator();
        return;
    }

    const auto renderWindowsByState = [&](bool floating) {
        for (const auto& windowRef : workspaceImage->windows) {
            const auto window = getOverviewWindowToShow(windowRef.lock());
            if (!window || window->isFloating() != floating)
                continue;

            renderOverviewWindow(window);
        }
    };

    renderWindowsByState(false);
    renderWindowsByState(true);
    renderDropIndicator();
}

void CScrollOverview::renderWorkspaceLabels(PHLMONITOR monitor, size_t activeIdx, const Vector2D& pitch2D, float renderScale) {
    if (!monitor || !ScrollOverview::Config::getWorkspaceLabels(monitor))
        return;

    const float targetScale      = ScrollOverview::Config::getScale(monitor);
    const float openProgress     = std::clamp((1.F - renderScale) / std::max(0.001F, 1.F - targetScale), 0.F, 1.F);
    if (openProgress <= 0.001F)
        return;

    const float settledCardWidth = sc<float>(monitor->m_size.x) * targetScale * monitor->m_scale;
    const float margin           = std::round(10.F * monitor->m_scale);

    for (size_t workspaceIdx = 0; workspaceIdx < images.size(); ++workspaceIdx) {
        const auto& workspaceImage = images[workspaceIdx];
        if (!workspaceImage || !workspaceImage->pWorkspace)
            continue;

        const float alpha = std::clamp(workspaceOverviewAlpha(workspaceIdx) * openProgress, 0.F, 1.F);
        if (alpha <= 0.001F)
            continue;

        const auto WORKSPACEOFFSET = workspaceOverviewOffset(workspaceIdx, activeIdx, pitch2D);
        const auto WORKSPACEBOX    = getOverviewWorkspaceBox(monitor, renderScale, viewOffset->value(), WORKSPACEOFFSET);
        const float topOverflow    = workspaceImage->overflowTop * renderScale * monitor->m_scale;

        std::vector<PHLWINDOW> visibleWindows;
        visibleWindows.reserve(workspaceImage->windows.size());
        for (const auto& windowRef : workspaceImage->windows) {
            const auto window = getOverviewWindowToShow(windowRef.lock());
            if (!shouldShowOverviewWindow(window))
                continue;
            visibleWindows.push_back(window);
        }

        if (visibleWindows.empty())
            continue;

        const auto tex = workspaceLabels.getLabelTexture(visibleWindows, settledCardWidth, monitor->m_scale);
        if (!tex || tex->m_size.x <= 0 || tex->m_size.y <= 0)
            continue;

        const CBox labelBox{
            std::round(WORKSPACEBOX.x + (WORKSPACEBOX.width - tex->m_size.x) * 0.5),
            std::round(WORKSPACEBOX.y - topOverflow - tex->m_size.y - margin),
            tex->m_size.x,
            tex->m_size.y,
        };

        if (!overviewBoxIntersectsMonitor(labelBox, monitor))
            continue;

        const CRegion damage{labelBox};
        g_pHyprRenderer->draw(g_pHyprRenderer->context(),
            CTexPassElement::SRenderData{
                .tex    = tex,
                .box    = labelBox,
                .a      = alpha,
                .damage = damage,
            },
            damage);
    }
}

void CScrollOverview::renderFloorRowLabels(PHLMONITOR monitor, size_t activeIdx, const Vector2D& pitch2D, float renderScale) {
    if (!monitor || !isFloorsMode() || !ScrollOverview::Config::getFloorsRowLabels(monitor))
        return;

    const float targetScale  = ScrollOverview::Config::getScale(monitor);
    const float openProgress = std::clamp((1.F - renderScale) / std::max(0.001F, 1.F - targetScale), 0.F, 1.F);
    if (openProgress <= 0.001F)
        return;

    const float margin = std::round(16.F * monitor->m_scale);

    for (const auto& row : floorRows) {
        if (row.imageIndices.empty())
            continue;

        const size_t leftmostIdx = row.imageIndices.front();
        if (leftmostIdx >= images.size() || !images[leftmostIdx] || !images[leftmostIdx]->pWorkspace)
            continue;

        float rowAlpha = 0.F;
        for (size_t idx : row.imageIndices)
            rowAlpha = std::max(rowAlpha, workspaceOverviewAlpha(idx));

        const float alpha = std::clamp(rowAlpha * openProgress, 0.F, 1.F);
        if (alpha <= 0.001F)
            continue;

        const auto WORKSPACEOFFSET = workspaceOverviewOffset(leftmostIdx, activeIdx, pitch2D);
        const auto WORKSPACEBOX    = getOverviewWorkspaceBox(monitor, renderScale, viewOffset->value(), WORKSPACEOFFSET);
        const float leftOverflow   = images[leftmostIdx]->overflowLeft * renderScale * monitor->m_scale;

        const auto tex = workspaceLabels.getFloorBadgeTexture(row.floor, monitor->m_scale);
        if (!tex || tex->m_size.x <= 0 || tex->m_size.y <= 0)
            continue;

        float        badgeX       = std::round(WORKSPACEBOX.x - leftOverflow - tex->m_size.x - margin);
        const size_t rightmostIdx = row.imageIndices.back();
        float        rightEdge    = sc<float>(WORKSPACEBOX.x + WORKSPACEBOX.width) + images[leftmostIdx]->overflowRight * renderScale * monitor->m_scale;
        if (rightmostIdx < images.size() && images[rightmostIdx] && images[rightmostIdx]->pWorkspace) {
            const auto  RIGHTWORKSPACEOFFSET = workspaceOverviewOffset(rightmostIdx, activeIdx, pitch2D);
            const auto  RIGHTWORKSPACEBOX    = getOverviewWorkspaceBox(monitor, renderScale, viewOffset->value(), RIGHTWORKSPACEOFFSET);
            const float rightOverflow        = images[rightmostIdx]->overflowRight * renderScale * monitor->m_scale;
            rightEdge                        = sc<float>(RIGHTWORKSPACEBOX.x + RIGHTWORKSPACEBOX.width) + rightOverflow;
        }

        if (badgeX < margin)
            badgeX = std::max(badgeX, std::min(margin, sc<float>(std::round(rightEdge - tex->m_size.x))));

        const CBox badgeBox{
            badgeX,
            std::round(WORKSPACEBOX.y + (WORKSPACEBOX.height - tex->m_size.y) * 0.5),
            tex->m_size.x,
            tex->m_size.y,
        };

        if (!overviewBoxIntersectsMonitor(badgeBox, monitor))
            continue;

        const CRegion damage{badgeBox};
        g_pHyprRenderer->draw(g_pHyprRenderer->context(),
            CTexPassElement::SRenderData{
                .tex    = tex,
                .box    = badgeBox,
                .a      = alpha,
                .damage = damage,
            },
            damage);
    }
}

void CScrollOverview::renderDraggedWindow(PHLMONITOR monitor, size_t activeIdx, const Vector2D& pitch2D, float renderScale, const Time::steady_tp& now) {
    auto*      dragOwner = g_pointerGrabOverview && g_pointerGrabOverview->dragActiveWindow ? g_pointerGrabOverview : this;
    const auto WINDOW    = getOverviewWindowToShow(dragOwner->dragActiveWindow.lock());
    if (!shouldShowOverviewWindow(WINDOW) || !WINDOW->m_workspace)
        return;

    const auto GLOBALBOX  = dragOwner->draggedWindowGlobalBox();
    const auto MONITORBOX = monitor ? monitor->logicalBox() : CBox{};
    if (GLOBALBOX.empty() || MONITORBOX.empty() || GLOBALBOX.intersection(MONITORBOX).empty())
        return;

    const auto windowBox = CBox{
        (GLOBALBOX.pos() - monitor->m_position) * monitor->m_scale,
        GLOBALBOX.size() * monitor->m_scale,
    };

    renderWindowLive(monitor, WINDOW, windowBox, dragOwner->scale->value(), now, nullptr, true);
}

bool CScrollOverview::hasVisiblePrecomputedBlurWindow(PHLMONITOR monitor, size_t activeIdx, const Vector2D& pitch2D, float renderScale) const {
    if (!monitor)
        return false;

    const auto DRAGGEDWINDOW = getOverviewWindowToShow(dragActiveWindow.lock());

    for (size_t workspaceIdx = 0; workspaceIdx < images.size(); ++workspaceIdx) {
        const auto& workspaceImage = images[workspaceIdx];
        if (!workspaceImage || !workspaceImage->pWorkspace)
            continue;

        const auto WORKSPACEOFFSET = workspaceOverviewOffset(workspaceIdx, activeIdx, pitch2D);
        const auto WORKSPACEBOX    = getOverviewWorkspaceBox(monitor, renderScale, viewOffset->value(), WORKSPACEOFFSET);
        const auto VISIBLEBOX      = workspaceOverviewVisibleBox(workspaceIdx, WORKSPACEBOX, renderScale, monitor);
        if (!overviewBoxIntersectsMonitor(VISIBLEBOX, monitor))
            continue;

        const auto workspace = workspaceImage->pWorkspace;

        const auto isVisiblePrecomputedBlurWindow = [&](const PHLWINDOW& window) {
            if (window == DRAGGEDWINDOW || !OverviewWindow::shouldUseBlurFramebuffer(window))
                return false;

            const auto windowBox = getOverviewWindowBox(window, monitor, renderScale, viewOffset->value(), WORKSPACEOFFSET);
            return overviewBoxIntersectsMonitor(windowBox, monitor);
        };

        if (!isWorkspaceScrolling(workspace)) {
            const auto fullscreenWindow = getOverviewWindowToShow(Fullscreen::controller()->getFullscreenWindow(workspace));
            if (shouldShowOverviewWindow(fullscreenWindow) && fullscreenWindow->m_workspace == workspace) {
                if (isVisiblePrecomputedBlurWindow(fullscreenWindow))
                    return true;

                continue;
            }
        }

        for (const auto& windowRef : workspaceImage->windows) {
            if (isVisiblePrecomputedBlurWindow(getOverviewWindowToShow(windowRef.lock())))
                return true;
        }
    }

    return false;
}

void CScrollOverview::renderPinnedFloatingWindows(PHLMONITOR monitor, float overviewScale, const Time::steady_tp& now) {
    if (!monitor)
        return;

    const auto TARGETOVERVIEWSCALE = ScrollOverview::Config::getScale(pMonitor.lock());
    const auto ANIMATIONPROGRESS   = (1.F - TARGETOVERVIEWSCALE) > 0.001F ? (1.F - overviewScale) / (1.F - TARGETOVERVIEWSCALE) : 1.F;

    for (const auto& windowRef : pinnedFloatingWindows) {
        const auto window = getOverviewWindowToShow(windowRef.lock());
        if (!shouldShowPinnedFloatingOverviewWindow(window))
            continue;
        if (dragActiveWindow && window == getOverviewWindowToShow(dragActiveWindow.lock()))
            continue;

        if (window->m_monitor != monitor)
            continue;

        float renderScale = 1.F;
        CBox  windowBox   = getPinnedFloatingOverviewWindowBox(monitor, window, TARGETOVERVIEWSCALE, ANIMATIONPROGRESS, &renderScale);

        if (!overviewBoxIntersectsMonitor(windowBox, monitor))
            continue;

        renderWindowLive(monitor, window, windowBox, renderScale, now);
    }
}

void CScrollOverview::renderWindowLive(PHLMONITOR monitor, PHLWINDOW window, const CBox& windowBox, float renderScale, const Time::steady_tp& now, const CBox* workspaceBox,
                                       bool dragged) {
    if (!window)
        return;

    auto* const DRAGOWNER = g_pointerGrabOverview && g_pointerGrabOverview->dragActiveWindow ? g_pointerGrabOverview : this;
    const auto  DRAGGED   = getOverviewWindowToShow(DRAGOWNER->dragActiveWindow.lock());
    auto        PSEUDOFOCUSED = PHLWINDOW{};
    if (now < g_pseudoFocusUntil)
        PSEUDOFOCUSED = getOverviewWindowToShow(g_pseudoFocusedWindow.lock());
    else {
        g_pseudoFocusedWindow.reset();
        g_pseudoFocusUntil = {};
    }

    if (!shouldShowOverviewWindow(PSEUDOFOCUSED))
        PSEUDOFOCUSED.reset();

    const auto PSEUDOFOCUSWINDOW = DRAGGED ? DRAGGED : PSEUDOFOCUSED;

    forceWindowVisible(window);
    forceWindowSurfaceVisibility(window);

    OverviewWindow::renderOverviewWindow({
        .monitor              = monitor,
        .window               = window,
        .windowBox            = windowBox,
        .renderScale          = renderScale,
        .now                  = now,
        .workspaceBox         = workspaceBox,
        .selected             = closeOnWindow == window,
        .dragged              = dragged,
        .pseudoFocusWindow    = PSEUDOFOCUSWINDOW,
    });
}

void CScrollOverview::damage() {
    blockDamageReporting = true;
    g_pHyprRenderer->damageMonitor(pMonitor.lock());
    blockDamageReporting = false;
}

void CScrollOverview::requestInputFrame() {
    if (workspaceInsertTransition.active && !workspaceInsertProgress->isBeingAnimated() && !workspaceInsertFadeProgress->isBeingAnimated())
        workspaceInsertTransition.active = false;

    if (closing)
        return;

    const auto MONITOR = pMonitor.lock();
    if (!MONITOR)
        return;

    inputFramePending = true;
    MONITOR->scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_CURSOR_MOVE);
}

void CScrollOverview::markBlurDirty() {
    overviewBlurDirty = true;
}

void CScrollOverview::markBackdropBlurDirty() {
    backdropBlurDirty = true;
}

void CScrollOverview::onDamageReported() {
    return;
}

bool CScrollOverview::isVisibleRealtimePreviewWindow(const PHLWINDOW& window) const {
    const auto MONITOR = pMonitor.lock();
    if (!MONITOR || !window || !Fullscreen::controller()->isFullscreen(window) || window->m_monitor != MONITOR)
        return false;

    const auto ACTIVEIDX = activeWorkspaceIndex();
    const auto SCALE     = scale->value();
    const auto PITCH     = getWorkspaceRenderedPitch2D(MONITOR, SCALE);

    for (size_t workspaceIdx = 0; workspaceIdx < images.size(); ++workspaceIdx) {
        const auto& workspaceImage = images[workspaceIdx];
        if (!workspaceImage || !workspaceImage->pWorkspace || workspaceImage->pWorkspace != window->m_workspace)
            continue;

        const auto fullscreenWindow = getOverviewWindowToShow(Fullscreen::controller()->getFullscreenWindow(workspaceImage->pWorkspace));
        if (fullscreenWindow != window)
            return false;

        const auto WORKSPACEOFFSET = workspaceOverviewOffset(workspaceIdx, ACTIVEIDX, PITCH);
        const auto WINDOWBOX       = getOverviewWindowBox(window, MONITOR, SCALE, viewOffset->value(), WORKSPACEOFFSET);
        return overviewBoxIntersectsMonitor(WINDOWBOX, MONITOR);
    }

    return false;
}

bool CScrollOverview::shouldAllowRealtimePreviewFrame() const {
    if (lastRealtimePreviewFrame.time_since_epoch().count() == 0)
        return true;

    return Time::steadyNow() - lastRealtimePreviewFrame >= OVERVIEW_WINDOW_FRAME_INTERVAL;
}

bool CScrollOverview::shouldAllowRealtimePreviewSchedule() {
    if (inputFramePending) {
        inputFramePending = false;
        return true;
    }

    if (selectedWorkspaceFramePending) {
        selectedWorkspaceFramePending = false;
        return true;
    }

    if (closing)
        return true;

    if (scale->isBeingAnimated() || hasRunningWorkspaceAnimation())
        return true;

    if (realtimePreviewFrameQueued) {
        scheduleRealtimePreviewFrame();
        return false;
    }

    if (shouldAllowRealtimePreviewFrame()) {
        realtimePreviewFrameQueued = true;
        return true;
    }

    scheduleRealtimePreviewFrame();
    return false;
}

void CScrollOverview::schedulePreviewFrameAfter(std::chrono::milliseconds delay) {
    if (!realtimePreviewTimer)
        return;

    const auto DELAY = std::max<int>(1, sc<int>(delay.count()));
    const auto DUE   = Time::steadyNow() + std::chrono::milliseconds(DELAY);

    if (realtimePreviewTimerArmed && realtimePreviewTimerDue <= DUE)
        return;

    realtimePreviewTimerArmed = true;
    realtimePreviewTimerDue   = DUE;
    wl_event_source_timer_update(realtimePreviewTimer, DELAY);
}

void CScrollOverview::scheduleMinimumPreviewFrame() {
    schedulePreviewFrameAfter(getOverviewIdleFrameInterval());
}

void CScrollOverview::scheduleRealtimePreviewFrame() {
    const auto NOW     = Time::steadyNow();
    const auto ELAPSED = lastRealtimePreviewFrame.time_since_epoch().count() == 0 ? OVERVIEW_WINDOW_FRAME_INTERVAL :
                                                                                   std::chrono::duration_cast<std::chrono::milliseconds>(NOW - lastRealtimePreviewFrame);
    const auto DELAY   = OVERVIEW_WINDOW_FRAME_INTERVAL - std::min(ELAPSED, OVERVIEW_WINDOW_FRAME_INTERVAL);
    schedulePreviewFrameAfter(DELAY);
}

int CScrollOverview::realtimePreviewTimerCallback(void* data) {
    const auto OVERVIEW = sc<CScrollOverview*>(data);
    if (!OVERVIEW)
        return 0;

    OVERVIEW->realtimePreviewTimerArmed  = false;
    OVERVIEW->realtimePreviewTimerDue    = {};
    OVERVIEW->realtimePreviewFrameQueued = false;
    OVERVIEW->damage();
    OVERVIEW->scheduleMinimumPreviewFrame();
    return 0;
}

bool CScrollOverview::hasRunningWorkspaceAnimation() const {
    return viewOffset->isBeingAnimated() || workspaceInsertProgress->isBeingAnimated() || workspaceInsertFadeProgress->isBeingAnimated();
}

bool CScrollOverview::shouldSuppressRenderDamage() const {
    const auto MONITOR = pMonitor.lock();
    if (!MONITOR || closing)
        return false;

    if (scale->isBeingAnimated() || hasRunningWorkspaceAnimation())
        return false;

    const auto ACTIVEIDX = activeWorkspaceIndex();
    const auto SCALE     = scale->value();
    const auto PITCH     = getWorkspaceRenderedPitch2D(MONITOR, SCALE);
    const auto DRAGGED   = getOverviewWindowToShow(dragActiveWindow.lock());

    const auto isVisibleAnimatedWindow = [&](const PHLWINDOW& window, const Vector2D& workspaceOffset) {
        if (!shouldShowOverviewWindow(window) || window == DRAGGED)
            return false;

        const auto WINDOWBOX = getOverviewWindowBox(window, MONITOR, SCALE, viewOffset->value(), workspaceOffset);
        return overviewBoxIntersectsMonitor(WINDOWBOX, MONITOR) && windowHasOverviewAnimation(window);
    };

    for (const auto& windowRef : pinnedFloatingWindows) {
        const auto window = getOverviewWindowToShow(windowRef.lock());
        if (!shouldShowPinnedFloatingOverviewWindow(window) || window->m_monitor != MONITOR)
            continue;

        if (windowHasOverviewAnimation(window))
            return false;
    }

    for (size_t workspaceIdx = 0; workspaceIdx < images.size(); ++workspaceIdx) {
        const auto& workspaceImage = images[workspaceIdx];
        if (!workspaceImage || !workspaceImage->pWorkspace)
            continue;

        const auto WORKSPACEOFFSET = workspaceOverviewOffset(workspaceIdx, ACTIVEIDX, PITCH);
        const auto WORKSPACEBOX    = getOverviewWorkspaceBox(MONITOR, SCALE, viewOffset->value(), WORKSPACEOFFSET);
        const auto VISIBLEBOX      = workspaceOverviewVisibleBox(workspaceIdx, WORKSPACEBOX, SCALE, MONITOR);
        if (!overviewBoxIntersectsMonitor(VISIBLEBOX, MONITOR))
            continue;

        const auto workspace = workspaceImage->pWorkspace;
        if (!isWorkspaceScrolling(workspace)) {
            const auto fullscreenWindow = getOverviewWindowToShow(Fullscreen::controller()->getFullscreenWindow(workspace));
            if (shouldShowOverviewWindow(fullscreenWindow) && fullscreenWindow->m_workspace == workspace) {
                if (isVisibleAnimatedWindow(fullscreenWindow, WORKSPACEOFFSET))
                    return false;

                for (const auto& windowRef : workspaceImage->windows) {
                    const auto window = getOverviewWindowToShow(windowRef.lock());
                    if (window && window->isFloating() && isVisibleAnimatedWindow(window, WORKSPACEOFFSET))
                        return false;
                }

                continue;
            }
        }

        for (const auto& windowRef : workspaceImage->windows) {
            const auto window = getOverviewWindowToShow(windowRef.lock());
            if (isVisibleAnimatedWindow(window, WORKSPACEOFFSET))
                return false;
        }
    }

    for (const auto LAYER : {ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND, ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM}) {
        for (const auto& layerRef : MONITOR->m_layerSurfaceLayers[LAYER]) {
            if (layerHasOverviewAnimation(layerRef.lock()))
                return false;
        }
    }

    return true;
}

void CScrollOverview::sendOverviewFrameCallbacks(const Time::steady_tp& now) {
    const auto MONITOR = pMonitor.lock();
    if (!MONITOR)
        return;

    const auto ACTIVEIDX = activeWorkspaceIndex();
    const auto SCALE     = scale->value();
    const auto PITCH     = getWorkspaceRenderedPitch2D(MONITOR, SCALE);
    const auto DRAGGED   = getOverviewWindowToShow(dragActiveWindow.lock());
    const bool CANFRAMETHROTTLEDWINDOWS = closing || shouldAllowRealtimePreviewFrame();
    bool       sentThrottledWindowFrame = false;

    const bool PREVSENDINGFRAMECALLBACKS = sendingOverviewFrameCallbacks;
    sendingOverviewFrameCallbacks        = CANFRAMETHROTTLEDWINDOWS;
    auto resetSendingFrameCallbacks      = Hyprutils::Utils::CScopeGuard([this, PREVSENDINGFRAMECALLBACKS] { sendingOverviewFrameCallbacks = PREVSENDINGFRAMECALLBACKS; });

    const auto frameWindow = [&](const PHLWINDOW& window, const Vector2D& workspaceOffset, bool realtime) {
        if (!shouldShowOverviewWindow(window))
            return;

        const bool ISDRAGGED = window == DRAGGED;
        if (!ISDRAGGED) {
            const auto WINDOWBOX = getOverviewWindowBox(window, MONITOR, SCALE, viewOffset->value(), workspaceOffset);
            if (!overviewBoxIntersectsMonitor(WINDOWBOX, MONITOR))
                return;
        }

        if (!realtime && !ISDRAGGED && !CANFRAMETHROTTLEDWINDOWS) {
            scheduleRealtimePreviewFrame();
            return;
        }

        surfaceTreePresent(window->wlSurface() ? window->wlSurface()->resource() : nullptr, MONITOR, now);
        if (!realtime && !ISDRAGGED)
            sentThrottledWindowFrame = true;
    };

    for (const auto& windowRef : pinnedFloatingWindows) {
        const auto window = getOverviewWindowToShow(windowRef.lock());
        if (!shouldShowPinnedFloatingOverviewWindow(window) || window->m_monitor != MONITOR)
            continue;

        if (!CANFRAMETHROTTLEDWINDOWS) {
            scheduleRealtimePreviewFrame();
            continue;
        }

        surfaceTreePresent(window->wlSurface() ? window->wlSurface()->resource() : nullptr, MONITOR, now);
        sentThrottledWindowFrame = true;
    }

    for (size_t workspaceIdx = 0; workspaceIdx < images.size(); ++workspaceIdx) {
        const auto& workspaceImage = images[workspaceIdx];
        if (!workspaceImage || !workspaceImage->pWorkspace)
            continue;

        const auto WORKSPACEOFFSET = workspaceOverviewOffset(workspaceIdx, ACTIVEIDX, PITCH);
        const auto WORKSPACEBOX    = getOverviewWorkspaceBox(MONITOR, SCALE, viewOffset->value(), WORKSPACEOFFSET);
        const auto VISIBLEBOX      = workspaceOverviewVisibleBox(workspaceIdx, WORKSPACEBOX, SCALE, MONITOR);
        if (!overviewBoxIntersectsMonitor(VISIBLEBOX, MONITOR))
            continue;

        const auto workspace = workspaceImage->pWorkspace;
        const bool REALTIME  = isSelectedWorkspace(workspace);
        if (!isWorkspaceScrolling(workspace)) {
            const auto fullscreenWindow = getOverviewWindowToShow(Fullscreen::controller()->getFullscreenWindow(workspace));
            if (shouldShowOverviewWindow(fullscreenWindow) && fullscreenWindow->m_workspace == workspace) {
                frameWindow(fullscreenWindow, WORKSPACEOFFSET, REALTIME);
                for (const auto& windowRef : workspaceImage->windows) {
                    const auto window = getOverviewWindowToShow(windowRef.lock());
                    if (window && window->isFloating())
                        frameWindow(window, WORKSPACEOFFSET, REALTIME);
                }
                continue;
            }
        }

        for (const auto& windowRef : workspaceImage->windows) {
            frameWindow(getOverviewWindowToShow(windowRef.lock()), WORKSPACEOFFSET, REALTIME);
        }
    }

    if (sentThrottledWindowFrame)
        lastRealtimePreviewFrame = now;

    realtimePreviewFrameQueued = false;

    for (const auto LAYER :
         {ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND, ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM, ZWLR_LAYER_SHELL_V1_LAYER_TOP, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY}) {
        for (const auto& layerRef : MONITOR->m_layerSurfaceLayers[LAYER]) {
            const auto layer = layerRef.lock();
            if (Desktop::View::validMapped(layer) && surfaceTreeHasFrameCallbacks(layer->wlSurface() ? layer->wlSurface()->resource() : nullptr))
                surfaceTreePresent(layer->wlSurface() ? layer->wlSurface()->resource() : nullptr, MONITOR, now);
        }
    }
}

bool CScrollOverview::shouldAllowSurfaceFrame(SP<CWLSurfaceResource> surface, const Time::steady_tp& now) {
    const auto MONITOR = pMonitor.lock();
    if (!MONITOR || closing || !surface)
        return true;

    const auto HLSURFACE = Desktop::View::CWLSurface::fromResource(surface);
    if (!HLSURFACE)
        return true;

    auto view = HLSURFACE->view();
    if (!view)
        return true;

    auto layerOwner  = Desktop::View::CLayerSurface::fromView(view);
    auto windowOwner = Desktop::View::CWindow::fromView(view);

    if (!layerOwner && !windowOwner) {
        if (const auto POPUP = Desktop::View::CPopup::fromView(view)) {
            if (const auto T1OWNER = POPUP->getT1Owner(); T1OWNER && T1OWNER->view()) {
                layerOwner  = Desktop::View::CLayerSurface::fromView(T1OWNER->view());
                windowOwner = Desktop::View::CWindow::fromView(T1OWNER->view());
            }
        }
    }

    if (layerOwner)
        return true;

    auto window = getOverviewWindowToShow(windowOwner);
    if (g_pointerGrabOverview && g_pointerGrabOverview->dragActiveWindow &&
        window == getOverviewWindowToShow(g_pointerGrabOverview->dragActiveWindow.lock()))
        return true;

    if (!window || window->m_monitor != MONITOR)
        return true;

    if (shouldShowPinnedFloatingOverviewWindow(window)) {
        if (sendingOverviewFrameCallbacks)
            return true;

        scheduleRealtimePreviewFrame();
        return false;
    }

    if (!shouldShowOverviewWindow(window) || !window->m_workspace)
        return true;

    const auto ACTIVEIDX = activeWorkspaceIndex();
    const auto SCALE     = scale->value();
    const auto PITCH     = getWorkspaceRenderedPitch2D(MONITOR, SCALE);

    for (size_t workspaceIdx = 0; workspaceIdx < images.size(); ++workspaceIdx) {
        const auto& workspaceImage = images[workspaceIdx];
        if (!workspaceImage || workspaceImage->pWorkspace != window->m_workspace)
            continue;

        if (!isWorkspaceScrolling(workspaceImage->pWorkspace)) {
            const auto fullscreenWindow = getOverviewWindowToShow(Fullscreen::controller()->getFullscreenWindow(workspaceImage->pWorkspace));
            if (shouldShowOverviewWindow(fullscreenWindow) && fullscreenWindow->m_workspace == workspaceImage->pWorkspace && fullscreenWindow != window && !window->isFloating())
                return false;
        }

        const auto WORKSPACEOFFSET = workspaceOverviewOffset(workspaceIdx, ACTIVEIDX, PITCH);
        const auto WINDOWBOX       = getOverviewWindowBox(window, MONITOR, SCALE, viewOffset->value(), WORKSPACEOFFSET);
        if (!overviewBoxIntersectsMonitor(WINDOWBOX, MONITOR))
            return false;

        if (isSelectedWorkspace(workspaceImage->pWorkspace))
            return true;

        if (sendingOverviewFrameCallbacks)
            return true;

        scheduleRealtimePreviewFrame();
        return false;
    }

    return false;
}

bool CScrollOverview::shouldHandleSurfaceDamage(SP<CWLSurfaceResource> surface) {
    const auto MONITOR = pMonitor.lock();
    if (!MONITOR || closing || !surface)
        return true;

    const auto HLSURFACE = Desktop::View::CWLSurface::fromResource(surface);
    if (!HLSURFACE)
        return true;

    auto view = HLSURFACE->view();
    if (!view)
        return true;

    auto layerOwner = Desktop::View::CLayerSurface::fromView(view);
    auto windowOwner = Desktop::View::CWindow::fromView(view);

    if (!layerOwner && !windowOwner) {
        if (const auto POPUP = Desktop::View::CPopup::fromView(view)) {
            if (const auto T1OWNER = POPUP->getT1Owner(); T1OWNER && T1OWNER->view()) {
                layerOwner  = Desktop::View::CLayerSurface::fromView(T1OWNER->view());
                windowOwner = Desktop::View::CWindow::fromView(T1OWNER->view());
            }
        }
    }

    if (layerOwner) {
        if (layerOwner->m_monitor != MONITOR)
            return true;

        if (layerOwner->m_layer > ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM)
            return false;

        markBlurDirty();
        if (isWallpaperSurface(layerOwner, MONITOR))
            markBackdropBlurDirty();
        return true;
    }

    if (!windowOwner)
        return true;

    auto window = getOverviewWindowToShow(windowOwner);
    if (g_pointerGrabOverview && g_pointerGrabOverview->dragActiveWindow &&
        window == getOverviewWindowToShow(g_pointerGrabOverview->dragActiveWindow.lock())) {
        const auto DRAGBOX = g_pointerGrabOverview->draggedWindowGlobalBox();
        if (!DRAGBOX.empty() && !DRAGBOX.intersection(MONITOR->logicalBox()).empty())
            damage();
        return true;
    }

    if (shouldShowPinnedFloatingOverviewWindow(window)) {
        if (window->m_monitor != MONITOR)
            return true;

        if (!realtimePreviewFrameQueued && shouldAllowRealtimePreviewFrame())
            return true;

        scheduleRealtimePreviewFrame();
        return false;
    }

    if (window && window->m_monitor != MONITOR)
        return true;

    if (!shouldShowOverviewWindow(window) || !window->m_workspace)
        return false;

    const auto ACTIVEIDX = activeWorkspaceIndex();
    const auto SCALE     = scale->value();
    const auto PITCH     = getWorkspaceRenderedPitch2D(MONITOR, SCALE);

    for (size_t workspaceIdx = 0; workspaceIdx < images.size(); ++workspaceIdx) {
        const auto& workspaceImage = images[workspaceIdx];
        if (!workspaceImage || workspaceImage->pWorkspace != window->m_workspace)
            continue;

        if (!isWorkspaceScrolling(workspaceImage->pWorkspace)) {
            const auto fullscreenWindow = getOverviewWindowToShow(Fullscreen::controller()->getFullscreenWindow(workspaceImage->pWorkspace));
            if (shouldShowOverviewWindow(fullscreenWindow) && fullscreenWindow->m_workspace == workspaceImage->pWorkspace && fullscreenWindow != window && !window->isFloating())
                return false;
        }

        const auto WORKSPACEOFFSET = workspaceOverviewOffset(workspaceIdx, ACTIVEIDX, PITCH);
        const auto WINDOWBOX       = getOverviewWindowBox(window, MONITOR, SCALE, viewOffset->value(), WORKSPACEOFFSET);
        if (!overviewBoxIntersectsMonitor(WINDOWBOX, MONITOR))
            return false;

        if (isSelectedWorkspace(workspaceImage->pWorkspace)) {
            selectedWorkspaceFramePending = true;
            return true;
        }

        if (!realtimePreviewFrameQueued && shouldAllowRealtimePreviewFrame())
            return true;

        scheduleRealtimePreviewFrame();
        return false;

    }

    return false;
}

void CScrollOverview::render() {
    const auto MONITOR = pMonitor.lock();
    if (!MONITOR)
        return;

    if (g_pointerGrabOverview && g_pointerGrabOverview != this && g_pointerGrabOverview->dragActiveWindow && isOverviewPointerOnMonitor(MONITOR))
        lastMousePosLocal = getOverviewMousePosLocal(MONITOR);

    const bool PREVBLOCKSURFACEFEEDBACK       = g_pHyprRenderer->context().m_blockSurfaceFeedback;
    g_pHyprRenderer->context().m_blockSurfaceFeedback  = true;
    auto restoreSurfaceFeedback               = Hyprutils::Utils::CScopeGuard([PREVBLOCKSURFACEFEEDBACK] { g_pHyprRenderer->context().m_blockSurfaceFeedback = PREVBLOCKSURFACEFEEDBACK; });

    const auto NOW       = Time::steadyNow();
    const auto ACTIVEIDX = activeWorkspaceIndex();
    const auto SCALE     = scale->value();
    const auto PITCH     = getWorkspaceRenderedPitch2D(MONITOR, SCALE);

    const auto VIEWOFFSET = viewOffset->value();
    if (!overviewBlurStateValid || std::abs(lastOverviewBlurScale - SCALE) > 0.001F || lastOverviewBlurViewOffset.distanceSq(VIEWOFFSET) > 0.001F) {
        markBlurDirty();
        overviewBlurStateValid     = true;
        lastOverviewBlurScale      = SCALE;
        lastOverviewBlurViewOffset = VIEWOFFSET;
    }

    const auto WALLPAPERMODE = ScrollOverview::Config::getWallpaperMode(pMonitor.lock());

    if (ScrollOverview::Config::getBlur(pMonitor.lock()) && WALLPAPERMODE != 1) {
        updateBackdropBlurCache(MONITOR, WALLPAPERMODE, NOW);
        if (backdropBlurFB && backdropBlurFB->isAllocated() && backdropBlurFB->getTexture())
            renderBackdropBlurCache(MONITOR);
        else
            renderGlobalWallpaper(g_pHyprRenderer->context(), MONITOR, NOW);
    } else if (WALLPAPERMODE == 0 || WALLPAPERMODE == 2) {
        renderGlobalWallpaper(g_pHyprRenderer->context(), MONITOR, NOW);
    } else
        g_pHyprRenderer->draw(g_pHyprRenderer->context(), CClearPassElement::SClearData{CHyprColor{0.F, 0.F, 0.F, 1.F}}, {});

    Event::bus()->m_events.render.stage.emit(Event::SRenderStageEvent{.stage = RENDER_POST_WALLPAPER, .monitor = MONITOR, .context = g_pHyprRenderer->context()});

    for (size_t workspaceIdx = 0; workspaceIdx < images.size(); ++workspaceIdx) {
        renderWorkspaceBackground(MONITOR, workspaceIdx, ACTIVEIDX, PITCH, SCALE, WALLPAPERMODE, NOW);
    }

    if (workspaceInsertTransition.active && !workspaceInsertTransition.transitionFadeIn) {
        const auto     GHOSTALPHA  = 1.F - std::clamp(workspaceInsertFadeProgress->value(), 0.F, 1.F);
        const Vector2D GHOSTOFFSET = workspaceInsertTransition.transitionOldRelativeOffset * SCALE * MONITOR->m_scale;
        const auto     GHOSTBOX    = getOverviewWorkspaceBox(MONITOR, SCALE, viewOffset->value(), GHOSTOFFSET);

        if (GHOSTALPHA > 0.001F && overviewBoxIntersectsMonitor(GHOSTBOX, MONITOR)) {
            renderOverviewWorkspaceShadow(MONITOR, GHOSTBOX, SCALE, GHOSTALPHA);

            if (WALLPAPERMODE != 0)
                renderWallpaperLayers(MONITOR, GHOSTBOX, SCALE, NOW, GHOSTALPHA);

            renderWidgetLayers(MONITOR, GHOSTBOX, SCALE, NOW);
        }
    }

    const bool NEEDS_PRECOMPUTED_BLUR = hasVisiblePrecomputedBlurWindow(MONITOR, ACTIVEIDX, PITCH, SCALE);
    if (NEEDS_PRECOMPUTED_BLUR && overviewBlurDirty)
        Render::IHyprRenderer::currentPass(g_pHyprRenderer->context()).add(makeUnique<CPreBlurElement>());

    OverviewRender::flushPass(g_pHyprRenderer->context(), MONITOR);

    if (NEEDS_PRECOMPUTED_BLUR)
        overviewBlurDirty = false;

    for (size_t workspaceIdx = 0; workspaceIdx < images.size(); ++workspaceIdx) {
        renderWorkspaceLive(MONITOR, workspaceIdx, ACTIVEIDX, PITCH, SCALE, WALLPAPERMODE, NOW);
    }

    renderWorkspaceLabels(MONITOR, ACTIVEIDX, PITCH, SCALE);
    renderFloorRowLabels(MONITOR, ACTIVEIDX, PITCH, SCALE);

    renderDraggedWindow(MONITOR, ACTIVEIDX, PITCH, SCALE, NOW);
    renderPinnedFloatingWindows(MONITOR, SCALE, NOW);

    for (const auto LAYER : {ZWLR_LAYER_SHELL_V1_LAYER_TOP, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY}) {
        for (auto const& ls : MONITOR->m_layerSurfaceLayers[LAYER]) {
            if (!Desktop::View::validMapped(ls.lock()))
                continue;

            ScrollOverview::Compat::renderLayer(*g_pHyprRenderer, g_pHyprRenderer->context(), ls.lock(), MONITOR, NOW);
        }
    }

    sendOverviewFrameCallbacks(NOW);
}

void CScrollOverview::fullRender() {
    return;
}

void CScrollOverview::invalidateLabels() {
    if (const auto OPENGL = g_pHyprRenderer ? g_pHyprRenderer->glBackend() : WP<Render::GL::CHyprOpenGLImpl>{})
        OPENGL->makeEGLCurrent();
    workspaceLabels.clear();
    damage();
}

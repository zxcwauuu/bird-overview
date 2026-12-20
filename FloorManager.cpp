#include "FloorManager.hpp"

#include "Config.hpp"
#include "IOverview.hpp"

#include <algorithm>
#include <charconv>
#include <format>
#include <limits>
#include <optional>
#include <unordered_map>
#include <vector>

#include <hyprland/src/config/shared/actions/ConfigActions.hpp>
#include <hyprland/src/config/shared/animation/AnimationTree.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/state/WorkspaceState.hpp>
#include <hyprland/src/workspace/HLWorkspace.hpp>
#include <hyprutils/animation/AnimationConfig.hpp>
#include <hyprutils/utils/ScopeGuard.hpp>

namespace {

std::unordered_map<MONITORID, std::unordered_map<int, int>> g_lastSlotByMonitorFloor;
CHyprSignalListener                                         g_workspaceActiveListener;

struct SSavedAnimConfig {
    std::string                                    name;
    Hyprutils::Animation::SAnimationPropertyConfig config;
};

std::string_view trimWhitespace(std::string_view sv) {
    const auto first = sv.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos)
        return {};
    const auto last = sv.find_last_not_of(" \t\r\n");
    return sv.substr(first, last - first + 1);
}

std::optional<std::string> verticalStyleFor(std::string_view rawStyle) {
    const auto style = trimWhitespace(rawStyle);
    if (style.empty())
        return std::string{"slidevert"};

    if (style.starts_with("slidefadevert") || style.starts_with("slidevert"))
        return std::nullopt;

    if (style == "slidefade" || style.starts_with("slidefade ") || style.starts_with("slidefade\t"))
        return "slidefadevert" + std::string{style.substr(9)};

    if (style == "slide" || style.starts_with("slide ") || style.starts_with("slide\t"))
        return "slidevert" + std::string{style.substr(5)};

    return std::nullopt;
}

class CScopedVerticalWorkspaceAnim {
  public:
    CScopedVerticalWorkspaceAnim() {
        auto& animTree = ::Config::animationTree();
        if (!animTree)
            return;

        for (const std::string name : {"workspaces", "workspacesIn", "workspacesOut"}) {
            const auto CONFIG = animTree->getAnimationPropertyConfig(name);
            if (!CONFIG)
                continue;

            if (name != "workspaces" && !CONFIG->overridden)
                continue;

            const auto VALUES = CONFIG->overridden ? CONFIG : CONFIG->pValues.lock();
            const auto STYLE  = verticalStyleFor(VALUES ? std::string_view{VALUES->internalStyle} : std::string_view{});
            if (!STYLE)
                continue;

            m_saved.push_back({.name = name, .config = *CONFIG});

            const bool        ENABLED = VALUES ? (VALUES->internalEnabled != 0) : true;
            const float       SPEED   = VALUES ? VALUES->internalSpeed : 1.F;
            const std::string BEZIER  = VALUES ? VALUES->internalBezier : "default";

            animTree->setConfigForNode(name, ENABLED, SPEED, BEZIER, *STYLE);
        }
    }

    ~CScopedVerticalWorkspaceAnim() {
        auto& animTree = ::Config::animationTree();
        if (!animTree)
            return;

        const auto propagateAnimationValues = [&animTree](const SP<Hyprutils::Animation::SAnimationPropertyConfig>& parent, auto&& self) -> void {
            if (!parent)
                return;

            for (const auto& [name, animation] : animTree->getAnimationConfig()) {
                if (!animation || animation->overridden || animation->pParentAnimation != parent)
                    continue;

                animation->pValues = parent->pValues;
                self(animation, self);
            }
        };

        for (const auto& saved : m_saved) {
            const auto CONFIG = animTree->getAnimationPropertyConfig(saved.name);
            if (!CONFIG)
                continue;

            *CONFIG = saved.config;
            propagateAnimationValues(CONFIG, propagateAnimationValues);
        }
    }

    CScopedVerticalWorkspaceAnim(const CScopedVerticalWorkspaceAnim&)            = delete;
    CScopedVerticalWorkspaceAnim& operator=(const CScopedVerticalWorkspaceAnim&) = delete;

  private:
    std::vector<SSavedAnimConfig> m_saved;
};

struct SParsedTargetArg {
    std::string target;
    bool        silent = false;
    bool        valid  = false;
};

SParsedTargetArg parseTargetAndSilent(const std::string& arg) {
    const auto trimmed = trimWhitespace(arg);
    if (trimmed.empty())
        return {};

    const auto sep = trimmed.find_first_of(" \t");
    if (sep == std::string_view::npos)
        return {.target = std::string{trimmed}, .silent = false, .valid = true};

    const auto target = trimmed.substr(0, sep);
    const auto rest   = trimWhitespace(trimmed.substr(sep));
    if (rest == "silent")
        return {.target = std::string{target}, .silent = true, .valid = true};

    return {};
}

std::optional<int> parsePositiveInt(std::string_view sv) {
    int        value = 0;
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), value);
    if (ec != std::errc{} || ptr != sv.data() + sv.size() || value < 1)
        return std::nullopt;
    return value;
}

std::optional<int> resolveFloorTarget(std::string_view target, int currentFloor) {
    if (target == "up" || target == "prev")
        return std::max(1, currentFloor - 1);
    if (target == "down" || target == "next")
        return currentFloor + 1;
    return parsePositiveInt(target);
}

bool isWorkspaceOwnedByOtherMonitor(int64_t id, const PHLMONITOR& monitor) {
    if (id < 1)
        return false;

    const ::Workspace::SWorkspaceNumberedID wsID{static_cast<::Workspace::WorkspaceIDContainer>(id)};
    const auto                              existing = State::workspaceState()->query().numbered(wsID).run();
    if (!Workspace::valid(existing))
        return false;

    const auto owner = existing->m_monitor.lock();
    return owner && owner != monitor;
}

std::pair<PHLWORKSPACE, bool> findOrCreateNumberedWorkspace(int64_t id, PHLMONITOR monitor) {
    if (id < 1)
        return {nullptr, false};

    const ::Workspace::SWorkspaceNumberedID wsID{static_cast<::Workspace::WorkspaceIDContainer>(id)};
    if (auto existing = State::workspaceState()->query().numbered(wsID).run())
        return {existing, false};

    auto created = State::workspaceState()->createNumbered(wsID, monitor, "", true);
    return {created, created != nullptr};
}

}

namespace ScrollOverview::Floors {

void init() {
    g_lastSlotByMonitorFloor.clear();
    g_workspaceActiveListener = Event::bus()->m_events.workspace.active.listen([](PHLWORKSPACE ws) { rememberWorkspace(ws); });

    for (const auto& w : State::workspaceState()->workspaces()) {
        const auto ws = w.lock();
        if (ws && ws->visible())
            rememberWorkspace(ws);
    }
}

void shutdown() {
    g_workspaceActiveListener.reset();
    g_lastSlotByMonitorFloor.clear();
}

SFloorCoord coordForWorkspace(const PHLWORKSPACE& ws, int stride) {
    if (!ws)
        return {.floor = 1, .slot = 0};

    const auto numbered = ws->numberedID();
    if (!numbered || *numbered < 1)
        return {.floor = 1, .slot = 0};

    const int64_t safeStride = std::max(1, stride);
    const int64_t id         = static_cast<int64_t>(*numbered);
    return {
        .floor = static_cast<int>((id - 1) / safeStride + 1),
        .slot  = static_cast<int>((id - 1) % safeStride + 1),
    };
}

int64_t workspaceIdFor(int floor, int slot, int stride) {
    const int safeStride = std::max(1, stride);
    const int safeFloor  = std::max(1, floor);
    const int safeSlot   = std::clamp(slot, 1, safeStride);
    return static_cast<int64_t>(safeFloor - 1) * safeStride + safeSlot;
}

int rememberedSlot(PHLMONITOR monitor, int floor, int stride) {
    if (!monitor)
        return 1;

    const int          safeStride = std::max(1, stride);
    std::optional<int> remembered;
    if (const auto monIt = g_lastSlotByMonitorFloor.find(monitor->id()); monIt != g_lastSlotByMonitorFloor.end()) {
        if (const auto floorIt = monIt->second.find(floor); floorIt != monIt->second.end()) {
            if (floorIt->second >= 1 && floorIt->second <= safeStride)
                remembered = floorIt->second;
        }
    }

    bool hasAnyOnFloor    = false;
    bool rememberedExists = false;
    int  lowestSlot       = std::numeric_limits<int>::max();

    for (const auto& w : State::workspaceState()->workspaces()) {
        const auto ws = w.lock();
        if (!Workspace::valid(ws) || ws->m_monitor != monitor || ws->type() == Workspace::eWorkspaceType::SPECIAL)
            continue;

        const auto numbered = ws->numberedID();
        if (!numbered || *numbered < 1)
            continue;

        const auto coord = coordForWorkspace(ws, safeStride);
        if (coord.floor != floor)
            continue;

        hasAnyOnFloor = true;
        lowestSlot    = std::min(lowestSlot, coord.slot);
        if (remembered && coord.slot == *remembered)
            rememberedExists = true;
    }

    if (hasAnyOnFloor) {
        if (remembered && rememberedExists)
            return *remembered;
        return lowestSlot;
    }

    const int candidateSlot = remembered.value_or(1);
    if (!isWorkspaceOwnedByOtherMonitor(workspaceIdFor(floor, candidateSlot, safeStride), monitor))
        return candidateSlot;

    for (int slot = 1; slot <= safeStride; ++slot) {
        if (!isWorkspaceOwnedByOtherMonitor(workspaceIdFor(floor, slot, safeStride), monitor))
            return slot;
    }

    return 0;
}

void rememberWorkspace(const PHLWORKSPACE& ws) {
    if (!Workspace::valid(ws) || ws->type() == Workspace::eWorkspaceType::SPECIAL)
        return;

    const auto monitor = ws->m_monitor.lock();
    if (!monitor)
        return;

    const int  stride = Config::getFloorsStride(monitor);
    const auto coord  = coordForWorkspace(ws, stride);
    if (coord.slot < 1)
        return;

    g_lastSlotByMonitorFloor[monitor->id()][coord.floor] = coord.slot;
}

SDispatchResult dispatchFloor(std::string arg) {
    const auto monitor = Desktop::focusState()->monitor();
    if (!monitor)
        return {.success = false, .error = "no active monitor"};

    const int  stride       = Config::getFloorsStride(monitor);
    const int  currentFloor = coordForWorkspace(monitor->m_activeWorkspace, stride).floor;
    const auto targetFloor  = resolveFloorTarget(trimWhitespace(arg), currentFloor);
    if (!targetFloor)
        return {.success = false, .error = "invalid floor argument: " + arg};

    const int slot = rememberedSlot(monitor, *targetFloor, stride);
    if (slot < 1)
        return {.success = false, .error = std::format("all {} workspace slots on floor {} are occupied by other monitors", stride, *targetFloor)};

    const int64_t targetId = workspaceIdFor(*targetFloor, slot, stride);

    auto [targetWs, created] = findOrCreateNumberedWorkspace(targetId, monitor);
    if (!targetWs)
        return {.success = false, .error = std::format("failed to resolve workspace {}", targetId)};

    Hyprutils::Utils::CScopeGuard readyGuard([targetWs, created] {
        if (created && targetWs)
            targetWs->ready();
    });

    if (targetWs == monitor->m_activeWorkspace)
        return {};

    if (const auto overview = scrollOverviewForMonitor(monitor)) {
        overview->focusWorkspaceInOverview(targetWs);
        return {};
    }

    std::optional<CScopedVerticalWorkspaceAnim> scopedAnim;
    if (*targetFloor != currentFloor)
        scopedAnim.emplace();

    const auto result = ::Config::Actions::changeWorkspace(targetWs);
    if (!result)
        return {.success = false, .error = result.error().message};

    return {};
}

SDispatchResult dispatchMoveToFloor(std::string arg) {
    const auto window = Desktop::focusState()->window();
    if (!window)
        return {};

    const auto monitor = window->m_monitor.lock() ? window->m_monitor.lock() : Desktop::focusState()->monitor();
    if (!monitor)
        return {.success = false, .error = "no active monitor"};

    const auto parsed = parseTargetAndSilent(arg);
    if (!parsed.valid)
        return {.success = false, .error = "invalid movetofloor argument: " + arg};

    const int  stride       = Config::getFloorsStride(monitor);
    const int  currentFloor = coordForWorkspace(monitor->m_activeWorkspace, stride).floor;
    const auto targetFloor  = resolveFloorTarget(parsed.target, currentFloor);
    if (!targetFloor)
        return {.success = false, .error = "invalid movetofloor argument: " + arg};

    const int slot = rememberedSlot(monitor, *targetFloor, stride);
    if (slot < 1)
        return {.success = false, .error = std::format("all {} workspace slots on floor {} are occupied by other monitors", stride, *targetFloor)};

    const int64_t targetId = workspaceIdFor(*targetFloor, slot, stride);

    auto [targetWs, created] = findOrCreateNumberedWorkspace(targetId, monitor);
    if (!targetWs)
        return {.success = false, .error = std::format("failed to resolve workspace {}", targetId)};

    Hyprutils::Utils::CScopeGuard readyGuard([targetWs, created] {
        if (created && targetWs)
            targetWs->ready();
    });

    if (targetWs == window->m_workspace)
        return {};

    std::optional<CScopedVerticalWorkspaceAnim> scopedAnim;
    if (!parsed.silent && *targetFloor != currentFloor && !scrollOverviewForMonitor(monitor))
        scopedAnim.emplace();

    const auto result = ::Config::Actions::moveToWorkspace(targetWs, parsed.silent, window);
    if (!result)
        return {.success = false, .error = result.error().message};

    return {};
}

SDispatchResult dispatchWorkspace(std::string arg) {
    const auto monitor = Desktop::focusState()->monitor();
    if (!monitor)
        return {.success = false, .error = "no active monitor"};

    const auto slot = parsePositiveInt(trimWhitespace(arg));
    if (!slot)
        return {.success = false, .error = "invalid workspace argument: " + arg};

    int64_t targetId = *slot;
    if (Config::getFloorsEnabled(monitor)) {
        const int stride = Config::getFloorsStride(monitor);
        if (*slot > stride)
            return {.success = false, .error = std::format("slot {} exceeds floor stride {}", *slot, stride)};

        const int currentFloor = coordForWorkspace(monitor->m_activeWorkspace, stride).floor;
        targetId               = workspaceIdFor(currentFloor, *slot, stride);
    }

    auto [targetWs, created] = findOrCreateNumberedWorkspace(targetId, monitor);
    if (!targetWs)
        return {.success = false, .error = std::format("failed to resolve workspace {}", targetId)};

    Hyprutils::Utils::CScopeGuard readyGuard([targetWs, created] {
        if (created && targetWs)
            targetWs->ready();
    });

    if (targetWs == monitor->m_activeWorkspace)
        return {};

    if (const auto overview = scrollOverviewForMonitor(monitor)) {
        const auto targetMonitor = targetWs->m_monitor.lock();
        if (targetMonitor && targetMonitor != monitor) {
            if (const auto targetOverview = scrollOverviewForMonitor(targetMonitor)) {
                targetOverview->focusWorkspaceInOverview(targetWs);
                return {};
            }
        } else {
            overview->focusWorkspaceInOverview(targetWs);
            return {};
        }
    }

    const auto result = ::Config::Actions::changeWorkspace(targetWs);
    if (!result)
        return {.success = false, .error = result.error().message};

    return {};
}

SDispatchResult dispatchMoveToWorkspace(std::string arg) {
    const auto window = Desktop::focusState()->window();
    if (!window)
        return {};

    const auto monitor = window->m_monitor.lock() ? window->m_monitor.lock() : Desktop::focusState()->monitor();
    if (!monitor)
        return {.success = false, .error = "no active monitor"};

    const auto parsed = parseTargetAndSilent(arg);
    if (!parsed.valid)
        return {.success = false, .error = "invalid movetoworkspace argument: " + arg};

    const auto slot = parsePositiveInt(parsed.target);
    if (!slot)
        return {.success = false, .error = "invalid movetoworkspace argument: " + arg};

    int64_t targetId = *slot;
    if (Config::getFloorsEnabled(monitor)) {
        const int stride = Config::getFloorsStride(monitor);
        if (*slot > stride)
            return {.success = false, .error = std::format("slot {} exceeds floor stride {}", *slot, stride)};

        const int currentFloor = coordForWorkspace(monitor->m_activeWorkspace, stride).floor;
        targetId               = workspaceIdFor(currentFloor, *slot, stride);
    }

    auto [targetWs, created] = findOrCreateNumberedWorkspace(targetId, monitor);
    if (!targetWs)
        return {.success = false, .error = std::format("failed to resolve workspace {}", targetId)};

    Hyprutils::Utils::CScopeGuard readyGuard([targetWs, created] {
        if (created && targetWs)
            targetWs->ready();
    });

    if (targetWs == window->m_workspace)
        return {};

    const auto result = ::Config::Actions::moveToWorkspace(targetWs, parsed.silent, window);
    if (!result)
        return {.success = false, .error = result.error().message};

    return {};
}

}

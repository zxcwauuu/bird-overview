#include "HookManager.hpp"

#include "globals.hpp"

#include <memory>
#include <stdexcept>
#include <utility>

namespace ScrollOverview::Hooks {

CFunctionHook* CHookManager::registerFunctionHook(const std::string& name, EHookGroup group, void* targetAddress, void* replacement, bool enableImmediately) {
    if (name.empty())
        throw std::runtime_error("[scrolloverview] Hook name must not be empty");
    if (m_registry.hasHook(name))
        throw std::runtime_error("[scrolloverview] Duplicate hook registration: " + name);
    if (!targetAddress)
        throw std::runtime_error("[scrolloverview] Null target address for hook: " + name);

    HANDLE         handle = m_handle ? m_handle : SCROLLOVERVIEW_HANDLE;
    CFunctionHook* hook   = HyprlandAPI::createFunctionHook(handle, targetAddress, replacement);
    if (!hook)
        throw std::runtime_error("[scrolloverview] Failed creating hook: " + name);

    if (enableImmediately && !hook->hook()) {
        (void)HyprlandAPI::removeFunctionHook(handle, hook);
        throw std::runtime_error("[scrolloverview] Failed enabling hook: " + name);
    }

    const bool registered = m_registry.registerHook(
        name, group,
        [hook] { return hook->hook(); },
        [hook] { (void)hook->unhook(); },
        [handle, hook] { (void)HyprlandAPI::removeFunctionHook(handle, hook); },
        enableImmediately);

    if (!registered) {
        if (enableImmediately)
            (void)hook->unhook();
        (void)HyprlandAPI::removeFunctionHook(handle, hook);
        throw std::runtime_error("[scrolloverview] Duplicate hook registration: " + name);
    }

    return hook;
}

void CHookManager::registerListener(const std::string& name, Hyprutils::Signal::CHyprSignalListener listener) {
    if (name.empty())
        throw std::runtime_error("[scrolloverview] Listener name must not be empty");
    if (m_registry.hasListener(name))
        throw std::runtime_error("[scrolloverview] Duplicate listener registration: " + name);

    auto       holder     = std::make_shared<Hyprutils::Signal::CHyprSignalListener>(std::move(listener));
    const bool registered = m_registry.registerListener(name, [holder] { holder->reset(); });
    if (!registered) {
        holder->reset();
        throw std::runtime_error("[scrolloverview] Duplicate listener registration: " + name);
    }
}

bool CHookManager::enableGroup(EHookGroup group) {
    return m_registry.enableGroup(group);
}

void CHookManager::disableGroup(EHookGroup group) {
    m_registry.disableGroup(group);
}

bool CHookManager::isGroupActive(EHookGroup group) const {
    return m_registry.isGroupActive(group);
}

bool CHookManager::hasHook(std::string_view name) const {
    return m_registry.hasHook(name);
}

bool CHookManager::hasListener(std::string_view name) const {
    return m_registry.hasListener(name);
}

void CHookManager::detachListeners() {
    m_registry.clearListeners();
}

void CHookManager::shutdown() {
    m_registry.shutdown();
}

CRollbackGuard CHookManager::makeInitGuard() noexcept {
    return CRollbackGuard{m_registry};
}

CHookManager& manager() {
    static CHookManager instance;
    return instance;
}

} // namespace ScrollOverview::Hooks

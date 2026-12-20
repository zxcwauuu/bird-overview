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

    bool hookEnabled = false;
    auto cleanupHook = [&] noexcept {
        if (hookEnabled) {
            try {
                (void)hook->unhook();
            } catch (...) {
            }
            hookEnabled = false;
        }
        try {
            (void)HyprlandAPI::removeFunctionHook(handle, hook);
        } catch (...) {
        }
    };

    if (enableImmediately) {
        bool enabled = false;
        try {
            enabled = hook->hook();
        } catch (...) {
            cleanupHook();
            throw;
        }
        if (!enabled) {
            cleanupHook();
            throw std::runtime_error("[scrolloverview] Failed enabling hook: " + name);
        }
        hookEnabled = true;
    }

    bool registered = false;
    try {
        registered = m_registry.registerHook(
            name, group,
            [hook] { return hook->hook(); },
            [hook] { (void)hook->unhook(); },
            [handle, hook] { (void)HyprlandAPI::removeFunctionHook(handle, hook); },
            enableImmediately);
    } catch (...) {
        cleanupHook();
        throw;
    }

    if (!registered) {
        cleanupHook();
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

void CHookManager::registerCleanup(const std::string& name, std::function<void()> cleanupFn) {
    if (name.empty())
        throw std::runtime_error("[scrolloverview] Cleanup name must not be empty");
    if (m_registry.hasCleanup(name))
        throw std::runtime_error("[scrolloverview] Duplicate cleanup registration: " + name);

    if (!m_registry.registerCleanup(name, std::move(cleanupFn)))
        throw std::runtime_error("[scrolloverview] Duplicate cleanup registration: " + name);
}

bool CHookManager::enableGroup(EHookGroup group) {
    return m_registry.enableGroup(group);
}

void CHookManager::disableGroup(EHookGroup group) noexcept {
    m_registry.disableGroup(group);
}

bool CHookManager::disableHook(const std::string& name) noexcept {
    return m_registry.disableHook(name);
}

bool CHookManager::isHookActive(const std::string& name) const noexcept {
    return m_registry.isHookActive(name);
}

bool CHookManager::isGroupActive(EHookGroup group) const noexcept {
    return m_registry.isGroupActive(group);
}

bool CHookManager::hasHook(std::string_view name) const noexcept {
    return m_registry.hasHook(name);
}

bool CHookManager::hasListener(std::string_view name) const noexcept {
    return m_registry.hasListener(name);
}

bool CHookManager::hasCleanup(std::string_view name) const noexcept {
    return m_registry.hasCleanup(name);
}

void CHookManager::detachListeners() noexcept {
    m_registry.clearListeners();
}

void CHookManager::shutdown() noexcept {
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

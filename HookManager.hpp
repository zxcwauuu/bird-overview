#pragma once

#include "HookManagerCore.hpp"

#include <string>
#include <string_view>

#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprutils/signal/Listener.hpp>

namespace ScrollOverview::Hooks {

class CHookManager {
  public:
    CHookManager() = default;
    ~CHookManager() {
        shutdown();
    }

    CHookManager(const CHookManager&)            = delete;
    CHookManager& operator=(const CHookManager&) = delete;
    CHookManager(CHookManager&&)                 = delete;
    CHookManager& operator=(CHookManager&&)      = delete;

    void           setHandle(HANDLE handle) noexcept { m_handle = handle; }
    CFunctionHook* registerFunctionHook(const std::string& name, EHookGroup group, void* targetAddress, void* replacement, bool enableImmediately = false);
    void           registerListener(const std::string& name, Hyprutils::Signal::CHyprSignalListener listener);

    bool enableGroup(EHookGroup group);
    void disableGroup(EHookGroup group);
    bool isGroupActive(EHookGroup group) const;

    bool hasHook(std::string_view name) const;
    bool hasListener(std::string_view name) const;

    void           detachListeners();
    void           shutdown();
    CRollbackGuard makeInitGuard() noexcept;

  private:
    CHookRegistry m_registry;
    HANDLE        m_handle = nullptr;
};

CHookManager& manager();

} // namespace ScrollOverview::Hooks

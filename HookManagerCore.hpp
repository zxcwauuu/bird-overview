#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ScrollOverview::Hooks {

enum class EHookGroup {
    Persistent,
    OverviewActive,
    NativeDrag,
};

class CHookRegistry {
  public:
    CHookRegistry() = default;
    ~CHookRegistry() {
        shutdown();
    }

    CHookRegistry(const CHookRegistry&)            = delete;
    CHookRegistry& operator=(const CHookRegistry&) = delete;
    CHookRegistry(CHookRegistry&&)                 = delete;
    CHookRegistry& operator=(CHookRegistry&&)      = delete;

    bool registerHook(std::string name, EHookGroup group, std::function<bool()> enableFn, std::function<void()> disableFn, std::function<void()> destroyFn,
                      bool initiallyActive = false) {
        if (name.empty() || hasHook(name))
            return false;

        m_hooks.push_back(SHookEntry{
            .name      = std::move(name),
            .group     = group,
            .enableFn  = std::move(enableFn),
            .disableFn = std::move(disableFn),
            .destroyFn = std::move(destroyFn),
            .active    = initiallyActive,
        });
        return true;
    }

    bool registerListener(std::string name, std::function<void()> resetFn) {
        if (name.empty() || hasListener(name))
            return false;

        m_listeners.push_back(SListenerEntry{
            .name    = std::move(name),
            .resetFn = std::move(resetFn),
        });
        return true;
    }

    bool registerCleanup(std::string name, std::function<void()> cleanupFn) {
        if (name.empty() || hasCleanup(name))
            return false;

        m_cleanups.push_back(SCleanupEntry{
            .name      = std::move(name),
            .cleanupFn = std::move(cleanupFn),
        });
        return true;
    }

    bool enableGroup(EHookGroup group) {
        std::vector<size_t> enabledThisCall;
        try {
            enabledThisCall.reserve(m_hooks.size());
        } catch (...) {
            return false;
        }

        for (size_t i = 0; i < m_hooks.size(); ++i) {
            auto& entry = m_hooks[i];
            if (entry.group != group || entry.active)
                continue;

            bool ok = false;
            try {
                ok = !entry.enableFn || entry.enableFn();
            } catch (...) {
                ok = false;
            }

            if (!ok) {
                for (auto it = enabledThisCall.rbegin(); it != enabledThisCall.rend(); ++it)
                    disableEntry(m_hooks[*it]);
                return false;
            }

            entry.active = true;
            enabledThisCall.push_back(i);
        }

        return true;
    }

    bool disableHook(const std::string& name) noexcept {
        for (auto& entry : m_hooks) {
            if (entry.name == name) {
                if (!entry.active)
                    return false;
                disableEntry(entry);
                return true;
            }
        }
        return false;
    }

    bool isHookActive(const std::string& name) const noexcept {
        for (const auto& entry : m_hooks) {
            if (entry.name == name)
                return entry.active;
        }
        return false;
    }

    void disableGroup(EHookGroup group) noexcept {
        for (auto it = m_hooks.rbegin(); it != m_hooks.rend(); ++it) {
            if (it->group == group && it->active)
                disableEntry(*it);
        }
    }

    bool isGroupActive(EHookGroup group) const noexcept {
        bool foundAny = false;
        for (const auto& entry : m_hooks) {
            if (entry.group != group)
                continue;
            foundAny = true;
            if (!entry.active)
                return false;
        }
        return foundAny;
    }

    bool hasHook(std::string_view name) const noexcept {
        for (const auto& entry : m_hooks) {
            if (entry.name == name)
                return true;
        }
        return false;
    }

    bool hasListener(std::string_view name) const noexcept {
        for (const auto& entry : m_listeners) {
            if (entry.name == name)
                return true;
        }
        return false;
    }

    bool hasCleanup(std::string_view name) const noexcept {
        for (const auto& entry : m_cleanups) {
            if (entry.name == name)
                return true;
        }
        return false;
    }

    size_t hookCount() const noexcept {
        return m_hooks.size();
    }

    size_t listenerCount() const noexcept {
        return m_listeners.size();
    }

    size_t cleanupCount() const noexcept {
        return m_cleanups.size();
    }

    void clearListeners() noexcept {
        auto listeners = std::move(m_listeners);
        m_listeners.clear();

        for (auto it = listeners.rbegin(); it != listeners.rend(); ++it) {
            if (!it->resetFn)
                continue;
            try {
                it->resetFn();
            } catch (...) {
            }
        }
    }

    void clearHooks() noexcept {
        auto hooks = std::move(m_hooks);
        m_hooks.clear();

        for (auto it = hooks.rbegin(); it != hooks.rend(); ++it) {
            if (it->active)
                disableEntry(*it);
            if (!it->destroyFn)
                continue;
            try {
                it->destroyFn();
            } catch (...) {
            }
        }
    }

    void clearCleanups() noexcept {
        auto cleanups = std::move(m_cleanups);
        m_cleanups.clear();

        for (auto it = cleanups.rbegin(); it != cleanups.rend(); ++it) {
            if (!it->cleanupFn)
                continue;
            try {
                it->cleanupFn();
            } catch (...) {
            }
        }
    }

    void shutdown() noexcept {
        clearListeners();
        clearHooks();
        clearCleanups();
    }

  private:
    struct SHookEntry {
        std::string           name;
        EHookGroup            group = EHookGroup::Persistent;
        std::function<bool()> enableFn;
        std::function<void()> disableFn;
        std::function<void()> destroyFn;
        bool                  active = false;
    };

    struct SListenerEntry {
        std::string           name;
        std::function<void()> resetFn;
    };

    struct SCleanupEntry {
        std::string           name;
        std::function<void()> cleanupFn;
    };

    static void disableEntry(SHookEntry& entry) noexcept {
        if (!entry.active)
            return;

        if (entry.disableFn) {
            try {
                entry.disableFn();
            } catch (...) {
            }
        }
        entry.active = false;
    }

    std::vector<SHookEntry>     m_hooks;
    std::vector<SListenerEntry> m_listeners;
    std::vector<SCleanupEntry>  m_cleanups;
};

class CRollbackGuard {
  public:
    explicit CRollbackGuard(CHookRegistry& registry) noexcept : m_registry(&registry) {}
    ~CRollbackGuard() noexcept {
        if (!m_committed && m_registry)
            m_registry->shutdown();
    }

    CRollbackGuard(const CRollbackGuard&)            = delete;
    CRollbackGuard& operator=(const CRollbackGuard&) = delete;
    CRollbackGuard(CRollbackGuard&& other) noexcept : m_registry(other.m_registry), m_committed(other.m_committed) {
        other.m_registry  = nullptr;
        other.m_committed = true;
    }
    CRollbackGuard& operator=(CRollbackGuard&&) = delete;

    void commit() noexcept {
        m_committed = true;
    }

  private:
    CHookRegistry* m_registry  = nullptr;
    bool           m_committed = false;
};

} // namespace ScrollOverview::Hooks

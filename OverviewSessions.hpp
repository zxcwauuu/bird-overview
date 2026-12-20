#pragma once

#include <algorithm>
#include <cstddef>
#include <type_traits>
#include <utility>
#include <vector>

namespace ScrollOverview::Sessions {

template <typename TStrongPtr, typename TWeakPtr>
class COverviewSessionRegistry {
  public:
    using element_type = std::remove_pointer_t<decltype(std::declval<const TStrongPtr&>().get())>;

    const std::vector<TStrongPtr>& overviews() const noexcept {
        return m_overviews;
    }

    bool contains(const TStrongPtr& overview) const {
        return overview && std::ranges::find(m_overviews, overview) != m_overviews.end();
    }

    bool contains(const element_type* overview) const {
        return overview && findByRaw(overview) != m_overviews.end();
    }

    bool registerOverview(const TStrongPtr& overview) {
        if (!overview || std::ranges::find(m_overviews, overview) != m_overviews.end())
            return false;

        m_overviews.emplace_back(overview);
        return true;
    }

    // Removes overview from the registry and both sessions, returning the
    // strong pointer so the caller controls when destruction runs.
    TStrongPtr unregisterOverview(element_type* overview) {
        if (!overview)
            return {};

        const auto it = findByRaw(overview);
        if (it == m_overviews.end())
            return {};

        TStrongPtr removed = *it;
        removeFromCrossMonitorDragSession(overview);
        removeFromAltTabSession(overview);
        std::erase_if(m_overviews, [overview](const auto& candidate) { return candidate.get() == overview; });
        return removed;
    }

    // Clears registry and sessions first, returning the strong pointers so the
    // caller can clear external context references before destruction runs.
    std::vector<TStrongPtr> clearAll() {
        m_crossMonitorDragSession.clear();
        m_altTabSession.clear();
        auto overviews = std::move(m_overviews);
        m_overviews.clear();
        return overviews;
    }

    template <typename Fn>
    void forEach(Fn&& fn) const {
        const auto snapshot = m_overviews;
        for (const auto& overview : snapshot) {
            if (overview)
                fn(overview);
        }
    }

    template <typename CloseFn>
    void closeAll(CloseFn&& closeFn) const {
        forEach(std::forward<CloseFn>(closeFn));
    }

    void markCrossMonitorDragSession(element_type* source, const TStrongPtr& destination) {
        if (!source || !destination || source == destination.get())
            return;

        pruneCrossMonitorDragSession();

        const auto sourceIt = findByRaw(source);
        if (sourceIt == m_overviews.end() || std::ranges::find(m_overviews, destination) == m_overviews.end())
            return;

        const bool sourceInSession =
            std::ranges::any_of(m_crossMonitorDragSession, [source](const auto& ref) { return ref.lock().get() == source; });
        if (!sourceInSession)
            m_crossMonitorDragSession = {TWeakPtr{*sourceIt}};

        const bool destinationInSession =
            std::ranges::any_of(m_crossMonitorDragSession, [&destination](const auto& ref) { return ref.lock() == destination; });
        if (!destinationInSession)
            m_crossMonitorDragSession.emplace_back(destination);
    }

    void pruneCrossMonitorDragSession() {
        std::erase_if(m_crossMonitorDragSession, [this](const auto& ref) {
            const auto overview = ref.lock();
            return !overview || std::ranges::find(m_overviews, overview) == m_overviews.end();
        });

        if (m_crossMonitorDragSession.size() < 2)
            m_crossMonitorDragSession.clear();
    }

    template <typename CloseFn>
    bool closeCrossMonitorDragSession(CloseFn&& closeFn) {
        pruneCrossMonitorDragSession();
        if (m_crossMonitorDragSession.empty())
            return false;

        std::vector<TStrongPtr> members;
        members.reserve(m_crossMonitorDragSession.size());
        for (const auto& ref : m_crossMonitorDragSession) {
            if (const auto overview = ref.lock())
                members.emplace_back(overview);
        }

        for (const auto& overview : members)
            closeFn(overview);

        pruneCrossMonitorDragSession();
        return true;
    }

    void removeFromCrossMonitorDragSession(element_type* overview) {
        if (!overview)
            return;

        std::erase_if(m_crossMonitorDragSession, [this, overview](const auto& ref) {
            const auto member = ref.lock();
            return !member || member.get() == overview || std::ranges::find(m_overviews, member) == m_overviews.end();
        });
        if (m_crossMonitorDragSession.size() < 2)
            m_crossMonitorDragSession.clear();
    }

    void addToAltTabSession(element_type* overview) {
        if (!overview)
            return;

        pruneAltTabSession();

        const auto it = findByRaw(overview);
        if (it == m_overviews.end())
            return;

        const bool present = std::ranges::any_of(m_altTabSession, [overview](const auto& ref) { return ref.lock().get() == overview; });
        if (!present)
            m_altTabSession.emplace_back(*it);
    }

    void pruneAltTabSession() {
        std::erase_if(m_altTabSession, [this](const auto& ref) {
            const auto overview = ref.lock();
            return !overview || std::ranges::find(m_overviews, overview) == m_overviews.end();
        });
    }

    void removeFromAltTabSession(element_type* overview) {
        if (!overview)
            return;

        std::erase_if(m_altTabSession, [this, overview](const auto& ref) {
            const auto member = ref.lock();
            return !member || member.get() == overview || std::ranges::find(m_overviews, member) == m_overviews.end();
        });
    }

    template <typename CloseFn>
    bool closeAltTabSession(CloseFn&& closeFn) {
        pruneAltTabSession();
        if (m_altTabSession.empty())
            return false;

        std::vector<TStrongPtr> members;
        members.reserve(m_altTabSession.size());
        for (const auto& ref : m_altTabSession) {
            if (const auto overview = ref.lock())
                members.emplace_back(overview);
        }

        m_altTabSession.clear();

        for (const auto& overview : members)
            closeFn(overview);

        return true;
    }

    size_t crossMonitorDragSessionSize() const noexcept {
        return m_crossMonitorDragSession.size();
    }

    size_t altTabSessionSize() const noexcept {
        return m_altTabSession.size();
    }

  private:
    auto findByRaw(const element_type* overview) const {
        return std::ranges::find_if(m_overviews, [overview](const auto& candidate) { return candidate.get() == overview; });
    }

    std::vector<TStrongPtr> m_overviews;
    std::vector<TWeakPtr>   m_crossMonitorDragSession;
    std::vector<TWeakPtr>   m_altTabSession;
};

} // namespace ScrollOverview::Sessions

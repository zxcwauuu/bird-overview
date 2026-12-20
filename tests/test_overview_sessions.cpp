#include "../OverviewSessions.hpp"
#include "../SwipeState.hpp"
#include "test_harness.hpp"

#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {

using namespace ScrollOverview::Swipe;
using Registry = ScrollOverview::Sessions::COverviewSessionRegistry<std::shared_ptr<struct SFakeOverview>, std::weak_ptr<struct SFakeOverview>>;

struct SFakeOverview {
    std::string name;
    int         closeCount       = 0;
    int         altTabResetCount = 0;
    bool        altTabMode       = false;
    bool        closing          = false;
    bool        isSwiping        = false;
    bool        closeApplied     = false;
    bool        selectionCommit  = false;
    int*        destroyedCounter = nullptr;

    explicit SFakeOverview(std::string n, int* destroyed = nullptr) : name(std::move(n)), destroyedCounter(destroyed) {}
    ~SFakeOverview() {
        if (destroyedCounter)
            ++(*destroyedCounter);
    }

    void close() {
        ++closeCount;
        closing   = true;
        isSwiping = false;
    }

    void reopen() {
        closing   = false;
        isSwiping = false;
    }

    void setAltTabMode(bool enabled) {
        altTabMode = enabled;
        if (!enabled)
            ++altTabResetCount;
    }
};

struct SSwipeDriver {
    bool                       closing           = false;
    bool                       closeApplied      = false;
    bool                       isSwiping         = false;
    float                      scale             = 1.0F;
    float                      targetScale       = 0.5F;
    int                        selectedWorkspace = 1;
    std::optional<SSwipeState> state;
    ESwipeCancelAction         lastCancelAction = ESwipeCancelAction::None;

    void begin(bool createdByGesture) {
        const auto s = beginSwipeTransition(createdByGesture, closing);
        state        = s;
        isSwiping    = s.isSwiping;
        if (s.cancelPendingCloseRemoval) {
            closing      = false;
            closeApplied = false;
        }
    }

    void update(double delta, int distance) {
        const bool closingSwipe = state ? state->swipeClosing : closing;
        if (const auto next = computeSwipeScale(delta, distance, targetScale, closingSwipe, closeApplied)) {
            isSwiping = true;
            scale     = *next;
        }
    }

    ESwipeEndAction end(int pendingWorkspace) {
        isSwiping = false;
        const auto s = std::exchange(state, std::nullopt);
        const auto action = finishSwipeTransition(s, closing);
        if (action == ESwipeEndAction::CommitClose) {
            selectedWorkspace = pendingWorkspace;
            closing           = true;
            closeApplied      = true;
        } else {
            scale = targetScale;
        }
        return action;
    }

    ESwipeCancelAction cancel() {
        isSwiping = false;
        const auto s = std::exchange(state, std::nullopt);
        lastCancelAction = cancelSwipeTransition(s);
        if (lastCancelAction == ESwipeCancelAction::DismissTransient || lastCancelAction == ESwipeCancelAction::RestoreClosing)
            closing = true;
        return lastCancelAction;
    }
};

bool approxEq(float a, float b, float eps = 1e-5F) {
    return std::fabs(a - b) <= eps;
}

} // namespace

TEST_CASE("SwipeState beginSwipeTransition computes swipeClosing and cancelPendingCloseRemoval") {
    const auto openNew = beginSwipeTransition(true, false);
    CHECK(openNew.isSwiping);
    CHECK(openNew.createdByGesture);
    CHECK(!openNew.wasClosing);
    CHECK(!openNew.swipeClosing);
    CHECK(!openNew.cancelPendingCloseRemoval);

    const auto closeOpen = beginSwipeTransition(false, false);
    CHECK(closeOpen.isSwiping);
    CHECK(!closeOpen.createdByGesture);
    CHECK(!closeOpen.wasClosing);
    CHECK(closeOpen.swipeClosing);
    CHECK(!closeOpen.cancelPendingCloseRemoval);

    const auto interruptClosing = beginSwipeTransition(false, true);
    CHECK(interruptClosing.isSwiping);
    CHECK(!interruptClosing.createdByGesture);
    CHECK(interruptClosing.wasClosing);
    CHECK(!interruptClosing.swipeClosing);
    CHECK(interruptClosing.cancelPendingCloseRemoval);

    const auto recreatedDuringClosing = beginSwipeTransition(true, true);
    CHECK(recreatedDuringClosing.isSwiping);
    CHECK(!recreatedDuringClosing.swipeClosing);
    CHECK(!recreatedDuringClosing.cancelPendingCloseRemoval);
}

TEST_CASE("SwipeState computeSwipeScale interpolates, clamps, and guards invalid inputs") {
    // Opening swipe: 0 -> 1.0, half -> 0.75, full -> 0.5
    CHECK(approxEq(*computeSwipeScale(0.0, 200, 0.5F, false), 1.0F));
    CHECK(approxEq(*computeSwipeScale(100.0, 200, 0.5F, false), 0.75F));
    CHECK(approxEq(*computeSwipeScale(200.0, 200, 0.5F, false), 0.5F));
    CHECK(approxEq(*computeSwipeScale(-50.0, 200, 0.5F, false), 1.0F));
    CHECK(approxEq(*computeSwipeScale(500.0, 200, 0.5F, false), 0.5F));

    // Closing swipe: 0 -> 0.5, half -> 0.75, full -> 1.0
    CHECK(approxEq(*computeSwipeScale(0.0, 200, 0.5F, true), 0.5F));
    CHECK(approxEq(*computeSwipeScale(100.0, 200, 0.5F, true), 0.75F));
    CHECK(approxEq(*computeSwipeScale(200.0, 200, 0.5F, true), 1.0F));
    CHECK(approxEq(*computeSwipeScale(-50.0, 200, 0.5F, true), 0.5F));
    CHECK(approxEq(*computeSwipeScale(500.0, 200, 0.5F, true), 1.0F));

    // Guards: closeApplied, invalid distance, non-finite delta
    CHECK(!computeSwipeScale(100.0, 200, 0.5F, false, true).has_value());
    CHECK(!computeSwipeScale(100.0, 0, 0.5F, false).has_value());
    CHECK(!computeSwipeScale(100.0, -10, 0.5F, false).has_value());
    CHECK(!computeSwipeScale(std::numeric_limits<double>::quiet_NaN(), 200, 0.5F, false).has_value());
    CHECK(!computeSwipeScale(std::numeric_limits<double>::infinity(), 200, 0.5F, false).has_value());
}

TEST_CASE("SwipeState end, cancel, m_isSwiping reset, and 0-delta close removal guard") {
    // 1. Cancel newly created gesture -> DismissTransient, never commits selection.
    {
        SSwipeDriver d;
        d.begin(true);
        CHECK(d.isSwiping);
        d.update(100.0, 200);
        CHECK(approxEq(d.scale, 0.75F));
        CHECK(d.cancel() == ESwipeCancelAction::DismissTransient);
        CHECK(!d.isSwiping);
        CHECK(d.closing);
        CHECK_EQ(d.selectedWorkspace, 1);
    }

    // 2. Cancel closing gesture on already-open overview -> RestoreOpen, never commits selection.
    {
        SSwipeDriver d;
        d.scale = 0.5F;
        d.begin(false);
        CHECK(d.isSwiping);
        d.update(150.0, 200);
        CHECK(approxEq(d.scale, 0.875F));
        CHECK(d.cancel() == ESwipeCancelAction::RestoreOpen);
        CHECK(!d.isSwiping);
        CHECK(!d.closing);
        CHECK_EQ(d.selectedWorkspace, 1);
    }

    // 3. Cancel gesture interrupting closing animation -> RestoreClosing, never commits selection.
    {
        SSwipeDriver d;
        d.closing = true;
        d.begin(false);
        CHECK(!d.closing);
        CHECK(d.isSwiping);
        d.update(80.0, 200);
        CHECK(d.cancel() == ESwipeCancelAction::RestoreClosing);
        CHECK(!d.isSwiping);
        CHECK(d.closing);
        CHECK_EQ(d.selectedWorkspace, 1);
    }

    // 4. End closing gesture -> CommitClose commits selection and resets m_isSwiping.
    {
        SSwipeDriver d;
        d.begin(false);
        d.update(200.0, 200);
        CHECK(d.end(3) == ESwipeEndAction::CommitClose);
        CHECK(!d.isSwiping);
        CHECK(d.closing);
        CHECK_EQ(d.selectedWorkspace, 3);
    }

    // 5. End opening gesture -> AnimateOpen leaves overview open and resets m_isSwiping.
    {
        SSwipeDriver d;
        d.begin(true);
        d.update(200.0, 200);
        CHECK(d.end(3) == ESwipeEndAction::AnimateOpen);
        CHECK(!d.isSwiping);
        CHECK(!d.closing);
        CHECK_EQ(d.selectedWorkspace, 1);
        CHECK(approxEq(d.scale, 0.5F));
    }

    // 6. Cancel without active state -> None.
    CHECK(cancelSwipeTransition(std::nullopt) == ESwipeCancelAction::None);
    CHECK(finishSwipeTransition(std::nullopt, true) == ESwipeEndAction::CommitClose);
    CHECK(finishSwipeTransition(std::nullopt, false) == ESwipeEndAction::AnimateOpen);

    // 7. 0-delta close removal guard.
    CHECK(shouldScheduleImmediateCloseRemoval(false, false));
    CHECK(!shouldScheduleImmediateCloseRemoval(true, false));
    CHECK(!shouldScheduleImmediateCloseRemoval(false, true));
    CHECK(!shouldScheduleImmediateCloseRemoval(true, true));
}

TEST_CASE("Alt+Tab session closes only participating monitors and is idempotent") {
    Registry reg;
    auto     dp1 = std::make_shared<SFakeOverview>("DP-1");
    auto     dp2 = std::make_shared<SFakeOverview>("DP-2");
    auto     dp3 = std::make_shared<SFakeOverview>("DP-3");

    CHECK(reg.registerOverview(dp1));
    CHECK(reg.registerOverview(dp2));
    CHECK(reg.registerOverview(dp3));
    CHECK(!reg.registerOverview(dp1)); // duplicate rejected
    CHECK(!reg.registerOverview(nullptr));

    // Unregistered overview cannot join Alt+Tab session.
    auto outsider = std::make_shared<SFakeOverview>("OUTSIDER");
    reg.addToAltTabSession(outsider.get());
    CHECK_EQ(reg.altTabSessionSize(), size_t{0});

    // Single-monitor Alt+Tab closes only dp1, leaving dp2 and dp3 untouched.
    dp1->setAltTabMode(true);
    reg.addToAltTabSession(dp1.get());
    reg.addToAltTabSession(dp1.get()); // duplicate ignored
    CHECK_EQ(reg.altTabSessionSize(), size_t{1});

    CHECK(reg.closeAltTabSession([](const auto& o) {
        o->setAltTabMode(false);
        o->close();
    }));
    CHECK_EQ(dp1->closeCount, 1);
    CHECK(!dp1->altTabMode);
    CHECK_EQ(dp1->altTabResetCount, 1);
    CHECK_EQ(dp2->closeCount, 0);
    CHECK_EQ(dp3->closeCount, 0);

    // Idempotent second close.
    CHECK(!reg.closeAltTabSession([](const auto& o) { o->close(); }));
    CHECK_EQ(dp1->closeCount, 1);

    // Multi-monitor `alttab all` closes dp1 and dp2, leaving unrelated dp3 open.
    dp1->reopen();
    dp1->setAltTabMode(true);
    dp2->setAltTabMode(true);
    reg.addToAltTabSession(dp1.get());
    reg.addToAltTabSession(dp2.get());
    CHECK_EQ(reg.altTabSessionSize(), size_t{2});

    CHECK(reg.closeAltTabSession([](const auto& o) {
        o->setAltTabMode(false);
        o->close();
    }));
    CHECK_EQ(dp1->closeCount, 2);
    CHECK_EQ(dp2->closeCount, 1);
    CHECK_EQ(dp3->closeCount, 0);
    CHECK_EQ(reg.altTabSessionSize(), size_t{0});
}

TEST_CASE("Cross-monitor drag session enforces < 2 pruning and Escape/cancel cleanup") {
    Registry reg;
    auto     m1 = std::make_shared<SFakeOverview>("M1");
    auto     m2 = std::make_shared<SFakeOverview>("M2");
    auto     m3 = std::make_shared<SFakeOverview>("M3");
    auto     m4 = std::make_shared<SFakeOverview>("M4");

    reg.registerOverview(m1);
    reg.registerOverview(m2);
    reg.registerOverview(m3);
    reg.registerOverview(m4);

    // Self-drag and null/unregistered ignored.
    reg.markCrossMonitorDragSession(m1.get(), m1);
    reg.markCrossMonitorDragSession(nullptr, m2);
    reg.markCrossMonitorDragSession(m1.get(), nullptr);
    CHECK_EQ(reg.crossMonitorDragSessionSize(), size_t{0});

    // 2-monitor drag: removing source clears the entire session (< 2 rule).
    reg.markCrossMonitorDragSession(m1.get(), m2);
    CHECK_EQ(reg.crossMonitorDragSessionSize(), size_t{2});
    reg.removeFromCrossMonitorDragSession(m1.get());
    CHECK_EQ(reg.crossMonitorDragSessionSize(), size_t{0});
    CHECK(!reg.closeCrossMonitorDragSession([](const auto& o) { o->close(); }));

    // 3-monitor drag: removing destination m2 leaves {m1, m3}; closing affects only {m1, m3}.
    reg.markCrossMonitorDragSession(m1.get(), m2);
    reg.markCrossMonitorDragSession(m1.get(), m3);
    CHECK_EQ(reg.crossMonitorDragSessionSize(), size_t{3});
    reg.removeFromCrossMonitorDragSession(m2.get());
    CHECK_EQ(reg.crossMonitorDragSessionSize(), size_t{2});

    CHECK(reg.closeCrossMonitorDragSession([](const auto& o) { o->close(); }));
    CHECK_EQ(m1->closeCount, 1);
    CHECK_EQ(m2->closeCount, 0);
    CHECK_EQ(m3->closeCount, 1);
    CHECK_EQ(m4->closeCount, 0);
}

TEST_CASE("Monitor disconnect, rapid reopen, re-entrant closeAll, and clearAll unload") {
    int      destroyed = 0;
    Registry reg;

    {
        auto m1 = std::make_shared<SFakeOverview>("M1", &destroyed);
        auto m2 = std::make_shared<SFakeOverview>("M2", &destroyed);
        auto m3 = std::make_shared<SFakeOverview>("M3", &destroyed);

        reg.registerOverview(m1);
        reg.registerOverview(m2);
        reg.registerOverview(m3);
        reg.markCrossMonitorDragSession(m1.get(), m2);
        reg.addToAltTabSession(m1.get());
        reg.addToAltTabSession(m2.get());

        // Disconnect m1: cleans both sessions while returning strong ref to keep alive.
        auto removed = reg.unregisterOverview(m1.get());
        CHECK(removed == m1);
        CHECK(!reg.contains(m1.get()));
        CHECK_EQ(reg.overviews().size(), size_t{2});
        CHECK_EQ(reg.crossMonitorDragSessionSize(), size_t{0}); // m2 alone < 2 -> cleared
        CHECK_EQ(reg.altTabSessionSize(), size_t{1});           // m2 survives in Alt+Tab
        CHECK_EQ(destroyed, 0);
        removed.reset();
        m1.reset();
        CHECK_EQ(destroyed, 1);

        // Rapid open -> close -> open cycle on surviving m2.
        m2->close();
        CHECK(m2->closing);
        m2->reopen();
        CHECK(!m2->closing);
        CHECK(!m2->isSwiping);

        // Re-entrant closeAll safely unregisters m3 inside callback.
        reg.closeAll([&](const auto& o) {
            o->close();
            if (o == m3)
                (void)reg.unregisterOverview(o.get());
        });
        CHECK_EQ(m2->closeCount, 2);
        CHECK_EQ(m3->closeCount, 1);
        CHECK_EQ(reg.overviews().size(), size_t{1});

        // clearAll empties registry and sessions before caller destroys strong refs.
        auto leftover = reg.clearAll();
        CHECK(reg.overviews().empty());
        CHECK_EQ(reg.altTabSessionSize(), size_t{0});
        CHECK_EQ(reg.crossMonitorDragSessionSize(), size_t{0});
        CHECK_EQ(leftover.size(), size_t{1});
        CHECK_EQ(destroyed, 1);
        leftover.clear();
        m2.reset();
        m3.reset();
    }

    CHECK_EQ(destroyed, 3);
}

RUN_TEST_SUITE("OverviewSessions & SwipeState Tests")

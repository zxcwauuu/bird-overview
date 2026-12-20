#include "../HookManagerCore.hpp"
#include "test_harness.hpp"

#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

using ScrollOverview::Hooks::CHookRegistry;
using ScrollOverview::Hooks::CRollbackGuard;
using ScrollOverview::Hooks::EHookGroup;

static_assert(!std::is_copy_constructible_v<CHookRegistry>);
static_assert(!std::is_copy_assignable_v<CHookRegistry>);
static_assert(!std::is_move_constructible_v<CHookRegistry>);
static_assert(!std::is_move_assignable_v<CHookRegistry>);
static_assert(!std::is_copy_constructible_v<CRollbackGuard>);
static_assert(!std::is_copy_assignable_v<CRollbackGuard>);
static_assert(std::is_move_constructible_v<CRollbackGuard>);

TEST_CASE("registration guards reject empty and duplicate hook/listener keys") {
    int           destroyed = 0;
    CHookRegistry reg;

    CHECK(!reg.registerHook("", EHookGroup::Persistent, nullptr, nullptr, [&] { ++destroyed; }));
    CHECK(!reg.registerListener("", [&] { ++destroyed; }));
    CHECK_EQ(reg.hookCount(), size_t{0});
    CHECK_EQ(reg.listenerCount(), size_t{0});

    CHECK(reg.registerHook("h1", EHookGroup::Persistent, [] { return true; }, nullptr, nullptr));
    CHECK(!reg.registerHook("h1", EHookGroup::OverviewActive, nullptr, nullptr, [&] { ++destroyed; }));
    CHECK(reg.hasHook("h1"));
    CHECK(!reg.hasHook("h2"));
    CHECK_EQ(reg.hookCount(), size_t{1});

    CHECK(reg.registerListener("l1", [] {}));
    CHECK(!reg.registerListener("l1", [&] { ++destroyed; }));
    CHECK(reg.hasListener("l1"));
    CHECK(!reg.hasListener("l2"));
    CHECK_EQ(reg.listenerCount(), size_t{1});
    CHECK_EQ(destroyed, 0);
}

TEST_CASE("enableGroup rolls back atomically in reverse order when a hook returns false") {
    std::vector<std::string> events;
    CHookRegistry            reg;

    CHECK(reg.registerHook(
        "a", EHookGroup::OverviewActive,
        [&] {
            events.push_back("enable:a");
            return true;
        },
        [&] { events.push_back("disable:a"); },
        [&] { events.push_back("destroy:a"); }));
    CHECK(reg.registerHook(
        "b", EHookGroup::OverviewActive,
        [&] {
            events.push_back("enable:b");
            return true;
        },
        [&] { events.push_back("disable:b"); },
        [&] { events.push_back("destroy:b"); }));
    CHECK(reg.registerHook(
        "c", EHookGroup::OverviewActive,
        [&] {
            events.push_back("enable:c");
            return false;
        },
        [&] { events.push_back("disable:c"); },
        [&] { events.push_back("destroy:c"); }));

    CHECK(!reg.isGroupActive(EHookGroup::OverviewActive));
    CHECK(!reg.enableGroup(EHookGroup::OverviewActive));
    CHECK(!reg.isGroupActive(EHookGroup::OverviewActive));

    const std::vector<std::string> expected = {
        "enable:a", "enable:b", "enable:c", "disable:b", "disable:a",
    };
    CHECK(events == expected);
}

TEST_CASE("enableGroup rolls back atomically when a hook throws mid-group") {
    std::vector<std::string> events;
    CHookRegistry            reg;

    CHECK(reg.registerHook(
        "p", EHookGroup::Persistent,
        [&] {
            events.push_back("enable:p");
            return true;
        },
        [&] { events.push_back("disable:p"); },
        nullptr, true));
    CHECK(reg.registerHook(
        "x", EHookGroup::OverviewActive,
        [&] {
            events.push_back("enable:x");
            return true;
        },
        [&] { events.push_back("disable:x"); },
        nullptr));
    CHECK(reg.registerHook(
        "y", EHookGroup::OverviewActive,
        [&]() -> bool {
            events.push_back("enable:y");
            throw std::runtime_error("hook boom");
        },
        [&] { events.push_back("disable:y"); },
        nullptr));

    CHECK(reg.isGroupActive(EHookGroup::Persistent));
    CHECK(!reg.enableGroup(EHookGroup::OverviewActive));
    CHECK(!reg.isGroupActive(EHookGroup::OverviewActive));
    // Unrelated persistent group must stay untouched.
    CHECK(reg.isGroupActive(EHookGroup::Persistent));

    const std::vector<std::string> expected = {"enable:x", "enable:y", "disable:x"};
    CHECK(events == expected);
}

TEST_CASE("enableGroup, disableGroup, clearListeners, clearHooks, and shutdown are idempotent") {
    int           enables  = 0;
    int           disables = 0;
    int           destroys = 0;
    int           resets   = 0;
    CHookRegistry reg;

    CHECK(reg.registerHook(
        "h", EHookGroup::NativeDrag,
        [&] {
            ++enables;
            return true;
        },
        [&] { ++disables; },
        [&] { ++destroys; }));
    CHECK(reg.registerListener("l", [&] { ++resets; }));

    // Empty group reports inactive and enables trivially.
    CHECK(!reg.isGroupActive(EHookGroup::OverviewActive));
    CHECK(reg.enableGroup(EHookGroup::OverviewActive));

    CHECK(reg.enableGroup(EHookGroup::NativeDrag));
    CHECK(reg.enableGroup(EHookGroup::NativeDrag));
    CHECK_EQ(enables, 1);
    CHECK(reg.isGroupActive(EHookGroup::NativeDrag));

    reg.disableGroup(EHookGroup::NativeDrag);
    reg.disableGroup(EHookGroup::NativeDrag);
    CHECK_EQ(disables, 1);
    CHECK(!reg.isGroupActive(EHookGroup::NativeDrag));

    reg.clearListeners();
    reg.clearListeners();
    CHECK_EQ(resets, 1);
    CHECK_EQ(reg.listenerCount(), size_t{0});

    reg.clearHooks();
    reg.clearHooks();
    CHECK_EQ(destroys, 1);
    CHECK_EQ(reg.hookCount(), size_t{0});

    reg.shutdown();
    reg.shutdown();
    CHECK_EQ(disables, 1);
    CHECK_EQ(destroys, 1);
    CHECK_EQ(resets, 1);
}

TEST_CASE("teardown resets listeners and disables/destroys hooks in reverse registration order") {
    std::vector<std::string> events;
    CHookRegistry            reg;

    CHECK(reg.registerListener("l1", [&] { events.push_back("reset:l1"); }));
    CHECK(reg.registerListener("l2", [&] {
        events.push_back("reset:l2");
        throw std::runtime_error("ignored");
    }));
    CHECK(reg.registerListener("l3", [&] { events.push_back("reset:l3"); }));

    CHECK(reg.registerHook(
        "h1", EHookGroup::Persistent, nullptr,
        [&] { events.push_back("disable:h1"); },
        [&] { events.push_back("destroy:h1"); },
        true));
    CHECK(reg.registerHook(
        "h2", EHookGroup::OverviewActive, nullptr,
        [&] {
            events.push_back("disable:h2");
            throw 7;
        },
        [&] {
            events.push_back("destroy:h2");
            throw std::runtime_error("ignored");
        },
        true));
    CHECK(reg.registerHook(
        "h3", EHookGroup::NativeDrag, nullptr,
        [&] { events.push_back("disable:h3"); },
        [&] { events.push_back("destroy:h3"); },
        false));

    reg.shutdown();

    const std::vector<std::string> expected = {
        "reset:l3", "reset:l2", "reset:l1",
        "destroy:h3",
        "disable:h2", "destroy:h2",
        "disable:h1", "destroy:h1",
    };
    CHECK(events == expected);
}

TEST_CASE("CRollbackGuard rolls back partial init and preserves hooks after commit") {
    {
        int           disabled  = 0;
        int           destroyed = 0;
        int           reset     = 0;
        CHookRegistry reg;

        {
            CRollbackGuard guard(reg);
            CHECK(reg.registerHook("h1", EHookGroup::Persistent, nullptr, [&] { ++disabled; }, [&] { ++destroyed; }, true));
            CHECK(reg.registerListener("l1", [&] { ++reset; }));
            // Moved guard assumes ownership; moved-from guard does nothing.
            CRollbackGuard moved(std::move(guard));
            (void)moved;
        }

        CHECK_EQ(reg.hookCount(), size_t{0});
        CHECK_EQ(reg.listenerCount(), size_t{0});
        CHECK_EQ(disabled, 1);
        CHECK_EQ(destroyed, 1);
        CHECK_EQ(reset, 1);
    }

    {
        int           destroyed = 0;
        CHookRegistry reg;

        {
            CRollbackGuard guard(reg);
            CHECK(reg.registerHook("h1", EHookGroup::Persistent, nullptr, nullptr, [&] { ++destroyed; }, true));
            guard.commit();
        }

        CHECK_EQ(reg.hookCount(), size_t{1});
        CHECK_EQ(destroyed, 0);
        reg.shutdown();
        CHECK_EQ(destroyed, 1);
    }
}

TEST_CASE("hooks and listeners can be cleanly re-registered across plugin reload lifecycle") {
    int           cycle1Destroyed = 0;
    int           cycle2Enabled   = 0;
    CHookRegistry reg;

    CHECK(reg.registerHook("changeWorkspace", EHookGroup::Persistent, nullptr, nullptr, [&] { ++cycle1Destroyed; }, true));
    CHECK(reg.registerListener("render.pre", [] {}));
    reg.shutdown();

    CHECK_EQ(cycle1Destroyed, 1);
    CHECK(!reg.hasHook("changeWorkspace"));
    CHECK(!reg.hasListener("render.pre"));

    CHECK(reg.registerHook(
        "changeWorkspace", EHookGroup::Persistent,
        [&] {
            ++cycle2Enabled;
            return true;
        },
        nullptr, nullptr, false));
    CHECK(reg.registerListener("render.pre", [] {}));
    CHECK(reg.enableGroup(EHookGroup::Persistent));
    CHECK_EQ(cycle2Enabled, 1);
    CHECK(reg.hasHook("changeWorkspace"));
    CHECK(reg.hasListener("render.pre"));
}

TEST_CASE("disableHook updates active state and prevents double unhook on shutdown") {
    int           disables  = 0;
    int           destroys  = 0;
    int           otherDis  = 0;
    CHookRegistry reg;

    CHECK(reg.registerHook("changeWorkspace", EHookGroup::Persistent, nullptr, [&] { ++disables; }, [&] { ++destroys; }, true));
    CHECK(reg.registerHook("renderRect", EHookGroup::Persistent, nullptr, [&] { ++otherDis; }, nullptr, true));
    CHECK(reg.registerHook("inactiveHook", EHookGroup::OverviewActive, nullptr, [&] { ++disables; }, nullptr, false));

    CHECK(reg.isHookActive("changeWorkspace"));
    CHECK(reg.isHookActive("renderRect"));
    CHECK(!reg.isHookActive("inactiveHook"));
    CHECK(!reg.isHookActive("missing"));

    CHECK(!reg.disableHook("missing"));
    CHECK(!reg.disableHook("inactiveHook"));

    CHECK(reg.disableHook("changeWorkspace"));
    CHECK(!reg.isHookActive("changeWorkspace"));
    CHECK(!reg.isGroupActive(EHookGroup::Persistent));
    CHECK_EQ(disables, 1);

    // Repeating disableHook must be a no-op.
    CHECK(!reg.disableHook("changeWorkspace"));
    CHECK_EQ(disables, 1);

    // Shutdown must destroy changeWorkspace without disabling it a second time,
    // while still disabling renderRect once.
    reg.shutdown();
    CHECK_EQ(disables, 1);
    CHECK_EQ(otherDis, 1);
    CHECK_EQ(destroys, 1);
    CHECK(!reg.isHookActive("changeWorkspace"));
    CHECK(!reg.isHookActive("renderRect"));
}

TEST_CASE("throwing disableFn during enableGroup rollback and disableGroup still cleans up remaining hooks") {
    std::vector<std::string> events;
    CHookRegistry            reg;

    CHECK(reg.registerHook(
        "a", EHookGroup::OverviewActive,
        [&] {
            events.push_back("enable:a");
            return true;
        },
        [&] { events.push_back("disable:a"); },
        nullptr));
    CHECK(reg.registerHook(
        "b", EHookGroup::OverviewActive,
        [&] {
            events.push_back("enable:b");
            return true;
        },
        [&] {
            events.push_back("disable:b");
            throw std::runtime_error("disable boom");
        },
        nullptr));
    CHECK(reg.registerHook(
        "c", EHookGroup::OverviewActive,
        [&] {
            events.push_back("enable:c");
            return false;
        },
        [&] { events.push_back("disable:c"); },
        nullptr));

    CHECK(!reg.enableGroup(EHookGroup::OverviewActive));
    CHECK(!reg.isHookActive("a"));
    CHECK(!reg.isHookActive("b"));
    CHECK(!reg.isHookActive("c"));
    const std::vector<std::string> rollbackExpected = {
        "enable:a", "enable:b", "enable:c", "disable:b", "disable:a",
    };
    CHECK(events == rollbackExpected);

    events.clear();
    CHECK(reg.registerHook("d", EHookGroup::NativeDrag, nullptr, [&] { events.push_back("disable:d"); }, nullptr, true));
    CHECK(reg.registerHook(
        "e", EHookGroup::NativeDrag, nullptr,
        [&] {
            events.push_back("disable:e");
            throw 42;
        },
        nullptr, true));
    reg.disableGroup(EHookGroup::NativeDrag);
    CHECK(!reg.isHookActive("d"));
    CHECK(!reg.isHookActive("e"));
    const std::vector<std::string> groupExpected = {"disable:e", "disable:d"};
    CHECK(events == groupExpected);

    events.clear();
    CHECK(reg.registerHook(
        "f", EHookGroup::Persistent, nullptr,
        [&] {
            events.push_back("disable:f");
            throw std::runtime_error("single disable boom");
        },
        nullptr, true));
    CHECK(reg.disableHook("f"));
    CHECK(!reg.isHookActive("f"));
    CHECK(events == std::vector<std::string>{"disable:f"});
}

TEST_CASE("partial-init rollback runs registered cleanup callbacks in reverse order and swallows exceptions") {
    std::vector<std::string> events;
    int                      rejectedDestroyed = 0;

    {
        CHookRegistry reg;
        CHECK(!reg.registerCleanup("", [&] { ++rejectedDestroyed; }));
        CHECK(reg.registerCleanup("dup", [&] { events.push_back("dup"); }));
        CHECK(!reg.registerCleanup("dup", [&] { ++rejectedDestroyed; }));
        CHECK(reg.hasCleanup("dup"));
        CHECK(!reg.hasCleanup("missing"));
        CHECK_EQ(reg.cleanupCount(), size_t{1});
        CHECK_EQ(rejectedDestroyed, 0);

        events.clear();
        reg.clearCleanups();
        reg.clearCleanups();
        CHECK_EQ(reg.cleanupCount(), size_t{0});
        CHECK(events == std::vector<std::string>{"dup"});
    }

    events.clear();
    {
        CHookRegistry reg;
        {
            CRollbackGuard guard(reg);
            CHECK(reg.registerCleanup("resetHookPointers", [&] { events.push_back("cleanup:resetHookPointers"); }));
            CHECK(reg.registerCleanup("cleanupDecorationRenderer", [&] {
                events.push_back("cleanup:cleanupDecorationRenderer");
                throw std::runtime_error("cleanup boom");
            }));
            CHECK(reg.registerCleanup("workspaceLabels.shutdown", [&] { events.push_back("cleanup:workspaceLabels.shutdown"); }));
            CHECK(reg.registerHook(
                "changeWorkspace", EHookGroup::Persistent, nullptr,
                [&] {
                    events.push_back("disable:changeWorkspace");
                    throw std::runtime_error("disable boom");
                },
                [&] {
                    events.push_back("destroy:changeWorkspace");
                    throw std::runtime_error("destroy boom");
                },
                true));
            CHECK(reg.registerListener("render.pre", [&] {
                events.push_back("reset:render.pre");
                throw std::runtime_error("reset boom");
            }));
        }

        CHECK_EQ(reg.hookCount(), size_t{0});
        CHECK_EQ(reg.listenerCount(), size_t{0});
        CHECK_EQ(reg.cleanupCount(), size_t{0});
    }

    const std::vector<std::string> expected = {
        "reset:render.pre",
        "disable:changeWorkspace",
        "destroy:changeWorkspace",
        "cleanup:workspaceLabels.shutdown",
        "cleanup:cleanupDecorationRenderer",
        "cleanup:resetHookPointers",
    };
    CHECK(events == expected);
}

RUN_TEST_SUITE("HookManager Core Tests")

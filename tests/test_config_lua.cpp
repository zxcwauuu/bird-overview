extern "C" {
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
}

#include "../ConfigValidation.hpp"
#include "test_harness.hpp"

#include <memory>
#include <optional>
#include <string>

using namespace ScrollOverview::ConfigValidation;

namespace {

struct SLuaStateDeleter {
    void operator()(lua_State* L) const noexcept {
        if (L)
            lua_close(L);
    }
};

using LuaStatePtr = std::unique_ptr<lua_State, SLuaStateDeleter>;

LuaStatePtr makeLuaState() {
    LuaStatePtr L(luaL_newstate());
    if (L)
        luaL_openlibs(L.get());
    return L;
}

struct SRaiiSentinel {
    int* liveCount;
    int* destroyCount;
    std::string payload = "non-trivial-heap-buffer-to-verify-dtor-runs";

    SRaiiSentinel(int* live, int* destroyed) : liveCount(live), destroyCount(destroyed) {
        ++(*liveCount);
    }
    ~SRaiiSentinel() {
        --(*liveCount);
        ++(*destroyCount);
    }
};

int g_liveSentinels      = 0;
int g_destroyedSentinels = 0;

int testSafeErrorCallback(lua_State* L) {
    return invokeWithSafeLuaError(L, []() -> std::optional<std::string> {
        SRaiiSentinel s1(&g_liveSentinels, &g_destroyedSentinels);
        SRaiiSentinel s2(&g_liveSentinels, &g_destroyedSentinels);
        (void)s1;
        (void)s2;
        return std::string{"safe-lua-error-payload"};
    });
}

int testSafeErrorWithNulCallback(lua_State* L) {
    return invokeWithSafeLuaError(L, []() -> std::optional<std::string> {
        SRaiiSentinel s(&g_liveSentinels, &g_destroyedSentinels);
        (void)s;
        return std::string("before\0after", 12);
    });
}

int testSafeOkCallback(lua_State* L) {
    return invokeWithSafeLuaError(
        L,
        [L]() -> std::optional<std::string> {
            SRaiiSentinel s(&g_liveSentinels, &g_destroyedSentinels);
            (void)s;
            lua_pushinteger(L, 42);
            return std::nullopt;
        },
        1);
}

int testPushBindAction(lua_State* L) {
    const char* name = luaL_checkstring(L, 1);
    const char* arg  = luaL_checkstring(L, 2);
    pushBindActionClosure(L, name, arg);
    return 1;
}

} // namespace

TEST_CASE("isOverviewArgValid matches all valid commands, aliases, targets, and rejects invalid inputs") {
    CHECK(isOverviewArgValid("select"));
    CHECK(isOverviewArgValid("toggle"));
    CHECK(isOverviewArgValid("on"));
    CHECK(isOverviewArgValid("open"));
    CHECK(isOverviewArgValid("enable"));
    CHECK(isOverviewArgValid("off"));
    CHECK(isOverviewArgValid("close"));
    CHECK(isOverviewArgValid("disable"));
    CHECK(isOverviewArgValid("alttab"));
    CHECK(isOverviewArgValid("alttab_prev"));
    CHECK(isOverviewArgValid("alttab_floor"));
    CHECK(isOverviewArgValid("alttab_floor_prev"));

    CHECK(isOverviewArgValid("open all"));
    CHECK(isOverviewArgValid("toggle DP-1"));
    CHECK(isOverviewArgValid("alttab\tHDMI-A-1"));
    CHECK(isOverviewArgValid("close   eDP-1"));

    CHECK(!isOverviewArgValid(""));
    CHECK(!isOverviewArgValid("select DP-1"));
    CHECK(!isOverviewArgValid("toggle "));
    CHECK(!isOverviewArgValid("toggle\t"));
    CHECK(!isOverviewArgValid("toggle all "));
    CHECK(!isOverviewArgValid("toggle a b"));
    CHECK(!isOverviewArgValid("toggle \"DP-1\""));
    CHECK(!isOverviewArgValid("toggle DP\\1"));
    CHECK(!isOverviewArgValid("unknown"));
    CHECK(!isOverviewArgValid(" toggle"));
}

TEST_CASE("isNavigateArgValid and isWindowArgValid enforce exact enums") {
    CHECK(isNavigateArgValid("left"));
    CHECK(isNavigateArgValid("right"));
    CHECK(isNavigateArgValid("up"));
    CHECK(isNavigateArgValid("down"));
    CHECK(!isNavigateArgValid(""));
    CHECK(!isNavigateArgValid("LEFT"));
    CHECK(!isNavigateArgValid("next"));
    CHECK(!isNavigateArgValid("left "));

    CHECK(isWindowArgValid("select"));
    CHECK(isWindowArgValid("close"));
    CHECK(!isWindowArgValid(""));
    CHECK(!isWindowArgValid("kill"));
    CHECK(!isWindowArgValid("select "));
}

TEST_CASE("floor, movetofloor, workspace, and movetoworkspace validators handle edge inputs") {
    CHECK(isFloorArgValid("1"));
    CHECK(isFloorArgValid("42"));
    CHECK(isFloorArgValid("up"));
    CHECK(isFloorArgValid("down"));
    CHECK(isFloorArgValid("prev"));
    CHECK(isFloorArgValid("next"));
    CHECK(!isFloorArgValid("0"));
    CHECK(!isFloorArgValid("01"));
    CHECK(!isFloorArgValid("-1"));
    CHECK(!isFloorArgValid(""));
    CHECK(!isFloorArgValid("1 silent"));

    CHECK(isMoveToFloorArgValid("1"));
    CHECK(isMoveToFloorArgValid("next"));
    CHECK(isMoveToFloorArgValid("2 silent"));
    CHECK(isMoveToFloorArgValid("prev\t\tsilent"));
    CHECK(!isMoveToFloorArgValid("0 silent"));
    CHECK(!isMoveToFloorArgValid("2 loud"));
    CHECK(!isMoveToFloorArgValid("2 "));
    CHECK(!isMoveToFloorArgValid("2 silent "));

    CHECK(isWorkspaceArgValid("1"));
    CHECK(isWorkspaceArgValid("100"));
    CHECK(!isWorkspaceArgValid("0"));
    CHECK(!isWorkspaceArgValid("01"));
    CHECK(!isWorkspaceArgValid("-5"));
    CHECK(!isWorkspaceArgValid("next"));
    CHECK(!isWorkspaceArgValid("1 silent"));

    CHECK(isMoveToWorkspaceArgValid("1"));
    CHECK(isMoveToWorkspaceArgValid("12 silent"));
    CHECK(isMoveToWorkspaceArgValid("3\tsilent"));
    CHECK(!isMoveToWorkspaceArgValid("0"));
    CHECK(!isMoveToWorkspaceArgValid("0 silent"));
    CHECK(!isMoveToWorkspaceArgValid("3 loud"));
    CHECK(!isMoveToWorkspaceArgValid("3 "));
    CHECK(!isMoveToWorkspaceArgValid("3 silent extra"));
}

TEST_CASE("invokeWithSafeLuaError destroys C++ RAII sentinels before lua_error longjmp") {
    auto L = makeLuaState();
    CHECK(L != nullptr);

    g_liveSentinels      = 0;
    g_destroyedSentinels = 0;

    // Error path: both sentinels must be destroyed before lua_pcall returns.
    lua_pushcfunction(L.get(), &testSafeErrorCallback);
    CHECK_EQ(lua_pcall(L.get(), 0, 0, 0), LUA_ERRRUN);
    CHECK_EQ(g_liveSentinels, 0);
    CHECK_EQ(g_destroyedSentinels, 2);
    CHECK_EQ(std::string{lua_tostring(L.get(), -1)}, std::string{"safe-lua-error-payload"});
    lua_pop(L.get(), 1);

    // Embedded NUL byte is preserved by lua_pushlstring.
    lua_pushcfunction(L.get(), &testSafeErrorWithNulCallback);
    CHECK_EQ(lua_pcall(L.get(), 0, 0, 0), LUA_ERRRUN);
    CHECK_EQ(g_liveSentinels, 0);
    CHECK_EQ(g_destroyedSentinels, 3);
    size_t      len = 0;
    const char* msg = lua_tolstring(L.get(), -1, &len);
    CHECK_EQ(len, size_t{12});
    CHECK_EQ(std::string(msg, len), std::string("before\0after", 12));
    lua_pop(L.get(), 1);

    // Success path: sentinel destroyed and return value preserved.
    lua_pushcfunction(L.get(), &testSafeOkCallback);
    CHECK_EQ(lua_pcall(L.get(), 0, 1, 0), LUA_OK);
    CHECK_EQ(g_liveSentinels, 0);
    CHECK_EQ(g_destroyedSentinels, 4);
    CHECK_EQ(lua_tointeger(L.get(), -1), lua_Integer{42});
    lua_pop(L.get(), 1);
}

TEST_CASE("pushBindActionClosure captures arguments verbatim including special characters") {
    auto L = makeLuaState();
    CHECK(L != nullptr);

    lua_pushcfunction(L.get(), &testPushBindAction);
    lua_setglobal(L.get(), "make_bind");

    const char* setupScript = R"lua(
        last_name = nil
        last_arg  = nil
        hl = {
            plugin = {
                scrolloverview = {
                    _dispatch = function(name, arg)
                        if arg == "BOOM" then
                            error("dispatch-boom")
                        end
                        last_name = name
                        last_arg  = arg
                        return "ok:" .. name
                    end
                }
            }
        }
        local special = "toggle \"DP-1\"\\'foo'\n]]--end;return 1"
        local fn = make_bind("overview", special)
        assert(type(fn) == "function")
        local res = fn()
        assert(res == "ok:overview")
        assert(last_name == "overview")
        assert(last_arg == special)

        local failFn = make_bind("window", "BOOM")
        local ok, err = pcall(failFn)
        assert(not ok)
        assert(string.find(err, "dispatch%-boom", 1, false) ~= nil)
    )lua";

    const int rc = luaL_dostring(L.get(), setupScript);
    if (rc != LUA_OK) {
        const char* err = lua_tostring(L.get(), -1);
        TestHarness::fail(__FILE__, __LINE__, std::string{"Lua script failed: "} + (err ? err : "unknown"));
    }
    CHECK_EQ(rc, LUA_OK);
}

RUN_TEST_SUITE("ConfigValidation & Lua Safety Tests")

#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace ScrollOverview::ConfigValidation {

namespace detail {

inline bool isSpaceOrTab(char c) noexcept {
    return c == ' ' || c == '\t';
}

inline bool isPositiveInteger(std::string_view value) noexcept {
    if (value.empty() || value[0] < '1' || value[0] > '9')
        return false;

    for (size_t i = 1; i < value.size(); ++i) {
        if (value[i] < '0' || value[i] > '9')
            return false;
    }
    return true;
}

inline bool splitWhitespaceArg(std::string_view input, std::string_view& first, std::string_view& rest) noexcept {
    const size_t sep = input.find_first_of(" \t");
    if (sep == std::string_view::npos) {
        first = input;
        rest  = {};
        return false;
    }

    first = input.substr(0, sep);
    size_t pos = sep;
    while (pos < input.size() && isSpaceOrTab(input[pos]))
        ++pos;
    rest = input.substr(pos);
    return true;
}

inline bool isOverviewCommand(std::string_view cmd) noexcept {
    return cmd == "toggle" || cmd == "on" || cmd == "open" || cmd == "enable" || cmd == "off" || cmd == "close" || cmd == "disable" ||
        cmd == "alttab" || cmd == "alttab_prev" || cmd == "alttab_floor" || cmd == "alttab_floor_prev";
}

inline bool isOverviewTarget(std::string_view target) noexcept {
    if (target.empty())
        return false;
    if (target == "all")
        return true;

    for (char c : target) {
        if (isSpaceOrTab(c) || c == '"' || c == '\\')
            return false;
    }
    return true;
}

} // namespace detail

inline bool isOverviewArgValid(std::string_view arg) noexcept {
    if (arg == "select")
        return true;

    std::string_view cmd;
    std::string_view target;
    const bool       hasWhitespace = detail::splitWhitespaceArg(arg, cmd, target);
    if (!detail::isOverviewCommand(cmd))
        return false;

    return !hasWhitespace || detail::isOverviewTarget(target);
}

inline bool isNavigateArgValid(std::string_view arg) noexcept {
    return arg == "left" || arg == "right" || arg == "up" || arg == "down";
}

inline bool isWindowArgValid(std::string_view arg) noexcept {
    return arg == "select" || arg == "close";
}

inline bool isFloorArgValid(std::string_view arg) noexcept {
    return detail::isPositiveInteger(arg) || arg == "up" || arg == "down" || arg == "prev" || arg == "next";
}

inline bool isMoveToFloorArgValid(std::string_view arg) noexcept {
    std::string_view target;
    std::string_view flag;
    const bool       hasWhitespace = detail::splitWhitespaceArg(arg, target, flag);
    if (!isFloorArgValid(target))
        return false;

    return !hasWhitespace || flag == "silent";
}

inline bool isWorkspaceArgValid(std::string_view arg) noexcept {
    return detail::isPositiveInteger(arg);
}

inline bool isMoveToWorkspaceArgValid(std::string_view arg) noexcept {
    std::string_view target;
    std::string_view flag;
    const bool       hasWhitespace = detail::splitWhitespaceArg(arg, target, flag);
    if (!isWorkspaceArgValid(target))
        return false;

    return !hasWhitespace || flag == "silent";
}

#if defined(LUA_VERSION_NUM)

// Runs `fn()` inside an inner scope so non-trivial C++ locals created inside
// `fn()` and its returned error string are destroyed before lua_error() runs.
// Do not capture non-trivial C++ objects by value into `fn`.
template <typename Fn>
inline int invokeWithSafeLuaError(lua_State* L, Fn&& fn, int okReturns = 0) {
    bool failed = false;
    {
        if (const auto error = std::forward<Fn>(fn)()) {
            lua_pushlstring(L, error->data(), error->size());
            failed = true;
        }
    }
    return failed ? lua_error(L) : okReturns;
}

inline void pushBindActionClosure(lua_State* L, const char* name, const char* arg) {
    static constexpr const char* CODE =
        "local name, arg = ...; return function() return hl.plugin.scrolloverview._dispatch(name, arg) end";

    if (luaL_loadstring(L, CODE) != LUA_OK)
        lua_error(L);

    lua_pushstring(L, name);
    lua_pushstring(L, arg);
    if (lua_pcall(L, 2, 1, 0) != LUA_OK)
        lua_error(L);
}

#endif

} // namespace ScrollOverview::ConfigValidation

#pragma once

#include <charconv>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

namespace ScrollOverview::Floors {

struct SFloorCoord {
    int floor = 1;
    int slot  = 1;

    bool operator==(const SFloorCoord&) const = default;
};

struct SParsedTargetArg {
    std::string target;
    bool        silent = false;
    bool        valid  = false;
};

constexpr int64_t MAX_WORKSPACE_ID = std::numeric_limits<uint32_t>::max();

inline std::string_view trimWhitespace(std::string_view sv) {
    const auto first = sv.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos)
        return {};
    const auto last = sv.find_last_not_of(" \t\r\n");
    return sv.substr(first, last - first + 1);
}

inline SParsedTargetArg parseTargetAndSilent(const std::string& arg) {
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

inline std::optional<int> parsePositiveInt(std::string_view sv) {
    int        value = 0;
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), value);
    if (ec != std::errc{} || ptr != sv.data() + sv.size() || value < 1)
        return std::nullopt;
    return value;
}

inline bool isValidWorkspaceId(int64_t id) {
    return id >= 1 && id <= MAX_WORKSPACE_ID;
}

inline std::optional<int> resolveFloorTarget(std::string_view target, int currentFloor) {
    if (target == "up" || target == "prev")
        return currentFloor > 1 ? currentFloor - 1 : 1;
    if (target == "down" || target == "next")
        return currentFloor < std::numeric_limits<int>::max() ? std::optional<int>{currentFloor + 1} : std::nullopt;
    return parsePositiveInt(target);
}

inline SFloorCoord coordForWorkspaceId(int64_t id, int stride) {
    if (id < 1 || stride < 1)
        return {.floor = 1, .slot = 0};

    const int64_t safeStride = static_cast<int64_t>(stride);
    const int64_t floor      = (id - 1) / safeStride + 1;
    const int64_t slot       = (id - 1) % safeStride + 1;
    if (floor > std::numeric_limits<int>::max() || slot > std::numeric_limits<int>::max())
        return {.floor = 1, .slot = 0};

    return {
        .floor = static_cast<int>(floor),
        .slot  = static_cast<int>(slot),
    };
}

inline int64_t workspaceIdFor(int floor, int slot, int stride) {
    if (stride < 1 || floor < 1 || slot < 1 || slot > stride)
        return 0;

    const int64_t floorOffset = static_cast<int64_t>(floor - 1);
    const int64_t stride64    = static_cast<int64_t>(stride);
    if (floorOffset > (MAX_WORKSPACE_ID - slot) / stride64)
        return 0;

    return floorOffset * stride64 + slot;
}

}

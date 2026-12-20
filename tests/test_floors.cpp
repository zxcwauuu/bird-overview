#include "../FloorMath.hpp"
#include "test_harness.hpp"

#include <cstdint>
#include <limits>
#include <string>

using namespace ScrollOverview::Floors;

TEST_CASE("coordForWorkspaceId maps sequential IDs into floors and slots") {
    constexpr int stride = 10;

    CHECK(coordForWorkspaceId(1, stride) == (SFloorCoord{1, 1}));
    CHECK(coordForWorkspaceId(10, stride) == (SFloorCoord{1, 10}));
    CHECK(coordForWorkspaceId(11, stride) == (SFloorCoord{2, 1}));
    CHECK(coordForWorkspaceId(25, stride) == (SFloorCoord{3, 5}));
    CHECK(coordForWorkspaceId(0, stride) == (SFloorCoord{1, 0}));
    CHECK(coordForWorkspaceId(-3, stride) == (SFloorCoord{1, 0}));
    CHECK(coordForWorkspaceId(1, 0) == (SFloorCoord{1, 0}));
    CHECK(coordForWorkspaceId(MAX_WORKSPACE_ID, 1) == (SFloorCoord{1, 0}));
}

TEST_CASE("coordForWorkspaceId and workspaceIdFor roundtrip") {
    for (int stride : {2, 5, 10, 100}) {
        for (int floor = 1; floor <= 5; ++floor) {
            for (int slot = 1; slot <= stride; ++slot) {
                const auto id = workspaceIdFor(floor, slot, stride);
                CHECK(isValidWorkspaceId(id));
                const auto back = coordForWorkspaceId(id, stride);
                CHECK_EQ(back.floor, floor);
                CHECK_EQ(back.slot, slot);
            }
        }
    }
}

TEST_CASE("overflow case stride=10 floor=429496731 slot=1 is rejected") {
    const auto id = workspaceIdFor(429496731, 1, 10);
    CHECK_EQ(id, int64_t{0});
    CHECK(!isValidWorkspaceId(id));
}

TEST_CASE("workspaceIdFor and isValidWorkspaceId enforce INT32_MAX and UINT32_MAX boundaries") {
    constexpr int     kInt32Max  = std::numeric_limits<int32_t>::max();
    constexpr int64_t kUint32Max = std::numeric_limits<uint32_t>::max();

    CHECK_EQ(workspaceIdFor(kInt32Max, 1, 1), static_cast<int64_t>(kInt32Max));
    CHECK(isValidWorkspaceId(static_cast<int64_t>(kInt32Max) + 1));

    CHECK(isValidWorkspaceId(kUint32Max));
    CHECK(!isValidWorkspaceId(kUint32Max + 1));
    CHECK(!isValidWorkspaceId(0));
    CHECK(!isValidWorkspaceId(-1));

    // stride=10: floor=429496730, slot=5 -> 4294967295 (exact max), slot=6 -> 0 (overflow)
    CHECK_EQ(workspaceIdFor(429496730, 5, 10), kUint32Max);
    CHECK_EQ(workspaceIdFor(429496730, 6, 10), int64_t{0});

    // Large ints must not trigger signed overflow UB.
    CHECK_EQ(workspaceIdFor(kInt32Max, 1, 10), int64_t{0});
    CHECK_EQ(workspaceIdFor(1000000000, 1, kInt32Max), int64_t{0});
}

TEST_CASE("workspaceIdFor rejects zero, negative, and out-of-range inputs") {
    CHECK_EQ(workspaceIdFor(0, 1, 10), int64_t{0});
    CHECK_EQ(workspaceIdFor(-1, 1, 10), int64_t{0});
    CHECK_EQ(workspaceIdFor(1, 0, 10), int64_t{0});
    CHECK_EQ(workspaceIdFor(1, -2, 10), int64_t{0});
    CHECK_EQ(workspaceIdFor(1, 11, 10), int64_t{0});
    CHECK_EQ(workspaceIdFor(1, 1, 0), int64_t{0});
    CHECK_EQ(workspaceIdFor(1, 1, -10), int64_t{0});
}

TEST_CASE("parseTargetAndSilent and resolveFloorTarget handle edge cases") {
    const auto a = parseTargetAndSilent("  3   silent  ");
    CHECK(a.valid);
    CHECK(a.silent);
    CHECK_EQ(a.target, std::string{"3"});

    const auto b = parseTargetAndSilent("down");
    CHECK(b.valid);
    CHECK(!b.silent);
    CHECK_EQ(b.target, std::string{"down"});

    CHECK(!parseTargetAndSilent("   ").valid);
    CHECK(!parseTargetAndSilent("2 loud").valid);

    CHECK_EQ(*resolveFloorTarget("up", 1), 1);
    CHECK_EQ(*resolveFloorTarget("prev", 3), 2);
    CHECK_EQ(*resolveFloorTarget("down", 2), 3);
    CHECK_EQ(*resolveFloorTarget("next", 2), 3);
    CHECK(!resolveFloorTarget("next", std::numeric_limits<int>::max()).has_value());
    CHECK(!resolveFloorTarget("0", 1).has_value());
    CHECK(!resolveFloorTarget("-1", 1).has_value());
    CHECK(!resolveFloorTarget("999999999999999", 1).has_value());
}

RUN_TEST_SUITE("FloorMath Regression Tests")

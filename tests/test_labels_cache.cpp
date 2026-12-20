#include "../LruCache.hpp"
#include "test_harness.hpp"

#include <cstddef>
#include <string>

TEST_CASE("CLruCache evicts least recently used entry when exceeding byte budget") {
    CLruCache<std::string, int> cache(16, 250);

    cache.put("a", 1, 100);
    cache.put("b", 2, 100);
    CHECK_EQ(cache.bytes(), size_t{200});

    // Access "a" so "b" becomes least recently used.
    const auto* a = cache.find("a");
    CHECK(a != nullptr);
    CHECK_EQ(*a, 1);

    // Inserting "c" exceeds 250 bytes -> evicts "b", keeps "a" and "c".
    cache.put("c", 3, 100);
    CHECK_EQ(cache.size(), size_t{2});
    CHECK_EQ(cache.bytes(), size_t{200});
    CHECK(cache.find("a") != nullptr);
    CHECK(cache.find("b") == nullptr);
    CHECK(cache.find("c") != nullptr);
}

TEST_CASE("CLruCache updates existing keys and drops oversized entries safely") {
    CLruCache<std::string, int> cache(16, 250);
    cache.put("a", 1, 100);
    cache.put("c", 3, 100);

    // Updating an existing key adjusts byte accounting cleanly.
    cache.put("c", 30, 150);
    CHECK_EQ(cache.bytes(), size_t{250});
    CHECK_EQ(*cache.find("c"), 30);

    // Oversized new key is skipped without evicting live entries.
    cache.put("huge", 99, 500);
    CHECK(cache.find("huge") == nullptr);
    CHECK_EQ(cache.size(), size_t{2});
    CHECK_EQ(cache.bytes(), size_t{250});

    // Overwriting an existing key with an oversized value removes the old entry.
    cache.put("a", 2, 500);
    CHECK(cache.find("a") == nullptr);
    CHECK_EQ(cache.size(), size_t{1});
    CHECK_EQ(cache.bytes(), size_t{150});
}

TEST_CASE("CLruCache enforces entry cap and resets cleanly on clear") {
    CLruCache<std::string, int> cache(2, 10000);
    cache.put("k1", 1, 10);
    cache.put("k2", 2, 10);
    cache.put("k3", 3, 10);
    CHECK_EQ(cache.size(), size_t{2});
    CHECK(cache.find("k1") == nullptr);
    CHECK(cache.find("k2") != nullptr);
    CHECK(cache.find("k3") != nullptr);

    cache.clear();
    CHECK_EQ(cache.size(), size_t{0});
    CHECK_EQ(cache.bytes(), size_t{0});
}

RUN_TEST_SUITE("LruCache Regression Tests")

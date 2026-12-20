#include "../LruCache.hpp"
#include "../WorkspaceLabelsCore.hpp"
#include "test_harness.hpp"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <poll.h>
#include <stdexcept>
#include <string>
#include <sys/eventfd.h>
#include <thread>
#include <type_traits>
#include <unistd.h>
#include <vector>

namespace {

static_assert(!std::is_copy_constructible_v<CLruCache<std::string, int>>);
static_assert(!std::is_copy_assignable_v<CLruCache<std::string, int>>);
static_assert(std::is_move_constructible_v<CLruCache<std::string, int>>);
static_assert(std::is_move_assignable_v<CLruCache<std::string, int>>);

template <typename Pred>
bool waitUntil(Pred&& pred, std::chrono::milliseconds timeout = std::chrono::milliseconds{3000}) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!pred()) {
        if (std::chrono::steady_clock::now() >= deadline)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds{2});
    }
    return true;
}

struct SThrowingKey {
    std::string          id;
    std::shared_ptr<int> copiesLeft;

    SThrowingKey(std::string s, std::shared_ptr<int> limit = nullptr) : id(std::move(s)), copiesLeft(std::move(limit)) {}

    SThrowingKey(const SThrowingKey& other) : id(other.id), copiesLeft(other.copiesLeft) {
        if (copiesLeft && *copiesLeft >= 0) {
            if (*copiesLeft == 0)
                throw std::runtime_error("key copy failed");
            --(*copiesLeft);
        }
    }

    SThrowingKey(SThrowingKey&&) noexcept            = default;
    SThrowingKey& operator=(const SThrowingKey&)     = delete;
    SThrowingKey& operator=(SThrowingKey&&) noexcept = default;

    bool operator==(const SThrowingKey& other) const {
        return id == other.id;
    }
};

struct SThrowingValue {
    int  v             = 0;
    bool throwOnMove   = false;

    SThrowingValue(int val, bool shouldThrow = false) : v(val), throwOnMove(shouldThrow) {}

    SThrowingValue(const SThrowingValue&) = default;
    SThrowingValue(SThrowingValue&& other) : v(other.v), throwOnMove(other.throwOnMove) {
        if (throwOnMove)
            throw std::runtime_error("value move failed");
    }

    SThrowingValue& operator=(const SThrowingValue&) = default;
    SThrowingValue& operator=(SThrowingValue&&)      = default;
};

struct STestIndex {
    int version = 0;
};

} // namespace

namespace std {
template <>
struct hash<SThrowingKey> {
    size_t operator()(const SThrowingKey& k) const noexcept {
        return std::hash<std::string>{}(k.id);
    }
};
} // namespace std

TEST_CASE("CLruCache evicts least recently used entry when exceeding byte budget") {
    CLruCache<std::string, int> cache(16, 250);

    CHECK(cache.empty());
    CHECK_EQ(cache.maxEntries(), size_t{16});
    CHECK_EQ(cache.maxBytes(), size_t{250});

    cache.put("a", 1, 100);
    cache.put("b", 2, 100);
    CHECK(!cache.empty());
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
    CHECK(cache.empty());
    CHECK_EQ(cache.size(), size_t{0});
    CHECK_EQ(cache.bytes(), size_t{0});
}

TEST_CASE("CLruCache supports move ctor, move assign, self-move, and moved-from reuse") {
    CLruCache<std::string, int> original(3, 300);
    original.put("a", 1, 100);
    original.put("b", 2, 100);
    original.put("c", 3, 100);
    CHECK_EQ(*original.find("a"), 1); // Order: a, c, b

    CLruCache<std::string, int> movedCtor(std::move(original));
    CHECK(original.empty());
    CHECK_EQ(original.size(), size_t{0});
    CHECK_EQ(original.bytes(), size_t{0});
    CHECK_EQ(original.maxEntries(), size_t{3});
    CHECK_EQ(original.maxBytes(), size_t{300});

    // Moved-from cache remains usable.
    original.put("x", 9, 50);
    CHECK_EQ(original.size(), size_t{1});
    CHECK_EQ(original.bytes(), size_t{50});
    CHECK_EQ(*original.find("x"), 9);

    // Moved-to iterators remain valid and LRU order is preserved.
    CHECK_EQ(movedCtor.size(), size_t{3});
    CHECK_EQ(movedCtor.bytes(), size_t{300});
    movedCtor.put("d", 4, 100); // Should evict "b".
    CHECK(movedCtor.find("b") == nullptr);
    CHECK_EQ(*movedCtor.find("a"), 1);
    CHECK_EQ(*movedCtor.find("c"), 3);
    CHECK_EQ(*movedCtor.find("d"), 4);

    // Self-move assignment is safe.
    auto& selfRef = movedCtor;
    movedCtor     = std::move(selfRef);
    CHECK_EQ(movedCtor.size(), size_t{3});
    CHECK_EQ(movedCtor.bytes(), size_t{300});
    CHECK_EQ(*movedCtor.find("a"), 1);

    // Move assignment transfers cleanly and resets moved-from cache.
    CLruCache<std::string, int> movedAssign(1, 10);
    movedAssign = std::move(movedCtor);
    CHECK(movedCtor.empty());
    CHECK_EQ(movedCtor.bytes(), size_t{0});
    CHECK_EQ(movedAssign.maxEntries(), size_t{3});
    CHECK_EQ(movedAssign.maxBytes(), size_t{300});
    CHECK_EQ(movedAssign.size(), size_t{3});
    CHECK_EQ(*movedAssign.find("d"), 4);

    movedCtor.put("reused", 42, 100);
    CHECK_EQ(movedCtor.size(), size_t{1});
    CHECK_EQ(*movedCtor.find("reused"), 42);
}

TEST_CASE("CLruCache guards against size_t overflow and zero capacities") {
    constexpr size_t kMax = std::numeric_limits<size_t>::max();

    CLruCache<std::string, int> zeroEntries(0, 1024);
    zeroEntries.put("a", 1, 10);
    CHECK(zeroEntries.empty());
    CHECK_EQ(zeroEntries.bytes(), size_t{0});

    CLruCache<std::string, int> zeroBytes(8, 0);
    zeroBytes.put("a", 1, 0);
    CHECK(zeroBytes.empty());
    CHECK_EQ(zeroBytes.bytes(), size_t{0});

    CLruCache<std::string, int> maxCache(4, kMax);
    maxCache.put("a", 1, kMax - 10);
    CHECK_EQ(maxCache.size(), size_t{1});
    CHECK_EQ(maxCache.bytes(), kMax - 10);

    // Inserting 20 would overflow (kMax - 10) + 20; must evict "a" instead.
    maxCache.put("b", 2, 20);
    CHECK(maxCache.find("a") == nullptr);
    CHECK_EQ(*maxCache.find("b"), 2);
    CHECK_EQ(maxCache.bytes(), size_t{20});

    // Adding kMax - 20 fits exactly at kMax without overflow.
    maxCache.put("c", 3, kMax - 20);
    CHECK_EQ(maxCache.size(), size_t{2});
    CHECK_EQ(maxCache.bytes(), kMax);

    // Updating "b" to kMax evicts "c" without overflow.
    maxCache.put("b", 200, kMax);
    CHECK(maxCache.find("c") == nullptr);
    CHECK_EQ(*maxCache.find("b"), 200);
    CHECK_EQ(maxCache.size(), size_t{1});
    CHECK_EQ(maxCache.bytes(), kMax);
}

TEST_CASE("CLruCache provides strong exception safety on throwing key and value") {
    {
        CLruCache<SThrowingKey, int> cache(4, 1000);
        SThrowingKey                 k1("k1");
        cache.put(k1, 11, 100);
        CHECK_EQ(cache.size(), size_t{1});
        CHECK_EQ(cache.bytes(), size_t{100});

        // Allow 1 copy (for list node), throw on 2nd copy (inside m_map.emplace).
        auto         limit = std::make_shared<int>(1);
        SThrowingKey badKey("k2", limit);
        bool         threw = false;
        try {
            cache.put(badKey, 22, 200);
        } catch (const std::runtime_error&) {
            threw = true;
        }
        CHECK(threw);
        CHECK_EQ(cache.size(), size_t{1});
        CHECK_EQ(cache.bytes(), size_t{100});
        CHECK(cache.find(k1) != nullptr);
        CHECK_EQ(*cache.find(k1), 11);
        CHECK(cache.find(SThrowingKey("k2")) == nullptr);
    }

    {
        CLruCache<std::string, SThrowingValue> cache(4, 1000);
        cache.put("a", SThrowingValue(10, false), 100);

        bool threwInsert = false;
        try {
            cache.put("b", SThrowingValue(20, true), 100);
        } catch (const std::runtime_error&) {
            threwInsert = true;
        }
        CHECK(threwInsert);
        CHECK_EQ(cache.size(), size_t{1});
        CHECK_EQ(cache.bytes(), size_t{100});
        CHECK_EQ(cache.find("a")->v, 10);

        bool threwUpdate = false;
        try {
            cache.put("a", SThrowingValue(99, true), 250);
        } catch (const std::runtime_error&) {
            threwUpdate = true;
        }
        CHECK(threwUpdate);
        CHECK_EQ(cache.size(), size_t{1});
        CHECK_EQ(cache.bytes(), size_t{100});
        CHECK_EQ(cache.find("a")->v, 10);
    }
}

TEST_CASE("WorkspaceLabelsCore lazy invalidation skips indexing until syncRenderCaches") {
    std::atomic<int> buildCount{0};

    CWorkspaceLabelsCore<STestIndex> core(
        [&](uint64_t, const auto&) {
            const int n = buildCount.fetch_add(1, std::memory_order_acq_rel) + 1;
            return std::make_shared<STestIndex>(STestIndex{.version = n});
        },
        [](const std::string&, int) { return SDecodedIcon{}; });

    // No worker and no builds on construction or repeated lazy clearCache().
    CHECK(!core.isWorkerRunning());
    core.clearCache();
    core.clearCache();
    core.clearCache();
    std::this_thread::sleep_for(std::chrono::milliseconds{20});
    CHECK(!core.isWorkerRunning());
    CHECK_EQ(buildCount.load(std::memory_order_acquire), 0);

    // First syncRenderCaches() lazily spawns worker and builds exactly once.
    auto s0 = core.syncRenderCaches();
    CHECK(s0.clearCaches);
    CHECK(waitUntil([&] { return buildCount.load(std::memory_order_acquire) == 1 && core.indexGeneration() > 0; }));
    auto s1 = core.syncRenderCaches();
    CHECK(s1.indexChanged);
    CHECK(s1.index != nullptr);
    CHECK_EQ(s1.index->version, 1);

    // Subsequent clearCache() calls with worker alive must NOT trigger any build until next syncRenderCaches().
    core.clearCache();
    core.clearCache();
    std::this_thread::sleep_for(std::chrono::milliseconds{30});
    CHECK_EQ(buildCount.load(std::memory_order_acquire), 1);

    core.syncRenderCaches();
    CHECK(waitUntil([&] { return buildCount.load(std::memory_order_acquire) == 2; }));
    auto s2 = core.syncRenderCaches();
    CHECK(s2.indexChanged);
    CHECK(s2.index != nullptr);
    CHECK_EQ(s2.index->version, 2);

    core.shutdown();
}

TEST_CASE("WorkspaceLabelsCore preserves last working index on exceptions and recovers") {
    std::atomic<int> attempt{0};

    CWorkspaceLabelsCore<STestIndex> core(
        [&](uint64_t, const auto&) -> std::shared_ptr<const STestIndex> {
            const int n = attempt.fetch_add(1, std::memory_order_acq_rel) + 1;
            if (n == 2)
                throw std::runtime_error("boom");
            if (n == 3)
                throw 42;
            return std::make_shared<STestIndex>(STestIndex{.version = n});
        },
        [](const std::string&, int) { return SDecodedIcon{}; });

    core.syncRenderCaches();
    CHECK(waitUntil([&] { return attempt.load() == 1 && core.indexGeneration() == 1; }));
    auto ok1 = core.syncRenderCaches();
    CHECK(ok1.indexChanged);
    CHECK_EQ(ok1.index->version, 1);
    CHECK_EQ(core.indexFailureCount(), uint64_t{0});

    // Attempt 2 throws std::runtime_error -> preserve gen 1.
    core.clearCache();
    core.syncRenderCaches();
    CHECK(waitUntil([&] { return core.indexFailureCount() == 1; }));
    auto fail2 = core.syncRenderCaches();
    CHECK(!fail2.indexChanged);
    CHECK_EQ(core.indexGeneration(), uint64_t{1});

    // Attempt 3 throws non-std exception -> still preserve gen 1.
    core.clearCache();
    core.syncRenderCaches();
    CHECK(waitUntil([&] { return core.indexFailureCount() == 2; }));
    auto fail3 = core.syncRenderCaches();
    CHECK(!fail3.indexChanged);
    CHECK_EQ(core.indexGeneration(), uint64_t{1});

    // Attempt 4 succeeds -> worker is healthy and publishes new index.
    core.clearCache();
    core.syncRenderCaches();
    CHECK(waitUntil([&] { return attempt.load() == 4 && core.indexGeneration() == 4; }));
    auto ok4 = core.syncRenderCaches();
    CHECK(ok4.indexChanged);
    CHECK(ok4.index != nullptr);
    CHECK_EQ(ok4.index->version, 4);

    core.shutdown();
}

TEST_CASE("WorkspaceLabelsCore bounds and deduplicates icon decode queue and caches failures") {
    std::mutex              gateMutex;
    std::condition_variable gateCv;
    bool                    blockDecode = true;
    std::atomic<bool>       inDecode{false};
    std::atomic<int>        decodeCalls{0};

    CWorkspaceLabelsCore<STestIndex> core(
        [](uint64_t, const auto&) { return std::make_shared<STestIndex>(STestIndex{.version = 1}); },
        [&](const std::string& path, int sizePx) -> SDecodedIcon {
            decodeCalls.fetch_add(1, std::memory_order_acq_rel);
            inDecode.store(true, std::memory_order_release);
            {
                std::unique_lock<std::mutex> lock(gateMutex);
                gateCv.wait(lock, [&] { return !blockDecode; });
            }
            if (path == "throw_std.svg")
                throw std::runtime_error("svg parse error");
            if (path == "throw_int.svg")
                throw 7;
            if (path == "fail.png")
                return SDecodedIcon{};

            SDecodedIcon out;
            out.width  = sizePx;
            out.height = sizePx;
            out.stride = sizePx * 4;
            out.pixels.assign(static_cast<size_t>(out.stride * out.height), 0xAB);
            out.ok = true;
            return out;
        });

    // Unblock gate automatically if any assertion throws before manual release.
    struct SGateGuard {
        std::mutex&              m;
        std::condition_variable& cv;
        bool&                    blocked;
        ~SGateGuard() {
            {
                std::lock_guard<std::mutex> lock(m);
                blocked = false;
            }
            cv.notify_all();
        }
    } gateGuard{gateMutex, gateCv, blockDecode};

    core.syncRenderCaches();
    CHECK(waitUntil([&] { return core.indexGeneration() == 1; }));
    core.syncRenderCaches();
    (void)core.consumeAssetsUpdated();

    // First job enters decode and blocks on gate.
    CHECK(core.enqueueIconDecode("first.svg", 32));
    CHECK(waitUntil([&] { return inDecode.load(std::memory_order_acquire); }));
    // Deduplicating the in-flight key returns false.
    CHECK(!core.enqueueIconDecode("first.svg", 32));

    // Enqueue up to kMaxPendingDecodeJobs unique entries.
    CHECK(core.enqueueIconDecode("throw_std.svg", 32));
    CHECK(core.enqueueIconDecode("throw_int.svg", 32));
    CHECK(core.enqueueIconDecode("fail.png", 32));
    // Duplicate queued key is rejected.
    CHECK(!core.enqueueIconDecode("fail.png", 32));

    for (size_t i = 3; i < CWorkspaceLabelsCore<STestIndex>::kMaxPendingDecodeJobs; ++i)
        CHECK(core.enqueueIconDecode("icon_" + std::to_string(i) + ".svg", 32));

    CHECK_EQ(core.pendingDecodeCount(), CWorkspaceLabelsCore<STestIndex>::kMaxPendingDecodeJobs);
    // Beyond cap is dropped.
    CHECK(!core.enqueueIconDecode("overflow.svg", 32));

    {
        std::lock_guard<std::mutex> lock(gateMutex);
        blockDecode = false;
    }
    gateCv.notify_all();

    CHECK(waitUntil([&] {
        return core.pendingDecodeCount() == 0 &&
               core.readyDecodeCount() == CWorkspaceLabelsCore<STestIndex>::kMaxPendingDecodeJobs + 1;
    }));
    CHECK(core.consumeAssetsUpdated());
    CHECK_EQ(core.iconFailureCount(), uint64_t{3});

    auto sync = core.syncRenderCaches();
    CHECK_EQ(sync.readyIcons.size(), CWorkspaceLabelsCore<STestIndex>::kMaxPendingDecodeJobs + 1);

    int okCount   = 0;
    int failCount = 0;
    for (const auto& icon : sync.readyIcons) {
        if (icon.ok) {
            ++okCount;
            CHECK_EQ(icon.width, 32);
            CHECK_EQ(icon.pixels.size(), size_t{32 * 32 * 4});
        } else {
            ++failCount;
        }
    }
    CHECK_EQ(failCount, 3);
    CHECK_EQ(okCount, static_cast<int>(CWorkspaceLabelsCore<STestIndex>::kMaxPendingDecodeJobs - 2));

    // Also verify ready queue cap (128) is enforced when results are never drained.
    for (int batch = 0; batch < 2; ++batch) {
        for (size_t i = 0; i < 64; ++i)
            (void)core.enqueueIconDecode("cap_b" + std::to_string(batch) + "_" + std::to_string(i) + ".svg", 16);
        CHECK(waitUntil([&] { return core.pendingDecodeCount() == 0; }));
    }
    for (size_t i = 0; i < 16; ++i)
        (void)core.enqueueIconDecode("cap_extra_" + std::to_string(i) + ".svg", 16);
    CHECK(waitUntil([&] { return core.pendingDecodeCount() == 0; }));
    CHECK(core.readyDecodeCount() <= CWorkspaceLabelsCore<STestIndex>::kMaxReadyDecodeResults);

    core.shutdown();
}

TEST_CASE("WorkspaceLabelsCore discards stale decode results across reload") {
    std::mutex              gateMutex;
    std::condition_variable gateCv;
    bool                    blockDecode = true;
    std::atomic<bool>       enteredDecode{false};

    CWorkspaceLabelsCore<STestIndex> core(
        [](uint64_t gen, const auto&) { return std::make_shared<STestIndex>(STestIndex{.version = static_cast<int>(gen)}); },
        [&](const std::string&, int sizePx) {
            enteredDecode.store(true, std::memory_order_release);
            {
                std::unique_lock<std::mutex> lock(gateMutex);
                gateCv.wait(lock, [&] { return !blockDecode; });
            }
            SDecodedIcon out;
            out.width  = sizePx;
            out.height = sizePx;
            out.stride = sizePx * 4;
            out.pixels.assign(static_cast<size_t>(out.stride * out.height), 0x55);
            out.ok = true;
            return out;
        });

    // Also ensure gate is released before core dtor if any CHECK throws.
    struct SReloadGateGuard {
        std::mutex&              m;
        std::condition_variable& cv;
        bool&                    blocked;
        ~SReloadGateGuard() {
            {
                std::lock_guard<std::mutex> lock(m);
                blocked = false;
            }
            cv.notify_all();
        }
    } gateGuard{gateMutex, gateCv, blockDecode};

    core.syncRenderCaches();
    CHECK(waitUntil([&] { return core.indexGeneration() == 1; }));
    core.syncRenderCaches();
    (void)core.consumeAssetsUpdated();

    CHECK(core.enqueueIconDecode("stale.svg", 24));
    CHECK(waitUntil([&] { return enteredDecode.load(std::memory_order_acquire); }));
    // Queue another job from the old generation that should also be dropped.
    CHECK(core.enqueueIconDecode("stale_queued.svg", 24));

    // Reload mid-decode!
    core.clearCache();
    CHECK_EQ(core.pendingDecodeCount(), size_t{0});

    {
        std::lock_guard<std::mutex> lock(gateMutex);
        blockDecode = false;
    }
    gateCv.notify_all();

    // Give worker time to finish the stale in-flight decode and discard it.
    std::this_thread::sleep_for(std::chrono::milliseconds{40});
    CHECK_EQ(core.readyDecodeCount(), size_t{0});
    CHECK(!core.consumeAssetsUpdated());

    auto sync = core.syncRenderCaches();
    CHECK(sync.clearCaches);
    CHECK_EQ(sync.readyIcons.size(), size_t{0});

    core.shutdown();
}

TEST_CASE("WorkspaceLabelsCore handles concurrent stress and idempotent shutdown") {
    std::atomic<int> buildNum{0};

    CWorkspaceLabelsCore<STestIndex> core(
        [&](uint64_t, const auto& shouldAbort) -> std::shared_ptr<const STestIndex> {
            for (int i = 0; i < 4; ++i) {
                if (shouldAbort())
                    return nullptr;
                std::this_thread::yield();
            }
            return std::make_shared<STestIndex>(STestIndex{.version = buildNum.fetch_add(1, std::memory_order_relaxed) + 1});
        },
        [](const std::string&, int sizePx) {
            SDecodedIcon out;
            out.width  = sizePx;
            out.height = sizePx;
            out.stride = sizePx * 4;
            out.pixels.assign(static_cast<size_t>(out.stride * out.height), 0x01);
            out.ok = true;
            return out;
        });

    std::atomic<bool> stopStress{false};
    std::thread       reloader([&] {
        for (int i = 0; i < 50 && !stopStress.load(std::memory_order_relaxed); ++i) {
            core.clearCache();
            std::this_thread::yield();
        }
    });

    for (int i = 0; i < 200; ++i) {
        (void)core.syncRenderCaches();
        (void)core.enqueueIconDecode("s_" + std::to_string(i % 20) + ".svg", 16);
        (void)core.consumeAssetsUpdated();
        if (i % 15 == 0)
            core.clearCache();
    }

    stopStress.store(true, std::memory_order_relaxed);
    reloader.join();

    core.shutdown();
    core.shutdown(); // Idempotent.
    CHECK(!core.isWorkerRunning());
    CHECK(!core.enqueueIconDecode("after_shutdown.svg", 16));
}

TEST_CASE("WorkspaceLabelsCore wakes sleeping thread immediately via eventfd and poll") {
    const int efd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    CHECK(efd >= 0);

    struct SFdGuard {
        int fd;
        ~SFdGuard() {
            if (fd >= 0)
                ::close(fd);
        }
    } fdGuard{efd};

    std::atomic<int> notifyCount{0};

    auto waitAndDrainEventFd = [&](int timeoutMs) -> bool {
        struct pollfd pfd{.fd = efd, .events = POLLIN, .revents = 0};
        int           rc = 0;
        do {
            rc = ::poll(&pfd, 1, timeoutMs);
        } while (rc < 0 && errno == EINTR);
        if (rc <= 0 || (pfd.revents & POLLIN) == 0)
            return false;

        uint64_t val = 0;
        while (true) {
            const ssize_t n = ::read(efd, &val, sizeof(val));
            if (n > 0)
                continue;
            if (n < 0 && errno == EINTR)
                continue;
            break;
        }
        return true;
    };

    CWorkspaceLabelsCore<STestIndex> core(
        [](uint64_t gen, const auto&) {
            std::this_thread::sleep_for(std::chrono::milliseconds{25});
            return std::make_shared<STestIndex>(STestIndex{.version = static_cast<int>(gen)});
        },
        [](const std::string&, int sizePx) {
            std::this_thread::sleep_for(std::chrono::milliseconds{25});
            SDecodedIcon out;
            out.width  = sizePx;
            out.height = sizePx;
            out.stride = sizePx * 4;
            out.pixels.assign(static_cast<size_t>(out.stride * out.height), 0xCD);
            out.ok = true;
            return out;
        });

    core.setOnAssetsReady([&] {
        notifyCount.fetch_add(1, std::memory_order_release);
        const uint64_t one = 1;
        while (true) {
            const ssize_t rc = ::write(efd, &one, sizeof(one));
            if (rc == static_cast<ssize_t>(sizeof(one)))
                return;
            if (rc < 0 && errno == EINTR)
                continue;
            return;
        }
    });

    // 1. Indexing completion wakes poll() immediately.
    const auto t0 = std::chrono::steady_clock::now();
    (void)core.syncRenderCaches();
    CHECK(waitAndDrainEventFd(2000));
    const auto indexWakeMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    CHECK(indexWakeMs < 1000);
    CHECK(core.consumeAssetsUpdated());
    CHECK(!core.consumeAssetsUpdated());
    auto idxSync = core.syncRenderCaches();
    CHECK(idxSync.indexChanged);
    CHECK(idxSync.index != nullptr);

    // 2. Icon decode completion wakes poll() immediately.
    const auto t1 = std::chrono::steady_clock::now();
    CHECK(core.enqueueIconDecode("wake_test.svg", 32));
    CHECK(waitAndDrainEventFd(2000));
    const auto iconWakeMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t1).count();
    CHECK(iconWakeMs < 1000);
    CHECK(core.consumeAssetsUpdated());
    auto iconSync = core.syncRenderCaches();
    CHECK_EQ(iconSync.readyIcons.size(), size_t{1});
    CHECK(iconSync.readyIcons[0].ok);
    CHECK_EQ(notifyCount.load(std::memory_order_acquire), 2);

    core.shutdown();
    core.setOnAssetsReady(nullptr);
}

TEST_CASE("WorkspaceLabelsCore survives throwing onAssetsReady callback") {
    std::atomic<int> notifyCalls{0};
    std::atomic<int> buildCalls{0};

    CWorkspaceLabelsCore<STestIndex> core(
        [&](uint64_t, const auto&) {
            const int n = buildCalls.fetch_add(1, std::memory_order_acq_rel) + 1;
            return std::make_shared<STestIndex>(STestIndex{.version = n});
        },
        [](const std::string&, int sizePx) {
            SDecodedIcon out;
            out.width  = sizePx;
            out.height = sizePx;
            out.stride = sizePx * 4;
            out.pixels.assign(static_cast<size_t>(out.stride * out.height), 0x77);
            out.ok = true;
            return out;
        });

    core.setOnAssetsReady([&] {
        const int n = notifyCalls.fetch_add(1, std::memory_order_acq_rel) + 1;
        if (n == 1)
            throw std::runtime_error("notify boom");
        if (n == 2)
            throw 99;
    });

    // Build 1: callback throws std::runtime_error.
    (void)core.syncRenderCaches();
    CHECK(waitUntil([&] { return notifyCalls.load(std::memory_order_acquire) == 1 && core.indexGeneration() > 0; }));
    CHECK(core.consumeAssetsUpdated());
    auto s1 = core.syncRenderCaches();
    CHECK(s1.indexChanged);
    CHECK_EQ(s1.index->version, 1);

    // Icon decode: callback throws non-std exception.
    CHECK(core.enqueueIconDecode("after_throw.svg", 24));
    CHECK(waitUntil([&] { return notifyCalls.load(std::memory_order_acquire) == 2 && core.readyDecodeCount() == 1; }));
    CHECK(core.consumeAssetsUpdated());
    auto s2 = core.syncRenderCaches();
    CHECK_EQ(s2.readyIcons.size(), size_t{1});
    CHECK(s2.readyIcons[0].ok);

    // Build 2: worker is still alive and healthy; callback succeeds.
    core.clearCache();
    (void)core.syncRenderCaches();
    CHECK(waitUntil([&] { return notifyCalls.load(std::memory_order_acquire) == 3 && buildCalls.load(std::memory_order_acquire) == 2; }));
    auto s3 = core.syncRenderCaches();
    CHECK(s3.indexChanged);
    CHECK_EQ(s3.index->version, 2);

    core.shutdown();
}

TEST_CASE("WorkspaceLabelsCore supports shutdown followed by resetForRestart") {
    std::atomic<int> buildCalls{0};
    std::atomic<int> notifyCalls{0};

    CWorkspaceLabelsCore<STestIndex> core(
        [&](uint64_t, const auto&) {
            const int n = buildCalls.fetch_add(1, std::memory_order_acq_rel) + 1;
            return std::make_shared<STestIndex>(STestIndex{.version = n});
        },
        [](const std::string&, int sizePx) {
            SDecodedIcon out;
            out.width  = sizePx;
            out.height = sizePx;
            out.stride = sizePx * 4;
            out.pixels.assign(static_cast<size_t>(out.stride * out.height), 0x33);
            out.ok = true;
            return out;
        });

    core.setOnAssetsReady([&] { notifyCalls.fetch_add(1, std::memory_order_release); });

    // Initial lifecycle.
    (void)core.syncRenderCaches();
    CHECK(waitUntil([&] { return buildCalls.load(std::memory_order_acquire) == 1 && core.indexGeneration() > 0; }));
    auto s1 = core.syncRenderCaches();
    CHECK(s1.indexChanged);
    CHECK_EQ(s1.index->version, 1);
    const uint64_t gen1 = s1.generation;
    CHECK(core.consumeAssetsUpdated());

    // Calling resetForRestart() while active (not shut down) must be a safe no-op.
    core.resetForRestart();
    CHECK(!core.isDirty());
    CHECK_EQ(core.indexGeneration(), gen1);

    // Shutdown blocks new work.
    core.shutdown();
    CHECK(!core.isWorkerRunning());
    CHECK(!core.enqueueIconDecode("blocked.svg", 16));
    (void)core.syncRenderCaches();
    CHECK(!core.isWorkerRunning());

    // Simulate plugin reload in the same process.
    core.resetForRestart();
    CHECK(core.isDirty());
    auto restartStart = core.syncRenderCaches();
    CHECK(restartStart.clearCaches);
    CHECK(waitUntil([&] { return buildCalls.load(std::memory_order_acquire) == 2 && core.indexGeneration() > gen1; }));
    CHECK(core.consumeAssetsUpdated());
    auto s2 = core.syncRenderCaches();
    CHECK(s2.indexChanged);
    CHECK(s2.index != nullptr);
    CHECK_EQ(s2.index->version, 2);

    // Icon decode works again after restart and fires notify callback.
    const int notifyBeforeIcon = notifyCalls.load(std::memory_order_acquire);
    CHECK(core.enqueueIconDecode("reloaded.svg", 20));
    CHECK(waitUntil([&] {
        return core.readyDecodeCount() == 1 && notifyCalls.load(std::memory_order_acquire) > notifyBeforeIcon;
    }));
    auto s3 = core.syncRenderCaches();
    CHECK_EQ(s3.readyIcons.size(), size_t{1});
    CHECK(s3.readyIcons[0].ok);

    core.shutdown();
}

RUN_TEST_SUITE("LruCache & WorkspaceLabelsCore Tests")

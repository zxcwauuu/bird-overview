#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

struct SDecodedIcon {
    std::string          key;
    uint64_t             generation = 0;
    int                  width      = 0;
    int                  height     = 0;
    int                  stride     = 0;
    std::vector<uint8_t> pixels;
    bool                 ok         = false;
};

template <typename IndexT>
class CWorkspaceLabelsCore {
  public:
    static constexpr size_t kMaxPendingDecodeJobs  = 64;
    static constexpr size_t kMaxReadyDecodeResults = 128;

    using TShouldAbortFn   = std::function<bool()>;
    using TIndexBuilderFn  = std::function<std::shared_ptr<const IndexT>(uint64_t targetGen, const TShouldAbortFn& shouldAbort)>;
    using TIconDecoderFn   = std::function<SDecodedIcon(const std::string& path, int sizePx)>;
    using TOnAssetsReadyFn = std::function<void()>;

    struct SSyncResult {
        uint64_t                      generation   = 0;
        bool                          indexChanged = false;
        bool                          clearCaches  = false;
        std::shared_ptr<const IndexT> index;
        std::vector<SDecodedIcon>     readyIcons;
    };

    CWorkspaceLabelsCore(TIndexBuilderFn indexBuilder, TIconDecoderFn iconDecoder)
        : m_indexBuilder(std::move(indexBuilder)), m_iconDecoder(std::move(iconDecoder)) {}

    CWorkspaceLabelsCore(const CWorkspaceLabelsCore&)            = delete;
    CWorkspaceLabelsCore& operator=(const CWorkspaceLabelsCore&) = delete;
    CWorkspaceLabelsCore(CWorkspaceLabelsCore&&)                 = delete;
    CWorkspaceLabelsCore& operator=(CWorkspaceLabelsCore&&)      = delete;

    ~CWorkspaceLabelsCore() {
        shutdown();
    }

    static std::string iconCacheKey(const std::string& iconPath, int sizePx) {
        return iconPath + "#" + std::to_string(sizePx);
    }

    // Thread-safe setter for an optional wakeup callback invoked whenever the background
    // worker publishes a new index or pushes a decoded icon result.
    // Invoked outside m_mutex and wrapped in try/catch(...) so it cannot deadlock or crash the worker.
    void setOnAssetsReady(TOnAssetsReadyFn cb) {
        std::lock_guard<std::mutex> lock(m_notifyMutex);
        m_onAssetsReady = std::move(cb);
    }

    bool isDirty() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_dirty;
    }

    // Must be called strictly on the render thread.
    // Lazily spawns/wakes the background worker only when indexing is needed,
    // and drains ready decoded icon buffers.
    SSyncResult syncRenderCaches() {
        SSyncResult result;
        bool        notify = false;

        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_shuttingDown) {
                result.generation = m_renderCacheGen;
                return result;
            }

            if (m_dirty) {
                m_dirty = false;
                if (m_requestedGeneration == m_lastAttemptedGen)
                    ++m_requestedGeneration;

                m_activeTargetGen.store(m_requestedGeneration, std::memory_order_release);
                m_indexBuildPending = true;
                m_indexTargetGen    = m_requestedGeneration;
                ensureWorkerLocked();
                notify = true;
            }

            const uint64_t pubGen       = m_publishedGeneration.load(std::memory_order_acquire);
            const bool     clearPending = m_clearRenderCachesPending;
            m_clearRenderCachesPending  = false;

            if (pubGen != m_renderCacheGen) {
                result.indexChanged = true;
                result.clearCaches  = true;
                result.index        = m_index;
                m_renderCacheGen    = pubGen;
            } else if (clearPending) {
                result.clearCaches = true;
            }

            result.generation = m_renderCacheGen;

            if (!m_readyResults.empty()) {
                if (result.clearCaches) {
                    for (auto& icon : m_readyResults) {
                        if (icon.generation == m_requestedGeneration)
                            result.readyIcons.push_back(std::move(icon));
                    }
                } else {
                    result.readyIcons = std::move(m_readyResults);
                }
                m_readyResults.clear();
                m_readyKeys.clear();
            }
        }

        if (notify)
            m_cv.notify_all();

        return result;
    }

    // Non-blocking enqueue for background icon decoding.
    // Returns true if a new job was queued, false if invalid, duplicated, full, or shutting down.
    bool enqueueIconDecode(const std::string& iconPath, int sizePx) {
        if (iconPath.empty() || sizePx <= 0)
            return false;

        const std::string key = iconCacheKey(iconPath, sizePx);
        bool              notify = false;

        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_shuttingDown)
                return false;

            const uint64_t jobGen = m_requestedGeneration;

            if (m_pendingKeys.contains(key) || m_readyKeys.contains(key))
                return false;
            if (m_inflightGen == jobGen && m_inflightKey == key)
                return false;
            if (m_pendingJobs.size() >= kMaxPendingDecodeJobs)
                return false;

            m_pendingKeys.insert(key);
            m_pendingJobs.push_back(SDecodeJob{
                .path       = iconPath,
                .sizePx     = sizePx,
                .key        = key,
                .generation = jobGen,
            });
            ensureWorkerLocked();
            notify = true;
        }

        if (notify)
            m_cv.notify_all();

        return true;
    }

    // Lazy invalidation: aborts any in-flight scan and discards queued/ready decode work,
    // without spawning or waking the background worker thread.
    void clearCache() {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shuttingDown)
            return;

        ++m_requestedGeneration;
        m_activeTargetGen.store(m_requestedGeneration, std::memory_order_release);
        m_dirty                    = true;
        m_indexBuildPending        = false;
        m_clearRenderCachesPending = true;

        m_pendingJobs.clear();
        m_pendingKeys.clear();
        m_readyResults.clear();
        m_readyKeys.clear();
    }

    bool consumeAssetsUpdated() {
        return m_assetsUpdated.exchange(false, std::memory_order_acq_rel);
    }

    uint64_t indexGeneration() const {
        return m_publishedGeneration.load(std::memory_order_acquire);
    }

    uint64_t requestedGeneration() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_requestedGeneration;
    }

    uint64_t indexFailureCount() const {
        return m_indexFailureCount.load(std::memory_order_acquire);
    }

    uint64_t iconFailureCount() const {
        return m_iconFailureCount.load(std::memory_order_acquire);
    }

    size_t pendingDecodeCount() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_pendingJobs.size();
    }

    size_t readyDecodeCount() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_readyResults.size();
    }

    bool isWorkerRunning() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_worker.joinable();
    }

    void shutdown() {
        std::thread workerToJoin;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_shuttingDown  = true;
            m_stopRequested = true;
            m_stopAtomic.store(true, std::memory_order_release);
            m_indexBuildPending = false;
            workerToJoin        = std::move(m_worker);
        }

        m_cv.notify_all();
        if (workerToJoin.joinable())
            workerToJoin.join();

        std::lock_guard<std::mutex> lock(m_mutex);
        m_pendingJobs.clear();
        m_pendingKeys.clear();
        m_readyResults.clear();
        m_readyKeys.clear();
        m_inflightKey.clear();
        m_inflightGen = 0;
        m_index.reset();
    }

    // Re-enables the core after shutdown() (e.g., in-process plugin unload and reload).
    // No-op if the core is not shut down or a worker thread is still joinable.
    void resetForRestart() {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_shuttingDown || m_worker.joinable())
            return;

        m_shuttingDown             = false;
        m_stopRequested            = false;
        m_dirty                    = true;
        m_indexBuildPending        = false;
        m_clearRenderCachesPending = true;
        ++m_requestedGeneration;
        m_indexTargetGen = 0;
        m_index.reset();
        m_pendingJobs.clear();
        m_pendingKeys.clear();
        m_inflightKey.clear();
        m_inflightGen = 0;
        m_readyResults.clear();
        m_readyKeys.clear();

        m_stopAtomic.store(false, std::memory_order_release);
        m_activeTargetGen.store(m_requestedGeneration, std::memory_order_release);
        m_assetsUpdated.store(false, std::memory_order_release);
    }

  private:
    struct SDecodeJob {
        std::string path;
        int         sizePx     = 0;
        std::string key;
        uint64_t    generation = 0;
    };

    const TIndexBuilderFn m_indexBuilder;
    const TIconDecoderFn  m_iconDecoder;

    mutable std::mutex m_notifyMutex;
    TOnAssetsReadyFn   m_onAssetsReady;

    mutable std::mutex             m_mutex;
    std::condition_variable        m_cv;
    std::thread                    m_worker;
    bool                           m_shuttingDown             = false;
    bool                           m_stopRequested            = false;
    bool                           m_dirty                    = true;
    bool                           m_indexBuildPending        = false;
    bool                           m_clearRenderCachesPending = false;
    uint64_t                       m_requestedGeneration      = 0;
    uint64_t                       m_indexTargetGen           = 0;
    uint64_t                       m_lastAttemptedGen         = 0;
    std::shared_ptr<const IndexT>  m_index;

    std::deque<SDecodeJob>          m_pendingJobs;
    std::unordered_set<std::string> m_pendingKeys;
    std::string                     m_inflightKey;
    uint64_t                        m_inflightGen = 0;
    std::vector<SDecodedIcon>       m_readyResults;
    std::unordered_set<std::string> m_readyKeys;

    // Render-thread-only generation tracker.
    uint64_t m_renderCacheGen = 0;

    std::atomic<bool>     m_stopAtomic{false};
    std::atomic<uint64_t> m_activeTargetGen{0};
    std::atomic<uint64_t> m_publishedGeneration{0};
    std::atomic<bool>     m_assetsUpdated{false};
    std::atomic<uint64_t> m_indexFailureCount{0};
    std::atomic<uint64_t> m_iconFailureCount{0};

    void ensureWorkerLocked() {
        if (!m_worker.joinable())
            m_worker = std::thread([this] { workerLoop(); });
    }

    bool shouldAbort(uint64_t targetGen) const {
        return m_stopAtomic.load(std::memory_order_acquire) ||
               m_activeTargetGen.load(std::memory_order_acquire) != targetGen;
    }

    void notifyAssetsReady() const {
        TOnAssetsReadyFn cb;
        {
            std::lock_guard<std::mutex> lock(m_notifyMutex);
            cb = m_onAssetsReady;
        }
        if (!cb)
            return;
        try {
            cb();
        } catch (...) {
        }
    }

    void workerLoop() {
        while (true) {
            bool       doIndex     = false;
            uint64_t   indexTarget = 0;
            bool       doDecode    = false;
            SDecodeJob decodeJob;

            {
                std::unique_lock<std::mutex> lock(m_mutex);
                m_cv.wait(lock, [&] {
                    return m_stopRequested || m_indexBuildPending || !m_pendingJobs.empty();
                });
                if (m_stopRequested)
                    return;

                if (m_indexBuildPending) {
                    doIndex             = true;
                    indexTarget         = m_indexTargetGen;
                    m_indexBuildPending = false;
                    m_lastAttemptedGen  = indexTarget;
                } else if (!m_pendingJobs.empty()) {
                    decodeJob = std::move(m_pendingJobs.front());
                    m_pendingJobs.pop_front();
                    m_pendingKeys.erase(decodeJob.key);
                    m_inflightKey = decodeJob.key;
                    m_inflightGen = decodeJob.generation;
                    doDecode      = true;
                }
            }

            if (doIndex) {
                std::shared_ptr<const IndexT> newIndex;
                bool                          succeeded = false;

                try {
                    if (m_indexBuilder) {
                        newIndex  = m_indexBuilder(indexTarget, [this, indexTarget] { return shouldAbort(indexTarget); });
                        succeeded = (newIndex != nullptr);
                    }
                } catch (const std::exception&) {
                    m_indexFailureCount.fetch_add(1, std::memory_order_release);
                } catch (...) {
                    m_indexFailureCount.fetch_add(1, std::memory_order_release);
                }

                if (!succeeded && !newIndex) {
                    // Preserve last working m_index; do not terminate or wedge worker.
                    continue;
                }

                bool notifyReady = false;
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    if (m_stopRequested)
                        return;
                    if (m_requestedGeneration != indexTarget)
                        continue;

                    m_index = std::move(newIndex);
                    m_publishedGeneration.store(indexTarget, std::memory_order_release);
                    m_assetsUpdated.store(true, std::memory_order_release);
                    notifyReady = true;
                }
                if (notifyReady)
                    notifyAssetsReady();
            } else if (doDecode) {
                SDecodedIcon decoded;
                decoded.key        = decodeJob.key;
                decoded.generation = decodeJob.generation;
                decoded.ok         = false;

                try {
                    if (m_iconDecoder) {
                        decoded            = m_iconDecoder(decodeJob.path, decodeJob.sizePx);
                        decoded.key        = decodeJob.key;
                        decoded.generation = decodeJob.generation;
                    }
                } catch (const std::exception&) {
                    decoded.pixels.clear();
                    decoded.width  = 0;
                    decoded.height = 0;
                    decoded.stride = 0;
                    decoded.ok     = false;
                } catch (...) {
                    decoded.pixels.clear();
                    decoded.width  = 0;
                    decoded.height = 0;
                    decoded.stride = 0;
                    decoded.ok     = false;
                }

                if (!decoded.ok)
                    m_iconFailureCount.fetch_add(1, std::memory_order_release);

                bool notifyReady = false;
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    if (m_inflightGen == decodeJob.generation && m_inflightKey == decodeJob.key) {
                        m_inflightKey.clear();
                        m_inflightGen = 0;
                    }
                    if (m_stopRequested)
                        return;
                    if (decodeJob.generation != m_requestedGeneration)
                        continue;

                    if (m_readyResults.size() < kMaxReadyDecodeResults && !m_readyKeys.contains(decoded.key)) {
                        m_readyKeys.insert(decoded.key);
                        m_readyResults.push_back(std::move(decoded));
                        m_assetsUpdated.store(true, std::memory_order_release);
                        notifyReady = true;
                    }
                }
                if (notifyReady)
                    notifyAssetsReady();
            }
        }
    }
};

#pragma once

#include <cstddef>
#include <list>
#include <unordered_map>
#include <utility>

template <typename Key, typename Value>
class CLruCache {
  public:
    struct SEntry {
        Key    key;
        Value  value;
        size_t bytes = 0;
    };

    using TList = std::list<SEntry>;
    using TMap  = std::unordered_map<Key, typename TList::iterator>;

    CLruCache(size_t maxEntries, size_t maxBytes) : m_maxEntries(maxEntries), m_maxBytes(maxBytes) {}

    CLruCache(const CLruCache&)            = delete;
    CLruCache& operator=(const CLruCache&) = delete;

    CLruCache(CLruCache&& other) noexcept
        : m_maxEntries(other.m_maxEntries),
          m_maxBytes(other.m_maxBytes),
          m_bytes(other.m_bytes),
          m_entries(std::move(other.m_entries)),
          m_map(std::move(other.m_map)) {
        other.m_entries.clear();
        other.m_map.clear();
        other.m_bytes = 0;
    }

    CLruCache& operator=(CLruCache&& other) noexcept {
        if (this == &other)
            return *this;

        m_maxEntries = other.m_maxEntries;
        m_maxBytes   = other.m_maxBytes;
        m_bytes      = other.m_bytes;
        m_entries    = std::move(other.m_entries);
        m_map        = std::move(other.m_map);

        other.m_entries.clear();
        other.m_map.clear();
        other.m_bytes = 0;
        return *this;
    }

    const Value* find(const Key& key) {
        auto it = m_map.find(key);
        if (it == m_map.end())
            return nullptr;
        m_entries.splice(m_entries.begin(), m_entries, it->second);
        return &it->second->value;
    }

    void put(const Key& key, Value value, size_t bytes) {
        if (m_maxEntries == 0 || m_maxBytes == 0 || bytes > m_maxBytes) {
            if (auto it = m_map.find(key); it != m_map.end()) {
                m_bytes -= it->second->bytes;
                m_entries.erase(it->second);
                m_map.erase(it);
            }
            return;
        }

        if (auto it = m_map.find(key); it != m_map.end()) {
            m_entries.push_front(SEntry{.key = key, .value = std::move(value), .bytes = bytes});
            auto oldIt = it->second;
            it->second = m_entries.begin();
            m_bytes -= oldIt->bytes;
            m_entries.erase(oldIt);
            evictFor(bytes);
            m_bytes += bytes;
            return;
        }

        m_entries.push_front(SEntry{.key = key, .value = std::move(value), .bytes = bytes});
        try {
            m_map.emplace(m_entries.front().key, m_entries.begin());
        } catch (...) {
            m_entries.pop_front();
            throw;
        }
        evictFor(bytes);
        m_bytes += bytes;
    }

    void clear() {
        m_map.clear();
        m_entries.clear();
        m_bytes = 0;
    }

    size_t size() const {
        return m_map.size();
    }

    bool empty() const {
        return m_map.empty();
    }

    size_t bytes() const {
        return m_bytes;
    }

    size_t maxEntries() const {
        return m_maxEntries;
    }

    size_t maxBytes() const {
        return m_maxBytes;
    }

  private:
    void evictFor(size_t incomingBytes) {
        while (m_entries.size() > 1 && (m_entries.size() > m_maxEntries || incomingBytes > m_maxBytes - m_bytes)) {
            auto& back = m_entries.back();
            m_bytes -= back.bytes;
            m_map.erase(back.key);
            m_entries.pop_back();
        }
    }

    size_t m_maxEntries = 0;
    size_t m_maxBytes   = 0;
    size_t m_bytes      = 0;
    TList  m_entries;
    TMap   m_map;
};

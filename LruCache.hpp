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

    const Value* find(const Key& key) {
        auto it = m_map.find(key);
        if (it == m_map.end())
            return nullptr;
        m_entries.splice(m_entries.begin(), m_entries, it->second);
        return &it->second->value;
    }

    void put(const Key& key, Value value, size_t bytes) {
        if (m_maxEntries == 0 || bytes > m_maxBytes) {
            if (auto it = m_map.find(key); it != m_map.end()) {
                m_bytes -= it->second->bytes;
                m_entries.erase(it->second);
                m_map.erase(it);
            }
            return;
        }

        if (auto it = m_map.find(key); it != m_map.end()) {
            m_bytes -= it->second->bytes;
            it->second->value = std::move(value);
            it->second->bytes = bytes;
            m_bytes += bytes;
            m_entries.splice(m_entries.begin(), m_entries, it->second);
            evict();
            return;
        }

        m_entries.push_front(SEntry{.key = key, .value = std::move(value), .bytes = bytes});
        m_map.emplace(m_entries.front().key, m_entries.begin());
        m_bytes += bytes;
        evict();
    }

    void clear() {
        m_map.clear();
        m_entries.clear();
        m_bytes = 0;
    }

    size_t size() const {
        return m_map.size();
    }

    size_t bytes() const {
        return m_bytes;
    }

  private:
    void evict() {
        while (!m_entries.empty() && (m_entries.size() > m_maxEntries || m_bytes > m_maxBytes)) {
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

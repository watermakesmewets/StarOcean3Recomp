#pragma once
// A bounded cache that ages out by generation instead of being emptied at its limit.
//
// The runtime's lookup caches (texture content hashes, the texture upload cache's "seen twice" counter) used to call clear() when
// they reached their size limit. In a long session that is a cliff: on the next frames every texture is hashed again from its texels
// (a 512x512 texture is about 260,000 pixel reads), all at once. Here the full table becomes the "old" one, a new one starts, and
// an entry that is used again is moved back from the old table. Only entries nobody used for a whole generation are dropped, at most
// twice `limit` entries are held, and the drop happens one table at a time.
#include <cstddef>
#include <unordered_map>
#include <utility>

namespace ps2 {

template <class K, class V>
class AgingMap {
public:
    explicit AgingMap(std::size_t limit) : limit_(limit) {}

    // The value for `key`, or nullptr. A hit in the old table moves the entry to the current one.
    V *find(const K &key) {
        if (auto it = now_.find(key); it != now_.end()) return &it->second;
        if (auto it = old_.find(key); it != old_.end()) {
            V value = std::move(it->second);
            old_.erase(it);
            return &put(key, std::move(value));
        }
        return nullptr;
    }

    // Sets `key` to `value` (in the current table).
    V &put(const K &key, V value) {
        if (auto it = now_.find(key); it != now_.end()) return it->second = std::move(value);
        if (now_.size() >= limit_) {
            old_.swap(now_);
            now_.clear();
        }
        old_.erase(key);
        return now_.emplace(key, std::move(value)).first->second;
    }

    // The value for `key`, made with V{} when there is none (like unordered_map::operator[]).
    V &operator[](const K &key) {
        if (V *v = find(key)) return *v;
        return put(key, V{});
    }

    std::size_t size() const { return now_.size() + old_.size(); }
    void clear() {
        now_.clear();
        old_.clear();
    }

private:
    std::size_t limit_;
    std::unordered_map<K, V> now_, old_;
};

}  // namespace ps2

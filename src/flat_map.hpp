#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace regml {

// Lightweight power-of-2 open-addressed hash map with linear probing and
// backward-shift deletion (no tombstones). Elements are stored contiguously
// inside a std::vector<Slot> for cache locality and zero per-node allocations.
// Note: insertions/rehashes and erasures invalidate pointers/references/iterators.
template <class Key, class Value, class Hash = std::hash<Key>, class KeyEqual = std::equal_to<Key>>
class FlatMap {
  public:
    using key_type = Key;
    using mapped_type = Value;
    using value_type = std::pair<Key, Value>;
    using size_type = std::size_t;
    using hasher = Hash;
    using key_equal = KeyEqual;

  private:
    struct Slot {
        alignas(value_type) unsigned char storage[sizeof(value_type)];
        std::uint8_t occupied = 0;

        value_type *ptr() noexcept {
            return std::launder(reinterpret_cast<value_type *>(storage));
        }
        const value_type *ptr() const noexcept {
            return std::launder(reinterpret_cast<const value_type *>(storage));
        }
        value_type &ref() noexcept {
            return *ptr();
        }
        const value_type &ref() const noexcept {
            return *ptr();
        }
    };

    template <bool IsConst>
    class IteratorImpl {
        using OuterValue = typename FlatMap::value_type;
        using SlotPtr = std::conditional_t<IsConst, const Slot *, Slot *>;
        using Ref = std::conditional_t<IsConst, const OuterValue &, OuterValue &>;
        using Ptr = std::conditional_t<IsConst, const OuterValue *, OuterValue *>;

      public:
        using iterator_category = std::forward_iterator_tag;
        using difference_type = std::ptrdiff_t;
        using value_type = OuterValue;
        using reference = Ref;
        using pointer = Ptr;

        IteratorImpl() noexcept = default;
        IteratorImpl(SlotPtr cur, SlotPtr end) noexcept : cur_(cur), end_(end) {
            skip_empty();
        }
        template <bool OtherConst, class = std::enable_if_t<IsConst && !OtherConst>>
        IteratorImpl(const IteratorImpl<OtherConst> &other) noexcept
            : cur_(other.cur_), end_(other.end_) {}

        Ref operator*() const noexcept {
            return cur_->ref();
        }
        Ptr operator->() const noexcept {
            return cur_->ptr();
        }
        IteratorImpl &operator++() noexcept {
            ++cur_;
            skip_empty();
            return *this;
        }
        IteratorImpl operator++(int) noexcept {
            IteratorImpl tmp(*this);
            ++(*this);
            return tmp;
        }
        bool operator==(const IteratorImpl &other) const noexcept {
            return cur_ == other.cur_;
        }
        bool operator!=(const IteratorImpl &other) const noexcept {
            return cur_ != other.cur_;
        }

      private:
        friend class FlatMap;
        SlotPtr cur_ = nullptr;
        SlotPtr end_ = nullptr;

        void skip_empty() noexcept {
            while (cur_ != end_ && !cur_->occupied)
                ++cur_;
        }
    };

  public:
    using iterator = IteratorImpl<false>;
    using const_iterator = IteratorImpl<true>;

    FlatMap() = default;
    explicit FlatMap(size_type initial_capacity, Hash hash = Hash(), KeyEqual equal = KeyEqual())
        : hasher_(std::move(hash)), equal_(std::move(equal)) {
        if (initial_capacity > 0)
            rehash_to(capacity_for(initial_capacity));
    }
    FlatMap(const FlatMap &other)
        : size_(other.size_), generation_(other.generation_), hasher_(other.hasher_), equal_(other.equal_) {
        slots_.resize(other.slots_.size());
        for (size_type i = 0; i < other.slots_.size(); ++i) {
            if (other.slots_[i].occupied)
                construct_slot(i, other.slots_[i].ref());
        }
    }
    FlatMap(FlatMap &&other) noexcept
        : slots_(std::move(other.slots_)),
          size_(other.size_),
          generation_(other.generation_),
          hasher_(std::move(other.hasher_)),
          equal_(std::move(other.equal_)) {
        other.size_ = 0;
    }
    FlatMap(std::initializer_list<value_type> init, Hash hash = Hash(), KeyEqual equal = KeyEqual())
        : hasher_(std::move(hash)), equal_(std::move(equal)) {
        if (init.size() > 0)
            rehash_to(capacity_for(init.size()));
        for (const auto &kv : init)
            insert_or_assign(kv.first, kv.second);
    }
    FlatMap &operator=(std::initializer_list<value_type> init) {
        clear();
        if (init.size() > 0)
            rehash_to(capacity_for(init.size()));
        for (const auto &kv : init)
            insert_or_assign(kv.first, kv.second);
        return *this;
    }
    FlatMap &operator=(const FlatMap &other) {
        if (this == &other)
            return *this;
        FlatMap copy(other);
        swap(copy);
        return *this;
    }
    FlatMap &operator=(FlatMap &&other) noexcept {
        if (this == &other)
            return *this;
        destroy_all();
        slots_ = std::move(other.slots_);
        size_ = other.size_;
        generation_ = other.generation_;
        hasher_ = std::move(other.hasher_);
        equal_ = std::move(other.equal_);
        other.size_ = 0;
        return *this;
    }
    ~FlatMap() {
        destroy_all();
    }

    void swap(FlatMap &other) noexcept {
        using std::swap;
        swap(slots_, other.slots_);
        swap(size_, other.size_);
        swap(generation_, other.generation_);
        swap(hasher_, other.hasher_);
        swap(equal_, other.equal_);
    }

    bool empty() const noexcept {
        return size_ == 0;
    }
    size_type size() const noexcept {
        return size_;
    }
    size_type capacity() const noexcept {
        return slots_.size();
    }
    size_type bucket_count() const noexcept {
        return slots_.size();
    }
    std::uint32_t generation() const noexcept {
        return generation_;
    }

    iterator begin() noexcept {
        Slot *base = slots_.data();
        return iterator(base, base + slots_.size());
    }
    iterator end() noexcept {
        Slot *end_ptr = slots_.data() + slots_.size();
        return iterator(end_ptr, end_ptr);
    }
    const_iterator begin() const noexcept {
        const Slot *base = slots_.data();
        return const_iterator(base, base + slots_.size());
    }
    const_iterator end() const noexcept {
        const Slot *end_ptr = slots_.data() + slots_.size();
        return const_iterator(end_ptr, end_ptr);
    }
    const_iterator cbegin() const noexcept {
        return begin();
    }
    const_iterator cend() const noexcept {
        return end();
    }

    void clear() noexcept {
        destroy_all();
        size_ = 0;
        ++generation_;
    }

    void rehash(size_type count) {
        reserve(count);
    }

    void reserve(size_type count) {
        if (count == 0)
            return;
        const size_type needed = capacity_for(count);
        if (needed > slots_.size())
            rehash_to(needed);
    }

    template <class K>
    iterator find(const K &key) noexcept {
        const size_type idx = find_slot(key);
        if (idx == npos)
            return end();
        Slot *base = slots_.data();
        return iterator(base + idx, base + slots_.size());
    }
    template <class K>
    const_iterator find(const K &key) const noexcept {
        const size_type idx = find_slot(key);
        if (idx == npos)
            return end();
        const Slot *base = slots_.data();
        return const_iterator(base + idx, base + slots_.size());
    }
    template <class K>
    bool contains(const K &key) const noexcept {
        return find_slot(key) != npos;
    }
    template <class K>
    size_type count(const K &key) const noexcept {
        return find_slot(key) != npos ? 1 : 0;
    }

    template <class... Args>
    std::pair<iterator, bool> try_emplace(const Key &key, Args &&...args) {
        if (size_type existing = find_slot(key); existing != npos) {
            Slot *base = slots_.data();
            return {iterator(base + existing, base + slots_.size()), false};
        }
        ensure_capacity_for_insert();
        return try_emplace_impl(key, std::forward<Args>(args)...);
    }
    template <class... Args>
    std::pair<iterator, bool> try_emplace(Key &&key, Args &&...args) {
        if (size_type existing = find_slot(key); existing != npos) {
            Slot *base = slots_.data();
            return {iterator(base + existing, base + slots_.size()), false};
        }
        ensure_capacity_for_insert();
        return try_emplace_impl(std::move(key), std::forward<Args>(args)...);
    }

    template <class M>
    std::pair<iterator, bool> insert_or_assign(const Key &key, M &&value) {
        auto [it, inserted] = try_emplace(key, std::forward<M>(value));
        if (!inserted)
            it->second = std::forward<M>(value);
        return {it, inserted};
    }
    template <class M>
    std::pair<iterator, bool> insert_or_assign(Key &&key, M &&value) {
        auto [it, inserted] = try_emplace(std::move(key), std::forward<M>(value));
        if (!inserted)
            it->second = std::forward<M>(value);
        return {it, inserted};
    }

    std::pair<iterator, bool> insert(const value_type &kv) {
        return try_emplace(kv.first, kv.second);
    }
    std::pair<iterator, bool> insert(value_type &&kv) {
        return try_emplace(std::move(kv.first), std::move(kv.second));
    }

    template <class... Args>
    std::pair<iterator, bool> emplace(Args &&...args) {
        value_type kv(std::forward<Args>(args)...);
        return try_emplace(std::move(kv.first), std::move(kv.second));
    }

    mapped_type &operator[](const Key &key) {
        return try_emplace(key).first->second;
    }
    mapped_type &operator[](Key &&key) {
        return try_emplace(std::move(key)).first->second;
    }

    template <class K>
    mapped_type &at(const K &key) {
        const size_type idx = find_slot(key);
        if (idx == npos)
            throw std::out_of_range("FlatMap::at");
        return slots_[idx].ref().second;
    }
    template <class K>
    const mapped_type &at(const K &key) const {
        const size_type idx = find_slot(key);
        if (idx == npos)
            throw std::out_of_range("FlatMap::at");
        return slots_[idx].ref().second;
    }
    const Hash &hash_function() const noexcept {
        return hasher_;
    }
    const KeyEqual &key_eq() const noexcept {
        return equal_;
    }

    template <class K>
    size_type erase(const K &key) noexcept {
        const size_type idx = find_slot(key);
        if (idx == npos)
            return 0;
        erase_slot(idx);
        return 1;
    }
    iterator erase(iterator pos) noexcept {
        return erase(const_iterator(pos));
    }
    iterator erase(const_iterator pos) noexcept {
        if (pos == end())
            return end();
        Slot *base = slots_.data();
        const size_type idx = static_cast<size_type>(pos.cur_ - base);
        if (idx >= slots_.size() || !slots_[idx].occupied)
            return end();
        erase_slot(idx);
        return iterator(base + idx, base + slots_.size());
    }

  private:
    static constexpr size_type npos = static_cast<size_type>(-1);

    std::vector<Slot> slots_;
    size_type size_ = 0;
    std::uint32_t generation_ = 0;
    Hash hasher_{};
    KeyEqual equal_{};

    template <class K>
    size_type hash_key(const K &key) const noexcept {
        size_type h = hasher_(key);
        if constexpr (std::is_integral_v<std::decay_t<K>> || std::is_pointer_v<std::decay_t<K>>) {
            if constexpr (sizeof(size_type) >= 8) {
                h ^= h >> 30;
                h *= static_cast<size_type>(0xbf58476d1ce4e5b9ULL);
                h ^= h >> 27;
            } else {
                h ^= h >> 16;
                h *= static_cast<size_type>(0x45d9f3bU);
                h ^= h >> 16;
            }
        }
        return h;
    }

    static size_type capacity_for(size_type count) noexcept {
        size_type cap = 8;
        while (cap * 7 < count * 10)
            cap <<= 1;
        return cap;
    }

    template <class... Args>
    void construct_slot(size_type idx, Args &&...args) {
        ::new (static_cast<void *>(slots_[idx].storage)) value_type(std::forward<Args>(args)...);
        slots_[idx].occupied = 1;
    }

    void destroy_slot(size_type idx) noexcept {
        if (slots_[idx].occupied) {
            slots_[idx].ptr()->~value_type();
            slots_[idx].occupied = 0;
        }
    }

    void destroy_all() noexcept {
        if (size_ == 0)
            return;
        for (size_type i = 0; i < slots_.size(); ++i)
            destroy_slot(i);
    }

    void ensure_capacity_for_insert() {
        const size_type cap = slots_.size();
        if (cap == 0) {
            rehash_to(8);
        } else if ((size_ + 1) * 10 > cap * 7) {
            rehash_to(cap << 1);
        }
    }

    void rehash_to(size_type new_cap) {
        std::vector<Slot> old_slots = std::move(slots_);
        slots_.clear();
        slots_.resize(new_cap);
        const size_type mask = new_cap - 1;
        for (auto &old : old_slots) {
            if (!old.occupied)
                continue;
            size_type idx = hash_key(old.ref().first) & mask;
            while (slots_[idx].occupied)
                idx = (idx + 1) & mask;
            construct_slot(idx, std::move(old.ref()));
            old.ptr()->~value_type();
            old.occupied = 0;
        }
        ++generation_;
    }

    template <class K>
    size_type find_slot(const K &key) const noexcept {
        const size_type cap = slots_.size();
        if (cap == 0)
            return npos;
        const size_type mask = cap - 1;
        size_type idx = hash_key(key) & mask;
        while (slots_[idx].occupied) {
            if (equal_(slots_[idx].ref().first, key))
                return idx;
            idx = (idx + 1) & mask;
        }
        return npos;
    }

    template <class K, class... Args>
    std::pair<iterator, bool> try_emplace_impl(K &&key, Args &&...args) {
        const size_type mask = slots_.size() - 1;
        size_type idx = hash_key(key) & mask;
        Slot *base = slots_.data();
        Slot *end_ptr = base + slots_.size();
        while (slots_[idx].occupied) {
            if (equal_(slots_[idx].ref().first, key))
                return {iterator(base + idx, end_ptr), false};
            idx = (idx + 1) & mask;
        }
        construct_slot(idx, std::piecewise_construct,
                       std::forward_as_tuple(std::forward<K>(key)),
                       std::forward_as_tuple(std::forward<Args>(args)...));
        ++size_;
        return {iterator(base + idx, end_ptr), true};
    }

    void erase_slot(size_type idx) noexcept {
        const size_type mask = slots_.size() - 1;
        destroy_slot(idx);
        size_type hole = idx;
        size_type cur = (hole + 1) & mask;
        while (slots_[cur].occupied) {
            const size_type ideal = hash_key(slots_[cur].ref().first) & mask;
            const size_type dist_cur = (cur - ideal) & mask;
            const size_type dist_hole = (cur - hole) & mask;
            if (dist_cur >= dist_hole) {
                construct_slot(hole, std::move(slots_[cur].ref()));
                destroy_slot(cur);
                hole = cur;
            }
            cur = (cur + 1) & mask;
        }
        --size_;
        ++generation_;
    }
};

} // namespace regml

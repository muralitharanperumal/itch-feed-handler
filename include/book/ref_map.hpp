#pragma once

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace book {

// Maps an order reference to a T, stored inline in one flat array (open addressing with
// linear probing). It replaces std::unordered_map in the book builder:
//   - no heap allocation per entry (unordered_map mallocs one node per insert)
//   - a lookup usually touches one cache line (no bucket -> node pointer chase)
// Ref 0 marks an empty slot, so 0 can't be stored as a key.
template <typename T>
class RefMap {
public:
    explicit RefMap(std::size_t expected = 1024) { allocate(capacity_for(expected)); }

    std::size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }

    // The value stored under `ref`, or nullptr if there is none.
    T* find(uint64_t ref) {
        if (ref == kEmpty) return nullptr;   // 0 would "match" an empty slot
        Slot& s = slots_[probe(ref)];
        return s.ref == ref ? &s.value : nullptr;
    }

    const T* find(uint64_t ref) const {
        if (ref == kEmpty) return nullptr;
        const Slot& s = slots_[probe(ref)];
        return s.ref == ref ? &s.value : nullptr;
    }

    bool contains(uint64_t ref) const { return find(ref) != nullptr; }

    // Store `value` under `ref`. Returns false, changing nothing, if ref is 0 or already
    // stored (like unordered_map::try_emplace(...).second).
    bool insert(uint64_t ref, const T& value) {
        if (ref == kEmpty) return false;
        if ((size_ + 1) * 2 > slots_.size()) grow();   // keep the table at most half full

        Slot& s = slots_[probe(ref)];
        if (s.ref == ref) return false;   // probe stopped on ref itself: a duplicate
        s = Slot{ref, value};             // otherwise it stopped on an empty slot: take it
        ++size_;
        return true;
    }

    // Remove `ref`. Returns false if it isn't stored.
    //
    // A plain blank would cut the probe run: an entry after the hole whose path passes
    // through it could no longer be found. So walk the rest of the run and pull each such
    // entry back into the hole (backward-shift deletion). No tombstones, so probe runs
    // don't lengthen under the constant add/delete churn of a book.
    bool erase(uint64_t ref) {
        if (ref == kEmpty) return false;
        std::size_t hole = probe(ref);
        if (slots_[hole].ref != ref) return false;

        for (std::size_t j = (hole + 1) & mask_; slots_[j].ref != kEmpty; j = (j + 1) & mask_) {
            // Steps from the entry's home to where it sits, vs. from the hole to there.
            // It may move back only if its home is at or before the hole on its path.
            const std::size_t from_home = (j - home(slots_[j].ref)) & mask_;
            const std::size_t from_hole = (j - hole) & mask_;
            if (from_home >= from_hole) {
                slots_[hole] = slots_[j];
                hole = j;
            }
        }
        slots_[hole] = Slot{};
        --size_;
        return true;
    }

private:
    static constexpr uint64_t kEmpty = 0;

    struct Slot {
        uint64_t ref = kEmpty;   // kEmpty: nothing stored here
        T value{};
    };

    // At most half full keeps probe runs short: a power of two >= 2 * expected.
    static std::size_t capacity_for(std::size_t expected) {
        return std::bit_ceil(std::max<std::size_t>(expected * 2, 16));
    }

    // A fresh, all-empty table with `capacity` slots (a power of two).
    void allocate(std::size_t capacity) {
        slots_.assign(capacity, Slot{});
        mask_ = capacity - 1;
        shift_ = 64 - std::countr_zero(capacity);
        size_ = 0;
    }

    // The slot where a ref starts probing. Fibonacci hashing: multiply by 2^64 / phi and
    // keep the TOP bits, which depend on every bit of ref (the low bits wouldn't).
    std::size_t home(uint64_t ref) const {
        return static_cast<std::size_t>((ref * 0x9E3779B97F4A7C15ull) >> shift_);
    }

    // Walk from home(ref) to the slot holding ref or, if ref isn't stored, to the first
    // empty slot (which is also where insert would put it). The table is never full, so
    // an empty slot always exists and the loop always ends.
    std::size_t probe(uint64_t ref) const {
        std::size_t i = home(ref);
        while (slots_[i].ref != ref && slots_[i].ref != kEmpty) i = (i + 1) & mask_;
        return i;
    }

    // Double the table and re-place every stored ref: home() depends on the capacity, so
    // each ref's slot changes. Costly but rare; a good `expected` means it never happens.
    void grow() {
        std::vector<Slot> old = std::move(slots_);
        allocate(old.size() * 2);   // all empty, size_ = 0
        for (const Slot& s : old) {
            if (s.ref == kEmpty) continue;
            slots_[probe(s.ref)] = s;   // refs are unique, so probe stops on an empty slot
            ++size_;
        }
    }

    std::vector<Slot> slots_;
    std::size_t mask_ = 0;    // capacity - 1: (i + 1) & mask_ wraps to slot 0
    int shift_ = 64;          // 64 - log2(capacity): keeps log2(capacity) top bits
    std::size_t size_ = 0;    // refs stored
};

} // namespace book

#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>

namespace engine::renderer {

// Ranges [first, first + count) of a buffer of capacity elements, first fit; freed
// ranges merge with their free neighbours. Used for the meshlet pool of
// GpuResourceRuntime (one allocator per pool buffer).
class RangeAllocator
{
public:
    static constexpr uint32_t kNone = ~0u;

    void Reset(uint32_t capacity)
    {
        m_capacity = capacity;
        m_free.clear();
        if (capacity > 0u)
            m_free.push_back(Range{ 0u, capacity });
    }

    // First element of a new range of count elements; kNone if none fits or count is 0.
    [[nodiscard]] uint32_t Allocate(uint32_t count)
    {
        if (count == 0u)
            return kNone;
        for (size_t i = 0u; i < m_free.size(); ++i)
        {
            Range& range = m_free[i];
            if (range.count < count)
                continue;
            const uint32_t first = range.first;
            range.first += count;
            range.count -= count;
            if (range.count == 0u)
                m_free.erase(m_free.begin() + static_cast<std::ptrdiff_t>(i));
            return first;
        }
        return kNone;
    }

    // Gives back a range Allocate returned (ignored: empty, outside, or overlapping
    // a free range, which would be a double free).
    void Free(uint32_t first, uint32_t count)
    {
        if (count == 0u || first >= m_capacity || count > m_capacity - first)
            return;
        const auto at = std::lower_bound(m_free.begin(), m_free.end(), first,
                                         [](const Range& r, uint32_t f) { return r.first < f; });
        if (at != m_free.end() && first + count > at->first)
            return;
        if (at != m_free.begin() && std::prev(at)->first + std::prev(at)->count > first)
            return;
        auto it = m_free.insert(at, Range{ first, count });
        // Merge with the next, then with the previous range.
        if (std::next(it) != m_free.end() && it->first + it->count == std::next(it)->first)
        {
            it->count += std::next(it)->count;
            m_free.erase(std::next(it));
        }
        if (it != m_free.begin() && std::prev(it)->first + std::prev(it)->count == it->first)
        {
            std::prev(it)->count += it->count;
            m_free.erase(it);
        }
    }

    [[nodiscard]] uint32_t Capacity() const noexcept { return m_capacity; }
    [[nodiscard]] uint64_t FreeTotal() const noexcept
    {
        uint64_t total = 0u;
        for (const Range& r : m_free)
            total += r.count;
        return total;
    }
    [[nodiscard]] size_t FreeRangeCount() const noexcept { return m_free.size(); }

private:
    struct Range
    {
        uint32_t first;
        uint32_t count;
    };
    uint32_t m_capacity = 0u;
    std::vector<Range> m_free;   // sorted by first, never adjacent
};

} // namespace engine::renderer

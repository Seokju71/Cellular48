#pragma once

#include <array>
#include <atomic>
#include <cstddef>

namespace cellular48 {

// Lock-free Single-Producer Single-Consumer Ring Buffer.
// Capacity must be a power of 2; usable capacity is (Capacity - 1).
template <typename T, size_t Capacity>
class SpscQueue {
    static_assert((Capacity >= 2) && ((Capacity & (Capacity - 1)) == 0),
                  "SpscQueue Capacity must be a power of two >= 2");

public:
    bool push(const T& item) noexcept {
        const size_t head = m_head.load(std::memory_order_relaxed);
        const size_t next = (head + 1) & kMask;
        if (next == m_tail.load(std::memory_order_acquire)) {
            return false; // Queue full
        }
        m_buffer[head] = item;
        m_head.store(next, std::memory_order_release);
        return true;
    }

    bool pop(T& out) noexcept {
        const size_t tail = m_tail.load(std::memory_order_relaxed);
        if (tail == m_head.load(std::memory_order_acquire)) {
            return false; // Queue empty
        }
        out = m_buffer[tail];
        m_tail.store((tail + 1) & kMask, std::memory_order_release);
        return true;
    }

    bool empty() const noexcept {
        return m_head.load(std::memory_order_acquire) == m_tail.load(std::memory_order_acquire);
    }

    bool full() const noexcept {
        const size_t next = (m_head.load(std::memory_order_acquire) + 1) & kMask;
        return next == m_tail.load(std::memory_order_acquire);
    }

    size_t size() const noexcept {
        const size_t head = m_head.load(std::memory_order_acquire);
        const size_t tail = m_tail.load(std::memory_order_acquire);
        return (head - tail) & kMask;
    }

    static constexpr size_t maxCapacity() noexcept {
        return Capacity - 1;
    }

    void clear() noexcept {
        m_tail.store(m_head.load(std::memory_order_acquire), std::memory_order_release);
    }

private:
    static constexpr size_t kMask = Capacity - 1;

    // Cache-line padding without over-alignment (keeps macOS 10.13 operator new compatibility)
    std::atomic<size_t> m_head{0};
    char m_pad0[64 - sizeof(std::atomic<size_t>)]{};
    std::atomic<size_t> m_tail{0};
    char m_pad1[64 - sizeof(std::atomic<size_t>)]{};
    std::array<T, Capacity> m_buffer{};
};

} // namespace cellular48

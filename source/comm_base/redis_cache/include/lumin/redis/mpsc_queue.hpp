#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

namespace lumin::redis {

// 有界 MPSC 队列：多个生产者无锁入队，单消费者出队。
// capacity 会向上取整为 2 的幂；满时 try_push 返回 false，不阻塞生产者。
template <typename T>
class MpscQueue {
 public:
    explicit MpscQueue(std::size_t capacity)
    {
        std::size_t size = 1;
        while (size < (capacity == 0 ? 1 : capacity))
            size <<= 1;
        mask_ = size - 1;
        slots_ = std::make_unique<Slot[]>(size);
        capacity_ = size;
        for (std::size_t i = 0; i < size; ++i)
            slots_[i].sequence.store(i, std::memory_order_relaxed);
    }

    MpscQueue(const MpscQueue&) = delete;
    MpscQueue& operator=(const MpscQueue&) = delete;

    bool try_push(T value)
    {
        std::size_t position = enqueue_pos_.load(std::memory_order_relaxed);
        for (;;) {
            Slot& slot = slots_[position & mask_];
            const std::size_t sequence = slot.sequence.load(std::memory_order_acquire);
            const std::intptr_t difference =
                static_cast<std::intptr_t>(sequence) - static_cast<std::intptr_t>(position);
            if (difference == 0) {
                if (enqueue_pos_.compare_exchange_weak(position, position + 1, std::memory_order_relaxed)) {
                    slot.value = std::move(value);
                    slot.sequence.store(position + 1, std::memory_order_release);
                    return true;
                }
            } else if (difference < 0) {
                return false;
            } else {
                position = enqueue_pos_.load(std::memory_order_relaxed);
            }
        }
    }

    bool try_pop(T& value)
    {
        const std::size_t position = dequeue_pos_;
        Slot& slot = slots_[position & mask_];
        if (slot.sequence.load(std::memory_order_acquire) != position + 1) return false;
        value = std::move(slot.value);
        slot.sequence.store(position + capacity_, std::memory_order_release);
        dequeue_pos_ = position + 1;
        return true;
    }

    std::size_t capacity() const { return capacity_; }

 private:
    struct Slot {
        std::atomic<std::size_t> sequence{0};
        T value{};
    };

    std::unique_ptr<Slot[]> slots_;
    std::size_t capacity_ = 0;
    std::size_t mask_ = 0;
    std::atomic<std::size_t> enqueue_pos_{0};
    // 只有单消费者访问，不需要 atomic。
    std::size_t dequeue_pos_ = 0;
};

}  // namespace lumin::redis

#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <new>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace cratchet {

// Bounded single-producer single-consumer lock-free ring buffer.
//
// Capacity: fixed at construction and rounded UP to a power of two (5 -> 8, 8 -> 8,
// 1 -> 1). Capacity 0 throws std::invalid_argument. The usable capacity is the rounded
// value itself, not value - 1: full and empty are told apart by the counters, not by
// sacrificing a slot.
//
// Threading contract: exactly one thread may call try_push (the producer) and exactly
// one thread may call try_pop (the consumer). They may be different threads running
// concurrently. Both are wait-free (no loops, no locks) and never allocate after
// construction. size_approx(), empty_approx() and capacity() may be called from either
// thread; capacity() is exact, the other two are approximate under concurrency.
//
// Protocol summary:
//   * tail_ counts every element ever pushed; only the producer writes it.
//   * head_ counts every element ever popped; only the consumer writes it.
//   * Both counters grow forever (wrapping at 2^64 is harmless because the capacity is
//     a power of two dividing 2^64) and are masked to find the slot. size = tail - head;
//     empty is size == 0, full is size == capacity.
//   * A slot holds a live T only between the push that constructed it and the pop that
//     destroyed it. The producer publishes a freshly constructed slot with a release
//     store to tail_; the consumer's acquire load of tail_ makes it visible. Symmetrically
//     the consumer hands a slot back with a release store to head_, and the producer's
//     acquire load of head_ guarantees the consumer is done with it before it is reused.
//   * Each side reads its own counter relaxed: it is the only writer, so it always sees
//     its latest value in program order.
//
// Storage: aligned raw storage plus placement new, rather than std::optional<T> slots.
// An optional per slot would add an engaged flag that duplicates what head_/tail_ already
// say, and a second piece of state the two threads would have to keep consistent. Raw
// storage keeps each slot exactly sizeof(T) and lets the counters alone decide which
// slots hold live objects (the destructor relies on this).
//
// Note: try_push takes its argument by value, so the argument is consumed even when the
// ring is full and false is returned. Callers that retry must pass a fresh value or copy.
template <typename T>
class spsc_ring {
  static_assert(std::is_nothrow_move_constructible_v<T>,
                "spsc_ring requires a nothrow move-constructible element type");

 public:
  explicit spsc_ring(std::size_t requested_capacity)
      : capacity_(round_up_pow2(requested_capacity)), mask_(capacity_ - 1), slots_(capacity_) {}

  spsc_ring(const spsc_ring&) = delete;
  spsc_ring& operator=(const spsc_ring&) = delete;
  spsc_ring(spsc_ring&&) = delete;
  spsc_ring& operator=(spsc_ring&&) = delete;

  // Destructor: not thread-safe with respect to the producer/consumer; the caller must
  // have joined both threads (which also provides the happens-before for these relaxed
  // loads). Destroys every element still queued.
  ~spsc_ring() {
    std::size_t head = head_.load(std::memory_order_relaxed);
    const std::size_t tail = tail_.load(std::memory_order_relaxed);
    for (; head != tail; ++head) {
      element_at(head)->~T();
    }
  }

  // Producer thread only. Returns false (leaving the ring unchanged) if full.
  bool try_push(T value) {
    // Relaxed: tail_ is written only by this thread, so we read our own latest value.
    // A weaker order does not exist; nothing to synchronize with.
    const std::size_t tail = tail_.load(std::memory_order_relaxed);

    // Acquire: pairs with the consumer's release store to head_ in try_pop. It makes the
    // consumer's move-out and destruction of the slot happen-before our placement new
    // over it. With relaxed, we could see the advanced head_ yet still race with the
    // consumer's reads of that slot (a data race, and on ARM a real stale-data bug).
    const std::size_t head = head_.load(std::memory_order_acquire);

    if (tail - head == capacity_) {
      return false;
    }
    ::new (static_cast<void*>(slot_at(tail))) T(std::move(value));

    // Release: pairs with the consumer's acquire load of tail_ in try_pop. It makes the
    // construction of the element above happen-before the consumer's read of it. With
    // relaxed, the consumer could observe the new tail_ but read a half-constructed or
    // stale slot (data race; TSan reports it).
    tail_.store(tail + 1, std::memory_order_release);
    return true;
  }

  // Consumer thread only. Returns nullopt if empty.
  std::optional<T> try_pop() {
    // Relaxed: head_ is written only by this thread.
    const std::size_t head = head_.load(std::memory_order_relaxed);

    // Acquire: pairs with the producer's release store to tail_ in try_push. It makes the
    // producer's construction of slot `head` visible before we read it. With relaxed we
    // could read an unconstructed or stale element.
    const std::size_t tail = tail_.load(std::memory_order_acquire);

    if (head == tail) {
      return std::nullopt;
    }
    T* element = element_at(head);
    std::optional<T> result(std::move(*element));
    element->~T();

    // Release: pairs with the producer's acquire load of head_ in try_push. It makes our
    // move-out and destructor call happen-before the producer reuses the slot. With
    // relaxed, the producer could construct into the slot while we are still reading it.
    head_.store(head + 1, std::memory_order_release);
    return result;
  }

  // Exact and constant: the rounded power-of-two capacity.
  [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

  // Approximate when called while the other side runs; exact when quiescent. The result
  // is always within [0, capacity()].
  [[nodiscard]] std::size_t size_approx() const noexcept {
    // Relaxed: this is only a hint and orders nothing. head_ is loaded BEFORE tail_ so the
    // later tail_ is >= the earlier head_ (both only grow), so the subtraction cannot
    // underflow. The value may be momentarily stale, and may exceed capacity_ if the
    // consumer advanced between the loads, hence the clamp.
    const std::size_t head = head_.load(std::memory_order_relaxed);
    const std::size_t tail = tail_.load(std::memory_order_relaxed);
    const std::size_t size = tail - head;
    return size > capacity_ ? capacity_ : size;
  }

  // Approximate under concurrency, like size_approx().
  [[nodiscard]] bool empty_approx() const noexcept { return size_approx() == 0; }

 private:
  // Named constant so the layout intent is explicit. Not
  // std::hardware_destructive_interference_size: GCC warns about it (-Winterference-size)
  // and CI builds with -Werror.
  static constexpr std::size_t cache_line_size = 64;

  struct slot {
    alignas(T) std::array<std::byte, sizeof(T)> bytes;
  };

  static std::size_t round_up_pow2(std::size_t n) {
    if (n == 0) {
      throw std::invalid_argument("spsc_ring capacity must be > 0");
    }
    std::size_t p = 1;
    while (p < n) {
      if (p > (static_cast<std::size_t>(-1) >> 1)) {
        throw std::invalid_argument("spsc_ring capacity too large");
      }
      p <<= 1;
    }
    return p;
  }

  std::byte* slot_at(std::size_t counter) noexcept { return slots_[counter & mask_].bytes.data(); }

  T* element_at(std::size_t counter) noexcept {
    return std::launder(reinterpret_cast<T*>(slot_at(counter)));  // NOLINT
  }

  // Written once at construction, read-only afterwards, so shared freely.
  const std::size_t capacity_;
  const std::size_t mask_;
  std::vector<slot> slots_;  // sized once in the constructor, never resized

  // Each counter on its own cache line so the producer and consumer do not false-share.
  alignas(cache_line_size) std::atomic<std::size_t> head_{0};  // consumer-written
  alignas(cache_line_size) std::atomic<std::size_t> tail_{0};  // producer-written
};

}  // namespace cratchet

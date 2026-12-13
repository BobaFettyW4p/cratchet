#include "cratchet/spsc_ring.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

namespace cratchet {
namespace {

static_assert(!std::is_copy_constructible_v<spsc_ring<int>>);
static_assert(!std::is_move_constructible_v<spsc_ring<int>>);
static_assert(!std::is_copy_assignable_v<spsc_ring<int>>);
static_assert(!std::is_move_assignable_v<spsc_ring<int>>);

TEST(spsc_ring, capacity_rounds_up_to_power_of_two) {
  EXPECT_EQ(spsc_ring<int>(1).capacity(), 1U);
  EXPECT_EQ(spsc_ring<int>(2).capacity(), 2U);
  EXPECT_EQ(spsc_ring<int>(5).capacity(), 8U);
  EXPECT_EQ(spsc_ring<int>(8).capacity(), 8U);
  EXPECT_EQ(spsc_ring<int>(9).capacity(), 16U);
}

TEST(spsc_ring, zero_capacity_rejected) { EXPECT_THROW(spsc_ring<int>(0), std::invalid_argument); }

TEST(spsc_ring, usable_capacity_is_rounded_value) {
  spsc_ring<int> ring(5);  // rounds to 8
  for (int i = 0; i < 8; ++i) {
    EXPECT_TRUE(ring.try_push(i)) << i;
  }
  EXPECT_FALSE(ring.try_push(99));
  EXPECT_EQ(ring.size_approx(), 8U);
}

TEST(spsc_ring, capacity_one_works) {
  spsc_ring<int> ring(1);
  EXPECT_TRUE(ring.try_push(7));
  EXPECT_FALSE(ring.try_push(8));
  EXPECT_EQ(ring.try_pop(), 7);
  EXPECT_EQ(ring.try_pop(), std::nullopt);
}

TEST(spsc_ring, full_push_fails_and_leaves_contents) {
  spsc_ring<int> ring(4);
  for (int i = 0; i < 4; ++i) {
    ASSERT_TRUE(ring.try_push(i));
  }
  EXPECT_FALSE(ring.try_push(100));
  EXPECT_FALSE(ring.try_push(101));
  EXPECT_EQ(ring.size_approx(), 4U);
  for (int i = 0; i < 4; ++i) {
    EXPECT_EQ(ring.try_pop(), i);
  }
  EXPECT_EQ(ring.try_pop(), std::nullopt);
}

TEST(spsc_ring, pop_from_empty_returns_nullopt) {
  spsc_ring<int> ring(4);
  EXPECT_TRUE(ring.empty_approx());
  EXPECT_EQ(ring.try_pop(), std::nullopt);
  EXPECT_EQ(ring.size_approx(), 0U);
}

constexpr std::uint64_t wrap_target = 160;  // 20 full turns of a capacity-8 ring

TEST(spsc_ring, fifo_across_many_wraparounds) {
  spsc_ring<std::uint64_t> ring(8);
  std::uint64_t next_push = 0;
  std::uint64_t next_pop = 0;
  // Irregular pattern: bursts of varying length, never just fill-then-drain.
  for (std::size_t round = 0; next_pop < wrap_target; ++round) {
    const std::size_t pushes = (round * 3) % 7 + 1;
    for (std::size_t i = 0; i < pushes; ++i) {
      if (!ring.try_push(next_push)) {
        break;
      }
      ++next_push;
    }
    const std::size_t pops = (round * 5) % 6 + 1;
    for (std::size_t i = 0; i < pops; ++i) {
      auto v = ring.try_pop();
      if (!v) {
        break;
      }
      ASSERT_EQ(*v, next_pop);
      ++next_pop;
    }
  }
  while (auto v = ring.try_pop()) {
    ASSERT_EQ(*v, next_pop);
    ++next_pop;
  }
  EXPECT_EQ(next_pop, next_push);
  EXPECT_GT(next_pop, 2U * ring.capacity());
}

TEST(spsc_ring, move_only_type) {
  spsc_ring<std::unique_ptr<int>> ring(4);
  EXPECT_TRUE(ring.try_push(std::make_unique<int>(42)));
  EXPECT_TRUE(ring.try_push(std::make_unique<int>(43)));
  auto a = ring.try_pop();
  if (!a.has_value() || *a == nullptr) {
    FAIL() << "expected a non-null element";
  }
  EXPECT_EQ(**a, 42);
  auto b = ring.try_pop();
  if (!b.has_value() || *b == nullptr) {
    FAIL() << "expected a non-null element";
  }
  EXPECT_EQ(**b, 43);
}

TEST(spsc_ring, non_trivial_string_type) {
  spsc_ring<std::string> ring(4);
  const std::string long_a(100, 'a');
  const std::string long_b = "a string comfortably longer than any small-string buffer";
  EXPECT_TRUE(ring.try_push(long_a));
  EXPECT_TRUE(ring.try_push(long_b));
  EXPECT_EQ(ring.try_pop(), long_a);
  EXPECT_EQ(ring.try_pop(), long_b);
}

struct counted {
  static inline int live = 0;
  int value;
  explicit counted(int v) : value(v) { ++live; }
  counted(counted&& other) noexcept : value(other.value) { ++live; }
  counted(const counted&) = delete;
  counted& operator=(const counted&) = delete;
  counted& operator=(counted&&) = delete;
  ~counted() { --live; }
};

TEST(spsc_ring, destructor_releases_queued_items) {
  counted::live = 0;
  {
    spsc_ring<counted> ring(8);
    for (int i = 0; i < 5; ++i) {
      ASSERT_TRUE(ring.try_push(counted(i)));
    }
    EXPECT_EQ(counted::live, 5);
    { auto popped = ring.try_pop(); }  // pop and destroy one
    EXPECT_EQ(counted::live, 4);
  }
  EXPECT_EQ(counted::live, 0);
}

TEST(spsc_ring, destructor_after_wraparound_with_items_left) {
  counted::live = 0;
  {
    spsc_ring<counted> ring(4);
    for (int i = 0; i < 11; ++i) {
      ASSERT_TRUE(ring.try_push(counted(i)));
      if (i % 3 != 2) {
        ASSERT_TRUE(ring.try_pop().has_value());
      }
    }
    EXPECT_GT(counted::live, 0);
  }
  EXPECT_EQ(counted::live, 0);
}

TEST(spsc_ring, destructor_when_empty) {
  counted::live = 0;
  {
    spsc_ring<counted> ring(4);
    ASSERT_TRUE(ring.try_push(counted(1)));
    ASSERT_TRUE(ring.try_pop().has_value());
    EXPECT_EQ(counted::live, 0);
  }
  EXPECT_EQ(counted::live, 0);
}

constexpr std::uint64_t transfer_count = 200000;

TEST(spsc_ring_concurrent, transfers_integers_in_order) {
  spsc_ring<std::uint64_t> ring(8);
  std::vector<std::uint64_t> received;
  received.reserve(transfer_count);

  std::thread consumer([&] {
    while (received.size() < transfer_count) {
      if (auto v = ring.try_pop()) {
        received.push_back(*v);
      } else {
        std::this_thread::yield();
      }
    }
  });
  std::thread producer([&] {
    for (std::uint64_t i = 0; i < transfer_count; ++i) {
      while (!ring.try_push(i)) {
        std::this_thread::yield();
      }
    }
  });
  producer.join();
  consumer.join();

  ASSERT_EQ(received.size(), transfer_count);
  std::uint64_t sum = 0;
  bool in_order = true;
  for (std::uint64_t i = 0; i < transfer_count; ++i) {
    in_order = in_order && received[i] == i;
    sum += received[i];
  }
  EXPECT_TRUE(in_order);
  EXPECT_EQ(sum, transfer_count * (transfer_count - 1) / 2);
  EXPECT_TRUE(ring.empty_approx());
}

TEST(spsc_ring_concurrent, transfers_strings_intact) {
  spsc_ring<std::string> ring(8);
  std::uint64_t mismatches = 0;
  std::uint64_t received = 0;

  std::thread consumer([&] {
    while (received < transfer_count) {
      if (auto v = ring.try_pop()) {
        // Long enough to defeat SSO, so a torn read touches heap memory.
        if (*v != "payload-" + std::to_string(received) + "-xxxxxxxxxxxxxxxxxxxxxxxxxxxx") {
          ++mismatches;
        }
        ++received;
      } else {
        std::this_thread::yield();
      }
    }
  });
  std::thread producer([&] {
    for (std::uint64_t i = 0; i < transfer_count; ++i) {
      std::string s = "payload-" + std::to_string(i) + "-xxxxxxxxxxxxxxxxxxxxxxxxxxxx";
      // try_push takes its argument by value, so a failed attempt consumes it: pass a copy.
      while (!ring.try_push(std::string(s))) {
        std::this_thread::yield();
      }
    }
  });
  producer.join();
  consumer.join();

  EXPECT_EQ(received, transfer_count);
  EXPECT_EQ(mismatches, 0U);
}

}  // namespace
}  // namespace cratchet

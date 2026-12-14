/*
 * Copyright 2026 Rive
 */

#include "rive/inlined_vector.hpp"

#include <catch.hpp>
#include <vector>

TEST_CASE("InlinedVector basics", "[inlined_vector]")
{
  // Testing with a basic type and no allocator.
  constexpr auto InlineCapacity = 4u;
  rive::InlinedVector<uint32_t, InlineCapacity> vec;
  const auto& cvec = vec;
  CHECK(vec.size() == 0);
  CHECK(vec.empty());
  CHECK(vec.begin() != nullptr); // Should be pointing to internal storage
  CHECK(vec.begin() == vec.end());
  CHECK(vec.begin() == vec.data());
  CHECK(vec.capacity() == InlineCapacity);
  CHECK(cvec.size() == 0);
  CHECK(cvec.empty());
  CHECK(cvec.begin() != nullptr); // Should be pointing to internal storage
  CHECK(cvec.begin() == cvec.end());
  CHECK(cvec.begin() == cvec.data());
  CHECK(cvec.capacity() == InlineCapacity);

  auto* internalBuffer = vec.begin();

  for (auto i = 0u; i < InlineCapacity; i++)
  {
    vec.push_back(i + 1);
    CHECK(vec.size() == i + 1);
    CHECK(!vec.empty());
    CHECK(vec.begin() == vec.data());
    CHECK(vec.begin() + i + 1 == vec.end());
    CHECK(vec.capacity() == InlineCapacity);
    CHECK(vec.data() == internalBuffer);
    CHECK(vec.front() == 1);
    CHECK(vec.back() == i + 1);

    CHECK(cvec.begin() == vec.begin());
    CHECK(cvec.end() == vec.end());
    CHECK(cvec.data() == vec.data());
    CHECK(cvec.front() == 1);
    CHECK(cvec.back() == i + 1);
  }

  {
    auto i = 1u;
    for (auto& v : vec)
    {
      CHECK(v == i);
      i++;
    }
    CHECK(i == 5);
  }

  for (auto i = 0u; i < vec.size(); i++)
  {
    CHECK(vec[i] == i + 1);
    CHECK(cvec[i] == i + 1);
  }

  // Now add another element which will need to reallocate
  vec.push_back(InlineCapacity + 1);
  CHECK(vec.size() == InlineCapacity + 1);
  CHECK(!vec.empty());
  CHECK(vec.begin() == vec.data());
  CHECK(vec.begin() + InlineCapacity + 1 == vec.end());
  CHECK(vec.capacity() == InlineCapacity * 2);
  CHECK(vec.data() != internalBuffer);
  CHECK(vec.front() == 1);
  CHECK(vec.back() == 5);

  CHECK(cvec.begin() == vec.begin());
  CHECK(cvec.end() == vec.end());
  CHECK(cvec.data() == vec.data());
  CHECK(cvec.front() == 1);
  CHECK(cvec.back() == InlineCapacity + 1);
  {
    auto i = 1u;
    for (auto& v : vec)
    {
      CHECK(v == i);
      i++;
    }
    CHECK(i == 6);
  }

  for (auto i = 0u; i < vec.size(); i++)
  {
    CHECK(vec[i] == i + 1);
    CHECK(cvec[i] == i + 1);
  }

  auto curData = vec.data();
  auto curCap = vec.capacity();
  vec.clear();

  // These should not change
  CHECK(vec.data() == curData);
  CHECK(vec.capacity() == curCap);

  // But the vector should now be empty.
  CHECK(vec.empty());
  CHECK(vec.size() == 0);
}

namespace
{
template <typename T> struct TrackingAllocator
{
  using value_type = T;

  T* allocate(size_t n)
  {
    tl_allocCallCount++;
    tl_allocElementCount += n;
    return std::allocator<T>{}.allocate(n);
  }
  void deallocate(T* p, size_t n)
  {
    tl_deallocCallCount++;
    tl_deallocElementCount += n;
    std::allocator<T>{}.deallocate(p, n);
  }

  static void resetCounts()
  {
    tl_allocCallCount = 0u;
    tl_deallocCallCount = 0u;
    tl_allocElementCount = 0u;
    tl_deallocElementCount = 0u;
  }

  static inline thread_local auto tl_allocCallCount = 0u;
  static inline thread_local auto tl_deallocCallCount = 0u;
  static inline thread_local auto tl_allocElementCount = 0u;
  static inline thread_local auto tl_deallocElementCount = 0u;
};

struct TrackOps
{
  static constexpr auto MovedFromValue = 0xFDFDFDFDu;
  static constexpr auto DestructedValue = 0xDADADADAu;

  TrackOps() { tl_defaultConstructCount++; }
  TrackOps(const TrackOps& v) : value(v.value) { tl_copyConstructCount++; }
  TrackOps(TrackOps&& v) noexcept
      : value(std::exchange(v.value, MovedFromValue))
  {
    tl_moveConstructCount++;
  }
  TrackOps& operator=(const TrackOps& v)
  {
    tl_copyAssignCount++;
    value = v.value;
    return *this;
  }

  TrackOps& operator=(TrackOps&& v) noexcept
  {
    tl_moveAssignCount++;
    value = std::exchange(v.value, MovedFromValue);
    return *this;
  }

  TrackOps(uint32_t v) : value(v) { tl_valueConstructCount++; }

  ~TrackOps()
  {
    value = DestructedValue;
    tl_destructCount++;
  }

  uint32_t value = 0;

  static void resetCounts()
  {
    tl_defaultConstructCount = 0u;
    tl_copyConstructCount = 0u;
    tl_moveConstructCount = 0u;
    tl_copyAssignCount = 0u;
    tl_moveAssignCount = 0u;
    tl_destructCount = 0u;
    tl_valueConstructCount = 0u;
  }

  static inline thread_local auto tl_defaultConstructCount = 0u;
  static inline thread_local auto tl_copyConstructCount = 0u;
  static inline thread_local auto tl_moveConstructCount = 0u;
  static inline thread_local auto tl_copyAssignCount = 0u;
  static inline thread_local auto tl_moveAssignCount = 0u;
  static inline thread_local auto tl_destructCount = 0u;
  static inline thread_local auto tl_valueConstructCount = 0u;
};

template <typename T, size_t N>
using AllocTrackedVector = rive::InlinedVector<T, N, TrackingAllocator<T>>;

} // namespace

TEST_CASE("InlinedVector push allocs and destructors", "[inlined_vector]")
{
  constexpr auto InlineCapacity = 4u;
  using V = AllocTrackedVector<TrackOps, InlineCapacity>;
  using Alloc = V::allocator_type;

  Alloc::resetCounts();
  TrackOps::resetCounts();

  {
    V vec;

    // Nothing should happen on vec construction
    CHECK(Alloc::tl_allocCallCount == 0u);
    CHECK(Alloc::tl_deallocCallCount == 0u);
    CHECK(TrackOps::tl_defaultConstructCount == 0u);
    CHECK(TrackOps::tl_copyConstructCount == 0u);
    CHECK(TrackOps::tl_moveConstructCount == 0u);
    CHECK(TrackOps::tl_copyAssignCount == 0u);
    CHECK(TrackOps::tl_moveAssignCount == 0u);
    CHECK(TrackOps::tl_destructCount == 0u);
    CHECK(TrackOps::tl_valueConstructCount == 0u);

    // Clear with no elements should do nothing.
    vec.clear();
    CHECK(Alloc::tl_allocCallCount == 0u);
    CHECK(Alloc::tl_deallocCallCount == 0u);
    CHECK(TrackOps::tl_defaultConstructCount == 0u);
    CHECK(TrackOps::tl_copyConstructCount == 0u);
    CHECK(TrackOps::tl_moveConstructCount == 0u);
    CHECK(TrackOps::tl_copyAssignCount == 0u);
    CHECK(TrackOps::tl_moveAssignCount == 0u);
    CHECK(TrackOps::tl_destructCount == 0u);
    CHECK(TrackOps::tl_valueConstructCount == 0u);

    for (auto i = 0u; i < InlineCapacity; i++)
    {
      vec.emplace_back(uint32_t(vec.size()));
    }

    // No allocations expected yet
    CHECK(Alloc::tl_allocCallCount == 0u);
    CHECK(Alloc::tl_deallocCallCount == 0u);

    // Only value constructions thus far
    CHECK(TrackOps::tl_defaultConstructCount == 0u);
    CHECK(TrackOps::tl_copyConstructCount == 0u);
    CHECK(TrackOps::tl_moveConstructCount == 0u);
    CHECK(TrackOps::tl_copyAssignCount == 0u);
    CHECK(TrackOps::tl_moveAssignCount == 0u);
    CHECK(TrackOps::tl_destructCount == 0u);
    CHECK(TrackOps::tl_valueConstructCount == InlineCapacity);

    vec.emplace_back(uint32_t(vec.size()));

    // Expect an alloc but not a deallocation yet.
    CHECK(Alloc::tl_allocCallCount == 1u);
    CHECK(Alloc::tl_allocElementCount == vec.capacity());
    CHECK(Alloc::tl_deallocCallCount == 0u);

    // These should all still be 0.
    CHECK(TrackOps::tl_defaultConstructCount == 0u);
    CHECK(TrackOps::tl_copyConstructCount == 0u);
    CHECK(TrackOps::tl_copyAssignCount == 0u);
    CHECK(TrackOps::tl_moveAssignCount == 0u);

    // Now we've moved then destructed the old ones and value constructed one
    // more element
    CHECK(TrackOps::tl_destructCount == InlineCapacity);
    CHECK(TrackOps::tl_moveConstructCount == InlineCapacity);
    CHECK(TrackOps::tl_valueConstructCount == InlineCapacity + 1);

    for (auto i = vec.size(); i < vec.capacity(); i++)
    {
      vec.emplace_back(uint32_t(vec.size()));
    }

    // No additional allocations.
    CHECK(Alloc::tl_allocCallCount == 1u);
    CHECK(Alloc::tl_allocElementCount == vec.capacity());
    CHECK(Alloc::tl_deallocCallCount == 0u);

    Alloc::resetCounts();
    TrackOps::resetCounts();

    // Add one more (again), this time we expect it to reallocate and deallocate
    vec.emplace_back(uint32_t(vec.size()));
    CHECK(Alloc::tl_allocCallCount == 1u);
    CHECK(Alloc::tl_allocElementCount == vec.capacity());
    CHECK(Alloc::tl_deallocCallCount == 1u);
    CHECK(
        Alloc::tl_deallocElementCount ==
        vec.size() - 1); // (size is old capacity)

    // These should all still be 0.
    CHECK(TrackOps::tl_defaultConstructCount == 0u);
    CHECK(TrackOps::tl_copyConstructCount == 0u);
    CHECK(TrackOps::tl_copyAssignCount == 0u);
    CHECK(TrackOps::tl_moveAssignCount == 0u);

    // Now we've moved then destructed the old ones and value constructed one
    // more element
    CHECK(TrackOps::tl_destructCount == vec.size() - 1);
    CHECK(TrackOps::tl_moveConstructCount == vec.size() - 1);
    CHECK(TrackOps::tl_valueConstructCount == 1);

    size_t oldSize = vec.size();
    size_t oldCap = vec.capacity();

    Alloc::resetCounts();
    TrackOps::resetCounts();

    vec.clear();

    // No allocations expected on clear
    CHECK(Alloc::tl_allocCallCount == 0u);
    CHECK(Alloc::tl_deallocCallCount == 0u);

    // Only destructions should have happened
    CHECK(TrackOps::tl_destructCount == oldSize);
    CHECK(TrackOps::tl_defaultConstructCount == 0u);
    CHECK(TrackOps::tl_copyConstructCount == 0u);
    CHECK(TrackOps::tl_moveConstructCount == 0u);
    CHECK(TrackOps::tl_copyAssignCount == 0u);
    CHECK(TrackOps::tl_moveAssignCount == 0u);
    CHECK(TrackOps::tl_valueConstructCount == 0u);

    // This should completely free everything.
    vec.shrink_to_fit();
    CHECK(Alloc::tl_allocCallCount == 0u);
    CHECK(Alloc::tl_deallocCallCount == 1u);
    CHECK(Alloc::tl_deallocElementCount == oldCap);
    CHECK(vec.capacity() == InlineCapacity);

    Alloc::resetCounts();
    TrackOps::resetCounts();

    vec.push_back(TrackOps{});
    // one default construct, one move construct, and then one destruct (of the
    // parameter to push_back)
    CHECK(TrackOps::tl_defaultConstructCount == 1u);
    CHECK(TrackOps::tl_moveConstructCount == 1u);
    CHECK(TrackOps::tl_destructCount == 1u);

    // and nothing else
    CHECK(Alloc::tl_allocCallCount == 0u);
    CHECK(Alloc::tl_deallocCallCount == 0u);
    CHECK(TrackOps::tl_copyConstructCount == 0u);
    CHECK(TrackOps::tl_copyAssignCount == 0u);
    CHECK(TrackOps::tl_moveAssignCount == 0u);
    CHECK(TrackOps::tl_valueConstructCount == 0u);

    {
      auto newV = TrackOps{};
      TrackOps::resetCounts();
      vec.push_back(newV);

      // one copy construct
      CHECK(TrackOps::tl_copyConstructCount == 1u);

      // and nothing else
      CHECK(Alloc::tl_allocCallCount == 0u);
      CHECK(Alloc::tl_deallocCallCount == 0u);
      CHECK(TrackOps::tl_destructCount == 0u);
      CHECK(TrackOps::tl_defaultConstructCount == 0u);
      CHECK(TrackOps::tl_moveConstructCount == 0u);
      CHECK(TrackOps::tl_copyAssignCount == 0u);
      CHECK(TrackOps::tl_moveAssignCount == 0u);
      CHECK(TrackOps::tl_valueConstructCount == 0u);
    }

    TrackOps::resetCounts();
  }

  // The 2 elements we had in there should have destructed, and nothing else
  // should happen.
  CHECK(TrackOps::tl_destructCount == 2u);

  CHECK(Alloc::tl_allocCallCount == 0u);
  CHECK(Alloc::tl_deallocCallCount == 0u);
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);

  size_t prevSize;
  size_t prevCap;
  {
    V vec;
    for (auto i = 0u; i < 10 * InlineCapacity; i++)
    {
      vec.push_back(i);
    }

    CHECK(Alloc::tl_allocCallCount != 0u);
    CHECK(Alloc::tl_deallocCallCount != 0u);
    CHECK(TrackOps::tl_defaultConstructCount == 0u);
    CHECK(TrackOps::tl_moveConstructCount != 0u);
    CHECK(TrackOps::tl_copyConstructCount == 0u);
    CHECK(TrackOps::tl_copyAssignCount == 0u);
    CHECK(TrackOps::tl_moveAssignCount == 0u);
    CHECK(TrackOps::tl_valueConstructCount != 0u);
    prevSize = vec.size();
    prevCap = vec.capacity();
    CHECK(prevSize == 10 * InlineCapacity);

    Alloc::resetCounts();
    TrackOps::resetCounts();
  }

  // We should have destructed the elements and freed internal storage on
  // destruction.
  CHECK(Alloc::tl_allocCallCount == 0u);
  CHECK(Alloc::tl_deallocCallCount == 1u);
  CHECK(Alloc::tl_deallocElementCount == prevCap);
  CHECK(TrackOps::tl_destructCount == prevSize);
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 0u);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);
}

TEST_CASE("InlinedVector reserve", "[inlined_vector]")
{
  constexpr auto InlineCapacity = 16u;
  using V = AllocTrackedVector<TrackOps, InlineCapacity>;
  using Alloc = V::allocator_type;

  Alloc::resetCounts();
  TrackOps::resetCounts();

  V vec;

  for (auto i = 0u; i < InlineCapacity; i++)
  {
    vec.reserve(i);

    // Nothing at all should happen on reserve when we're within capacity.
    CHECK(Alloc::tl_allocCallCount == 0u);
    CHECK(Alloc::tl_deallocCallCount == 0u);
    CHECK(Alloc::tl_deallocElementCount == 0u);
    CHECK(TrackOps::tl_destructCount == 0u);
    CHECK(TrackOps::tl_defaultConstructCount == 0u);
    CHECK(TrackOps::tl_copyConstructCount == 0u);
    CHECK(TrackOps::tl_moveConstructCount == 0u);
    CHECK(TrackOps::tl_copyAssignCount == 0u);
    CHECK(TrackOps::tl_moveAssignCount == 0u);
    CHECK(TrackOps::tl_valueConstructCount == 0u);
  }

  vec.reserve(InlineCapacity + 1);
  CHECK(vec.capacity() == InlineCapacity * 2);

  // Should allocate a new buffer now, but no elements still.
  CHECK(Alloc::tl_allocCallCount == 1u);
  CHECK(Alloc::tl_allocElementCount == vec.capacity());
  CHECK(Alloc::tl_deallocCallCount == 0u);
  CHECK(TrackOps::tl_destructCount == 0u);
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 0u);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);

  Alloc::resetCounts();
  for (auto i = 0u; i < vec.capacity(); i++)
  {
    vec.reserve(i);

    // Nothing at all should happen on reserve when we're within capacity.
    CHECK(Alloc::tl_allocCallCount == 0u);
    CHECK(Alloc::tl_deallocCallCount == 0u);
    CHECK(Alloc::tl_deallocElementCount == 0u);
    CHECK(TrackOps::tl_destructCount == 0u);
    CHECK(TrackOps::tl_defaultConstructCount == 0u);
    CHECK(TrackOps::tl_copyConstructCount == 0u);
    CHECK(TrackOps::tl_moveConstructCount == 0u);
    CHECK(TrackOps::tl_copyAssignCount == 0u);
    CHECK(TrackOps::tl_moveAssignCount == 0u);
    CHECK(TrackOps::tl_valueConstructCount == 0u);
  }

  // Now add one more and make sure we doubled again.
  size_t expectedCap = vec.capacity() * 2;
  vec.reserve(vec.capacity() + 1);
  CHECK(vec.capacity() == expectedCap);

  // Should allocate a new buffer now, but no elements still.
  CHECK(Alloc::tl_allocCallCount == 1u);
  CHECK(Alloc::tl_allocElementCount == expectedCap);
  CHECK(Alloc::tl_deallocCallCount == 1u);
  CHECK(Alloc::tl_deallocElementCount == expectedCap / 2);
  CHECK(TrackOps::tl_destructCount == 0u);
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 0u);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);

  // reserve should use the same resize logic as everything else, just ensure
  // that elements get moved to new storage properly if a reserve requires us to
  // size up.
  for (auto i = 0u; i < vec.capacity() * 3 / 4; i++)
  {
    vec.emplace_back(i);
  }
  CHECK(vec.capacity() == expectedCap);

  TrackOps::resetCounts();
  Alloc::resetCounts();

  vec.reserve(vec.capacity() + 1);
  CHECK(vec.capacity() == expectedCap * 2);
  for (auto i = 0u; i < vec.size(); i++)
  {
    CHECK(vec[i].value == i);
  }

  CHECK(Alloc::tl_allocCallCount == 1u);
  CHECK(Alloc::tl_allocElementCount == expectedCap * 2);
  CHECK(Alloc::tl_deallocCallCount == 1u);
  CHECK(Alloc::tl_deallocElementCount == expectedCap);
  CHECK(TrackOps::tl_destructCount == expectedCap * 3 / 4);
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 0u);
  CHECK(TrackOps::tl_moveConstructCount == expectedCap * 3 / 4);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);
}

TEST_CASE("InlinedVector shrink_to_fit", "[inlined_vector]")
{
  constexpr auto InlineCapacity = 16u;
  using V = AllocTrackedVector<TrackOps, InlineCapacity>;
  using Alloc = V::allocator_type;

  Alloc::resetCounts();
  TrackOps::resetCounts();

  V vec;

  vec.shrink_to_fit();

  // Nothing at all should happen on shrink_to_fit after construct.
  CHECK(Alloc::tl_allocCallCount == 0u);
  CHECK(Alloc::tl_deallocCallCount == 0u);
  CHECK(Alloc::tl_deallocElementCount == 0u);
  CHECK(TrackOps::tl_destructCount == 0u);
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 0u);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);

  for (auto i = 0u; i < InlineCapacity; i++)
  {
    vec.emplace_back(i);

    TrackOps::resetCounts();
    Alloc::resetCounts();

    vec.shrink_to_fit();

    // Nothing at all should happen on shrink_to_fit when we're within capacity.
    CHECK(Alloc::tl_allocCallCount == 0u);
    CHECK(Alloc::tl_deallocCallCount == 0u);
    CHECK(Alloc::tl_deallocElementCount == 0u);
    CHECK(TrackOps::tl_destructCount == 0u);
    CHECK(TrackOps::tl_defaultConstructCount == 0u);
    CHECK(TrackOps::tl_copyConstructCount == 0u);
    CHECK(TrackOps::tl_moveConstructCount == 0u);
    CHECK(TrackOps::tl_copyAssignCount == 0u);
    CHECK(TrackOps::tl_moveAssignCount == 0u);
    CHECK(TrackOps::tl_valueConstructCount == 0u);
  }

  for (auto i = 0u; i < 4 * InlineCapacity; i++)
  {
    size_t expectedCap = vec.capacity() * 2;
    vec.emplace_back(uint32_t(vec.size()));
    CHECK(vec.capacity() == expectedCap);

    TrackOps::resetCounts();
    Alloc::resetCounts();

    vec.shrink_to_fit();

    // Nothing at all should happen on shrink_to_fit when we're within capacity.
    CHECK(Alloc::tl_allocCallCount == 1u);
    CHECK(Alloc::tl_allocElementCount == vec.size());
    CHECK(Alloc::tl_deallocCallCount == 1u);
    CHECK(Alloc::tl_deallocElementCount == expectedCap);
    CHECK(TrackOps::tl_destructCount == vec.size());
    CHECK(TrackOps::tl_moveConstructCount == vec.size());

    CHECK(TrackOps::tl_defaultConstructCount == 0u);
    CHECK(TrackOps::tl_copyConstructCount == 0u);
    CHECK(TrackOps::tl_copyAssignCount == 0u);
    CHECK(TrackOps::tl_moveAssignCount == 0u);
    CHECK(TrackOps::tl_valueConstructCount == 0u);
  }

  // Ensure that through all of that our expected element values stayed
  for (auto i = 0u; i < vec.size(); i++)
  {
    CHECK(vec[i].value == i);
  }
}

TEST_CASE("InlinedVector pop_back", "[inlined_vector]")
{
  constexpr auto InlineCapacity = 16u;
  using V = AllocTrackedVector<TrackOps, InlineCapacity>;
  using Alloc = V::allocator_type;

  V vec;

  for (auto i = 0u; i < InlineCapacity; i++)
  {
    vec.emplace_back(i);
  }

  // Validate pop_back works within the inline capacity
  for (auto c = vec.size(); c > 0; c--)
  {
    Alloc::resetCounts();
    TrackOps::resetCounts();
    vec.pop_back();
    CHECK(vec.size() == c - 1);

    // A single destruction, nothing else should change.
    CHECK(TrackOps::tl_destructCount == 1u);

    CHECK(Alloc::tl_allocCallCount == 0u);
    CHECK(Alloc::tl_deallocCallCount == 0u);
    CHECK(Alloc::tl_deallocElementCount == 0u);
    CHECK(TrackOps::tl_defaultConstructCount == 0u);
    CHECK(TrackOps::tl_copyConstructCount == 0u);
    CHECK(TrackOps::tl_moveConstructCount == 0u);
    CHECK(TrackOps::tl_copyAssignCount == 0u);
    CHECK(TrackOps::tl_moveAssignCount == 0u);
    CHECK(TrackOps::tl_valueConstructCount == 0u);

    for (auto i = 0u; i < vec.size(); i++)
    {
      CHECK(vec[i].value == i);
    }
  }

  CHECK(vec.size() == 0);
  CHECK(vec.empty());

  for (auto i = 0u; i < 10 * InlineCapacity; i++)
  {
    vec.emplace_back(i);
  }

  // Validate pop_back works within the inline capacity
  auto oldCap = vec.capacity();
  for (auto c = vec.size(); c > 0; c--)
  {
    Alloc::resetCounts();
    TrackOps::resetCounts();
    vec.pop_back();
    CHECK(vec.size() == c - 1);

    // A single destruction, nothing else should change.
    CHECK(TrackOps::tl_destructCount == 1u);

    CHECK(Alloc::tl_allocCallCount == 0u);
    CHECK(Alloc::tl_deallocCallCount == 0u);
    CHECK(Alloc::tl_deallocElementCount == 0u);
    CHECK(TrackOps::tl_defaultConstructCount == 0u);
    CHECK(TrackOps::tl_moveConstructCount == 0u);
    CHECK(TrackOps::tl_copyConstructCount == 0u);
    CHECK(TrackOps::tl_copyAssignCount == 0u);
    CHECK(TrackOps::tl_moveAssignCount == 0u);
    CHECK(TrackOps::tl_valueConstructCount == 0u);

    for (auto i = 0u; i < vec.size(); i++)
    {
      CHECK(vec[i].value == i);
    }
  }

  CHECK(vec.capacity() == oldCap);
  CHECK(vec.size() == 0);
  CHECK(vec.empty());
}

TEST_CASE("InlinedVector resize", "[inlined_vector]")
{
  constexpr auto InlineCapacity = 16u;
  using V = AllocTrackedVector<TrackOps, InlineCapacity>;
  using Alloc = V::allocator_type;

  Alloc::resetCounts();
  TrackOps::resetCounts();

  V vec;

  // Resizing to 0 from 0 should do nothing.
  vec.resize(0u);
  CHECK(vec.size() == 0u);

  CHECK(Alloc::tl_allocCallCount == 0u);
  CHECK(Alloc::tl_deallocCallCount == 0u);
  CHECK(Alloc::tl_deallocElementCount == 0u);
  CHECK(TrackOps::tl_destructCount == 0u);
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 0u);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);

  // Resize by 1.
  vec.resize(1u);
  CHECK(vec.size() == 1u);

  // Should have a single default construct.
  CHECK(TrackOps::tl_defaultConstructCount == 1u);

  // Resize a little bigger.
  vec.resize(7u);
  CHECK(TrackOps::tl_defaultConstructCount == vec.size());
  CHECK(vec.size() == 7u);

  // Test resizing up to capacity
  vec.resize(InlineCapacity);
  CHECK(vec.size() == InlineCapacity);

  CHECK(TrackOps::tl_defaultConstructCount == InlineCapacity);
  CHECK(Alloc::tl_allocCallCount == 0u);
  CHECK(Alloc::tl_deallocCallCount == 0u);
  CHECK(Alloc::tl_deallocElementCount == 0u);
  CHECK(TrackOps::tl_destructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 0u);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);

  vec.resize(InlineCapacity + 1);
  CHECK(vec.capacity() == InlineCapacity * 2);
  CHECK(vec.size() == InlineCapacity + 1);

  // This time we should have also allocated a new buffer and moved the old
  // ones.

  CHECK(TrackOps::tl_defaultConstructCount == InlineCapacity + 1);
  CHECK(Alloc::tl_allocCallCount == 1u);
  CHECK(Alloc::tl_allocElementCount == vec.capacity());
  CHECK(TrackOps::tl_moveConstructCount == vec.size() - 1);
  CHECK(TrackOps::tl_destructCount == vec.size() - 1);

  CHECK(Alloc::tl_deallocCallCount == 0u);
  CHECK(Alloc::tl_deallocElementCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);

  // Test resizing *much larger*
  size_t oldCap = vec.capacity();
  size_t oldSize = vec.size();
  Alloc::resetCounts();
  TrackOps::resetCounts();

  vec.resize(10 * InlineCapacity);
  CHECK(vec.size() == 10 * InlineCapacity);
  CHECK(vec.capacity() == 10 * InlineCapacity);
  CHECK(TrackOps::tl_defaultConstructCount == vec.size() - oldSize);
  CHECK(Alloc::tl_allocCallCount == 1u);
  CHECK(Alloc::tl_allocElementCount == vec.capacity());
  CHECK(Alloc::tl_deallocCallCount == 1u);
  CHECK(Alloc::tl_deallocElementCount == oldCap);
  CHECK(TrackOps::tl_moveConstructCount == oldSize);
  CHECK(TrackOps::tl_destructCount == oldSize);

  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);

  // Great, now start resizing down!
  oldSize = vec.size();
  oldCap = vec.capacity();
  Alloc::resetCounts();
  TrackOps::resetCounts();

  vec.resize(vec.size() - 1);
  CHECK(vec.size() == oldSize - 1);
  CHECK(vec.capacity() == oldCap);

  // Only a single destruct, nothing else
  CHECK(TrackOps::tl_destructCount == 1u);
  CHECK(Alloc::tl_allocCallCount == 0u);
  CHECK(Alloc::tl_deallocCallCount == 0u);
  CHECK(Alloc::tl_deallocElementCount == 0u);
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);

  vec.resize(oldSize - 7u);
  CHECK(vec.size() == oldSize - 7u);
  CHECK(vec.capacity() == oldCap);
  CHECK(TrackOps::tl_destructCount == 7u);
  CHECK(Alloc::tl_allocCallCount == 0u);
  CHECK(Alloc::tl_deallocCallCount == 0u);
  CHECK(Alloc::tl_deallocElementCount == 0u);
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 0u);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);

  // Resizing *all the way down* should have destructed everything (but not
  // changed the allocation at all)
  vec.resize(0u);
  CHECK(vec.size() == 0u);
  CHECK(vec.capacity() == oldCap);
  CHECK(TrackOps::tl_destructCount == oldSize);
  CHECK(Alloc::tl_allocCallCount == 0u);
  CHECK(Alloc::tl_deallocCallCount == 0u);
  CHECK(Alloc::tl_deallocElementCount == 0u);
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 0u);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);
}

TEST_CASE("InlinedVector insert", "[inlined_vector]")
{
  constexpr auto InlineCapacity = 16u;
  using V = AllocTrackedVector<TrackOps, InlineCapacity>;
  using Alloc = V::allocator_type;

  for (auto originalVecSize :
       {0u, 1u, InlineCapacity - 1u, InlineCapacity, 4 * InlineCapacity})
  {
    for (auto insertPos = 0u; insertPos <= originalVecSize; insertPos++)
    {
      bool reallocated = (originalVecSize >= InlineCapacity);
      size_t movedElementCount = reallocated
                                     ? originalVecSize
                                     : ((originalVecSize - insertPos) +
                                        ((insertPos != originalVecSize) ? 1
                                                                        : 0));
      size_t expectedAllocCallCount = (reallocated ? 1u : 0u);
      size_t expectedDeallocCallCount =
          ((originalVecSize <= InlineCapacity) ? 0u : 1u);

      // Test insert copy with index
      {
        V vec;
        vec.resize(originalVecSize);
        for (auto i = 0u; i < vec.size(); i++)
        {
          vec[i].value = i;
        }

        auto element = TrackOps{1'000'000u};

        Alloc::resetCounts();
        TrackOps::resetCounts();

        vec.insert(insertPos, element);

        CHECK(Alloc::tl_allocCallCount == expectedAllocCallCount);
        CHECK(Alloc::tl_deallocCallCount == expectedDeallocCallCount);
        CHECK(TrackOps::tl_destructCount == movedElementCount);
        CHECK(TrackOps::tl_moveConstructCount == movedElementCount);
        CHECK(TrackOps::tl_defaultConstructCount == 0u);
        CHECK(TrackOps::tl_copyConstructCount == 1u);
        CHECK(TrackOps::tl_copyAssignCount == 0u);
        CHECK(TrackOps::tl_moveAssignCount == 0u);
        CHECK(TrackOps::tl_valueConstructCount == 0u);

        for (auto i = 0u; i < vec.size(); i++)
        {
          // At the insertion point we added a big number, otherwise anything
          // after it should be 1 less than our index.
          auto expected = (i == insertPos) ? 1'000'000
                                           : (i - uint32_t(i > insertPos));
          CHECK(vec[i].value == expected);
        }
      }

      // Test insert move with index
      {
        V vec;
        vec.resize(originalVecSize);
        for (auto i = 0u; i < vec.size(); i++)
        {
          vec[i].value = i;
        }

        Alloc::resetCounts();
        TrackOps::resetCounts();

        vec.insert(insertPos, TrackOps{1'000'000u});
        CHECK(vec.size() == originalVecSize + 1);

        CHECK(Alloc::tl_allocCallCount == expectedAllocCallCount);
        CHECK(Alloc::tl_deallocCallCount == expectedDeallocCallCount);
        CHECK(TrackOps::tl_destructCount == movedElementCount + 1);
        CHECK(TrackOps::tl_moveConstructCount == movedElementCount + 1u);
        CHECK(TrackOps::tl_defaultConstructCount == 0u);
        CHECK(TrackOps::tl_copyConstructCount == 0u);
        CHECK(TrackOps::tl_copyAssignCount == 0u);
        CHECK(TrackOps::tl_moveAssignCount == 0u);
        CHECK(TrackOps::tl_valueConstructCount == 1u);

        for (auto i = 0u; i < vec.size(); i++)
        {
          auto expected = (i == insertPos) ? 1'000'000u
                                           : (i - uint32_t(i > insertPos));
          CHECK(vec[i].value == expected);
        }
      }

      // Test insert emplace with index
      {
        V vec;
        vec.resize(originalVecSize);
        for (auto i = 0u; i < vec.size(); i++)
        {
          vec[i].value = i;
        }

        Alloc::resetCounts();
        TrackOps::resetCounts();

        vec.emplace(insertPos, 1'000'000u);

        CHECK(Alloc::tl_allocCallCount == expectedAllocCallCount);
        CHECK(Alloc::tl_deallocCallCount == expectedDeallocCallCount);
        CHECK(TrackOps::tl_destructCount == movedElementCount);
        CHECK(TrackOps::tl_moveConstructCount == movedElementCount);
        CHECK(TrackOps::tl_defaultConstructCount == 0u);
        CHECK(TrackOps::tl_copyConstructCount == 0u);
        CHECK(TrackOps::tl_copyAssignCount == 0u);
        CHECK(TrackOps::tl_moveAssignCount == 0u);
        CHECK(TrackOps::tl_valueConstructCount == 1u);

        for (auto i = 0u; i < vec.size(); i++)
        {
          auto expected = (i == insertPos) ? 1'000'000u
                                           : (i - uint32_t(i > insertPos));
          CHECK(vec[i].value == expected);
        }
      }

      // Test insert copy with iterator
      {
        V vec;
        vec.resize(originalVecSize);
        for (auto i = 0u; i < vec.size(); i++)
        {
          vec[i].value = i;
        }

        auto element = TrackOps{1'000'000u};

        Alloc::resetCounts();
        TrackOps::resetCounts();

        vec.insert(vec.begin() + insertPos, element);

        CHECK(Alloc::tl_allocCallCount == expectedAllocCallCount);
        CHECK(Alloc::tl_deallocCallCount == expectedDeallocCallCount);
        CHECK(TrackOps::tl_destructCount == movedElementCount);
        CHECK(TrackOps::tl_moveConstructCount == movedElementCount);
        CHECK(TrackOps::tl_defaultConstructCount == 0u);
        CHECK(TrackOps::tl_copyConstructCount == 1u);
        CHECK(TrackOps::tl_copyAssignCount == 0u);
        CHECK(TrackOps::tl_moveAssignCount == 0u);
        CHECK(TrackOps::tl_valueConstructCount == 0u);

        for (auto i = 0u; i < vec.size(); i++)
        {
          auto expected = (i == insertPos) ? 1'000'000
                                           : (i - uint32_t(i > insertPos));
          CHECK(vec[i].value == expected);
        }
      }

      // Test insert move with iterator
      {
        V vec;
        vec.resize(originalVecSize);
        for (auto i = 0u; i < vec.size(); i++)
        {
          vec[i].value = i;
        }

        Alloc::resetCounts();
        TrackOps::resetCounts();

        vec.insert(vec.begin() + insertPos, TrackOps{1'000'000u});

        CHECK(Alloc::tl_allocCallCount == expectedAllocCallCount);
        CHECK(Alloc::tl_deallocCallCount == expectedDeallocCallCount);
        CHECK(TrackOps::tl_destructCount == movedElementCount + 1);
        CHECK(TrackOps::tl_moveConstructCount == movedElementCount + 1u);
        CHECK(TrackOps::tl_defaultConstructCount == 0u);
        CHECK(TrackOps::tl_copyConstructCount == 0u);
        CHECK(TrackOps::tl_copyAssignCount == 0u);
        CHECK(TrackOps::tl_moveAssignCount == 0u);
        CHECK(TrackOps::tl_valueConstructCount == 1u);

        for (auto i = 0u; i < vec.size(); i++)
        {
          auto expected = (i == insertPos) ? 1'000'000u
                                           : (i - uint32_t(i > insertPos));
          CHECK(vec[i].value == expected);
        }
      }

      // Test insert emplace with iterator
      {
        V vec;
        vec.resize(originalVecSize);
        for (auto i = 0u; i < vec.size(); i++)
        {
          vec[i].value = i;
        }

        Alloc::resetCounts();
        TrackOps::resetCounts();

        vec.emplace(vec.begin() + insertPos, 1'000'000u);

        CHECK(Alloc::tl_allocCallCount == expectedAllocCallCount);
        CHECK(Alloc::tl_deallocCallCount == expectedDeallocCallCount);
        CHECK(TrackOps::tl_destructCount == movedElementCount);
        CHECK(TrackOps::tl_moveConstructCount == movedElementCount);
        CHECK(TrackOps::tl_defaultConstructCount == 0u);
        CHECK(TrackOps::tl_copyConstructCount == 0u);
        CHECK(TrackOps::tl_copyAssignCount == 0u);
        CHECK(TrackOps::tl_moveAssignCount == 0u);
        CHECK(TrackOps::tl_valueConstructCount == 1u);

        for (auto i = 0u; i < vec.size(); i++)
        {
          auto expected = (i == insertPos) ? 1'000'000u
                                           : (i - uint32_t(i > insertPos));
          CHECK(vec[i].value == expected);
        }
      }
    }
  }
}

TEST_CASE("InlinedVector emplace/insert from within vec", "[inlined_vector]")
{
  constexpr auto InlineCapacity = 16u;
  using V = AllocTrackedVector<TrackOps, InlineCapacity>;
  using Alloc = V::allocator_type;

  for (auto originalVecSize :
       {1u, InlineCapacity - 1u, InlineCapacity, 4 * InlineCapacity})
  {
    for (auto insertPos = 0u; insertPos <= originalVecSize; insertPos++)
    {
      bool reallocated = (originalVecSize >= InlineCapacity);
      size_t movedElementCount = reallocated
                                     ? originalVecSize
                                     : ((originalVecSize - insertPos) +
                                        ((insertPos != originalVecSize) ? 1
                                                                        : 0));
      size_t expectedAllocCallCount = (reallocated ? 1u : 0u);
      size_t expectedDeallocCallCount =
          ((originalVecSize <= InlineCapacity) ? 0u : 1u);

      // Test inserting from the start, somewhere in the middle, and the very
      // last element
      for (auto srcPos : {0u, originalVecSize / 2u, originalVecSize - 1u})
      {
        size_t adjustedSrcPos = srcPos + ((srcPos >= insertPos) ? 1 : 0);
        if (insertPos == originalVecSize)
        {
          // test push_back (copy)
          {
            V vec;
            vec.resize(originalVecSize);
            for (auto i = 0u; i < vec.size(); i++)
            {
              vec[i].value = i;
            }

            Alloc::resetCounts();
            TrackOps::resetCounts();

            vec.push_back(vec[srcPos]);

            CHECK(Alloc::tl_allocCallCount == expectedAllocCallCount);
            CHECK(Alloc::tl_deallocCallCount == expectedDeallocCallCount);
            CHECK(TrackOps::tl_destructCount == movedElementCount);
            CHECK(TrackOps::tl_moveConstructCount == movedElementCount);
            CHECK(TrackOps::tl_defaultConstructCount == 0u);
            CHECK(TrackOps::tl_copyConstructCount == 1u);
            CHECK(TrackOps::tl_copyAssignCount == 0u);
            CHECK(TrackOps::tl_moveAssignCount == 0u);
            CHECK(TrackOps::tl_valueConstructCount == 0u);

            for (auto i = 0u; i < vec.size(); i++)
            {
              auto expected = (i == insertPos) ? srcPos
                                               : (i - uint32_t(i > insertPos));
              CHECK(vec[i].value == expected);
            }
          }

          // test push_back (move)
          {
            V vec;
            vec.resize(originalVecSize);
            for (auto i = 0u; i < vec.size(); i++)
            {
              vec[i].value = i;
            }

            Alloc::resetCounts();
            TrackOps::resetCounts();

            vec.push_back(std::move(vec[srcPos]));

            CHECK(Alloc::tl_allocCallCount == expectedAllocCallCount);
            CHECK(Alloc::tl_deallocCallCount == expectedDeallocCallCount);
            CHECK(TrackOps::tl_destructCount == movedElementCount);
            CHECK(TrackOps::tl_moveConstructCount == movedElementCount + 1);
            CHECK(TrackOps::tl_defaultConstructCount == 0u);
            CHECK(TrackOps::tl_copyConstructCount == 0u);
            CHECK(TrackOps::tl_copyAssignCount == 0u);
            CHECK(TrackOps::tl_moveAssignCount == 0u);
            CHECK(TrackOps::tl_valueConstructCount == 0u);

            for (auto i = 0u; i < vec.size(); i++)
            {
              auto expected = (i == insertPos) ? srcPos
                              : (i == adjustedSrcPos)
                                  ? TrackOps::MovedFromValue
                                  : (i - uint32_t(i > insertPos));
              CHECK(vec[i].value == expected);
            }
          }

          // test emplace_back
          {
            V vec;
            vec.resize(originalVecSize);
            for (auto i = 0u; i < vec.size(); i++)
            {
              vec[i].value = i;
            }

            Alloc::resetCounts();
            TrackOps::resetCounts();

            vec.emplace_back(vec[srcPos]);

            CHECK(Alloc::tl_allocCallCount == expectedAllocCallCount);
            CHECK(Alloc::tl_deallocCallCount == expectedDeallocCallCount);
            CHECK(TrackOps::tl_destructCount == movedElementCount);
            CHECK(TrackOps::tl_moveConstructCount == movedElementCount);
            CHECK(TrackOps::tl_defaultConstructCount == 0u);
            CHECK(TrackOps::tl_copyConstructCount == 1u);
            CHECK(TrackOps::tl_copyAssignCount == 0u);
            CHECK(TrackOps::tl_moveAssignCount == 0u);
            CHECK(TrackOps::tl_valueConstructCount == 0u);

            for (auto i = 0u; i < vec.size(); i++)
            {
              auto expected = (i == insertPos) ? srcPos
                                               : (i - uint32_t(i > insertPos));
              CHECK(vec[i].value == expected);
            }
          }
        }

        // test insert (move)
        {
          V vec;
          vec.resize(originalVecSize);
          for (auto i = 0u; i < vec.size(); i++)
          {
            vec[i].value = i;
          }

          Alloc::resetCounts();
          TrackOps::resetCounts();

          vec.insert(insertPos, std::move(vec[srcPos]));

          CHECK(Alloc::tl_allocCallCount == expectedAllocCallCount);
          CHECK(Alloc::tl_deallocCallCount == expectedDeallocCallCount);
          CHECK(TrackOps::tl_destructCount == movedElementCount);
          CHECK(TrackOps::tl_moveConstructCount == movedElementCount + 1);
          CHECK(TrackOps::tl_defaultConstructCount == 0u);
          CHECK(TrackOps::tl_copyConstructCount == 0u);
          CHECK(TrackOps::tl_copyAssignCount == 0u);
          CHECK(TrackOps::tl_moveAssignCount == 0u);
          CHECK(TrackOps::tl_valueConstructCount == 0u);

          for (auto i = 0u; i < vec.size(); i++)
          {
            auto expected = (i == insertPos) ? srcPos
                            : (i == adjustedSrcPos)
                                ? TrackOps::MovedFromValue
                                : (i - uint32_t(i > insertPos));
            CHECK(vec[i].value == expected);
          }
        }

        {
          V vec;
          vec.resize(originalVecSize);
          for (auto i = 0u; i < vec.size(); i++)
          {
            vec[i].value = i;
          }

          Alloc::resetCounts();
          TrackOps::resetCounts();

          vec.insert(insertPos, vec[srcPos]);

          CHECK(Alloc::tl_allocCallCount == expectedAllocCallCount);
          CHECK(Alloc::tl_deallocCallCount == expectedDeallocCallCount);
          CHECK(TrackOps::tl_destructCount == movedElementCount);
          CHECK(TrackOps::tl_moveConstructCount == movedElementCount);
          CHECK(TrackOps::tl_defaultConstructCount == 0u);
          CHECK(TrackOps::tl_copyConstructCount == 1u);
          CHECK(TrackOps::tl_copyAssignCount == 0u);
          CHECK(TrackOps::tl_moveAssignCount == 0u);
          CHECK(TrackOps::tl_valueConstructCount == 0u);

          for (auto i = 0u; i < vec.size(); i++)
          {
            auto expected = (i == insertPos) ? srcPos
                                             : (i - uint32_t(i > insertPos));
            CHECK(vec[i].value == expected);
          }
        }

        // test emplace
        {
          V vec;
          vec.resize(originalVecSize);
          for (auto i = 0u; i < vec.size(); i++)
          {
            vec[i].value = i;
          }

          Alloc::resetCounts();
          TrackOps::resetCounts();

          vec.emplace(insertPos, vec[srcPos]);

          CHECK(Alloc::tl_allocCallCount == expectedAllocCallCount);
          CHECK(Alloc::tl_deallocCallCount == expectedDeallocCallCount);
          CHECK(TrackOps::tl_destructCount == movedElementCount);
          CHECK(TrackOps::tl_moveConstructCount == movedElementCount);
          CHECK(TrackOps::tl_defaultConstructCount == 0u);
          CHECK(TrackOps::tl_copyConstructCount == 1u);
          CHECK(TrackOps::tl_copyAssignCount == 0u);
          CHECK(TrackOps::tl_moveAssignCount == 0u);
          CHECK(TrackOps::tl_valueConstructCount == 0u);

          for (auto i = 0u; i < vec.size(); i++)
          {
            auto expected = (i == insertPos) ? srcPos
                                             : (i - uint32_t(i > insertPos));
            CHECK(vec[i].value == expected);
          }
        }
      }
    }
  }
}

TEST_CASE("InlinedVector erase", "[inlined_vector]")
{
  constexpr auto InlineCapacity = 16u;
  using V = AllocTrackedVector<TrackOps, InlineCapacity>;
  using Alloc = V::allocator_type;

  for (auto originalVecSize :
       {1u, InlineCapacity - 1u, InlineCapacity, 3 * InlineCapacity})
  {
    for (auto eraseStart = 0u; eraseStart < originalVecSize; eraseStart++)
    {
      // Test erase with a single index
      {
        size_t moveCount = originalVecSize - eraseStart - 1;
        V vec;
        vec.resize(originalVecSize);
        for (auto i = 0u; i < vec.size(); i++)
        {
          vec[i].value = i;
        }

        Alloc::resetCounts();
        TrackOps::resetCounts();

        vec.erase(eraseStart);
        CHECK(vec.size() == originalVecSize - 1);

        CHECK(Alloc::tl_allocCallCount == 0u);
        CHECK(Alloc::tl_deallocCallCount == 0u);
        CHECK(Alloc::tl_deallocElementCount == 0u);
        CHECK(TrackOps::tl_destructCount == 1u);
        CHECK(TrackOps::tl_defaultConstructCount == 0u);
        CHECK(TrackOps::tl_copyConstructCount == 0u);
        CHECK(TrackOps::tl_moveConstructCount == 0u);
        CHECK(TrackOps::tl_copyAssignCount == 0u);
        CHECK(TrackOps::tl_moveAssignCount == moveCount);
        CHECK(TrackOps::tl_valueConstructCount == 0u);

        for (auto i = 0u; i < vec.size(); i++)
        {
          // Anything past the erase start position should be off from i by
          // the erase count.
          auto expected = i + uint32_t(i >= eraseStart);
          CHECK(vec[i].value == expected);
        }
      }

      // Test erase with a single iterator
      {
        size_t moveCount = originalVecSize - eraseStart - 1;
        V vec;
        vec.resize(originalVecSize);
        for (auto i = 0u; i < vec.size(); i++)
        {
          vec[i].value = i;
        }

        Alloc::resetCounts();
        TrackOps::resetCounts();

        vec.erase(vec.begin() + eraseStart);
        CHECK(vec.size() == originalVecSize - 1);

        CHECK(Alloc::tl_allocCallCount == 0u);
        CHECK(Alloc::tl_deallocCallCount == 0u);
        CHECK(Alloc::tl_deallocElementCount == 0u);
        CHECK(TrackOps::tl_destructCount == 1u);
        CHECK(TrackOps::tl_defaultConstructCount == 0u);
        CHECK(TrackOps::tl_copyConstructCount == 0u);
        CHECK(TrackOps::tl_moveConstructCount == 0u);
        CHECK(TrackOps::tl_copyAssignCount == 0u);
        CHECK(TrackOps::tl_moveAssignCount == moveCount);
        CHECK(TrackOps::tl_valueConstructCount == 0u);

        for (auto i = 0u; i < vec.size(); i++)
        {
          // Anything past the erase start position should be off from i by
          // the erase count.
          auto expected = i + uint32_t(i >= eraseStart);
          CHECK(vec[i].value == expected);
        }
      }

      for (auto eraseEnd :
           {eraseStart, // Test erasing 0 elements
            eraseStart + 1u,
            std::min(eraseStart + 3u, originalVecSize),
            originalVecSize})
      {
        size_t eraseCount = eraseEnd - eraseStart;
        size_t moveCount = (eraseCount > 0u) ? originalVecSize - eraseEnd : 0u;

        // Test erase with indices
        {
          V vec;
          vec.resize(originalVecSize);
          for (auto i = 0u; i < vec.size(); i++)
          {
            vec[i].value = i;
          }

          Alloc::resetCounts();
          TrackOps::resetCounts();

          vec.erase(eraseStart, eraseCount);
          CHECK(vec.size() == originalVecSize - eraseCount);

          CHECK(Alloc::tl_allocCallCount == 0u);
          CHECK(Alloc::tl_deallocCallCount == 0u);
          CHECK(Alloc::tl_deallocElementCount == 0u);
          CHECK(TrackOps::tl_destructCount == eraseCount);
          CHECK(TrackOps::tl_defaultConstructCount == 0u);
          CHECK(TrackOps::tl_copyConstructCount == 0u);
          CHECK(TrackOps::tl_moveConstructCount == 0u);
          CHECK(TrackOps::tl_copyAssignCount == 0u);
          CHECK(TrackOps::tl_moveAssignCount == moveCount);
          CHECK(TrackOps::tl_valueConstructCount == 0u);

          for (auto i = 0u; i < vec.size(); i++)
          {
            // Anything past the erase start position should be off from i by
            // the erase count.
            auto expected = i + ((i >= eraseStart) ? eraseCount : 0u);
            CHECK(vec[i].value == expected);
          }
        }

        // Test erase with iterators
        {
          V vec;
          vec.resize(originalVecSize);
          for (auto i = 0u; i < vec.size(); i++)
          {
            vec[i].value = i;
          }

          Alloc::resetCounts();
          TrackOps::resetCounts();

          vec.erase(vec.begin() + eraseStart, vec.begin() + eraseEnd);
          CHECK(vec.size() == originalVecSize - eraseCount);

          CHECK(Alloc::tl_allocCallCount == 0u);
          CHECK(Alloc::tl_deallocCallCount == 0u);
          CHECK(Alloc::tl_deallocElementCount == 0u);
          CHECK(TrackOps::tl_destructCount == eraseCount);
          CHECK(TrackOps::tl_defaultConstructCount == 0u);
          CHECK(TrackOps::tl_copyConstructCount == 0u);
          CHECK(TrackOps::tl_moveConstructCount == 0u);
          CHECK(TrackOps::tl_copyAssignCount == 0u);
          CHECK(TrackOps::tl_moveAssignCount == moveCount);
          CHECK(TrackOps::tl_valueConstructCount == 0u);

          for (auto i = 0u; i < vec.size(); i++)
          {
            // Anything past the erase start position should be off from i by
            // the erase count.
            auto expected = i + ((i >= eraseStart) ? eraseCount : 0u);
            CHECK(vec[i].value == expected);
          }
        }
      }
    }
  }
}

TEST_CASE("InlinedVector assign single element", "[inlined_vector]")
{
  constexpr auto InlineCapacity = 16u;
  using V = AllocTrackedVector<TrackOps, InlineCapacity>;
  using Alloc = V::allocator_type;

  V vec;

  auto element = TrackOps{100u};

  TrackOps::resetCounts();
  Alloc::resetCounts();

  // Nothing should happen when assigning 0 elements to an empty vector.
  vec.assign(0, element);
  CHECK(vec.size() == 0);
  CHECK(vec.empty());
  CHECK(Alloc::tl_allocCallCount == 0u);
  CHECK(Alloc::tl_deallocCallCount == 0u);
  CHECK(Alloc::tl_deallocElementCount == 0u);
  CHECK(TrackOps::tl_destructCount == 0u);
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 0u);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);

  TrackOps::resetCounts();
  Alloc::resetCounts();
  element.value++;
  vec.assign(1, element);
  CHECK(vec.size() == 1u);
  {
    auto c = 0u;
    for (auto& v : vec)
    {
      CHECK(v.value == element.value);
      c++;
    }
    CHECK(c == vec.size());
  }

  CHECK(Alloc::tl_allocCallCount == 0u);
  CHECK(Alloc::tl_deallocCallCount == 0u);
  CHECK(Alloc::tl_deallocElementCount == 0u);
  CHECK(TrackOps::tl_destructCount == 0u);
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 1u);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);

  TrackOps::resetCounts();
  Alloc::resetCounts();
  element.value++;
  vec.assign(InlineCapacity, element);
  CHECK(vec.size() == InlineCapacity);
  {
    auto c = 0u;
    for (auto& v : vec)
    {
      CHECK(v.value == element.value);
      c++;
    }
    CHECK(c == vec.size());
  }
  CHECK(Alloc::tl_allocCallCount == 0u);
  CHECK(Alloc::tl_deallocCallCount == 0u);
  CHECK(Alloc::tl_deallocElementCount == 0u);
  CHECK(TrackOps::tl_destructCount == 1u);
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == InlineCapacity);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);

  TrackOps::resetCounts();
  Alloc::resetCounts();
  element.value++;
  vec.assign(InlineCapacity + 1, element);
  CHECK(vec.size() == InlineCapacity + 1);
  {
    auto c = 0u;
    for (auto& v : vec)
    {
      CHECK(v.value == element.value);
      c++;
    }
    CHECK(c == vec.size());
  }
  CHECK(Alloc::tl_allocCallCount == 1u);
  CHECK(Alloc::tl_deallocCallCount == 0u);
  CHECK(TrackOps::tl_destructCount == InlineCapacity);
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == InlineCapacity + 1);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);

  TrackOps::resetCounts();
  Alloc::resetCounts();
  element.value++;
  vec.assign(InlineCapacity * 10, element);
  CHECK(vec.size() == InlineCapacity * 10);
  {
    auto c = 0u;
    for (auto& v : vec)
    {
      CHECK(v.value == element.value);
      c++;
    }
    CHECK(c == vec.size());
  }
  CHECK(Alloc::tl_allocCallCount == 1u);
  CHECK(Alloc::tl_deallocCallCount == 1u);
  CHECK(TrackOps::tl_destructCount == InlineCapacity + 1);
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == InlineCapacity * 10);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);

  // Now test assigning the same number of elements

  TrackOps::resetCounts();
  Alloc::resetCounts();
  element.value++;
  vec.assign(InlineCapacity * 10, element);
  CHECK(vec.size() == InlineCapacity * 10);
  {
    auto c = 0u;
    for (auto& v : vec)
    {
      CHECK(v.value == element.value);
      c++;
    }
    CHECK(c == vec.size());
  }
  CHECK(Alloc::tl_allocCallCount == 0u);
  CHECK(Alloc::tl_deallocCallCount == 0u);
  CHECK(TrackOps::tl_destructCount == InlineCapacity * 10);
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == InlineCapacity * 10);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);

  // Now go smaller
  TrackOps::resetCounts();
  Alloc::resetCounts();
  element.value++;
  vec.assign(InlineCapacity, element);
  CHECK(vec.size() == InlineCapacity);
  {
    auto c = 0u;
    for (auto& v : vec)
    {
      CHECK(v.value == element.value);
      c++;
    }
    CHECK(c == vec.size());
  }
  CHECK(Alloc::tl_allocCallCount == 0u);
  CHECK(Alloc::tl_deallocCallCount == 0u);
  CHECK(TrackOps::tl_destructCount == InlineCapacity * 10);
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == InlineCapacity);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);

  // Back to 0
  TrackOps::resetCounts();
  Alloc::resetCounts();
  element.value++;
  vec.assign(0, element);
  CHECK(vec.size() == 0);
  CHECK(vec.empty());
  CHECK(Alloc::tl_allocCallCount == 0u);
  CHECK(Alloc::tl_deallocCallCount == 0u);
  CHECK(TrackOps::tl_destructCount == InlineCapacity);
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 0u);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);
}

TEST_CASE(
    "InlinedVector assign single element from within vector",
    "[inlined_vector]")
{
  constexpr auto InlineCapacity = 16u;
  using V = AllocTrackedVector<TrackOps, InlineCapacity>;
  using Alloc = V::allocator_type;

  for (auto initialSize : {1u, 4u, 16u, 30u})
  {
    for (auto targetSize : {1u, 4u, 16u, 30u})
    {
      for (auto srcPos : {0u, initialSize / 2, initialSize - 1})
      {
        V vec;

        for (auto i = 0u; i < initialSize; i++)
        {
          vec.emplace_back(i);
        }
        TrackOps::resetCounts();
        Alloc::resetCounts();

        bool reallocated = targetSize > InlineCapacity &&
                           initialSize <= InlineCapacity;
        auto expectedAllocCallCount = uint32_t(reallocated);

        // We'll destruct every original element, except when we're not
        // reallocating and we're copying from element 0.
        auto expectedDestructCount = initialSize -
                                     ((srcPos == 0 && !reallocated) ? 1 : 0);

        // There will be a copy for every target element (minus element 0 if
        // that's where we assigned from)
        auto expectedCopyCount = targetSize -
                                 ((srcPos == 0 && !reallocated) ? 1 : 0);

        vec.assign(targetSize, vec[srcPos]);
        CHECK(vec.size() == targetSize);
        CHECK(Alloc::tl_allocCallCount == expectedAllocCallCount);
        CHECK(Alloc::tl_deallocCallCount == 0u);
        CHECK(TrackOps::tl_destructCount == expectedDestructCount);
        CHECK(TrackOps::tl_defaultConstructCount == 0u);
        CHECK(TrackOps::tl_copyConstructCount == expectedCopyCount);
        CHECK(TrackOps::tl_moveConstructCount == 0u);
        CHECK(TrackOps::tl_copyAssignCount == 0u);
        CHECK(TrackOps::tl_moveAssignCount == 0u);
        CHECK(TrackOps::tl_valueConstructCount == 0u);

        for (auto& v : vec)
        {
          assert(v.value == srcPos);
        }
      }
    }
  }
}

TEST_CASE("InlinedVector assign from vector iterator", "[inlined_vector]")
{
  constexpr auto InlineCapacity = 8u;
  using V = AllocTrackedVector<TrackOps, InlineCapacity>;
  using Alloc = V::allocator_type;

  V vec;

  std::vector<TrackOps> src;
  for (auto i = 0u; i < 100; i++)
  {
    src.emplace_back(i);
  }

  TrackOps::resetCounts();
  Alloc::resetCounts();

  // Nothing should happen if assigning no elements
  vec.assign(src.begin(), src.begin());
  CHECK(vec.size() == 0);
  CHECK(vec.empty());
  CHECK(Alloc::tl_allocCallCount == 0u);
  CHECK(Alloc::tl_deallocCallCount == 0u);
  CHECK(TrackOps::tl_destructCount == 0u);
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 0u);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);

  // This should also not explode in any way
  TrackOps::resetCounts();
  Alloc::resetCounts();
  vec.assign(src.end(), src.end());
  CHECK(vec.size() == 0);
  CHECK(vec.empty());
  CHECK(Alloc::tl_allocCallCount == 0u);
  CHECK(Alloc::tl_deallocCallCount == 0u);
  CHECK(TrackOps::tl_destructCount == 0u);
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 0u);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);

  TrackOps::resetCounts();
  Alloc::resetCounts();
  vec.assign(src.begin() + 2, src.begin() + 3);
  CHECK(vec.size() == 1);
  CHECK(vec[0].value == src[2].value);
  CHECK(Alloc::tl_allocCallCount == 0u);
  CHECK(Alloc::tl_deallocCallCount == 0u);
  CHECK(TrackOps::tl_destructCount == 0u);
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 1u);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);

  TrackOps::resetCounts();
  Alloc::resetCounts();
  vec.assign(src.begin() + 8, src.begin() + 16);
  CHECK(vec.size() == 8u);
  for (size_t i = 0; i < vec.size(); i++)
  {
    CHECK(vec[i].value == src[i + 8].value);
  }

  CHECK(Alloc::tl_allocCallCount == 0u);
  CHECK(Alloc::tl_deallocCallCount == 0u);
  CHECK(TrackOps::tl_destructCount == 1u);
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 8u);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);

  TrackOps::resetCounts();
  Alloc::resetCounts();
  vec.assign(src.begin() + 3, src.begin() + 3 + 13);
  CHECK(vec.size() == 13u);
  for (size_t i = 0; i < vec.size(); i++)
  {
    CHECK(vec[i].value == src[i + 3].value);
  }

  CHECK(Alloc::tl_allocCallCount == 1u);
  CHECK(Alloc::tl_deallocCallCount == 0u);
  CHECK(TrackOps::tl_destructCount == 8u);
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 13u);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);

  // This should be able to do the whole thing with a single allocation (i.e.
  // not growing by 2x at a time)
  TrackOps::resetCounts();
  Alloc::resetCounts();
  vec.assign(src.begin(), src.end());
  CHECK(vec.size() == src.size());
  for (size_t i = 0; i < vec.size(); i++)
  {
    CHECK(vec[i].value == src[i].value);
  }

  CHECK(Alloc::tl_allocCallCount == 1u);
  CHECK(Alloc::tl_deallocCallCount == 1u);
  CHECK(TrackOps::tl_destructCount == 13u);
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == src.size());
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);

  // Resize back down again

  TrackOps::resetCounts();
  Alloc::resetCounts();
  vec.assign(src.begin() + 3, src.begin() + 3 + 13);
  CHECK(vec.size() == 13u);
  for (size_t i = 0; i < vec.size(); i++)
  {
    CHECK(vec[i].value == src[i + 3].value);
  }

  CHECK(Alloc::tl_allocCallCount == 0u);
  CHECK(Alloc::tl_deallocCallCount == 0u);
  CHECK(TrackOps::tl_destructCount == src.size());
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 13u);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);

  TrackOps::resetCounts();
  Alloc::resetCounts();
  vec.assign(src.begin(), src.begin());
  CHECK(vec.size() == 0u);
  CHECK(Alloc::tl_allocCallCount == 0u);
  CHECK(Alloc::tl_deallocCallCount == 0u);
  CHECK(TrackOps::tl_destructCount == 13u);
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 0u);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);
}

TEST_CASE("InlinedVector assign initializer list", "[inlined_vector]")
{
  constexpr auto InlineCapacity = 8u;
  using V = AllocTrackedVector<TrackOps, InlineCapacity>;
  using Alloc = V::allocator_type;

  V vec;

  auto element = TrackOps{100u};

  TrackOps::resetCounts();
  Alloc::resetCounts();

  // Nothing should happen when assigning 0 elements to an empty vector.
  vec.assign({});
  CHECK(vec.size() == 0);
  CHECK(vec.empty());
  CHECK(Alloc::tl_allocCallCount == 0u);
  CHECK(Alloc::tl_deallocCallCount == 0u);
  CHECK(TrackOps::tl_destructCount == 0u);
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 0u);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);

  vec.assign({1u});
  CHECK(vec.size() == 1);
  CHECK(vec[0].value == 1u);
  CHECK(Alloc::tl_allocCallCount == 0u);
  CHECK(Alloc::tl_deallocCallCount == 0u);

  // value constructs and destructs include the values *in* the initializer list
  CHECK(TrackOps::tl_destructCount == 1u);
  CHECK(TrackOps::tl_valueConstructCount == 1u);

  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 1u);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);

  TrackOps::resetCounts();
  Alloc::resetCounts();
  vec.assign({2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u});
  CHECK(vec.size() == 8);
  for (auto i = 0u; i < 8u; i++)
  {
    CHECK(vec[i].value == i + 2);
  }
  CHECK(Alloc::tl_allocCallCount == 0u);
  CHECK(Alloc::tl_deallocCallCount == 0u);

  // value constructs and destructs include the values *in* the initializer list
  CHECK(TrackOps::tl_destructCount == 1u + 8u);
  CHECK(TrackOps::tl_valueConstructCount == 8u);

  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 8u);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);

  TrackOps::resetCounts();
  Alloc::resetCounts();
  vec.assign({
      10u,
      11u,
      12u,
      13u,
      14u,
      15u,
      16u,
      17u,
      18u,
      19u,
      20u,
      21u,
      22u,
      23u,
  });
  CHECK(vec.size() == 14);
  for (auto i = 0u; i < vec.size(); i++)
  {
    CHECK(vec[i].value == i + 10);
  }
  CHECK(Alloc::tl_allocCallCount == 1u);
  CHECK(Alloc::tl_deallocCallCount == 0u);

  // value constructs and destructs include the values *in* the initializer list
  CHECK(TrackOps::tl_destructCount == 8u + 14u);
  CHECK(TrackOps::tl_valueConstructCount == 14u);

  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 14u);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);

  TrackOps::resetCounts();
  Alloc::resetCounts();
  vec.assign({
      40u, 41u, 42u, 43u, 44u, 45u, 46u, 47u, 48u, 49u, 50u,
      51u, 52u, 53u, 54u, 55u, 56u, 57u, 58u, 59u, 60u, 61u,
  });
  CHECK(vec.size() == 22);
  for (auto i = 0u; i < vec.size(); i++)
  {
    CHECK(vec[i].value == i + 40u);
  }
  CHECK(Alloc::tl_allocCallCount == 1u);
  CHECK(Alloc::tl_deallocCallCount == 1u);

  // value constructs and destructs include the values *in* the initializer list
  CHECK(TrackOps::tl_destructCount == 14u + 22u);
  CHECK(TrackOps::tl_valueConstructCount == 22u);

  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 22u);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);

  // Now go smaller
  TrackOps::resetCounts();
  Alloc::resetCounts();
  vec.assign({1u, 2u});
  CHECK(vec.size() == 2);
  for (auto i = 0u; i < vec.size(); i++)
  {
    CHECK(vec[i].value == i + 1u);
  }
  CHECK(Alloc::tl_allocCallCount == 0u);
  CHECK(Alloc::tl_deallocCallCount == 0u);

  // value constructs and destructs include the values *in* the initializer list
  CHECK(TrackOps::tl_destructCount == 22u + 2u);
  CHECK(TrackOps::tl_valueConstructCount == 2u);

  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 2u);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);

  // Back to empty
  TrackOps::resetCounts();
  Alloc::resetCounts();
  vec.assign({});
  CHECK(vec.size() == 0);
  CHECK(vec.empty());
  CHECK(Alloc::tl_allocCallCount == 0u);
  CHECK(Alloc::tl_deallocCallCount == 0u);
  CHECK(TrackOps::tl_destructCount == 2u);
  CHECK(TrackOps::tl_defaultConstructCount == 0u);
  CHECK(TrackOps::tl_copyConstructCount == 0u);
  CHECK(TrackOps::tl_moveConstructCount == 0u);
  CHECK(TrackOps::tl_copyAssignCount == 0u);
  CHECK(TrackOps::tl_moveAssignCount == 0u);
  CHECK(TrackOps::tl_valueConstructCount == 0u);

  std::vector<int> f;
  f.emplace(f.begin(), 1);
}
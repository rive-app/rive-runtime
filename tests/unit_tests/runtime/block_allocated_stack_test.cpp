#include <catch.hpp>

#include "rive/block_allocated_stack.hpp"
#include "rive/block_pool_allocator.hpp"
#include "rive/renderer/trivial_block_allocator.hpp"

TEST_CASE("BlockAllocatedStack, no allocator", "[block_allocated_stack]")
{
  using namespace rive;

  static auto constructCount = 0;
  static auto destructCount = 0;

  struct T
  {
    T() { constructCount++; }
    T(uint64_t v) : data(v) { constructCount++; }
    T(uint32_t a, uint32_t b) : data(a + b) { constructCount++; }
    ~T() { destructCount++; }

    uint64_t data = 0;
  };

  constructCount = 0;
  destructCount = 0;

  {
    BlockAllocatedStack<T, 1> stack;
    const auto& cstack = stack;

    CHECK(stack.begin() == stack.end());
    CHECK(stack.rbegin() == stack.rend());
    CHECK(cstack.begin() == cstack.end());
    CHECK(cstack.rbegin() == cstack.rend());
    CHECK(stack.empty());
    CHECK(stack.size() == 0);
    CHECK(!stack.has_memory());

    stack.push_back(T{4u});
    CHECK(constructCount == 1);
    CHECK(stack.back().data == 4u);
    CHECK(!stack.empty());
    CHECK(stack.size() == 1);
    CHECK(stack.has_memory());

    // Store this for later, it should be reused.
    auto firstPushed = &stack.back();

    stack.push_back(T{8u});
    CHECK(constructCount == 2);
    CHECK(stack.back().data == 8u);
    CHECK(stack.size() == 2);
    auto secondPushed = &stack.back();

    stack.emplace_back(12u, 24u);
    CHECK(constructCount == 3);
    CHECK(stack.back().data == 36u);
    CHECK(stack.size() == 3);

    {
      auto it = stack.begin();
      CHECK(it->data == 4u);
      ++it;
      CHECK(it->data == 8u);
      ++it;
      CHECK(it->data == 36u);
      ++it;
      CHECK(it == stack.end());
    }

    {
      auto it = stack.rbegin();
      CHECK(it->data == 36u);
      ++it;
      CHECK(it->data == 8u);
      ++it;
      CHECK(it->data == 4u);
      ++it;
      CHECK(it == stack.rend());
    }

    CHECK(constructCount == 3);

    // The two values we pushed by value destructed so there are 2 destructs
    // (neither of which is from the stack directly).
    CHECK(destructCount == 2);
    stack.pop_back();
    CHECK(destructCount == 3);
    CHECK(stack.size() == 2);
    CHECK(stack.back().data == 8u);

    stack.pop_back();
    CHECK(destructCount == 4);
    CHECK(stack.size() == 1);
    CHECK(stack.back().data == 4u);

    CHECK(!stack.empty());
    stack.pop_back();
    CHECK(destructCount == 5);
    CHECK(stack.size() == 0);
    CHECK(stack.empty());
    CHECK(stack.begin() == stack.end());
    CHECK(constructCount == 3); // this shouldn't have changed

    // Ensure that we reuse-memory when possible.
    stack.emplace_back();
    CHECK(constructCount == 4);
    CHECK(&stack.back() == firstPushed);
    CHECK(stack.back().data == 0);

    stack.emplace_back();
    CHECK(constructCount == 5);
    CHECK(&stack.back() == secondPushed);
    CHECK(stack.back().data == 0);

    stack.pop_back();
    CHECK(destructCount == 6);

    CHECK(stack.size() == 1);

    // Now release the two blocks that we allocated
    stack.shrink_to_fit();

    // These shouldn't have changed
    CHECK(constructCount == 5);
    CHECK(destructCount == 6);

    CHECK(stack.size() == 1);

    stack.emplace_back(100);
    CHECK(constructCount == 6);
    CHECK(stack.size() == 2);
    CHECK(stack.back().data == 100);

    // Ideally we would check this (that we now *don't* get this block back
    // since we returned it to the system) but it turns out there is a *small
    // chance* that the system allocator can give the same address back, so it's
    // not a valid test in practice.
    // CHECK(&stack.back() != secondPushed);

    // Clear, but don't release memory
    CHECK(destructCount == 6);
    stack.clear();
    CHECK(destructCount == 8);
    CHECK(stack.empty());
    CHECK(stack.begin() == stack.end());
    CHECK(stack.size() == 0);
    CHECK(stack.has_memory());

    stack.emplace_back(200);
    CHECK(constructCount == 7);
    CHECK(stack.size() == 1);
    CHECK(&stack.back() == firstPushed); // Still reuse this first block first.
    stack.emplace_back(201);
    CHECK(constructCount == 8);

    // Reset the whole thing (destruct all elements, release all memory)
    stack.reset();
    CHECK(constructCount == 8);
    CHECK(destructCount == 10);
    CHECK(stack.empty());
    CHECK(stack.begin() == stack.end());
    CHECK(stack.size() == 0);
    CHECK(!stack.has_memory());
  }

  {
    constexpr auto BlockElementCount = 1024u;
    BlockAllocatedStack<T, BlockElementCount> stack;

    // Now do some testing for larger blocks
    constructCount = 0;
    destructCount = 0;

    // Allocate 10 blocks worth of elements
    constexpr auto TestElementCount = 10 * BlockElementCount;
    for (auto i = 0u; i < TestElementCount; i++)
    {
      stack.emplace_back(i);
      CHECK(constructCount == i + 1);
    }

    CHECK(destructCount == 0);
    CHECK(stack.size() == TestElementCount);
    CHECK(stack.back().data == (TestElementCount - 1));

    // Test iteration (forward and backward)
    {
      auto i = 0u;
      for (auto& v : stack)
      {
        CHECK(v.data == i);
        i++;
      }

      for (auto it = stack.rbegin(); it != stack.rend(); ++it)
      {
        i--;
        CHECK(it->data == i);
      }
    }

    stack.clear();
    CHECK(destructCount == TestElementCount);
    CHECK(stack.empty());

    // Calling clear again shouldn't explode.
    stack.clear();

    // Reuse all the existing pages plus some more
    for (auto i = 0u; i < 2 * TestElementCount; i++)
    {
      stack.emplace_back(i);
    }

    CHECK(constructCount == 3 * TestElementCount);
    CHECK(destructCount == TestElementCount);
    for (auto i = 2 * TestElementCount; i > 0;)
    {
      i--;

      CHECK(stack.back().data == i);
      destructCount = 0;
      stack.pop_back();
      CHECK(destructCount == 1);
    }
  }
}

TEST_CASE(
    "BlockAllocatedStack using TrivialBlockAllocator",
    "[block_allocated_stack]")
{
  using namespace rive;
  static auto constructCount = 0;
  static auto destructCount = 0;

  struct T
  {
    T() { constructCount++; }
    T(uint64_t v) : data(v) { constructCount++; }
    T(uint32_t a, uint32_t b) : data(a + b) { constructCount++; }
    ~T() { destructCount++; }

    uint64_t data = 0;
  };

  constructCount = 0;
  destructCount = 0;

  TrivialBlockAllocator alloc{1024};

  BlockAllocatedStack<T, 128, TrivialBlockAllocatorSTLWrapper<T>> stack{&alloc};

  constexpr auto TestElementCount = 16 * 1024;

  for (auto i = 0u; i < TestElementCount; i++)
  {
    stack.emplace_back(i);
  }

  CHECK(constructCount == TestElementCount);
  CHECK(destructCount == 0);

  {
    auto i = 0u;
    for (auto& v : stack)
    {
      CHECK(v.data == i);
      i++;
    }
  }

  stack.reset();
  CHECK(destructCount == TestElementCount);
  CHECK(!stack.has_memory());
}

TEST_CASE(
    "BlockAllocatedStack using BlockPoolAllocator",
    "[block_allocated_stack]")
{
  using namespace rive;
  static auto constructCount = 0;
  static auto destructCount = 0;

  struct T
  {
    T() { constructCount++; }
    T(uint64_t v) : data(v) { constructCount++; }
    T(uint32_t a, uint32_t b) : data(a + b) { constructCount++; }
    ~T() { destructCount++; }

    uint64_t data = 0;
  };

  constructCount = 0;
  destructCount = 0;

  constexpr auto PoolBlockSize = BlockAllocatedStack<T, 128>::BlockByteCount;
  constexpr auto
      PoolBlockAlignment = BlockAllocatedStack<T, 128>::BlockAlignment;

  BlockPoolAllocator<PoolBlockSize, PoolBlockAlignment> alloc;

  using Stack = BlockAllocatedStack<
      T,
      128,
      BlockPoolAllocatorSTLWrapper<T, PoolBlockSize, PoolBlockAlignment>>;
  Stack stack{&alloc};

  constexpr auto TestElementCount = 16 * 1024;

  for (auto i = 0u; i < TestElementCount; i++)
  {
    stack.emplace_back(i);
  }

  CHECK(constructCount == TestElementCount);
  CHECK(destructCount == 0);

  {
    auto i = 0u;
    for (auto& v : stack)
    {
      CHECK(v.data == i);
      i++;
    }
  }

  stack.reset();
  CHECK(destructCount == TestElementCount);
  CHECK(!stack.has_memory());
}

TEST_CASE(
    "BlockAllocatedStack, clear with trivial type",
    "[block_allocated_stack]")
{
  using namespace rive;

  struct T
  {
    uint64_t data = 0;
  };

  constexpr auto CountPerBlock = 16u;

  // Test both within a single block and also a couple multi-block varieties
  for (auto elementCount :
       {CountPerBlock / 2, CountPerBlock * 2, CountPerBlock * 8})
  {
    BlockAllocatedStack<T, CountPerBlock> stack;

    for (auto i = 0u; i < elementCount; i++)
    {
      stack.push_back({.data = i + 1});
    }

    CHECK(stack.size() == elementCount);

    {
      auto v = 0u;
      for (auto& t : stack)
      {
        v++;
        CHECK(t.data == v);
      }

      CHECK(v == elementCount);
    }

    // Validate that clear works properly with trivially-destructed types
    stack.clear();
    CHECK(stack.empty());
    CHECK(stack.size() == 0);
    CHECK(stack.begin() == stack.end());
    CHECK(stack.rbegin() == stack.rend());
  }
}

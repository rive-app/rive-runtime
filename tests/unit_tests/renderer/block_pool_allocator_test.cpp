#include <catch.hpp>

namespace
{
// A strongly-typed value used to override which new/delete are used in a
// file-local way.
enum class TrackAllocs
{
  Yes,
};

thread_local uint32_t tl_newCount = 0;
thread_local uint32_t tl_deleteCount = 0;
} // namespace

void* operator new(size_t s, TrackAllocs, size_t alignment)
{
  tl_newCount++;
  return ::operator new(s, std::align_val_t(alignment));
}

void operator delete(void* ptr, TrackAllocs, size_t alignment) noexcept
{
  ::operator delete(ptr, std::align_val_t(alignment));
  tl_deleteCount++;
}

// Override the new and delete used by the allocator so that they use our fancy
// new/delete instead.
#define new new (TrackAllocs::Yes, alignof(AllocBlock))
#define delete(p) ::operator delete(p, TrackAllocs::Yes, alignof(AllocBlock))

#include "rive/block_pool_allocator.hpp"

inline bool isPointerAligned(void* ptr, size_t alignment)
{
  uintptr_t p = uintptr_t(ptr);
  return (p % alignment) == 0;
}

TEST_CASE("small block pool allocation", "[block_pool_allocator]")
{
  // Super tiny block size
  constexpr auto BlockSize = 1u;
  constexpr auto BlockAlignment = 2u;

  {
    rive::BlockPoolAllocator<BlockSize, BlockAlignment> allocator;

    tl_newCount = tl_deleteCount = 0;

    auto block1 = allocator.allocateBlock();
    CHECK(isPointerAligned(block1, BlockAlignment));
    CHECK(tl_newCount == 1);
    auto block2 = allocator.allocateBlock();
    CHECK(tl_newCount == 2);
    CHECK(block2 != block1);
    CHECK(isPointerAligned(block2, BlockAlignment));

    // Deallocate then reallocate, and ensure that we get the same block we got
    // before (i.e. blocks get reused).
    allocator.deallocateBlock(block1);
    CHECK(tl_deleteCount == 0); // should not have freed memory yet
    auto block3 = allocator.allocateBlock();
    CHECK(block1 == block3);
    CHECK(tl_newCount == 2);

    auto block4 = allocator.allocateBlock();
    CHECK(tl_newCount == 3);
    CHECK(isPointerAligned(block4, BlockAlignment));
    CHECK(block4 != block2);
    CHECK(block4 != block3);

    // Deallocate 2 then reallocate, ensure they come back out again.
    allocator.deallocateBlock(block2);
    allocator.deallocateBlock(block3);
    auto block5 = allocator.allocateBlock();
    auto block6 = allocator.allocateBlock();
    CHECK(block5 == block3);
    CHECK(block6 == block2);

    allocator.deallocateBlock(block4);
    allocator.deallocateBlock(block5);
    allocator.deallocateBlock(block6);

    // still no memory should have been freed
    CHECK(tl_deleteCount == 0);
  }

  // Now all 3 blocks we allocated should have been freed.
  CHECK(tl_deleteCount == 3);
}

TEST_CASE("large block pool allocation", "[block_pool_allocator]")
{
  // Extra large block size and alignment.
  constexpr auto BlockSize = 32 * 1024 * 1024;
  constexpr auto BlockAlignment = 8192;

  rive::BlockPoolAllocator<BlockSize, BlockAlignment> allocator;

  {
    rive::BlockPoolAllocator<BlockSize, BlockAlignment> allocator;

    tl_newCount = tl_deleteCount = 0;

    auto block1 = allocator.allocateBlock();
    CHECK(isPointerAligned(block1, BlockAlignment));
    CHECK(tl_newCount == 1);
    auto block2 = allocator.allocateBlock();
    CHECK(tl_newCount == 2);
    CHECK(block2 != block1);
    CHECK(isPointerAligned(block2, BlockAlignment));

    // Deallocate then reallocate, and ensure that we get the same block we got
    // before (i.e. blocks get reused).
    allocator.deallocateBlock(block1);
    CHECK(tl_deleteCount == 0); // should not have freed memory yet
    auto block3 = allocator.allocateBlock();
    CHECK(block1 == block3);
    CHECK(tl_newCount == 2);

    auto block4 = allocator.allocateBlock();
    CHECK(tl_newCount == 3);
    CHECK(isPointerAligned(block4, BlockAlignment));
    CHECK(block4 != block2);
    CHECK(block4 != block3);

    // Deallocate 2 then reallocate, ensure they come back out again.
    allocator.deallocateBlock(block2);
    allocator.deallocateBlock(block3);
    auto block5 = allocator.allocateBlock();
    auto block6 = allocator.allocateBlock();
    CHECK(block5 == block3);
    CHECK(block6 == block2);

    allocator.deallocateBlock(block4);
    allocator.deallocateBlock(block5);
    allocator.deallocateBlock(block6);

    // still no memory should have been freed
    CHECK(tl_deleteCount == 0);
  }

  // Now all 3 blocks we allocated should have been freed.
  CHECK(tl_deleteCount == 3);
}

TEST_CASE("STL block pool allocation", "[block_pool_allocator]")
{
  struct Block
  {
    uint32_t ints[303];
  };

  {
    rive::BlockPoolAllocator<sizeof(Block), alignof(Block)> baseAllocator;
    {
      rive::BlockPoolAllocatorSTLWrapper<Block, sizeof(Block), alignof(Block)>
          allocator{&baseAllocator};

      tl_newCount = tl_deleteCount = 0;

      auto block1 = allocator.allocate(1);
      CHECK(isPointerAligned(block1, alignof(Block)));
      CHECK(tl_newCount == 1);
      auto block2 = allocator.allocate(1);
      CHECK(tl_newCount == 2);
      CHECK(block2 != block1);
      CHECK(isPointerAligned(block2, alignof(Block)));

      // Deallocate then reallocate, and ensure that we get the same block we
      // got before (i.e. blocks get reused).
      allocator.deallocate(block1, 1);
      CHECK(tl_deleteCount == 0); // should not have freed memory yet
      auto block3 = allocator.allocate(1);
      CHECK(block1 == block3);
      CHECK(tl_newCount == 2);

      auto block4 = allocator.allocate(1);
      CHECK(tl_newCount == 3);
      CHECK(isPointerAligned(block4, alignof(Block)));
      CHECK(block4 != block2);
      CHECK(block4 != block3);

      // Deallocate 2 then reallocate, ensure they come back out again.
      allocator.deallocate(block2, 1);
      allocator.deallocate(block3, 1);
      auto block5 = allocator.allocate(1);
      auto block6 = allocator.allocate(1);
      CHECK(block5 == block3);
      CHECK(block6 == block2);

      allocator.deallocate(block4, 1);
      allocator.deallocate(block5, 1);
      allocator.deallocate(block6, 1);

      // still no memory should have been freed
      CHECK(tl_deleteCount == 0);
    }

    // STL allocator isn't handling the actual blocks, so still nothing should
    // be freed.
    CHECK(tl_deleteCount == 0);
  }

  // Now all 3 blocks we allocated should have been freed.
  CHECK(tl_deleteCount == 3);
}
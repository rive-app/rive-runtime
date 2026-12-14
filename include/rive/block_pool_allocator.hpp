/*
 * Copyright 2026 Rive
 */

#pragma once

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstring>
#include <mutex>
#include <utility>

namespace rive
{
// Allocator that allocates blocks of data of a given size and alignment (using
// standard new/delete) in a thread-safe way.
template <size_t BlockByteCountT, size_t BlockAlignmentT>
class BlockPoolAllocator
{
public:
  static constexpr auto BlockByteCount = BlockByteCountT;
  static constexpr auto BlockAlignment = BlockAlignmentT;

  BlockPoolAllocator() = default;
  BlockPoolAllocator(const BlockPoolAllocator&) = delete;
  BlockPoolAllocator& operator=(const BlockPoolAllocator&) = delete;

  ~BlockPoolAllocator()
  {
    std::unique_lock lock{m_mutex};

#ifndef NDEBUG
    assert(
        m_inUseBlockCount == 0 &&
        "all blocks in the BlockPoolAllocator should be returned to it before destruction");
#endif

    while (m_nextAvailableBlock != nullptr)
    {
      AllocBlock* next = *reinterpret_cast<AllocBlock**>(m_nextAvailableBlock);

      // m_nextAvailableBlock is in parentheses here to allow unit tests to
      // #define delete(p) to use custom functions, which ends up looking like
      // ::operator delete(m_nextAvailableBlock, other args...)
      delete (m_nextAvailableBlock);
      m_nextAvailableBlock = next;
    }
  }

  void* allocateBlock()
  {
    AllocBlock* result = nullptr;

    // First check to see if we have any already-allocated-but-unused blocks.
    {
      std::unique_lock lock{m_mutex};
#ifndef NDEBUG
      // In debug builds we'll track how many blocks are in-use for the assert
      // in the destructor.
      m_inUseBlockCount++;
#endif
      if (m_nextAvailableBlock != nullptr)
      {
        AllocBlock* next = *reinterpret_cast<AllocBlock**>(
            m_nextAvailableBlock);
        result = std::exchange(m_nextAvailableBlock, next);
      }
    }

    if (result == nullptr)
    {
      // We couldn't get a result from the previously-freed pool so allocate a
      // new one.
      result = new AllocBlock;
    }

#ifndef NDEBUG
    {
      // Fill the data section with a byte pattern to catch uninitialized usage.
      std::memset(result->bytes, 0x3D, DataByteCount);

      // Copy our sentinel to the end of the block
      std::memcpy(
          result->bytes + DataByteCount,
          &AllocatedSentinelValue,
          sizeof(AllocatedSentinelValue));
    }
#endif
    return result;
  }

  void deallocateBlock(void* block)
  {
#ifndef NDEBUG
    {
      auto bytes = static_cast<uint8_t*>(block);
      uint64_t testSentinel;
      std::memcpy(&testSentinel, bytes + DataByteCount, sizeof(testSentinel));
      assert(testSentinel == AllocatedSentinelValue);

      // Fill with a memory pattern to explode if this block is still being used
      // somewhere.
      std::memset(bytes, 0xB0, BlockByteCount);
    }
#endif

    {
      std::unique_lock lock{m_mutex};

#ifndef NDEBUG
      assert(m_inUseBlockCount > 0);
      m_inUseBlockCount--;
#endif

      *reinterpret_cast<AllocBlock**>(block) = m_nextAvailableBlock;
      m_nextAvailableBlock = static_cast<AllocBlock*>(block);
    }
  }

private:
  static constexpr size_t DataByteCount = std::max(
      BlockByteCount,
      sizeof(uintptr_t));

#ifndef NDEBUG
  size_t m_inUseBlockCount = 0;
  // Use a sentinel value in debug builds, so allocate enough extra to fit the
  // sentinel in.
  static constexpr uint64_t AllocatedSentinelValue = 0xFabA110ca7edDa7a;
  static constexpr auto TrueAllocSize = DataByteCount +
                                        sizeof(AllocatedSentinelValue);
#else
  static constexpr auto TrueAllocSize = DataByteCount;
#endif

  struct alignas(std::max(alignof(uintptr_t), BlockAlignment)) AllocBlock
  {
    uint8_t bytes[TrueAllocSize];
  };

  std::mutex m_mutex;
  AllocBlock* m_nextAvailableBlock = nullptr;
};

// Wrapper around a BlockPoolAllocator instance so it can be used as an STL-like
// allocator (primarily for use with BlockAllocatedStack). Note that, like other
// STL allocators, this is not in charge of constructors or destructors.
template <typename T, size_t BlockByteCount, size_t BlockAlignment>
class BlockPoolAllocatorSTLWrapper
{
public:
  using value_type = T;

  // This structure is used by std::allocator_traits::rebind_alloc (the default
  // behavior can't be used because BlockByteCount and BlockAlignment are
  // non-type parameters)
  template <typename Other> struct rebind
  {
    using other = BlockPoolAllocatorSTLWrapper<
        Other,
        BlockByteCount,
        BlockAlignment>;
  };

  BlockPoolAllocatorSTLWrapper(
      BlockPoolAllocator<BlockByteCount, BlockAlignment>* allocator)
      : m_allocator(allocator)
  {}

  // This constructor is required for compilation, as internally the STL can use
  // a different allocator type than specified (frequently for safety checks)
  template <typename U>
  BlockPoolAllocatorSTLWrapper(
      const BlockPoolAllocatorSTLWrapper<U, BlockByteCount, BlockAlignment>&
          other)
      : m_allocator(other.m_allocator)
  {}

  T* allocate(std::size_t n)
  {
    static_assert(
        BlockByteCount == sizeof(T),
        "Block size mismatches the size of the type being allocated");
    static_assert(
        BlockAlignment >= alignof(T),
        "Block alignment mismatches the alignment of the type being allocated");

    assert(
        n == 1 &&
        "this allocator is expecting to allocate a single block at a time");
    return static_cast<T*>(m_allocator->allocateBlock());
  }

  void deallocate(T* ptr, [[maybe_unused]] std::size_t n) noexcept
  {
    assert(
        n == 1 &&
        "this allocator is expecting to deallocate a single block at a time");
    m_allocator->deallocateBlock(ptr);
  }

  friend bool operator==(
      const BlockPoolAllocatorSTLWrapper& a,
      const BlockPoolAllocatorSTLWrapper& b)
  {
    return a.m_allocator == b.m_allocator;
  }

  friend bool operator!=(
      const BlockPoolAllocatorSTLWrapper& a,
      const BlockPoolAllocatorSTLWrapper& b)
  {
    return !(a == b);
  }

private:
  BlockPoolAllocator<BlockByteCount, BlockAlignment>* m_allocator;

  // Friend all other varieties of this class so they can cross-construct.
  template <typename, size_t, size_t> friend class BlockPoolAllocatorSTLWrapper;
};
} // namespace rive
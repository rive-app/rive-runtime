/*
 * Copyright 2026 Rive
 */

#pragma once

#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <memory>
#include <type_traits>
#include <utility>

namespace rive
{

namespace detail::block_allocated_stack
{
enum class IterDir
{
  next,
  prev,
};

// BlockAllocatedStack Iterator: works with const and non-const blocks, and also
// works forward and reverse.
template <typename B, IterDir Dir> struct Iterator
{
  using value_type = typename B::ElementType;

  B* block;            // The current block that we're iterating in
  size_t elementIndex; // The current element we're referencing

  Iterator& operator++() noexcept
  {
    if constexpr (Dir == IterDir::next)
    {
      elementIndex++;
      if (elementIndex == B::ElementCount)
      {
        // Move on to the next block.
        block = block->next;
        elementIndex = 0;
      }
    }
    else
    {
      if (elementIndex == 0)
      {
        // We're at the start of this block so go to the previous one.
        block = block->prev;
        elementIndex = B::ElementCount - 1;
      }
      else
      {
        elementIndex--;
      }
    }

    return *this;
  }

  Iterator operator++(int) noexcept
  {
    auto prev = *this;
    ++(*this);
    return prev;
  }

  value_type* operator->() noexcept { return &block->elements()[elementIndex]; }

  const value_type* operator->() const noexcept
  {
    return &block->elements()[elementIndex];
  }

  value_type& operator*() noexcept { return block->elements()[elementIndex]; }

  const value_type& operator*() const noexcept
  {
    return block->elements()[elementIndex];
  }

  friend bool operator==(const Iterator& a, const Iterator& b)
  {
    return a.block == b.block && a.elementIndex == b.elementIndex;
  }

  friend bool operator!=(const Iterator& a, const Iterator& b)
  {
    return !(a == b);
  }
};

// Helper aliases for forward and reverse iterators.
template <typename B> using FwdIterator = Iterator<B, IterDir::next>;
template <typename B> using RevIterator = Iterator<B, IterDir::prev>;

} // namespace detail::block_allocated_stack

// A stack that allocates elements in blocks (with a given element count). Can
// use an STL-styled allocator if needed.
template <
    typename T,
    size_t ElementCountPerBlock,
    class Alloc = std::allocator<T>>
class BlockAllocatedStack
{
  // Need a few private declarations before the public block, so public
  // members can refer to these types.
private:
  struct Block
  {
    using ElementType = T;
    static constexpr auto ElementCount = ElementCountPerBlock;

    Block() = default;
    Block(const Block&) = delete;
    Block& operator=(const Block&) = delete;
    ~Block() = delete;

    T* elements() { return reinterpret_cast<T*>(storage); }

    alignas(T) uint8_t storage[ElementCountPerBlock * sizeof(T)];

    // Linked list prev/next nodes.
    Block *next, *prev;
  };

  using FwdMutIter = detail::block_allocated_stack::FwdIterator<Block>;
  using FwdConstIter = detail::block_allocated_stack::FwdIterator<const Block>;
  using RevMutIter = detail::block_allocated_stack::RevIterator<Block>;
  using RevConstIter = detail::block_allocated_stack::RevIterator<const Block>;

public:
  static constexpr auto BlockByteCount = sizeof(Block);
  static constexpr auto BlockAlignment = alignof(Block);

  BlockAllocatedStack() noexcept = default;

  BlockAllocatedStack(const BlockAllocatedStack&) = delete;
  BlockAllocatedStack& operator=(const BlockAllocatedStack&) = delete;

  explicit BlockAllocatedStack(const Alloc& alloc) noexcept : m_allocator(alloc)
  {}

  ~BlockAllocatedStack() noexcept(std::is_nothrow_destructible_v<T>)
  {
    reset();
  }

  bool empty() const { return m_totalElementCount == 0; }
  size_t size() const { return m_totalElementCount; }

  bool has_memory() const { return !empty() || m_removedBlockList != nullptr; }

  template <typename... Args> T* emplace_back(Args&&... args)
  {
    addBlockIfNecessary();

    // Construct the element in-place
    auto e = &m_lastBlock->elements()[m_lastBlockElementCount];
    new (e) T(std::forward<Args>(args)...);

    m_lastBlockElementCount++;
    m_totalElementCount++;
    return e;
  }

  void push_back(const T& v) { emplace_back(v); }
  void push_back(T&& v) { emplace_back(std::move(v)); }

  T& back()
  {
    assert(!empty());
    return m_lastBlock->elements()[m_lastBlockElementCount - 1];
  }

  const T& back() const
  {
    assert(!empty());
    return m_lastBlock->elements()[m_lastBlockElementCount - 1];
  }

  void pop_back()
  {
    assert(!empty());

    m_totalElementCount--;
    m_lastBlockElementCount--;
    m_lastBlock->elements()[m_lastBlockElementCount].~T();

    if (m_lastBlockElementCount == 0)
    {
      // Remove the last block (which will update m_lastBlockElementCount if
      // there are more blocks)
      removeLastBlock();
    }
  }

  // Destruct and remove all elements without releasing our memory to the
  // allocator.
  void clear() noexcept(std::is_nothrow_destructible_v<T>)
  {
    while (m_lastBlock != nullptr)
    {
      if constexpr (!std::is_trivially_destructible_v<T>)
      {
        // Free all the elements in the current last block.
        while (m_lastBlockElementCount > 0)
        {
          m_lastBlockElementCount--;
          m_lastBlock->elements()[m_lastBlockElementCount].~T();
        }
      }
      else
      {
        // The above loop will zero m_lastBlockElementCount if we need to run
        // destructors, but if there are no destructors we need to clear it
        // directly.
        m_lastBlockElementCount = 0;
      }

      // removeLastBlock will set m_lastBlockElementCount if there is another
      // block to remove, so the above loop will do the right thing on
      // successive blocks.
      removeLastBlock();
    }

    assert(m_firstBlock == nullptr);
    assert(m_lastBlock == nullptr);
    assert(m_lastBlockElementCount == 0);

    m_totalElementCount = 0;
  }

  // Free any blocks that are not currently in use.
  void shrink_to_fit() noexcept
  {
    while (m_removedBlockList != nullptr)
    {
      auto next = m_removedBlockList->next;
      m_allocator.deallocate(m_removedBlockList, 1);
      m_removedBlockList = next;
    }
  }

  // Empty the whole container and release all memory.
  void reset() noexcept(std::is_nothrow_destructible_v<T>)
  {
    clear();
    shrink_to_fit();
  }

  // Forward iteration

  FwdMutIter begin() noexcept { return {m_firstBlock, 0}; }
  FwdConstIter begin() const noexcept { return {m_firstBlock, 0}; }

  FwdMutIter end() noexcept
  {
    // If the last block is full then we want to iterate past the last block (to
    // the null block), otherwise iterate until we're past the last element in
    // the last block.
    return m_lastBlockElementCount == ElementCountPerBlock
               ? FwdMutIter{nullptr, 0}
               : FwdMutIter{m_lastBlock, m_lastBlockElementCount};
  }

  FwdConstIter end() const noexcept
  {
    return m_lastBlockElementCount == ElementCountPerBlock
               ? FwdConstIter{nullptr, 0}
               : FwdConstIter{m_lastBlock, m_lastBlockElementCount};
  }

  // Reverse iteration

  RevMutIter rbegin() noexcept
  {
    // If there are no elements in the list, go straight to rend(),
    // else return an iterator pointing to the last element of the last block.
    return (m_totalElementCount == 0)
               ? rend()
               : RevMutIter{m_lastBlock, m_lastBlockElementCount - 1};
  }
  RevConstIter rbegin() const noexcept
  {
    return (m_totalElementCount == 0)
               ? rend()
               : RevConstIter{m_lastBlock, m_lastBlockElementCount - 1};
  }

  // We're iterating backwards, so reverse iteration will end up pointing at the
  // (nonexistant) last element of the null block.
  RevMutIter rend() noexcept { return {nullptr, ElementCountPerBlock - 1}; }

  RevConstIter rend() const noexcept
  {
    return {nullptr, ElementCountPerBlock - 1};
  }

private:
  // Retarget the allocator we were given to allocate blocks instead.
  using BlockAlloc = typename std::allocator_traits<
      Alloc>::template rebind_alloc<Block>;

  // Helper to add a block if we either don't have any blocks yet, or the last
  // one is full.
  void addBlockIfNecessary()
  {
    assert((m_firstBlock == nullptr) == (m_lastBlock == nullptr));

    if (m_lastBlock != nullptr &&
        m_lastBlockElementCount < ElementCountPerBlock)
    {
      // There's still room in the current block, no need to add a new one.
      return;
    }

    assert(
        m_firstBlock == nullptr ||
        m_lastBlockElementCount == ElementCountPerBlock);

    // Pull from the removed block list if there is an element in it, otherwise
    // allocate a new one.
    Block* newBlock;
    if (m_removedBlockList != nullptr)
    {
      newBlock = std::exchange(m_removedBlockList, m_removedBlockList->next);
    }
    else
    {
      newBlock = m_allocator.allocate(1);
      new (newBlock) Block;
    }

    newBlock->next = nullptr;

    // point prev at the previous last block, and the last block at this new
    // one.
    newBlock->prev = m_lastBlock;
    if (m_lastBlock == nullptr)
    {
      m_firstBlock = newBlock;
      newBlock->prev = nullptr;
    }

    m_lastBlock = newBlock;
    if (newBlock->prev != nullptr)
    {
      // Point the next pointer of the previous block (which may be sentinel())
      // at this block.
      newBlock->prev->next = newBlock;
    }

    m_lastBlockElementCount = 0;
  }

  // Remove the last block from the list (making the assumption that it's
  // empty).
  void removeLastBlock()
  {
    assert(m_lastBlockElementCount == 0);
    assert(m_firstBlock != nullptr);
    assert(m_lastBlock != nullptr);

    auto removed = m_lastBlock;
    assert(removed->next == nullptr);

    m_lastBlock = removed->prev;
    if (removed->prev != nullptr)
    {
      // There are more elements, so point the new end of the block list at
      // nullptr and update the last-block element count (as we're now at a full
      // block)
      removed->prev->next = nullptr;
      m_lastBlockElementCount = ElementCountPerBlock;
    }
    else
    {
      // The list is emptied, clear the first block.
      m_firstBlock = nullptr;
    }

#ifndef NDEBUG
    // This value is unused in the removed block list, clear it in debug mode
    // with a memory pattern to catch bugs
    std::memset(&removed->prev, 0xDA, sizeof(removed->prev));
#endif

    // Put this block into the (singly-linked) removed block list so we can
    // reuse it before needing to allocate again.
    removed->next = std::exchange(m_removedBlockList, removed);
  }

  // The doubly-linked block list
  Block* m_firstBlock = nullptr;
  Block* m_lastBlock = nullptr;

  // A singly-linked list of removed block so that we can re-use
  Block* m_removedBlockList = nullptr;

  // The total number of elements in the stack.
  size_t m_totalElementCount = 0;

  // The number of elements in the last block of the stack (all previous blocks
  // are guaranteed to be full, so we only need to track this single count).
  size_t m_lastBlockElementCount = 0;

  BlockAlloc m_allocator;
};

} // namespace rive
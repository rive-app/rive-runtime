/*
 * Copyright 2026 Rive
 */

#pragma once

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <iterator>
#include <memory>
#include <type_traits>
#include <utility>

namespace rive
{

// InlinedVector is like std::vector, except it has a given amount of built-in
// capacity that it will use before it need to use the allocator.
template <typename T, size_t InlineCapacity, typename Alloc = std::allocator<T>>
class InlinedVector
{
public:
  using value_type = T;
  using allocator_type = Alloc;
  using size_type = size_t;

  InlinedVector() = default;
  InlinedVector(const Alloc& alloc) : m_allocator(alloc) {}

  InlinedVector(const InlinedVector&) = delete;
  InlinedVector& operator=(const InlinedVector&) = delete;

  ~InlinedVector()
  {
    // clear and shrink to fit combined will destruct and free everything.
    clear();
    shrink_to_fit();
  }

  T& operator[](size_t i)
  {
    assert(i < m_count);
    return m_elements[i];
  }
  const T& operator[](size_t i) const
  {
    assert(i < m_count);
    return m_elements[i];
  }

  T& front()
  {
    assert(!empty());
    return m_elements[0];
  }

  const T& front() const
  {
    assert(!empty());
    return m_elements[0];
  }

  T& back()
  {
    assert(!empty());
    return m_elements[m_count - 1];
  }

  const T& back() const
  {
    assert(!empty());
    return m_elements[m_count - 1];
  }

  T* data() { return m_elements; }
  const T* data() const { return m_elements; }

  T* begin() { return m_elements; }
  const T* begin() const { return m_elements; }

  T* end() { return m_elements + m_count; }
  const T* end() const { return m_elements + m_count; }

  bool empty() const { return m_count == 0; }
  size_t size() const { return m_count; }
  size_t capacity() const { return m_capacity; }

  void reserve(size_t count) { ensureCapacity(count); }

  void clear()
  {
    // Note that this loop will completely optimize away for
    // trivially-destructible types.
    for (size_t i = m_count; i > 0;)
    {
      i--;

      m_elements[i].~T();
    }

    m_count = 0;
  }

  // Resizes our capacity to exactly fit the given number of elements we have,
  // or, if it's small enough, moves us back into internal storage.
  void shrink_to_fit()
  {
    if (m_capacity == m_count || isUsingInternalStorage())
    {
      // No need to reallocate, we're as shrunk as we're going to get.
      return;
    }

    T* newElements;
    if (m_count <= InlineCapacity)
    {
      // Return to using internal storage
      newElements = reinterpret_cast<T*>(m_storage);
    }
    else
    {
      // Allocate the exact count we want
      newElements = m_allocator.allocate(m_count);
    }

    destructiveMoveConstructForward(m_elements, newElements, m_count);
    m_allocator.deallocate(m_elements, m_capacity);
    m_elements = newElements;
    m_capacity = std::max(InlineCapacity, m_count);
  }

  void push_back(const T& v) { emplace_back(v); }
  void push_back(T&& v) { emplace_back(std::move(v)); }

  template <typename... Args> void emplace_back(Args&&... args)
  {
    // Get new storage if needed.
    auto [newElements, newCapacity] = reallocateIfNecessary(m_count + 1);

    // Construct the new element in place at the new pointer (which may be the
    // same as the old pointer). Do this before moving the rest of the elements
    // in case any of the args happen to have references into this array.
    new (&newElements[m_count]) T{std::forward<Args>(args)...};

    if (newElements != m_elements)
    {
      // We reallocated so move the rest of the elements, then finalize the
      // reallocation (updating m_elements and m_capacity)
      destructiveMoveConstructForward(m_elements, newElements, m_count);
      finalizeReallocate(newElements, newCapacity);
    }

    m_count++;
  }

  void pop_back()
  {
    assert(!empty());
    m_count--;
    m_elements[m_count].~T();
  }

  void resize(size_t count)
  {
    if (count > m_count)
    {
      ensureCapacity(count);
      while (m_count < count)
      {
        new (&m_elements[m_count]) T{};
        m_count++;
      }
    }
    else
    {
      while (m_count > count)
      {
        m_count--;
        m_elements[m_count].~T();
      }
    }
  }

  void insert(size_t index, const T& value) { emplace(index, value); }
  void insert(size_t index, T&& value) { emplace(index, std::move(value)); }

  template <typename... Args> void emplace(size_t index, Args&&... args)
  {
    assert(index <= m_count);

    if (index == m_count)
    {
      // inserting at the end is the same as emplace_back, which we can always
      // do nicely without ever needing a temporary.
      emplace_back(std::forward<Args>(args)...);
      return;
    }

    auto [newElements, newCapacity] = reallocateIfNecessary(m_count + 1);
    if (newElements == m_elements)
    {
      // Because we didn't reallocate and we're not inserting past the end, we
      // need to construct a temporary element in case any of the arguments
      // alias into this vector.
      auto v = T{std::forward<Args>(args)...};

      // Now we can safely slide the elements that are past our insertion point
      // out of the way.
      destructiveMoveConstructBackward(
          m_elements + index,
          m_elements + index + 1,
          m_count - index);
      new (&m_elements[index]) T{std::move(v)};
    }
    else
    {
      // We reallocated so we can construct the new element in place before
      // moving things from the old location.
      new (&newElements[index]) T{std::forward<Args>(args)...};

      // Move all of the elements from before the insertion point
      destructiveMoveConstructForward(m_elements, newElements, index);

      // Now all the elements from after the insertion point
      destructiveMoveConstructBackward(
          m_elements + index,
          newElements + index + 1,
          m_count - index);
      finalizeReallocate(newElements, newCapacity);
    }

    m_count++;
  }

  template <typename... Args> void emplace(const T* iter, Args&&... args)
  {
    emplace(size_t(iter - m_elements), std::forward<Args>(args)...);
  }

  void insert(const T* iter, const T& value)
  {
    emplace(size_t(iter - m_elements), value);
  }

  void insert(const T* iter, T&& value)
  {
    emplace(size_t(iter - m_elements), std::move(value));
  }

  void erase(size_t startIndex, size_t eraseCount = 1)
  {
    // This first assert might seem redundant but it would catch if `startIndex`
    // is "negative" but wrapped around to valid with the addition of
    // `eraseCount`
    assert(startIndex <= m_count);
    assert(startIndex + eraseCount <= m_count);

    // No wrapping!
    assert(startIndex + eraseCount >= startIndex);

    if (eraseCount == 0)
    {
      return;
    }

    // Move all of the elements above our erase point down
    for (auto i = startIndex + eraseCount; i < m_count; i++)
    {
      m_elements[i - eraseCount] = std::move(m_elements[i]);
    }

    // Now destruct all of the elements past the new end.
    auto newCount = m_count - eraseCount;
    while (m_count > newCount)
    {
      m_count--;
      m_elements[m_count].~T();
    }
  }

  void erase(const T* posIter) { erase(size_t(posIter - m_elements)); }
  void erase(const T* beginIter, const T* endIter)
  {
    erase(size_t(beginIter - m_elements), size_t(endIter - beginIter));
  }

  // Replace the contents of this vector with a single, constant value.
  void assign(size_t n, const T& v)
  {
    if (n == 0)
    {
      // Just clear the vector.
      clear();
      return;
    }

    auto [newElements, newCapacity] = reallocateIfNecessary(n);
    if (newElements != m_elements)
    {
      // We reallocated so we can construct a new element 0 in the new location.
      new (&newElements[0]) T{v};

      // Destruct all the old elements and finalize the reallocation.
      clear();
      finalizeReallocate(newElements, newCapacity);

      // We now effectively have one element (the one we constructed above) in
      // our list.
      m_count = 1;
    }
    else if (m_count > 0)
    {
      if (&v != &m_elements[0])
      {
        // Do this as a destruct/placement-new rather than a copy to be
        // consistent with the other paths.
        m_elements[0].~T();
        new (&m_elements[0]) T{v};
      }

      // This will destruct all the later elements.
      resize(1);
    }
    else
    {
      // We're empty so emplace the first element.
      assert(m_count == 0);
      emplace_back(v);
    }

    // Now that the first element is our new value, we can copy it to all the
    // rest.
    assert(m_count == 1);
    while (m_count < n)
    {
      new (&m_elements[m_count]) T{m_elements[0]};
      m_count++;
    }
  }

  // Replace all the elements in this vector with the elements within a given
  // range. Behavior is undefined if the start/end iterators point into this
  // vector.
  template <typename InputIt> void assign(InputIt start, InputIt end)
  {
    clear();
    if constexpr (std::is_base_of_v<
                      std::forward_iterator_tag,
                      typename std::iterator_traits<
                          InputIt>::iterator_category>)
    {
      // If the iterator supports it we can do an ensureCapacity up front and
      // then know that it'll be a single allocation.
      ensureCapacity(std::distance(start, end));
    }

    while (start != end)
    {
      emplace_back(*start);
      ++start;
    }
  }

  void assign(std::initializer_list<T> list)
  {
    clear();
    ensureCapacity(list.size());
    for (auto& v : list)
    {
      new (&m_elements[m_count]) T{v};
      m_count++;
    }
  }

private:
  // "destructive move construct" is the term for this thing where we do a move
  // construction from one place to another, then destruct the original
  // location.
  void destructiveMoveConstructForward(T* src, T* dest, size_t count)
  {
    for (size_t i = 0u; i < count; i++)
    {
      new (&dest[i]) T{std::move(src[i])};
      src[i].~T();
    }
  }

  // Same as the above, but iterate backward instead of forward (for when moving
  // elements up for an insert)
  void destructiveMoveConstructBackward(T* src, T* dest, size_t count)
  {
    for (auto i = count; i > 0;)
    {
      i--;
      new (&dest[i]) T{std::move(src[i])};
      src[i].~T();
    }
  }

  bool isUsingInternalStorage() const
  {
    return m_elements == reinterpret_cast<const T*>(m_storage);
  }

  // If we don't have enough capacity, this will allocate a new buffer and
  // return the new pointer and capacity, otherwise it'll return our current
  // pointer/capacity.
  std::pair<T*, size_t> reallocateIfNecessary(size_t requestedCapacity)
  {
    if (requestedCapacity <= m_capacity)
    {
      // We already have enough space
      return {m_elements, m_capacity};
    }

    // We need to size up so allocate an uninitialized memory buffer and return
    // it (along with our new capacity)
    auto newCapacity = std::max(m_capacity * 2, requestedCapacity);
    T* newElements = m_allocator.allocate(newCapacity);
    return {newElements, newCapacity};
  }

  // Update our elements pointer and capacity to the newly allocated one, and
  // frees the old ones if relevant.
  void finalizeReallocate(T* newElements, size_t newCapacity)
  {
    assert(newElements != m_elements);
    if (!isUsingInternalStorage())
    {
      // Deallocate the old storage.
      m_allocator.deallocate(m_elements, m_capacity);
    }

    // Point at our new buffer
    m_elements = newElements;
    m_capacity = newCapacity;
  }

  // Helper to do the simple "reallocate the buffer, move elements, and
  // finalize" operation if needed.
  void ensureCapacity(size_t requestedCapacity)
  {
    auto [newElements, newCapacity] = reallocateIfNecessary(requestedCapacity);
    if (newElements != m_elements)
    {
      destructiveMoveConstructForward(m_elements, newElements, m_count);
      finalizeReallocate(newElements, newCapacity);
    }
  }

  alignas(T) uint8_t m_storage[sizeof(T) * InlineCapacity];
  T* m_elements = reinterpret_cast<T*>(m_storage);
  size_t m_capacity = InlineCapacity;
  size_t m_count = 0;
  Alloc m_allocator;

  static_assert(std::is_same_v<T, typename Alloc::value_type>);
};

} // namespace rive
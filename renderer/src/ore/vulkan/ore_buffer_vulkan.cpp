/*
 * Copyright 2025 Rive
 */

#include "ore_buffer_vulkan.hpp"
#include "rive/renderer/ore/ore_context_vulkan.hpp"

#include <vk_mem_alloc.h>

#include <cassert>
#include <cstring>
#include <iostream>
namespace rive::ore
{

BufferVulkan::~BufferVulkan()
{
  if (!m_pool.empty())
  {
    // Pooled buffer. m_vkBuffer aliases the current pool entry, so free the
    // pool rather than m_vkBuffer separately to avoid a double free.
    for (auto& b : m_pool)
      vmaDestroyBuffer(m_vk->allocator(), b.vkBuffer, b.vmaAllocation);
  }
  else if (m_vkBuffer != VK_NULL_HANDLE)
  {
    // Staging buffer. A single allocation set directly by TextureVulkan.
    vmaDestroyBuffer(m_vk->allocator(), m_vkBuffer, m_vmaAllocation);
  }
}

BufferVulkan::Backing BufferVulkan::allocateBacking()
{
  VkBufferCreateInfo bufCI{};
  bufCI.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  bufCI.size = m_size;
  bufCI.usage = m_vkUsage;

  // Host visible and persistently mapped so CPU writes go direct, no staging.
  VmaAllocationCreateInfo allocCI{};
  allocCI.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
  allocCI.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;

  VmaAllocationInfo allocInfo{};
  Backing b{};
  if (vmaCreateBuffer(
          m_vk->allocator(),
          &bufCI,
          &allocCI,
          &b.vkBuffer,
          &b.vmaAllocation,
          &allocInfo) != VK_SUCCESS)
    return {}; // Null backing; caller keeps the current one.
  b.mappedPtr = allocInfo.pMappedData;
  // A shader may read what no update has written, as in the first backing.
  const uint32_t end = writtenEnd();
  memset(static_cast<uint8_t*>(b.mappedPtr) + end, 0, m_size - end);
  return b;
}

void BufferVulkan::markBound()
{
  if (!m_pool.empty())
    m_pool[m_currentIndex].frameStamp = m_manager->currentFrameNumber();
  m_boundSinceUpdate = true;
}

bool BufferVulkan::acquireFreshBacking(uint32_t writeOffset, uint32_t writeSize)
{
  const uint64_t safe = m_manager->safeFrameNumber();
  const uint64_t current = m_manager->currentFrameNumber();
  void* oldMapped = m_pool[m_currentIndex].mappedPtr;

  // Reuse a backing the GPU has retired, else allocate one. The current
  // backing is never a candidate since it is the one we are orphaning from.
  // Require the bind to predate the current frame, not just safeFrameNumber,
  // so a host that ever reports safe == current cannot hand back an in flight
  // backing.
  size_t fresh = m_pool.size();
  for (size_t i = 0; i < m_pool.size(); ++i)
  {
    if (i != m_currentIndex && m_pool[i].frameStamp <= safe &&
        m_pool[i].frameStamp < current)
    {
      fresh = i;
      break;
    }
  }
  if (fresh == m_pool.size())
  {
    Backing nb = allocateBacking();
    if (nb.vkBuffer == VK_NULL_HANDLE)
      return false; // Allocation failed; keep the current backing.
    m_pool.push_back(nb);
  }

  m_currentIndex = fresh;
  Backing& b = m_pool[m_currentIndex];
  carryForward(b.mappedPtr, oldMapped, writeOffset, writeSize);

  // Mirror for direct readers.
  m_vkBuffer = b.vkBuffer;
  m_vmaAllocation = b.vmaAllocation;
  m_vkMappedPtr = b.mappedPtr;
  return true;
}

void BufferVulkan::update(const void* data, uint32_t size, uint32_t offset)
{
  assert(offset + size <= m_size);
  // The GPU writes it, so it cannot move to a fresh backing: the update is a
  // copy among the frame's commands.
  if (gpuOwned())
  {
    m_context->writeStorageBuffer(this, data, size, offset);
    return;
  }
  if (m_boundSinceUpdate && !m_pool.empty())
  {
    // On allocation failure keep the current backing and retry next update.
    if (acquireFreshBacking(offset, size))
    {
      m_boundSinceUpdate = false;
      m_context->noteBufferMoved(this);
    }
  }
  assert(m_vkMappedPtr != nullptr);
  noteWritten(offset + size);
  memcpy(static_cast<uint8_t*>(m_vkMappedPtr) + offset, data, size);
}

void BufferVulkan::writeUnsynchronized(
    const void* data, uint32_t size, uint32_t offset, bool discard)
{
  assert(offset + size <= m_size);
  if (gpuOwned())
    return update(data, size, offset);
  if (discard && !m_pool.empty())
  {
    const uint64_t stamp = m_pool[m_currentIndex].frameStamp;
    if ((stamp > m_manager->safeFrameNumber() ||
         stamp >= m_manager->currentFrameNumber()) &&
        acquireFreshBacking(0, m_size))
      m_context->noteBufferMoved(this);
  }
  noteWritten(offset + size);
  assert(m_vkMappedPtr != nullptr);
  memcpy(static_cast<uint8_t*>(m_vkMappedPtr) + offset, data, size);
}

} // namespace rive::ore

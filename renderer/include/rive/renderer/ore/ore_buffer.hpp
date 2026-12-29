/*
 * Copyright 2025 Rive
 */

#pragma once

#include "rive/renderer/gpu_resource.hpp"
#include "utils/lite_rtti.hpp"
#include "rive/renderer/ore/ore_types.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <vector>

namespace rive::ore
{

class Context;

// Where readBuffer leaves a buffer's bytes. The thread that drives the device
// finishes it and the thread that asked takes it.
class BufferRead : public RefCnt<BufferRead>
{
public:
  enum class State : uint8_t
  {
    pending,
    done,
    // Its frame never reached the device.
    failed,
    // Its frame reached the device, which gave no bytes.
    unread,
  };

  State state() const { return m_state.load(std::memory_order_acquire); }

  // The bytes of one that is done, none of any other. Its buffer takes
  // copies again from here. Not while pending.
  std::vector<uint8_t> take()
  {
    assert(state() != State::pending);
    m_taken.store(true, std::memory_order_release);
    return std::move(m_bytes);
  }
  bool taken() const { return m_taken.load(std::memory_order_acquire); }

  void finish(std::vector<uint8_t> bytes)
  {
    if (!m_settling.exchange(true))
    {
      m_bytes = std::move(bytes);
      m_state.store(State::done, std::memory_order_release);
    }
  }
  void finish(const void* bytes, uint32_t size)
  {
    const uint8_t* first = static_cast<const uint8_t*>(bytes);
    finish(std::vector<uint8_t>(first, first + size));
  }
  void fail() { settle(State::failed); }
  void failOnDevice() { settle(State::unread); }

  // True for the first replay to reach it, as a frame can replay twice.
  bool claim() { return !m_claimed.exchange(true); }

private:
  void settle(State as)
  {
    if (!m_settling.exchange(true))
      m_state.store(as, std::memory_order_release);
  }

  std::vector<uint8_t> m_bytes;
  std::atomic<State> m_state{State::pending};
  std::atomic<bool> m_settling{false};
  std::atomic<bool> m_claimed{false};
  std::atomic<bool> m_taken{false};
};

// Rides a recorded frame to its replay, and fails the read of a frame that
// is let go without one.
class BufferReadTicket : public rive::gpu::GPUResource
{
public:
  explicit BufferReadTicket(rcp<BufferRead> read)
      : rive::gpu::GPUResource(nullptr)
      , m_read(std::move(read))
  {}
  ~BufferReadTicket() override
  {
    if (m_read->claim())
      m_read->fail();
  }

  BufferRead* read() const { return m_read.get(); }

private:
  rcp<BufferRead> m_read;
};

class Buffer : public rive::gpu::GPUResource, public ENABLE_LITE_RTTI(Buffer)
{
public:
  uint32_t size() const { return m_size; }
  BufferUsage usage() const { return m_usage; }
  bool hasUsage(BufferUsage usage) const
  {
    return (m_usages & bufferUsageBit(usage)) != 0;
  }
  bool gpuOwned() const { return gpuOwnedUsages(m_usages); }
  // How many updates moved it to a fresh backing.
  uint32_t moves() const { return m_moves; }
  // From readBuffer until its read is taken, while no copy may write it.
  bool readPending() const { return m_read != nullptr && !m_read->taken(); }

  virtual void update(const void* data, uint32_t size, uint32_t offset = 0) = 0;

  // Start a new ring with discard. Until then, append only to ranges
  // that no pending draw reads.
  virtual void writeUnsynchronized(
      const void* data, uint32_t size, uint32_t offset, bool)
  {
    update(data, size, offset);
  }

  virtual ~Buffer() = default;

protected:
  friend class Context;
  friend class RenderPass;

  Buffer(uint32_t size, BufferUsage usage)
      : rive::gpu::GPUResource(nullptr)
      , m_size(size)
      , m_usage(usage)
      , m_usages(bufferUsageBit(usage))
  {}

  Buffer(
      rcp<rive::gpu::GPUResourceManager> manager,
      uint32_t size,
      BufferUsage usage)
      : rive::gpu::GPUResource(std::move(manager))
      , m_size(size)
      , m_usage(usage)
      , m_usages(bufferUsageBit(usage))
  {}

  // Where the bytes worth keeping end. A copy fills a readback buffer with no
  // update, so all of it counts.
  uint32_t writtenEnd() const
  {
    return hasUsage(BufferUsage::readback) ? m_size : m_writtenEnd;
  }
  void noteWritten(uint32_t end) { m_writtenEnd = std::max(m_writtenEnd, end); }

  // Copies what a partial update leaves alone from the backing it orphans to
  // a fresh one, whose bytes past writtenEnd are zero as the old one's are.
  void carryForward(
      void* fresh,
      const void* old,
      uint32_t writeOffset,
      uint32_t writeSize) const
  {
    const uint32_t end = writtenEnd();
    memcpy(fresh, old, std::min(writeOffset, end));
    const uint32_t tail = writeOffset + writeSize;
    if (tail < end)
    {
      memcpy(
          static_cast<uint8_t*>(fresh) + tail,
          static_cast<const uint8_t*>(old) + tail,
          end - tail);
    }
  }

  uint32_t m_size;
  BufferUsage m_usage;
  // m_usage and the desc's extraUsage, which makeBuffer adds.
  uint16_t m_usages;
  uint32_t m_moves = 0;
  uint32_t m_writtenEnd = 0;
  rcp<BufferRead> m_read;
};

} // namespace rive::ore

/*
 * Copyright 2025 Rive
 */

#pragma once

#include "rive/renderer/gpu_resource.hpp"
#include "utils/lite_rtti.hpp"
#include "rive/renderer/ore/ore_types.hpp"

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
    failed,
  };

  State state() const { return m_state.load(std::memory_order_acquire); }

  // The bytes of one that is done, none of one that failed. Its buffer takes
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
  void fail()
  {
    if (!m_settling.exchange(true))
      m_state.store(State::failed, std::memory_order_release);
  }

  // True for the first replay to reach it, as a frame can replay twice.
  bool claim() { return !m_claimed.exchange(true); }

private:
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

  uint32_t m_size;
  BufferUsage m_usage;
  // m_usage and the desc's extraUsage, which makeBuffer adds.
  uint16_t m_usages;
  uint32_t m_moves = 0;
  rcp<BufferRead> m_read;
};

} // namespace rive::ore

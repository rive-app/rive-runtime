/*
 * Copyright 2026 Rive
 */

#include "rive/renderer/ore/ore_draw_bounds.hpp"

#include "rive/renderer/ore/ore_context.hpp"
#include "rive/renderer/ore/ore_dispatch_bounds.hpp"
#include "draw_bounds_shaders.rstb.hpp"

#include <algorithm>
#include <string>
#include <utility>

namespace rive::ore
{

bool IndirectDrawBounds::prepare(Context& context)
{
  if (m_pipeline != nullptr)
    return true;
  rcp<BindGroupLayout> layout;
  rcp<ComputePipeline> kernel = makeKernel(
      context,
      draw_bounds_shaders::kShaderData,
      draw_bounds_shaders::kShaderOffsets[1],
      &layout);
  BufferDesc limitsDesc{};
  limitsDesc.usage = BufferUsage::uniform;
  limitsDesc.size = kLimitWords * sizeof(uint32_t);
  rcp<Buffer> limits = kernel != nullptr ? context.makeBuffer(limitsDesc)
                                         : nullptr;
  if (limits == nullptr)
    return false;
  m_layout = std::move(layout);
  m_limits = std::move(limits);
  m_pipeline = std::move(kernel);
  return true;
}

BindGroup* IndirectDrawBounds::groupFor(
    Context& context,
    Buffer* args,
    uint32_t chunk)
{
  for (Group& group : m_groups)
  {
    if (group.args.get() == args && group.chunk == chunk)
    {
      group.used = true;
      return group.group.get();
    }
  }
  const BindGroupDesc::StorageEntry storage[] = {
      {0, args, 0, 0},
      {1, m_scratch[chunk].get(), 0, 0}};
  const BindGroupDesc::UBOEntry limits[] = {
      {2, m_limits.get(), 0, m_limits->size()}};
  BindGroupDesc desc;
  desc.layout = m_layout.get();
  desc.storageBuffers = storage;
  desc.storageBufferCount = 2;
  desc.ubos = limits;
  desc.uboCount = 1;
  rcp<BindGroup> group = context.makeBindGroup(desc);
  if (group == nullptr)
    return nullptr;
  m_groups.push_back({ref_rcp(args), chunk, std::move(group), true});
  return m_groups.back().group.get();
}

IndirectDrawBounds::Checked IndirectDrawBounds::reserve(
    Context& context,
    const Pass* pass,
    Buffer* args,
    uint32_t offset,
    const DrawLimits& limits)
{
  if (!prepare(context))
    return {};
  const uint32_t slot = m_used;
  const uint32_t chunk = slot / kSlots;
  const uint32_t size = kSlots * kWords * sizeof(uint32_t);
  while (m_scratch.size() <= chunk)
  {
    BufferDesc desc{};
    desc.usage = BufferUsage::storage;
    desc.extraUsage = bufferUsageBit(BufferUsage::indirect);
    desc.size = size;
    rcp<Buffer> scratch = context.makeBuffer(desc);
    if (scratch == nullptr)
      return {};
    m_scratch.push_back(std::move(scratch));
  }
  // No pass has drawn from it yet this frame, so none holds the write back.
  if (m_zeroed <= chunk)
  {
    const std::vector<uint8_t> zeros(size);
    context.clearLastError();
    m_scratch[chunk]->update(zeros.data(), size, 0);
    if (!context.lastError().empty())
      return {};
    m_zeroed = chunk + 1;
  }
  if (groupFor(context, args, chunk) == nullptr)
    return {};

  const uint32_t to = (slot % kSlots) * kWords;
  m_reserved.push_back(
      {pass,
       ref_rcp(args),
       slot,
       {offset / static_cast<uint32_t>(sizeof(uint32_t)),
        to,
        limits.indexed,
        limits.held,
        limits.instances,
        limits.lowest,
        limits.highest,
        limits.vertices}});
  m_used++;
  return {m_scratch[chunk].get(), to * static_cast<uint32_t>(sizeof(uint32_t))};
}

void IndirectDrawBounds::flush(Context& context, const Pass* pass)
{
  std::unique_ptr<ComputePass> kernel;
  for (const Reserved& reserved : m_reserved)
  {
    if (reserved.pass != pass)
      continue;
    if (kernel == nullptr)
    {
      kernel = context.beginComputePass({});
      // Its draws then read the zeros their places hold.
      if (kernel == nullptr)
        break;
      kernel->setPipeline(m_pipeline.get());
    }
    BindGroup* group = groupFor(
        context,
        reserved.args.get(),
        reserved.slot / kSlots);
    if (group == nullptr)
      continue;
    m_limits->update(reserved.words, sizeof(reserved.words), 0);
    kernel->setBindGroup(0, group, nullptr, 0);
    kernel->dispatchWorkgroups(1, 1, 1);
  }
  if (kernel != nullptr)
    kernel->finish();
  size_t kept = 0;
  for (Reserved& reserved : m_reserved)
  {
    if (reserved.pass == pass)
      continue;
    if (&m_reserved[kept] != &reserved)
      m_reserved[kept] = std::move(reserved);
    kept++;
  }
  m_reserved.resize(kept);
}

void IndirectDrawBounds::resetFrame()
{
  size_t kept = 0;
  for (Group& group : m_groups)
  {
    if (!group.used)
      continue;
    group.used = false;
    if (&m_groups[kept] != &group)
      m_groups[kept] = std::move(group);
    kept++;
  }
  m_groups.resize(kept);
  m_reserved.clear();
  m_zeroed = 0;
  m_used = 0;
}

} // namespace rive::ore

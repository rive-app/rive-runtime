/*
 * Copyright 2026 Rive
 */

#include "rive/renderer/ore/ore_draw_bounds.hpp"

#include "rive/renderer/ore/cmd/ore_creation_observer.hpp"
#include "rive/renderer/ore/ore_context.hpp"
#include "rive/renderer/ore/ore_dispatch_bounds.hpp"
#include "draw_bounds_shaders.rstb.hpp"

#include <algorithm>
#include <string>
#include <utility>

namespace rive::ore
{

// Words a workgroup of the index kernel copies, and workgroups in a row of
// its dispatch, which its kRow covers.
static constexpr uint32_t kGroupWords = 64;
static constexpr uint32_t kRowGroups = 1024;

static uint32_t dividedUp(uint32_t count, uint32_t by)
{
  return count / by + (count % by != 0 ? 1 : 0);
}

bool IndirectDrawBounds::prepare(
    Context& context,
    Kernel& kernel,
    uint32_t limitWords)
{
  if (kernel.pipeline != nullptr)
    return true;
  // Baked in the order the members are declared.
  const uint32_t shader = &kernel == &m_check ? 0 : 1;
  const uint32_t* offsets = draw_bounds_shaders::kShaderOffsets;
  rcp<BindGroupLayout> layout;
  rcp<ComputePipeline> pipeline = makeKernel(
      context,
      draw_bounds_shaders::kShaderData + offsets[shader],
      offsets[shader + 1] - offsets[shader],
      &layout);
  BufferDesc limitsDesc{};
  limitsDesc.usage = BufferUsage::uniform;
  limitsDesc.size = limitWords * sizeof(uint32_t);
  rcp<Buffer> limits = pipeline != nullptr ? context.makeBuffer(limitsDesc)
                                           : nullptr;
  if (limits == nullptr)
    return false;
  kernel = {std::move(pipeline), std::move(layout), std::move(limits)};
  return true;
}

BindGroup* IndirectDrawBounds::groupFor(
    Context& context,
    const Kernel& kernel,
    Buffer* const* buffers,
    uint32_t count)
{
  for (Group& group : m_groups)
  {
    bool same = group.kernel == &kernel;
    for (uint32_t i = 0; same && i < count; ++i)
      same = group.buffers[i].get() == buffers[i];
    if (same)
    {
      group.used = true;
      return group.group.get();
    }
  }
  Group made{&kernel};
  BindGroupDesc::StorageEntry storage[kGroupBuffers];
  for (uint32_t i = 0; i < count; ++i)
  {
    storage[i] = {i, buffers[i], 0, 0};
    made.buffers[i] = ref_rcp(buffers[i]);
  }
  const BindGroupDesc::UBOEntry limits[] = {
      {count, kernel.limits.get(), 0, kernel.limits->size()}};
  BindGroupDesc desc;
  desc.layout = kernel.layout.get();
  desc.storageBuffers = storage;
  desc.storageBufferCount = count;
  desc.ubos = limits;
  desc.uboCount = 1;
  const cmd::Unobserved unobserved;
  made.group = context.makeBindGroup(desc);
  if (made.group == nullptr)
    return nullptr;
  made.used = true;
  m_groups.push_back(std::move(made));
  return m_groups.back().group.get();
}

bool IndirectDrawBounds::reserveSlot(Context& context, uint32_t* outSlot)
{
  const uint32_t chunk = m_used / kSlots;
  const uint32_t size = kSlots * kWords * sizeof(uint32_t);
  while (m_scratch.size() <= chunk)
  {
    BufferDesc desc{};
    desc.usage = BufferUsage::storage;
    desc.extraUsage = bufferUsageBit(BufferUsage::indirect);
    desc.size = size;
    rcp<Buffer> scratch = context.makeBuffer(desc);
    if (scratch == nullptr)
      return false;
    m_scratch.push_back(std::move(scratch));
  }
  // No pass has drawn from it yet this frame, so none holds the write back.
  if (m_zeroed <= chunk)
  {
    const std::vector<uint8_t> zeros(size);
    context.clearLastError();
    m_scratch[chunk]->update(zeros.data(), size, 0);
    if (!context.lastError().empty())
      return false;
    m_zeroed = chunk + 1;
  }
  *outSlot = m_used++;
  return true;
}

Buffer* IndirectDrawBounds::reserveIndices(
    Context& context,
    uint32_t words,
    uint32_t* outWord)
{
  for (IndexScratch& scratch : m_indexScratch)
  {
    const uint32_t holds = scratch.buffer->size() / sizeof(uint32_t);
    if (words <= holds - scratch.used)
    {
      *outWord = scratch.used;
      scratch.used += words;
      return scratch.buffer.get();
    }
  }
  BufferDesc desc{};
  desc.usage = BufferUsage::storage;
  desc.extraUsage = bufferUsageBit(BufferUsage::index);
  desc.size = std::max(words, kIndexWords) *
              static_cast<uint32_t>(sizeof(uint32_t));
  rcp<Buffer> scratch = context.makeBuffer(desc);
  if (scratch == nullptr)
    return nullptr;
  m_indexScratch.push_back({std::move(scratch), words});
  *outWord = 0;
  return m_indexScratch.back().buffer.get();
}

IndirectDrawBounds::Checked IndirectDrawBounds::reserve(
    Context& context,
    const Pass* pass,
    Buffer* args,
    uint32_t offset,
    const DrawLimits& limits)
{
  uint32_t slot = 0;
  if (!prepare(context, m_check, kCheckWords) || !reserveSlot(context, &slot))
    return {};
  Buffer* const buffers[] = {args, m_scratch[slot / kSlots].get()};
  BindGroup* group = groupFor(context, m_check, buffers, 2);
  if (group == nullptr)
    return {};
  const uint32_t to = (slot % kSlots) * kWords;
  m_reserved.push_back(
      {pass,
       &m_check,
       group,
       {offset / static_cast<uint32_t>(sizeof(uint32_t)),
        to,
        limits.indexed,
        limits.held,
        limits.instances,
        limits.lowest,
        limits.highest,
        limits.vertices},
       {1, 1}});
  return {buffers[1], to * static_cast<uint32_t>(sizeof(uint32_t))};
}

IndirectDrawBounds::Clamped IndirectDrawBounds::reserveIndexed(
    Context& context,
    const Pass* pass,
    const IndexRange& indices,
    Buffer* args,
    uint32_t offset,
    const uint32_t* given,
    const DrawLimits& limits)
{
  uint32_t first = indices.first;
  uint32_t count = indices.count;
  // A script's draw copies only the indices it reads.
  if (given != nullptr)
  {
    if (given[2] > count || given[0] > count - given[2])
    {
      context.setLastError("the draw reads past the index buffer");
      return {};
    }
    first += given[2];
    count = given[0];
  }
  const uint32_t perWord = indices.format == IndexFormat::uint16 ? 2 : 1;
  const uint32_t words = std::max(1u, dividedUp(count, perWord));
  if (words > UINT32_MAX / sizeof(uint32_t))
  {
    context.setLastError("the draw reads more indices than can be checked");
    return {};
  }
  uint32_t slot = 0;
  uint32_t word = 0;
  if (!prepare(context, m_clamp, kClampWords) || !reserveSlot(context, &slot))
    return {};
  Buffer* held = reserveIndices(context, words, &word);
  if (held == nullptr)
    return {};
  Buffer* const buffers[kGroupBuffers] = {
      indices.buffer,
      held,
      // A script's arguments come in the limits, from a buffer that may
      // not bind.
      given == nullptr ? args : indices.buffer,
      m_scratch[slot / kSlots].get()};
  BindGroup* group = groupFor(context, m_clamp, buffers, kGroupBuffers);
  if (group == nullptr)
    return {};
  const uint32_t to = (slot % kSlots) * kWords;
  const uint32_t groups = dividedUp(words, kGroupWords);
  Reserved reserved{
      pass,
      &m_clamp,
      group,
      {first,
       word,
       count,
       perWord,
       given != nullptr ? UINT32_MAX
                        : offset / static_cast<uint32_t>(sizeof(uint32_t)),
       to,
       limits.instances,
       limits.vertices},
      {std::min(groups, kRowGroups), dividedUp(groups, kRowGroups)}};
  if (given != nullptr)
  {
    // What is copied starts at the first index they read.
    const uint32_t draw[] = {given[0], given[1], 0, given[3], given[4]};
    std::copy(draw, draw + kWords, reserved.words + 8);
  }
  m_reserved.push_back(reserved);
  return {{buffers[3], to * static_cast<uint32_t>(sizeof(uint32_t))}, held};
}

void IndirectDrawBounds::flush(Context& context, const Pass* pass)
{
  std::unique_ptr<ComputePass> kernels;
  const Kernel* bound = nullptr;
  for (const Reserved& reserved : m_reserved)
  {
    if (reserved.pass != pass)
      continue;
    if (kernels == nullptr)
    {
      kernels = context.beginComputePass({});
      // Its draws then read the zeros their places hold.
      if (kernels == nullptr)
        break;
    }
    if (bound != reserved.kernel)
    {
      bound = reserved.kernel;
      kernels->setPipeline(bound->pipeline.get());
    }
    bound->limits->update(reserved.words, bound->limits->size(), 0);
    kernels->setBindGroup(0, reserved.group, nullptr, 0);
    kernels->dispatchWorkgroups(reserved.counts[0], reserved.counts[1], 1);
  }
  if (kernels != nullptr)
    kernels->finish();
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
  kept = 0;
  for (IndexScratch& scratch : m_indexScratch)
  {
    if (scratch.used == 0)
      continue;
    scratch.used = 0;
    if (&m_indexScratch[kept] != &scratch)
      m_indexScratch[kept] = std::move(scratch);
    kept++;
  }
  m_indexScratch.resize(kept);
  m_reserved.clear();
  m_zeroed = 0;
  m_used = 0;
}

} // namespace rive::ore

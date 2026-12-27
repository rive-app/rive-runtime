/*
 * Copyright 2026 Rive
 */

#include "rive/renderer/ore/ore_dispatch_bounds.hpp"

#include "rive/renderer/ore/ore_bind_group_layout.hpp"
#include "rive/renderer/ore/ore_context.hpp"
#include "rive/renderer/ore/ore_shader_asset_modules.hpp"
#include "rive/renderer/ore/ore_shader_module.hpp"
#include "dispatch_bounds_shaders.rstb.hpp"

#include <algorithm>
#include <string>
#include <utility>

namespace rive::ore
{

rcp<ComputePipeline> makeKernel(
    Context& context,
    const uint8_t* rstb,
    uint32_t size,
    rcp<BindGroupLayout>* outLayout)
{
  ShaderAsset asset;
  if (!decodeBareRstb(asset, rstb, size))
  {
    context.setLastError("a kernel of the runtime's did not decode");
    return nullptr;
  }
  rcp<ShaderModule> module;
  std::string entry;
  {
    const cmd::Unobserved unobserved;
    visitShaderAssetModules(
        context.shaderTarget(),
        asset,
        [&](const ShaderModuleDesc& desc,
            uint32_t first,
            uint32_t,
            const std::vector<RstbEntryView>& entries) {
          module = context.makeShaderModule(desc);
          entry = entries[first].physical;
          return module != nullptr;
        });
  }
  if (module == nullptr)
  {
    if (context.lastError().empty())
      context.setLastError("a kernel of the runtime's has no shader here");
    return nullptr;
  }
  // Observed, as a script's layout of the same shape is this one.
  rcp<BindGroupLayout> layout = makeBindGroupLayoutFromBindingMap(
      context,
      bindingMapForComputeEntry(module.get(), entry.c_str()),
      0);
  if (layout == nullptr)
    return nullptr;
  BindGroupLayout* layouts[] = {layout.get()};
  ComputePipelineDesc pipelineDesc;
  pipelineDesc.module = module.get();
  pipelineDesc.entryPoint = entry.c_str();
  pipelineDesc.bindGroupLayouts = layouts;
  pipelineDesc.bindGroupLayoutCount = 1;
  const cmd::Unobserved unobserved;
  rcp<ComputePipeline> kernel = context.makeComputePipeline(pipelineDesc);
  if (kernel != nullptr)
    *outLayout = std::move(layout);
  return kernel;
}

bool DispatchBounds::prepare(Context& context)
{
  if (pipeline != nullptr)
    return true;
  rcp<BindGroupLayout> layout;
  rcp<ComputePipeline> kernel = makeKernel(
      context,
      dispatch_bounds_shaders::kShaderData,
      dispatch_bounds_shaders::kShaderOffsets[1],
      &layout);
  if (kernel == nullptr)
    return false;

  uint32_t words[kSize / sizeof(uint32_t)] = {};
  // The most a count may be, which the kernel reads after the three asked.
  words[3] = context.features().maxComputeWorkgroupsPerDimension;
  BufferDesc bufferDesc{};
  bufferDesc.usage = BufferUsage::storage;
  bufferDesc.extraUsage = bufferUsageBit(BufferUsage::indirect);
  bufferDesc.size = kSize;
  bufferDesc.data = words;
  rcp<Buffer> buffer = context.makeBuffer(bufferDesc);
  if (buffer == nullptr)
    return false;

  const BindGroupDesc::StorageEntry storage[] = {{0, buffer.get(), 0, 0}};
  BindGroupDesc groupDesc;
  groupDesc.layout = layout.get();
  groupDesc.storageBuffers = storage;
  groupDesc.storageBufferCount = 1;
  const cmd::Unobserved unobserved;
  group = context.makeBindGroup(groupDesc);
  if (group == nullptr)
    return false;
  scratch = std::move(buffer);
  pipeline = std::move(kernel);
  return true;
}

void ComputePass::boundCounts(const DispatchBounds& bounds)
{
  rcp<ComputePipeline> pipeline = std::move(m_pipeline);
  rcp<BindGroup> groups[kMaxBindGroups];
  std::swap_ranges(groups, groups + kMaxBindGroups, m_groups);
  // The kernel's group takes no dynamic offset.
  const uint32_t offsetCount = std::exchange(m_groupOffsetCounts[0], 0);

  m_pipeline = bounds.pipeline;
  m_groups[0] = bounds.group;
  applyPipeline(m_pipeline.get());
  dispatch(1, 1, 1);

  std::swap_ranges(groups, groups + kMaxBindGroups, m_groups);
  m_groupOffsetCounts[0] = offsetCount;
  m_pipeline = std::move(pipeline);
  applyPipeline(m_pipeline.get());
}

} // namespace rive::ore

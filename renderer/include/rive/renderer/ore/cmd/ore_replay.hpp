/*
 * Copyright 2026 Rive
 */

#pragma once

#include "rive/renderer/ore/cmd/ore_command_buffer.hpp"
#include "rive/renderer/ore/cmd/ore_make_replay.hpp"
#include "rive/renderer/ore/ore_context.hpp"
#include "rive/renderer/ore/ore_render_pass.hpp"
#include <cassert>
#include <functional>
#include <memory>
#include <vector>

// Replays a recorded ore command stream against a live Context. Replay drives
// the same virtuals as immediate mode, so one implementation covers every
// backend and the pixels match immediate mode by construction.
namespace rive::ore::cmd
{

// Maps a captured resource to the object replay should use. Identity when
// passes captured real resources; deferred objects remap to the real object.
using ResourceRemap = std::function<rive::gpu::GPUResource*(
    rive::gpu::GPUResource*)>;

// Resolves a render command handle to the object replay should use, so the
// deferred objects recorded against can be discarded after recording.
using HandleResolver = std::function<rive::gpu::GPUResource*(ResourceHandle)>;

// Names the resource behind an unresolved handle (label + failure reason),
// or null when nothing is known beyond the handle itself.
using OreHandleDescribe = std::function<const char*(ResourceHandle)>;

// Whether the device draws from a base it was asked for, said to `table` when
// it does not.
inline bool drawsFromBase(
    const Context& ctx,
    OreResident* table,
    const char* call,
    int32_t baseVertex,
    uint32_t firstInstance)
{
  std::string refused;
  if (validateDrawBase(&ctx, call, baseVertex, firstInstance, &refused))
    return true;
  if (table != nullptr)
    table->fail(refused);
  else
    RIVE_WARN_THROTTLED("rive ore replay: %s\n", refused.c_str());
  return false;
}

// Returns false for a lifecycle opcode. dropDraws poisons the open pass when
// a handle fails to resolve: its pipeline never bound, so the state that
// would reference it is skipped along with the draws.
inline bool replayPassCommand(
    Context& ctx,
    std::unique_ptr<RenderPass>& pass,
    std::unique_ptr<ComputePass>& computePass,
    bool& dropDraws,
    CommandType type,
    OreCommandReader& reader,
    const OreKindResolve& resolve,
    const OreHandleDescribe& describe = nullptr,
    OreResident* table = nullptr)
{
  auto churned = [&](const char* what, ResourceHandle h) {
    // The first missing resource names the pass's loss; the rest only cost.
    if (dropDraws)
    {
      return;
    }
    dropDraws = true;
    const char* note = describe ? describe(h) : nullptr;
    if (table != nullptr)
    {
      table->fail(
          std::string(what) + " dropped a pass's draws: " +
              (note != nullptr ? note : "its resource is missing"),
          table->notReady(h));
      return;
    }
    if (note != nullptr)
    {
      RIVE_WARN_THROTTLED(
          "rive ore replay: %s handle %u dropped pass "
          "draws: %s\n",
          what,
          h,
          note);
    }
    else
    {
      RIVE_WARN_THROTTLED(
          "rive ore replay: %s handle %u churned, "
          "dropping pass draws\n",
          what,
          h);
    }
  };
  switch (type)
  {
    case CommandType::beginRenderPass:
    {
      auto c = reader.read<BeginRenderPassCmd>();
      RenderPassDesc desc{};
      desc.label = blobCString(reader, c.label);
      desc.colorCount = c.colorCount;
      desc.multiview = c.multiview;
      for (uint32_t i = 0; i < c.colorCount && i < 4; ++i)
      {
        const ColorAttachmentPOD& src = c.colors[i];
        ColorAttachment& dst = desc.colorAttachments[i];
        dst.view = static_cast<TextureView*>(
            resolve(src.view, OreKind::textureView));
        dst.resolveTarget = static_cast<TextureView*>(
            resolve(src.resolveTarget, OreKind::textureView));
        dst.loadOp = src.loadOp;
        dst.storeOp = src.storeOp;
        dst.clearColor = {src.clearR, src.clearG, src.clearB, src.clearA};
        dst.depthSlice = src.depthSlice;
      }
      const DepthStencilAttachmentPOD& ds = c.depthStencil;
      desc.depthStencil.view = static_cast<TextureView*>(
          resolve(ds.view, OreKind::textureView));
      desc.depthStencil.depthLoadOp = ds.depthLoadOp;
      desc.depthStencil.depthStoreOp = ds.depthStoreOp;
      desc.depthStencil.depthClearValue = ds.depthClearValue;
      desc.depthStencil.stencilLoadOp = ds.stencilLoadOp;
      desc.depthStencil.stencilStoreOp = ds.stencilStoreOp;
      desc.depthStencil.stencilClearValue = ds.stencilClearValue;
      dropDraws = false;
      for (uint32_t i = 0; i < c.colorCount && i < 4; ++i)
      {
        if (desc.colorAttachments[i].view == nullptr &&
            c.colors[i].view != kInvalidHandle)
        {
          churned("render pass view", c.colors[i].view);
          break;
        }
      }
      // Its pipelines were built for a depth format, so it cannot run
      // without one.
      if (!dropDraws && desc.depthStencil.view == nullptr &&
          ds.view != kInvalidHandle)
      {
        churned("render pass depth view", ds.view);
      }
      if (dropDraws)
      {
        break; // pass stays null, its commands no-op
      }
      OwnRefusal refusal(ctx);
      if (desc.multiview != 0 && ctx.featuresKnown() &&
          !ctx.features().multiview)
        ctx.setLastError("beginRenderPass: %s", kNoMultiview);
      else
        pass = ctx.beginRenderPass(desc);
      if (pass != nullptr && table != nullptr)
      {
        for (uint32_t i = 0; i < c.colorCount && i < 4; ++i)
        {
          table->noteOutputBegun(c.colors[i].view);
          table->noteOutputBegun(c.colors[i].resolveTarget);
        }
      }
      // GL begins a pass over an incomplete framebuffer and only says so.
      if (table != nullptr && (pass == nullptr || !ctx.lastError().empty()))
      {
        table->fail(
            describeLabelled("render pass", desc.label) +
            (pass == nullptr ? " could not begin: " : " began in error: ") +
            refusalReason(ctx.lastError()));
      }
      break;
    }
    case CommandType::setPipeline:
    {
      auto c = reader.read<SetPipelineCmd>();
      auto* pipeline = static_cast<Pipeline*>(
          resolve(c.pipeline, OreKind::pipeline));
      if (pipeline != nullptr && pass && !dropDraws && table != nullptr &&
          !settlePipelineAtBind(ctx, *table, c.pipeline))
      {
        pipeline = nullptr;
      }
      if (pipeline == nullptr && c.pipeline != kInvalidHandle)
      {
        churned("pipeline", c.pipeline);
      }
      else if (pass && !dropDraws)
      {
        pass->setPipeline(pipeline);
      }
      break;
    }
    case CommandType::setVertexBuffer:
    {
      auto c = reader.read<SetVertexBufferCmd>();
      auto* buffer = static_cast<Buffer*>(resolve(c.buffer, OreKind::buffer));
      if (buffer == nullptr && c.buffer != kInvalidHandle)
      {
        churned("vertex buffer", c.buffer);
      }
      else if (pass && !dropDraws)
      {
        pass->setVertexBuffer(c.slot, buffer, c.offset);
      }
      break;
    }
    case CommandType::setIndexBuffer:
    {
      auto c = reader.read<SetIndexBufferCmd>();
      auto* buffer = static_cast<Buffer*>(resolve(c.buffer, OreKind::buffer));
      if (buffer == nullptr && c.buffer != kInvalidHandle)
      {
        churned("index buffer", c.buffer);
      }
      else if (pass && !dropDraws)
      {
        pass->setIndexBuffer(buffer, c.format, c.offset);
      }
      break;
    }
    case CommandType::setBindGroup:
    {
      auto c = reader.read<SetBindGroupCmd>();
      const uint32_t* dynamicOffsets = nullptr;
      if (c.dynamicOffsetCount > 0)
      {
        Span<const uint8_t> blob = reader.blobAt(
            c.dynamicOffsetStart,
            c.dynamicOffsetCount * sizeof(uint32_t));
        dynamicOffsets = reinterpret_cast<const uint32_t*>(blob.data());
      }
      auto* bindGroup = static_cast<BindGroup*>(
          resolve(c.bindGroup, OreKind::bindGroup));
      if (bindGroup == nullptr && c.bindGroup != kInvalidHandle)
      {
        churned("bind group", c.bindGroup);
      }
      else if (computePass && !dropDraws)
      {
        computePass->setBindGroup(
            c.groupIndex,
            bindGroup,
            dynamicOffsets,
            c.dynamicOffsetCount);
      }
      else if (pass && !dropDraws)
      {
        pass->setBindGroup(
            c.groupIndex,
            bindGroup,
            dynamicOffsets,
            c.dynamicOffsetCount);
      }
      break;
    }
    case CommandType::setViewport:
    {
      auto c = reader.read<SetViewportCmd>();
      if (pass && !dropDraws)
      {
        pass->setViewport(c.x, c.y, c.width, c.height, c.minDepth, c.maxDepth);
      }
      break;
    }
    case CommandType::setScissorRect:
    {
      auto c = reader.read<SetScissorRectCmd>();
      if (pass && !dropDraws)
      {
        pass->setScissorRect(c.x, c.y, c.width, c.height);
      }
      break;
    }
    case CommandType::setStencilReference:
    {
      auto c = reader.read<SetStencilReferenceCmd>();
      if (pass && !dropDraws)
      {
        pass->setStencilReference(c.ref);
      }
      break;
    }
    case CommandType::setBlendColor:
    {
      auto c = reader.read<SetBlendColorCmd>();
      if (pass && !dropDraws)
      {
        pass->setBlendColor(c.r, c.g, c.b, c.a);
      }
      break;
    }
    case CommandType::draw:
    {
      auto c = reader.read<DrawCmd>();
      if (pass && !dropDraws &&
          drawsFromBase(ctx, table, "draw", 0, c.firstInstance))
      {
        pass->draw(
            c.vertexCount,
            c.instanceCount,
            c.firstVertex,
            c.firstInstance);
      }
      break;
    }
    case CommandType::drawIndexed:
    {
      auto c = reader.read<DrawIndexedCmd>();
      if (pass && !dropDraws &&
          drawsFromBase(
              ctx,
              table,
              "drawIndexed",
              c.baseVertex,
              c.firstInstance))
      {
        pass->drawIndexed(
            c.indexCount,
            c.instanceCount,
            c.firstIndex,
            c.baseVertex,
            c.firstInstance);
      }
      break;
    }
    case CommandType::drawIndirect:
    {
      auto c = reader.read<DrawIndirectCmd>();
      auto* buffer = static_cast<Buffer*>(resolve(c.buffer, OreKind::buffer));
      if (buffer == nullptr)
      {
        churned("indirect buffer", c.buffer);
      }
      else if (pass && !dropDraws)
      {
        if (c.indexed != 0)
          pass->drawIndexedIndirect(buffer, c.offset);
        else
          pass->drawIndirect(buffer, c.offset);
      }
      break;
    }
    case CommandType::finish:
    {
      if (pass)
      {
        pass->finish();
        pass.reset();
      }
      if (computePass)
      {
        computePass->finish();
        computePass.reset();
      }
      break;
    }
    case CommandType::beginComputePass:
    {
      auto c = reader.read<BeginComputePassCmd>();
      ComputePassDesc desc{};
      desc.label = blobCString(reader, c.label);
      dropDraws = false;
      OwnRefusal refusal(ctx);
      computePass = ctx.beginComputePass(desc);
      if (computePass == nullptr && table != nullptr)
      {
        table->fail(
            describeLabelled("compute pass", desc.label) +
            " could not begin: " + refusalReason(ctx.lastError()));
      }
      break;
    }
    case CommandType::setComputePipeline:
    {
      auto c = reader.read<SetPipelineCmd>();
      auto* pipeline = static_cast<ComputePipeline*>(
          resolve(c.pipeline, OreKind::computePipeline));
      if (pipeline == nullptr && c.pipeline != kInvalidHandle)
      {
        churned("compute pipeline", c.pipeline);
      }
      else if (computePass && !dropDraws)
      {
        computePass->setPipeline(pipeline);
      }
      break;
    }
    case CommandType::dispatchWorkgroups:
    {
      auto c = reader.read<DispatchWorkgroupsCmd>();
      if (computePass && !dropDraws)
      {
        computePass->dispatchWorkgroups(c.x, c.y, c.z);
      }
      break;
    }
    case CommandType::dispatchWorkgroupsIndirect:
    {
      auto c = reader.read<DispatchIndirectCmd>();
      auto* buffer = static_cast<Buffer*>(resolve(c.buffer, OreKind::buffer));
      if (buffer == nullptr)
      {
        churned("indirect buffer", c.buffer);
      }
      else if (computePass && !dropDraws)
      {
        computePass->dispatchWorkgroupsIndirect(buffer, c.offset);
      }
      break;
    }
    default:
      return false; // lifecycle opcode, handled elsewhere
  }
  return true;
}

// Replays a passes only stream, resolving every handle via resolveHandle.
inline void replayCommandBufferResolved(
    Context& ctx,
    const OreCommandBuffer& cmd,
    const HandleResolver& resolveHandle)
{
  // Handles here index the buffer's own typed keep alive table, so the
  // kind is already guaranteed and only the null check applies.
  auto resolve = [&](ResourceHandle h, OreKind) -> rive::gpu::GPUResource* {
    return h == kInvalidHandle ? nullptr : resolveHandle(h);
  };
  OreCommandReader reader(cmd.commandBytes(), cmd.blobBytes());
  std::unique_ptr<RenderPass> pass;
  std::unique_ptr<ComputePass> computePass;
  bool dropDraws = false;
  CommandType type;
  while (reader.next(type))
  {
    if (!replayPassCommand(
            ctx,
            pass,
            computePass,
            dropDraws,
            type,
            reader,
            resolve))
    {
      // The payload was not consumed, so later reads would desync.
      assert(false);
      break;
    }
  }
}

// Polls builds first, then says whether a pass binds a pipeline still
// building. A bound one the poll didn't reach is asked without waiting.
inline bool bindsBuildingPipeline(
    Context& ctx,
    OreResident& table,
    Span<const uint8_t> commands,
    Span<const uint8_t> blobs,
    bool madePipelines = true)
{
  if (!ctx.neverWaitsOnBuilds())
  {
    return false;
  }
  pollPendingPipelines(ctx, table);
  if (table.pendingPipelines.empty() && !madePipelines)
  {
    return false;
  }
  std::vector<uint8_t> madeHere;
  OreCommandReader reader(commands, blobs);
  CommandType type;
  while (reader.next(type))
  {
    if (type == CommandType::makePipeline)
    {
      auto m = reader.read<MakeResourcePOD>();
      reader.skip(orePayloadSizeOf(type) - sizeof(m));
      // Make replay skips a live slot, which keeps its status.
      if (!table.alive(m.id, m.generation))
      {
        if (m.id >= madeHere.size())
          madeHere.resize(m.id + 1);
        madeHere[m.id] = 1;
      }
    }
    else if (type == CommandType::setPipeline)
    {
      auto c = reader.read<SetPipelineCmd>();
      if ((c.pipeline < madeHere.size() && madeHere[c.pipeline] != 0) ||
          !settleBuilding(ctx, table, c.pipeline, false))
      {
        return true;
      }
    }
    else
    {
      skipOreCommand(type, reader);
    }
  }
  return false;
}

// Replays the single ordered stream. Flagged ids resolve via real; id reuse
// is safe because destroys are consumed in stream order. holdPasses skips
// every pass, and every copy and read, which can hand on what a pass wrote.
inline void replayOreStream(
    Context& ctx,
    Span<const uint8_t> commands,
    Span<const uint8_t> blobs,
    OreResident& table,
    const OreHandleResolve& real = nullptr,
    const OreCanvasResolve& canvasAt = {},
    const OreImageResolve& imageAt = {},
    bool holdPasses = false)
{
  auto resolve = [&](ResourceHandle h,
                     OreKind kind) -> rive::gpu::GPUResource* {
    return resolveOre(table, real, h, kind);
  };
  auto describe = [&](ResourceHandle h) -> const char* {
    return (h & kRealResourceFlag) ? nullptr : table.failureNote(h);
  };
  pollPendingPipelines(ctx, table);
  OreCommandReader reader(commands, blobs);
  std::unique_ptr<RenderPass> pass;
  std::unique_ptr<ComputePass> computePass;
  bool dropDraws = false;
  CommandType type;
  while (reader.next(type))
  {
    if (holdPasses && (isPassCommand(type) || carriesPassOutput(type)))
    {
      skipOreCommand(type, reader);
      continue;
    }
    if (replayOreLifecycle(
            ctx,
            table,
            type,
            reader,
            resolve,
            canvasAt,
            imageAt))
    {
      continue;
    }
    if (!replayPassCommand(
            ctx,
            pass,
            computePass,
            dropDraws,
            type,
            reader,
            resolve,
            describe,
            &table))
    {
      // The payload was not consumed, so later reads would desync.
      assert(false);
      break;
    }
  }
}

inline void replayOreStream(
    Context& ctx,
    const OreCommandBuffer& cmd,
    OreResident& table,
    const OreHandleResolve& real = nullptr,
    const OreCanvasResolve& canvasAt = {},
    const OreImageResolve& imageAt = {},
    bool holdPasses = false)
{
  replayOreStream(
      ctx,
      cmd.commandBytes(),
      cmd.blobBytes(),
      table,
      real,
      canvasAt,
      imageAt,
      holdPasses);
}

// Standalone buffer: handles index the buffer's own keep alive table, then
// run through an optional remap.
inline void replayCommandBuffer(
    Context& ctx,
    const OreCommandBuffer& cmd,
    const ResourceRemap& remap = nullptr)
{
  const std::vector<rcp<rive::gpu::GPUResource>>& keep = cmd.keepAlive();
  replayCommandBufferResolved(
      ctx,
      cmd,
      [&keep, &remap](ResourceHandle h) -> rive::gpu::GPUResource* {
        rive::gpu::GPUResource* r = h < keep.size() ? keep[h].get() : nullptr;
        return (remap && r) ? remap(r) : r;
      });
}

} // namespace rive::ore::cmd

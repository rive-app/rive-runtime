/*
 * Copyright 2026 Rive
 */

#pragma once

#include "rive/renderer/ore/cmd/ore_command_buffer.hpp"
#include "rive/renderer/ore/cmd/ore_compute_pass_recording.hpp"
#include "rive/renderer/ore/cmd/ore_creation_observer.hpp"
#include "rive/renderer/ore/cmd/ore_deferred_resource.hpp"
#include "rive/renderer/ore/cmd/ore_make_recording.hpp"
#include "rive/renderer/ore/cmd/ore_make_replay.hpp"
#include "rive/renderer/ore/cmd/ore_render_pass_recording.hpp"
#include "rive/renderer/ore/cmd/ore_replay.hpp"
#include "rive/renderer/cmd/id_allocator.hpp"
#include "rive/renderer/cmd/foreign_image_registry.hpp"
#include "rive/renderer/cmd/live_recorder_registry.hpp"
#include "rive/renderer/ore/ore_context.hpp"
#include "rive/span.hpp"
#include "utils/lite_rtti.hpp"
#include <cassert>
#include <functional>
#include <unordered_map>
#include <utility>
#include <vector>

// Ore Context used while recording in deferred mode. make* and beginRenderPass
// record into one ordered stream with no GPU work; replayFrame materializes it
// on a real context. Stream order makes id reuse safe, so the allocator can
// recycle handles without a recycled id aliasing a live resource.
namespace rive::ore::cmd
{

class DeferredOreContext : public Context
{
public:
  // The replay device's capabilities, carried as data so recording holds no
  // device. A host that also passes the real context keeps the sessionless
  // GM wrap fallback; every capability answer comes from the caps.
  explicit DeferredOreContext(const ReplayCaps& caps, Context* real = nullptr)
      : Context(nullptr)
      , m_caps(caps)
      , m_real(real)
  {
    adoptCapsFeatures();
    m_render.realHandleProvider = [this](rive::gpu::GPUResource* r) {
      return realHandleFor(r);
    };
    m_render.bindRecordingThread();
    rive::cmd::registerRecorder(&m_render);
    rive::cmd::registerRecorder(&m_ids);
  }

  // real may be null at construction and bound later via bindReal.
  explicit DeferredOreContext(Context* real)
      : DeferredOreContext(
            real != nullptr ? ReplayCaps::from(*real) : ReplayCaps{},
            real)
  {}

  ~DeferredOreContext() override
  {
    m_drawBounds = {};
    // Unregister first so a late finalizer release no-ops instead of
    // writing into a dead recorder.
    rive::cmd::unregisterRecorder(&m_render);
    rive::cmd::unregisterRecorder(&m_ids);
    // Drain cross thread destroys before the stream dies.
    m_render.drainDestroys();
  }

  // make*: record a create and return a deferred object that records its own
  // writes and destruction into the same stream.

  rcp<Buffer> makeBuffer(const BufferDesc& desc) override
  {
    // Replay cannot reach the script with the device's refusal.
    if (refusesBuffer(desc))
      return nullptr;
    auto a = m_ids.alloc();
    recordMakeBuffer(m_render, a.id, a.generation, desc);
    return make_rcp<DeferredBuffer>(
        a.id,
        a.generation,
        &m_render,
        &m_ids,
        this,
        desc);
  }

  rcp<Texture> makeTexture(const TextureDesc& desc) override
  {
    auto a = m_ids.alloc();
    recordMakeTexture(m_render, a.id, a.generation, desc);
    return make_rcp<DeferredTexture>(
        a.id,
        a.generation,
        &m_render,
        &m_ids,
        this,
        desc);
  }

  rcp<TextureView> makeTextureViewImpl(const TextureViewDesc& desc) override
  {
    auto a = m_ids.alloc();
    recordMakeTextureView(
        m_render,
        a.id,
        a.generation,
        desc,
        handleFor(desc.texture));
    return make_rcp<DeferredTextureView>(
        a.id,
        a.generation,
        &m_render,
        &m_ids,
        ref_rcp(desc.texture),
        desc);
  }

  rcp<Sampler> makeSampler(const SamplerDesc& desc) override
  {
    auto a = m_ids.alloc();
    recordMakeSampler(m_render, a.id, a.generation, desc);
    return describedSampler(
        make_rcp<DeferredSampler>(a.id, a.generation, &m_render, &m_ids),
        desc);
  }

  rcp<ShaderModule> makeShaderModule(const ShaderModuleDesc& desc) override
  {
    auto a = m_ids.alloc();
    recordMakeShaderModule(m_render, a.id, a.generation, desc);
    auto obj = make_rcp<DeferredShaderModule>(
        a.id,
        a.generation,
        &m_render,
        &m_ids);
    // Parse the binding map so record time validation and layout
    // derivation match the real backend.
    if (desc.bindingMapBytes != nullptr && desc.bindingMapSize > 0)
    {
      obj->applyBindingMapFromDesc(desc);
    }
    if (CreationObserver* observer = creationObserver())
      observer->onShaderModule(obj.get(), desc);
    return obj;
  }

  rcp<BindGroupLayout> makeBindGroupLayout(
      const BindGroupLayoutDesc& desc) override
  {
    auto a = m_ids.alloc();
    recordMakeBindGroupLayout(m_render, a.id, a.generation, desc);
    auto layout = make_rcp<DeferredBindGroupLayout>(
        a.id,
        a.generation,
        &m_render,
        &m_ids,
        desc);
    if (CreationObserver* observer = creationObserver())
      observer->onBindGroupLayout(layout.get(), desc);
    return layout;
  }

  rcp<Pipeline> makePipeline(
      const PipelineDesc& desc,
      std::string* outError = nullptr) override
  {
    // Replay cannot reach the script, so these checks run here.
    if (std::string err; !validateStageLimits(
                             desc.bindGroupLayouts,
                             desc.bindGroupLayoutCount,
                             &err) ||
                         !validateColorTargets(desc, &err) ||
                         !validateTextureLayouts(desc, &err))
    {
      setLastError("GPUPipeline.new: %s", err.c_str());
      if (outError != nullptr)
        *outError = err;
      return nullptr;
    }
    std::vector<ResourceHandle> bgls(desc.bindGroupLayoutCount);
    for (uint32_t i = 0; i < desc.bindGroupLayoutCount; ++i)
    {
      bgls[i] = handleFor(desc.bindGroupLayouts[i]);
    }
    auto a = m_ids.alloc();
    recordMakePipeline(
        m_render,
        a.id,
        a.generation,
        desc,
        handleFor(desc.vertexModule),
        handleFor(desc.fragmentModule),
        Span<const ResourceHandle>(bgls.data(), bgls.size()));
    ++m_pendingBuilds->made;
    auto pipeline = make_rcp<DeferredPipeline>(
        a.id,
        a.generation,
        &m_render,
        &m_ids,
        desc);
    if (CreationObserver* observer = creationObserver())
      observer->onPipeline(pipeline.get(), desc);
    return pipeline;
  }

  rcp<BindGroup> makeBindGroup(const BindGroupDesc& desc) override
  {
    for (uint32_t i = 0; i < desc.textureCount; ++i)
    {
      // The target is rewrapped every frame and may not be sampleable.
      auto* d = rive::lite_rtti_cast<DeferredTextureView*>(
          desc.textures[i].view);
      if (d != nullptr && (d->hostTarget || d->outputSlot >= 0))
      {
        setLastError("GPUBindGroup.new: the target view cannot be "
                     "sampled");
        return nullptr;
      }
    }
    // Replay cannot reach the script, so the range check runs here, and so
    // does the refusal of a device known to bind no storage buffers.
    const StorageBinding storageBinding = m_caps.featuresKnown &&
                                                  !features().storageBuffers
                                              ? StorageBinding::refused
                                              : StorageBinding::bound;
    const StorageBinding storageTextures = m_caps.featuresKnown &&
                                                   !features().storageTextures
                                               ? StorageBinding::refused
                                               : StorageBinding::bound;
    if (std::string err; !validateBindGroupDesc(
            desc,
            &err,
            storageBinding,
            storageTextures,
            !m_caps.featuresKnown || features().float32Filterable,
            m_caps.featuresKnown ? features().maxUniformBufferSize
                                 : UINT32_MAX))
    {
      setLastError("GPUBindGroup.new: %s", err.c_str());
      return nullptr;
    }
    std::vector<ResourceHandle> ubos(desc.uboCount), texs(desc.textureCount),
        samps(desc.samplerCount), storage(desc.storageBufferCount);
    for (uint32_t i = 0; i < desc.uboCount; ++i)
    {
      ubos[i] = handleFor(desc.ubos[i].buffer);
    }
    for (uint32_t i = 0; i < desc.textureCount; ++i)
    {
      texs[i] = handleFor(desc.textures[i].view);
    }
    for (uint32_t i = 0; i < desc.samplerCount; ++i)
    {
      samps[i] = handleFor(desc.samplers[i].sampler);
    }
    for (uint32_t i = 0; i < desc.storageBufferCount; ++i)
    {
      storage[i] = handleFor(desc.storageBuffers[i].buffer);
    }
    auto a = m_ids.alloc();
    recordMakeBindGroup(
        m_render,
        a.id,
        a.generation,
        desc,
        handleFor(desc.layout),
        Span<const ResourceHandle>(ubos.data(), ubos.size()),
        Span<const ResourceHandle>(texs.data(), texs.size()),
        Span<const ResourceHandle>(samps.data(), samps.size()),
        Span<const ResourceHandle>(storage.data(), storage.size()));
    auto group = make_rcp<DeferredBindGroup>(
        a.id,
        a.generation,
        &m_render,
        &m_ids,
        desc);
    if (CreationObserver* observer = creationObserver())
      observer->onBindGroup(group.get(), desc);
    return group;
  }

  std::unique_ptr<RenderPass> beginRenderPass(
      const RenderPassDesc& desc,
      std::string* /*outError*/ = nullptr) override
  {
    bool drawsTarget = false;
    std::vector<uint32_t> drawnOutputs;
    // Color attachments that are an output, with the slot each one names.
    std::vector<std::pair<uint32_t, uint32_t>> outputColors;
    std::vector<rcp<RenderImage>> writes;
    for (uint32_t i = 0; i < desc.colorCount; ++i)
    {
      const ColorAttachment& c = desc.colorAttachments[i];
      for (TextureView* view : {c.view, c.resolveTarget})
      {
        auto* d = rive::lite_rtti_cast<DeferredTextureView*>(view);
        if (d != nullptr && d->canvasImage != nullptr)
        {
          writes.push_back(d->canvasImage);
        }
        if (d != nullptr && d->outputSlot >= 0)
        {
          const Output* found = outputOf(d);
          if (found == nullptr || d != found->color.view.get())
          {
            setLastError("beginRenderPass: stale output view");
            return nullptr;
          }
          const Output& output = *found;
          // An ordinary pass would draw the first layer and leave the rest.
          if (output.desc.color.layers > 1 &&
              desc.multiview != output.desc.color.layers)
          {
            setLastError(
                "beginRenderPass: an output with a layer for each view takes "
                "a multiview pass");
            return nullptr;
          }
          // A withdrawn output drops the pass like a hidden target.
          if (output.hidden)
          {
            return nullptr;
          }
          const uint32_t slot = static_cast<uint32_t>(d->outputSlot);
          drawnOutputs.push_back(slot);
          if (view == c.view)
          {
            outputColors.emplace_back(i, slot);
          }
          continue;
        }
        if (d == nullptr || !d->hostTarget)
        {
          continue;
        }
        // A retired target view names an image that may be gone.
        if (d != m_targetView.get())
        {
          setLastError("beginRenderPass: stale target view");
          return nullptr;
        }
        // Like a frame with no target, the pass drops without error.
        if (m_targetHidden)
        {
          return nullptr;
        }
        drawsTarget = true;
      }
    }
    Output* depthOutput = nullptr;
    if (auto* d = rive::lite_rtti_cast<DeferredTextureView*>(
            desc.depthStencil.view);
        d != nullptr && d->outputSlot >= 0)
    {
      depthOutput = outputOf(d);
      if (depthOutput == nullptr || d != depthOutput->depth.view.get())
      {
        setLastError("beginRenderPass: stale output depth view");
        return nullptr;
      }
      if (depthOutput->desc.color.layers > 1 &&
          desc.multiview != depthOutput->desc.color.layers)
      {
        setLastError(
            "beginRenderPass: an output with a layer for each view takes "
            "a multiview pass");
        return nullptr;
      }
      if (depthOutput->hidden)
      {
        return nullptr;
      }
    }
    if (drawsTarget && !m_targetWrapped)
    {
      // The host may hand over a different image every frame.
      recordWrapTargetView();
    }
    // Scripts sharing an output know nothing of each other, so the host
    // owns its clear: the frame's first pass clears it and the rest keep it.
    RenderPassDesc hostCleared;
    const RenderPassDesc* recorded = &desc;
    if (!outputColors.empty() || depthOutput != nullptr)
    {
      hostCleared = desc;
      recorded = &hostCleared;
      for (const auto& [index, slot] : outputColors)
      {
        ColorAttachment& c = hostCleared.colorAttachments[index];
        c.loadOp = m_outputs[slot].color.drawn ? LoadOp::load : LoadOp::clear;
        c.clearColor = {0, 0, 0, 0};
        // A later pass or the host's compositor reads it.
        c.storeOp = StoreOp::store;
      }
    }
    for (uint32_t slot : drawnOutputs)
    {
      wrapAndMarkDrawn(slot, false);
    }
    if (depthOutput != nullptr)
    {
      // The clear value stays the script's: only it knows which way its
      // depth runs.
      const LoadOp op = depthOutput->depth.drawn ? LoadOp::load : LoadOp::clear;
      hostCleared.depthStencil.depthLoadOp = op;
      hostCleared.depthStencil.stencilLoadOp = op;
      hostCleared.depthStencil.depthStoreOp = StoreOp::store;
      hostCleared.depthStencil.stencilStoreOp = StoreOp::store;
      wrapAndMarkDrawn(
          static_cast<uint32_t>(depthOutput - m_outputs.data()),
          true);
    }
    m_targetDrawn = m_targetDrawn || drawsTarget;
    m_segmentDeps.pinned = m_segmentDeps.pinned || drawsTarget;
    m_segmentDeps.writes.insert(
        m_segmentDeps.writes.end(),
        writes.begin(),
        writes.end());
    return std::make_unique<TrackedRenderPass>(this, *recorded);
  }

  rcp<ComputePipeline> makeComputePipelineImpl(
      const ComputePipelineDesc& desc,
      std::string* /*outError*/) override
  {
    std::vector<ResourceHandle> bgls(desc.bindGroupLayoutCount);
    for (uint32_t i = 0; i < desc.bindGroupLayoutCount; ++i)
    {
      bgls[i] = handleFor(desc.bindGroupLayouts[i]);
    }
    auto a = m_ids.alloc();
    recordMakeComputePipeline(
        m_render,
        a.id,
        a.generation,
        desc,
        handleFor(desc.module),
        Span<const ResourceHandle>(bgls.data(), bgls.size()));
    auto pipeline = make_rcp<DeferredComputePipeline>(
        a.id,
        a.generation,
        &m_render,
        &m_ids,
        desc);
    if (CreationObserver* observer = creationObserver())
      observer->onComputePipeline(pipeline.get(), desc);
    return pipeline;
  }

  IndirectDrawBounds::Checked boundIndirectDraw(
      const Pass* pass,
      Buffer* args,
      uint32_t offset,
      const DrawLimits& limits) override
  {
    const IndirectDrawBounds::Checked
        checked = m_drawBounds.reserve(*this, pass, args, offset, limits);
    // Still the buffer the pass draws from, which holds its updates back.
    if (checked.buffer != nullptr)
      noteReadBuffer(pass, args);
    return checked;
  }

  IndirectDrawBounds::Clamped boundIndexedDraw(
      const Pass* pass,
      const IndexRange& indices,
      Buffer* args,
      uint32_t offset,
      const uint32_t* given,
      const DrawLimits& limits) override
  {
    const IndirectDrawBounds::Clamped checked = m_drawBounds.reserveIndexed(
        *this,
        pass,
        indices,
        args,
        offset,
        given,
        limits);
    if (checked.indices == nullptr)
      return checked;
    noteReadBuffer(pass, indices.buffer);
    if (args != nullptr)
      noteReadBuffer(pass, args);
    return checked;
  }

  ResourceHandle recordedHandle(Buffer* buffer) override
  {
    return recordsHere(buffer) ? handleFor(buffer) : kInvalidHandle;
  }

  std::unique_ptr<ComputePass> beginComputePass(
      const ComputePassDesc& desc,
      std::string* outError = nullptr) override
  {
    // Replay cannot reach the script with the device's refusal.
    if (m_caps.featuresKnown && !features().computeShaders)
    {
      refuse("beginComputePass", kNoCompute, outError);
      return nullptr;
    }
    return std::make_unique<TrackedComputePass>(this, desc);
  }

  bool copyTextureImpl(
      const TextureCopySide& source,
      const TextureCopySide& destination,
      const TextureCopySize& size,
      std::string* outError) override
  {
    // A view's stand in for a canvas or a target names no texture of ours.
    for (Texture* texture : {source.texture, destination.texture})
    {
      auto* recorded = rive::lite_rtti_cast<DeferredTexture*>(texture);
      if (recorded != nullptr && !recorded->recordsInto(&m_render))
      {
        *outError = "GPUTexture.copyTo: only a texture made here can be "
                    "copied";
        return false;
      }
    }
    const ResourceHandle from = handleFor(source.texture);
    const ResourceHandle to = handleFor(destination.texture);
    const size_t begin = m_render.commandBytes().size();
    recordCopyTexture(m_render, from, to, source, destination, size);
    hoistAheadOfOpenPass(m_render, begin, from, to);
    return true;
  }

  bool copyTextureToBufferImpl(
      const TextureCopySide& source,
      const TextureCopySize& size,
      Buffer* destination,
      const TextureBufferLayout& layout,
      std::string* outError) override
  {
    // A view's stand in for a canvas or a target names no texture of ours.
    auto* recorded = rive::lite_rtti_cast<DeferredTexture*>(source.texture);
    if ((recorded != nullptr && !recorded->recordsInto(&m_render)) ||
        !recordsHere(destination))
    {
      *outError = "GPUTexture.copyToBuffer: only a texture and a buffer made "
                  "here can be copied";
      return false;
    }
    const ResourceHandle from = handleFor(source.texture);
    const ResourceHandle to = handleFor(destination);
    const size_t begin = m_render.commandBytes().size();
    recordCopyTextureToBuffer(m_render, from, to, source, size, layout);
    hoistAheadOfOpenPass(m_render, begin, from, kInvalidHandle, to);
    return true;
  }

  bool copyBufferImpl(
      Buffer* source,
      uint32_t sourceOffset,
      Buffer* destination,
      uint32_t destinationOffset,
      uint32_t size,
      std::string* outError) override
  {
    if (!recordsHere(source) || !recordsHere(destination))
    {
      *outError = "GPUBuffer.copyTo: only a buffer made here can be copied";
      return false;
    }
    const ResourceHandle from = handleFor(source);
    const ResourceHandle to = handleFor(destination);
    const size_t begin = m_render.commandBytes().size();
    recordCopyBuffer(m_render, from, sourceOffset, to, destinationOffset, size);
    hoistBuffersAheadOfOpenPass(m_render, begin, from, to);
    return true;
  }

  bool readBufferImpl(
      Buffer* buffer,
      uint32_t offset,
      uint32_t size,
      const rcp<BufferRead>& read,
      std::string* outError) override
  {
    if (!recordsHere(buffer))
    {
      *outError = "GPUBuffer.read: only a buffer made here can be read";
      return false;
    }
    const ResourceHandle handle = handleFor(buffer);
    const rcp<BufferReadTicket> ticket = make_rcp<BufferReadTicket>(read);
    const size_t begin = m_render.commandBytes().size();
    recordReadBuffer(
        m_render,
        handle,
        realHandleFor(ticket.get()),
        offset,
        size);
    hoistAheadOfOpenPass(m_render, begin, handle);
    return true;
  }

  // The canvases one Ore run reads and writes. A run ends when no pass is left
  // open, so a nested pass counts toward its outer one.
  struct SegmentDeps
  {
    std::vector<rcp<RenderImage>> reads;
    std::vector<rcp<RenderImage>> writes;
    bool pinned = false;
  };
  // Told where each Ore run ends, so replay can move it ahead of the canvases
  // that sample what it wrote.
  std::function<void(size_t end, SegmentDeps&& deps)> segmentObserver;

  // The host declares its target before scripts record. A changed target
  // gets a new view, since the view carries its size and format. A host
  // that hides its target for a frame keeps the view for when it returns.
  void setTarget(const TargetDesc& desc)
  {
    m_targetHidden = desc.width == 0;
    if (!m_targetHidden && desc != m_target)
    {
      m_target = desc;
      m_targetView = nullptr;
    }
  }

  TargetDesc declaredTarget() const override
  {
    return m_targetHidden ? TargetDesc{0, 0} : m_target;
  }

  // Set before scripts init, which is when they decide on a fallback.
  void setExposesTarget(bool exposes) { m_exposesTarget = exposes; }
  bool exposesTarget() const override { return m_exposesTarget; }

  rcp<TextureView> targetView() override
  {
    if (m_targetHidden)
    {
      return nullptr;
    }
    if (m_targetView == nullptr)
    {
      m_targetView = makeTargetProxy(m_target);
      m_targetView->hostTarget = true;
      // Replay fills ids in mint order, so the slot is claimed now.
      recordWrapTargetView();
    }
    return m_targetView;
  }

  // The host declares its outputs before scripts record. A slot it leaves
  // out or gives no width keeps its view for when it returns.
  void setOutputs(Span<const OutputDesc> descs)
  {
    // drawnOutputs reports a bit per slot.
    assert(descs.size() <= 32);
    descs = Span<const OutputDesc>(
        descs.data(),
        std::min<size_t>(descs.size(), 32));
    if (m_outputs.size() < descs.size())
    {
      m_outputs.resize(descs.size());
    }
    m_outputCount = static_cast<uint32_t>(descs.size());
    for (size_t i = 0; i < m_outputs.size(); ++i)
    {
      Output& output = m_outputs[i];
      output.hidden = i >= descs.size() || descs[i].color.width == 0;
      if (!output.hidden && descs[i] != output.desc)
      {
        output.desc = descs[i];
        // A new image, so its first pass clears again.
        output.color = {};
        output.depth = {};
      }
    }
  }

  uint32_t outputCount() const override { return m_outputCount; }

  rcp<TextureView> outputView(uint32_t slot) override
  {
    if (slot >= m_outputs.size() || m_outputs[slot].hidden)
    {
      return nullptr;
    }
    return outputProxy(slot, false);
  }

  rcp<TextureView> outputDepthView(uint32_t slot) override
  {
    if (slot >= m_outputs.size() || m_outputs[slot].hidden ||
        !m_outputs[slot].desc.hasDepth)
    {
      return nullptr;
    }
    return outputProxy(slot, true);
  }

  bool outputDrawn(uint32_t slot) const
  {
    return slot < m_outputs.size() && m_outputs[slot].color.drawn;
  }
  // A bit per slot a pass drew into this frame, so a host knows which
  // outputs it is left to clear.
  uint32_t drawnOutputs() const
  {
    uint32_t drawn = 0;
    for (size_t i = 0; i < m_outputs.size(); ++i)
    {
      drawn |= static_cast<uint32_t>(m_outputs[i].color.drawn) << i;
    }
    return drawn;
  }

  // Script GPU work drew into the target this frame, so Rive's frame must
  // load it rather than clear it.
  bool targetDrawn() const { return m_targetDrawn; }
  // The packed size scripts drew the target at this frame, or 0.
  uint32_t drawnTargetSize() const
  {
    return m_targetDrawn ? packTargetSize(m_target.width, m_target.height) : 0;
  }

  // Maps a canvas to its shared canvas id for replay. Set by the
  // DeferredSession; when set wrapCanvasTexture never touches the device.
  std::function<uint32_t(gpu::RenderCanvas*)> canvasIdProvider;

  // Late binding for hosts whose real context outlives session creation.
  void bindReal(Context* real)
  {
    m_real = real;
    if (real != nullptr)
    {
      bindCaps(ReplayCaps::from(*real));
    }
  }

  // Descriptor form of the late bind, for hosts whose device lives on
  // another thread or process and only its capabilities travel.
  void bindCaps(const ReplayCaps& caps)
  {
    bool late = !m_caps.featuresKnown && caps.featuresKnown;
    if (late)
    {
      checkUnboundAssumptions(caps);
    }
    m_caps = caps;
    adoptCapsFeatures();
  }

  // A script must not branch on a capability this context cannot know. It
  // knows one only once a replay device's caps arrive.
  bool featuresKnown() const override { return m_caps.featuresKnown; }

  const ReplayCaps& caps() const { return m_caps; }
  const std::shared_ptr<PendingBuilds>& pendingBuilds() const
  {
    return m_pendingBuilds;
  }
  const std::shared_ptr<ReplayFailures>& replayFailures() const
  {
    return m_replayFailures;
  }

  // Who hears what replay could not do, in place of stderr. Called on the
  // recording thread, from reportReplayFailures. Set before the first replay.
  void onReplayFailure(std::function<void(const std::string&)> handler)
  {
    assert(handler != nullptr);
    m_onReplayFailure = std::move(handler);
    m_replayFailures->listen();
  }

  // Recording thread. Every frame's reset calls it; a host that records no
  // further frame calls it once replay is done.
  void reportReplayFailures()
  {
    for (const std::string& failure : m_replayFailures->take())
    {
      m_onReplayFailure(failure);
    }
  }

  bool isRecording() const override { return true; }

  // Maps a canvas backed image to its shared canvas id. Set by the owning
  // session, null on sessionless GMs.
  rive::cmd::ForeignImageRegistry* canvasRegistry = nullptr;

  // Proxy view a reserved canvas returns at record time. The proxy format
  // must match the real backing or checkPipelineCompat rejects every
  // pipeline bound against it, and RenderPassRecording::setPipeline drops
  // the command rather than appending it. Unbound there is nothing to ask,
  // so the base class default stands and checkUnboundAssumptions fires if a
  // late bound backend turns out to override it.
  static constexpr TextureFormat
      kUnboundCanvasFormat = TextureFormat::rgba8unorm;
  rcp<TextureView> makeReservedCanvasView(
      ResourceHandle id,
      uint32_t generation,
      uint32_t width,
      uint32_t height,
      RenderImage* image = nullptr)
  {
    rcp<DeferredTextureView> view = makeProxyView(
        id,
        generation,
        width,
        height,
        m_caps.canvasTargetFormat,
        1);
    view->canvasImage = ref_rcp(image);
    return view;
  }
  rcp<DeferredTextureView> makeProxyView(
      ResourceHandle id,
      uint32_t generation,
      uint32_t width,
      uint32_t height,
      TextureFormat format,
      uint32_t sampleCount,
      uint32_t layers = 1)
  {
    TextureDesc texDesc{};
    texDesc.width = width;
    texDesc.height = height;
    texDesc.depthOrArrayLayers = layers;
    texDesc.format = format;
    texDesc.type = layers > 1 ? TextureType::array2D : TextureType::texture2D;
    texDesc.renderTarget = true;
    texDesc.numMipmaps = 1;
    texDesc.sampleCount = sampleCount;
    auto proxyTex = make_rcp<DeferredTexture>(
        0u,
        0u,
        nullptr,
        nullptr,
        nullptr,
        texDesc);
    TextureViewDesc viewDesc{};
    viewDesc.texture = proxyTex.get();
    viewDesc.dimension = layers > 1 ? TextureViewDimension::array2D
                                    : TextureViewDimension::texture2D;
    viewDesc.baseMipLevel = 0;
    viewDesc.mipCount = 1;
    viewDesc.baseLayer = 0;
    viewDesc.layerCount = layers;
    return make_rcp<DeferredTextureView>(
        id,
        generation,
        &m_render,
        &m_ids,
        std::move(proxyTex),
        viewDesc);
  }

  rcp<TextureView> wrapCanvasTexture(gpu::RenderCanvas* c) override
  {
    if (!canvasIdProvider)
    {
      // Sessionless GM fallback: wrap the real host canvas directly.
      assert(m_real != nullptr);
      return m_real->wrapCanvasTexture(c);
    }
    // Reserve now; the consumer wraps at replay.
    uint32_t canvasId = canvasIdProvider(c);
    auto a = m_ids.alloc();
    recordWrapCanvasView(
        m_render,
        a.id,
        a.generation,
        canvasId,
        WrapCanvasViewMode::colorView);
    return makeReservedCanvasView(
        a.id,
        a.generation,
        c->width(),
        c->height(),
        c->renderImage());
  }

  // Same reserve as wrapCanvasTexture but tagged sampleView so the consumer
  // does the backend sampling wrap at replay. Routed through
  // canvasIdProvider, which both mints the id and registers the canvas for
  // this frame — minting alone would leave a canvas sampled in a frame it
  // was never opened in unresolvable, and the wrap never re-records.
  rcp<TextureView> recordWrapCanvasImage(
      gpu::RenderCanvas* canvas,
      uint32_t width,
      uint32_t height) override
  {
    if (!canvasIdProvider)
    {
      // Sessionless GM fallback: wrap the real host canvas directly.
      assert(m_real != nullptr);
      return m_real->wrapCanvasSampleView(canvas);
    }
    uint32_t canvasId = canvasIdProvider(canvas);
    auto a = m_ids.alloc();
    recordWrapCanvasView(
        m_render,
        a.id,
        a.generation,
        canvasId,
        WrapCanvasViewMode::sampleView);
    return makeReservedCanvasView(
        a.id,
        a.generation,
        width,
        height,
        canvas->renderImage());
  }

  // What replay asks of a context for a sampleView wrap. A stream replayed
  // into a recorder, to be recorded again, must reserve here too.
  rcp<TextureView> wrapCanvasSampleView(gpu::RenderCanvas* canvas) override
  {
    return recordWrapCanvasImage(canvas, canvas->width(), canvas->height());
  }

  // A foreign image has no mint id, so the registry assigns one. The flag
  // stays on: it is what tells the consumer to resolve in the registry
  // instead of the 2D mint space, the same convention drawImage uses.
  rcp<TextureView> recordWrapForeignImageView(
      RenderImage* image,
      uint32_t width,
      uint32_t height) override
  {
    assert(canvasRegistry != nullptr);
    uint32_t imageId = canvasRegistry->imageDrawId(image);
    auto a = m_ids.alloc();
    recordWrapCanvasView(
        m_render,
        a.id,
        a.generation,
        imageId,
        WrapCanvasViewMode::imageView);
    return makeReservedCanvasView(a.id, a.generation, width, height, image);
  }

  // Decoded image view: the consumer resolves the resident image and wraps
  // its texture at replay.
  rcp<TextureView> recordWrapImageView(
      uint32_t imageId,
      uint32_t width,
      uint32_t height) override
  {
    auto a = m_ids.alloc();
    recordWrapCanvasView(
        m_render,
        a.id,
        a.generation,
        imageId,
        WrapCanvasViewMode::imageView);
    return makeReservedCanvasView(a.id, a.generation, width, height);
  }
  rcp<TextureView> wrapRiveTexture(gpu::Texture* t, uint32_t w, uint32_t h)
      override
  {
    // Every script GPU op must be deferred. Hitting this while recording
    // means a caller wraps a texture without its own reserve path.
    fprintf(
        stderr,
        "rive deferred: TRIPWIRE wrapRiveTexture hit immediately "
        "during recording (a script GPU op is not deferred)\n");
    assert(false && "wrapRiveTexture must be deferred while recording");
    if (m_real == nullptr)
    {
      return nullptr;
    }
    return m_real->wrapRiveTexture(t, w, h);
  }
  // Selects the RSTB variant a script loads and records, so unlike features
  // there is no way to refuse: returning nothing loads no shader at all.
  // Web is the only host that binds late and web is GL, so the fallback is
  // an assumption about one host rather than a guess about any device, and
  // checkUnboundAssumptions fires if a late bind ever contradicts it.
  static constexpr ShaderTarget kUnboundShaderTarget = ShaderTarget::glsl;
  ShaderTarget shaderTarget() const override { return m_caps.shaderTarget; }

  // No GPU at record time.

  void beginFrame(const FrameDescriptor&) override {}
  void endFrame() override {}
  void waitForGPU() override {}

  // Resident table the consumer persists across frames.
  using RealTable = OreResident;

  // Creates are idempotent, so a frame can replay repeatedly without
  // recompiling. Persistent table for streaming, throwaway for single shot.
  void replayFrame(
      Context& realCtx,
      RealTable& table,
      const OreCanvasResolve& canvasAt = {})
  {
    // A host that declared caps recorded against them; a replay device
    // that disagrees executes a stream recorded for other hardware.
    assert(!m_caps.featuresKnown || m_caps.matchesReplayDevice(realCtx));
    const bool holdPasses = bindsBuildingPipeline(
        realCtx,
        table,
        m_render.commandBytes(),
        m_render.blobBytes());
    replayOreStream(
        realCtx,
        m_render,
        table,
        [this](ResourceHandle h) { return resolveReal(h); },
        canvasAt,
        {},
        holdPasses);
  }

  // Single shot replay against a throwaway table, used by goldens.
  void replay(Context& realCtx)
  {
    RealTable table;
    replayFrame(realCtx, table);
  }

  struct StreamBytes
  {
    size_t commands, blobs;
    size_t total() const { return commands + blobs; }
  };
  StreamBytes streamBytes() const
  {
    return {m_render.commandBytes().size(), m_render.blobBytes().size()};
  }

  // What this context references r by, the lookup every recorded cross
  // reference resolves through. A deferred object of ours answers for
  // itself: a live object cannot be stale about its own handle, so no
  // address the allocator recycles can ever speak for the dead object that
  // used to occupy it. Anything else is a real resource, retained by the
  // frame and addressed by a flagged index.
  ResourceHandle handleFor(Buffer* b) { return handleForAs<DeferredBuffer>(b); }
  ResourceHandle handleFor(Texture* t)
  {
    return handleForAs<DeferredTexture>(t);
  }
  ResourceHandle handleFor(TextureView* v)
  {
    return handleForAs<DeferredTextureView>(v);
  }
  ResourceHandle handleFor(Sampler* s)
  {
    return handleForAs<DeferredSampler>(s);
  }
  ResourceHandle handleFor(ShaderModule* m)
  {
    return handleForAs<DeferredShaderModule>(m);
  }
  ResourceHandle handleFor(BindGroupLayout* l)
  {
    return handleForAs<DeferredBindGroupLayout>(l);
  }
  ResourceHandle handleFor(Pipeline* p)
  {
    return handleForAs<DeferredPipeline>(p);
  }
  ResourceHandle handleFor(BindGroup* g)
  {
    return handleForAs<DeferredBindGroup>(g);
  }

  // Drain queued destroys into the stream without ending the frame. They
  // wait out an open pass, which reorders as if no handle is retaken in it.
  void drainPendingDestroys()
  {
    if (m_openPasses.empty())
    {
      m_render.drainDestroys();
    }
  }

  // The consumer keeps its resident table. Real bindings are re-captured
  // each frame, keeping the retained set bounded by what one frame binds.
  void resetFrame()
  {
    // A pass still open would append its finish into the next frame.
    finishOpenPassesFrom(0);
    reportReplayFailures();
    m_drawBounds.resetFrame();
    m_segmentDeps = {};
    m_render.reset();
    m_targetWrapped = false;
    m_targetDrawn = false;
    for (Output& output : m_outputs)
    {
      for (Output::Image* image : {&output.color, &output.depth})
      {
        image->wrapped = false;
        image->drawn = false;
      }
    }
    // Cross thread destroys drain on the recording thread, landing at the
    // new frame's stream head.
    m_render.drainDestroys();
    m_realPtrToHandle.clear();
    m_realResources.clear();
  }

  // Real bindings captured by this frame's stream, indexed by unflagged id.
  const std::vector<rcp<rive::gpu::GPUResource>>& realResources() const
  {
    return m_realResources;
  }

  const OreCommandBuffer& stream() const { return m_render; }

  // Open passes finish into this frame first; their offsets point into the
  // bytes being handed over.
  void takeStreamBytes(
      std::vector<uint8_t>& commands,
      std::vector<uint8_t>& blobs)
  {
    finishOpenPassesFrom(0);
    m_render.takeBytes(commands, blobs);
  }

private:
  // Feeds the replay scheduler what each Ore run samples.
  class TrackedRenderPass final : public RenderPassRecording
  {
  public:
    TrackedRenderPass(DeferredOreContext* owner, const RenderPassDesc& desc)
        : RenderPassRecording(owner, &owner->m_render, desc)
        , m_owner(owner)
    {}
    // The base destructor would only reach its own finish.
    ~TrackedRenderPass() override { finish(); }

    void setBindGroup(
        uint32_t groupIndex,
        BindGroup* bg,
        const uint32_t* dynamicOffsets = nullptr,
        uint32_t dynamicOffsetCount = 0) override
    {
      if (isFinished())
      {
        return;
      }
      RenderPassRecording::setBindGroup(
          groupIndex,
          bg,
          dynamicOffsets,
          dynamicOffsetCount);
      m_owner->noteGroupReads(bg, m_lastGroup);
    }

    void finish() override
    {
      if (m_finished)
      {
        return;
      }
      // The passes begun inside finish first, so the kernel runs over what
      // they wrote.
      m_owner->finishNestedPasses(this);
      m_owner->m_drawBounds.flush(*m_owner, this);
      RenderPassRecording::finish();
      m_owner->closeSegmentIfIdle();
    }

  private:
    DeferredOreContext* m_owner;
    rcp<DeferredBindGroup> m_lastGroup;
  };

  class TrackedComputePass final : public ComputePassRecording
  {
  public:
    TrackedComputePass(DeferredOreContext* owner, const ComputePassDesc& desc)
        : ComputePassRecording(owner, &owner->m_render, desc)
        , m_owner(owner)
    {}
    // The base destructor would only reach its own end.
    ~TrackedComputePass() override { finish(); }

    void setBindGroup(
        uint32_t groupIndex,
        BindGroup* bg,
        const uint32_t* dynamicOffsets = nullptr,
        uint32_t dynamicOffsetCount = 0) override
    {
      if (isFinished())
      {
        return;
      }
      ComputePassRecording::setBindGroup(
          groupIndex,
          bg,
          dynamicOffsets,
          dynamicOffsetCount);
      m_owner->noteGroupReads(bg, m_lastGroup);
    }

  protected:
    void end() override
    {
      ComputePassRecording::end();
      m_owner->closeSegmentIfIdle();
    }

  private:
    DeferredOreContext* m_owner;
    rcp<DeferredBindGroup> m_lastGroup;
  };

  // Passes often rebind one group per draw, so `last` skips the repeat.
  void noteGroupReads(BindGroup* bg, rcp<DeferredBindGroup>& last)
  {
    auto* group = rive::lite_rtti_cast<DeferredBindGroup*>(bg);
    if (group == nullptr || group == last.get())
    {
      return;
    }
    last = ref_rcp(group);
    m_segmentDeps.reads.insert(
        m_segmentDeps.reads.end(),
        group->canvasImages.begin(),
        group->canvasImages.end());
  }

  void closeSegmentIfIdle()
  {
    if (hasOpenPasses())
    {
      return;
    }
    SegmentDeps deps = std::move(m_segmentDeps);
    m_segmentDeps = {};
    if (segmentObserver)
    {
      segmentObserver(m_render.commandBytes().size(), std::move(deps));
    }
  }

  // The replay device's capabilities are the ones a recording script has to
  // see: it is the device the recorded branch will run on. Copied rather
  // than forwarded so features() stays a non-virtual field read, and the
  // copy cannot go stale because a backend measures its Features once, in
  // its Make.
  void adoptCapsFeatures()
  {
    if (m_caps.featuresKnown)
    {
      m_features = m_caps.features;
    }
  }

  // Everything answered before a late bind was answered without a device.
  // features() refused rather than guessing, but the shader target and the
  // canvas format had to answer something, and a script has already loaded
  // and recorded against both. If the caps that just arrived disagree, the
  // stream is already wrong in a way replay cannot detect: a mismatched
  // canvas format makes checkPipelineCompat drop every setPipeline, leaving
  // draws with no pipeline bound.
  void checkUnboundAssumptions(const ReplayCaps& incoming)
  {
    if (incoming.shaderTarget != m_caps.shaderTarget)
    {
      fprintf(
          stderr,
          "rive deferred: TRIPWIRE late bound backend consumes "
          "shader target %u, but recording already loaded %u\n",
          static_cast<unsigned>(incoming.shaderTarget),
          static_cast<unsigned>(m_caps.shaderTarget));
      assert(false && "late bind changed the recorded shader target");
    }
    if (incoming.canvasTargetFormat != m_caps.canvasTargetFormat)
    {
      fprintf(
          stderr,
          "rive deferred: TRIPWIRE late bound backend allocates "
          "canvases as format %u, but recording already reserved "
          "canvas views as %u\n",
          static_cast<unsigned>(incoming.canvasTargetFormat),
          static_cast<unsigned>(m_caps.canvasTargetFormat));
      assert(false && "late bind changed the recorded canvas format");
    }
  }

  void recordWrapTargetView()
  {
    recordWrapCanvasView(
        m_render,
        m_targetView->clientHandle(),
        m_targetView->generation(),
        packTargetSize(m_target.width, m_target.height),
        WrapCanvasViewMode::targetView);
    m_targetWrapped = true;
    m_segmentDeps.pinned = true;
  }

  rcp<TextureView> outputProxy(uint32_t slot, bool depth)
  {
    Output& output = m_outputs[slot];
    Output::Image& image = depth ? output.depth : output.color;
    if (image.view == nullptr)
    {
      TargetDesc desc = output.desc.color;
      if (depth)
      {
        desc.format = output.desc.depthFormat;
      }
      image.view = makeTargetProxy(desc);
      image.view->outputSlot = static_cast<int32_t>(slot);
      image.view->outputDepth = depth;
      // Replay fills ids in mint order, so the slot is claimed now.
      recordWrapOutputView(slot, depth);
    }
    return image.view;
  }

  void recordWrapOutputView(uint32_t slot, bool depth)
  {
    Output& output = m_outputs[slot];
    Output::Image& image = depth ? output.depth : output.color;
    recordWrapCanvasView(
        m_render,
        image.view->clientHandle(),
        image.view->generation(),
        packTargetSize(output.desc.color.width, output.desc.color.height),
        outputWrapMode(slot, depth));
    image.wrapped = true;
    m_segmentDeps.pinned = true;
  }

  void wrapAndMarkDrawn(uint32_t slot, bool depth)
  {
    Output::Image& image = depth ? m_outputs[slot].depth
                                 : m_outputs[slot].color;
    if (!image.wrapped)
    {
      recordWrapOutputView(slot, depth);
    }
    image.drawn = true;
  }

  rcp<DeferredTextureView> makeTargetProxy(const TargetDesc& desc)
  {
    auto a = m_ids.alloc();
    return makeProxyView(
        a.id,
        a.generation,
        desc.width,
        desc.height,
        desc.format,
        desc.sampleCount,
        desc.layers);
  }

  bool recordsHere(Buffer* buffer)
  {
    auto* recorded = rive::lite_rtti_cast<DeferredBuffer*>(buffer);
    return recorded != nullptr && recorded->recordsInto(&m_render);
  }

  // Resolves a flagged real id to its retained real object.
  rive::gpu::GPUResource* resolveReal(ResourceHandle h)
  {
    ResourceHandle i = h & kRealResourceMask;
    return i < m_realResources.size() ? m_realResources[i].get() : nullptr;
  }

  // A deferred object reports its own handle, but only if it records into
  // a stream this context writes: a reference is an index into the table
  // that stream feeds, and a foreign one would name whatever this context
  // happens to hold at that id. Those take the real path, as they did when
  // this was a map lookup that simply failed to find them.
  template <typename DeferredT, typename T> ResourceHandle handleForAs(T* r)
  {
    if (r == nullptr)
    {
      return kInvalidHandle;
    }
    if (auto* d = rive::lite_rtti_cast<DeferredT*>(r))
    {
      if (d->recordsInto(&m_render))
      {
        return d->clientHandle();
      }
    }
    return realHandleFor(r);
  }

  // An already real resource gets a flagged id and is retained so it lives
  // to replay.
  ResourceHandle realHandleFor(rive::gpu::GPUResource* r)
  {
    if (r == nullptr)
    {
      return kInvalidHandle;
    }
    auto rit = m_realPtrToHandle.find(r);
    if (rit != m_realPtrToHandle.end())
    {
      return rit->second;
    }
    // The unflagged index must fit under the flag bit.
    assert(m_realResources.size() <= kRealResourceMask);
    ResourceHandle h = kRealResourceFlag |
                       static_cast<ResourceHandle>(m_realResources.size());
    m_realResources.push_back(rive::ref_rcp(r));
    m_realPtrToHandle.emplace(r, h);
    return h;
  }

  // What the recording answers about the replay device; the only capability
  // source. m_real exists solely for the sessionless GM wrap fallback.
  ReplayCaps m_caps;
  std::shared_ptr<PendingBuilds>
      m_pendingBuilds = std::make_shared<PendingBuilds>();
  std::shared_ptr<ReplayFailures>
      m_replayFailures = std::make_shared<ReplayFailures>();
  std::function<void(const std::string&)> m_onReplayFailure;
  Context* m_real;
  OreCommandBuffer m_render; // the one ordered stream
  // Emptied by the destructor while the stream still lives.
  IndirectDrawBounds m_drawBounds;
  // Reusable id space shared by every resource type.
  rive::IdAllocator<ResourceHandle> m_ids;
  // Already real resources this frame bound, retained until replay and
  // addressed by flagged id. Cleared every resetFrame.
  PtrHandleMap m_realPtrToHandle;
  std::vector<rcp<rive::gpu::GPUResource>> m_realResources;
  TargetDesc m_target;
  rcp<DeferredTextureView> m_targetView;
  // This frame's stream already wraps the target.
  bool m_targetWrapped = false;
  bool m_targetDrawn = false;
  bool m_targetHidden = true;
  bool m_exposesTarget = true;
  struct Output
  {
    struct Image
    {
      rcp<DeferredTextureView> view;
      // This frame's stream already wraps it.
      bool wrapped = false;
      bool drawn = false;
    };
    OutputDesc desc;
    Image color;
    Image depth;
    bool hidden = true;
  };
  // Null for a view of a context that had more slots.
  Output* outputOf(const DeferredTextureView* view)
  {
    const size_t slot = static_cast<size_t>(view->outputSlot);
    return slot < m_outputs.size() ? &m_outputs[slot] : nullptr;
  }
  std::vector<Output> m_outputs;
  uint32_t m_outputCount = 0;
  SegmentDeps m_segmentDeps;
};

} // namespace rive::ore::cmd

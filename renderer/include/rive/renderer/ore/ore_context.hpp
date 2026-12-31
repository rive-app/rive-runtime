/*
 * Copyright 2025 Rive
 */

#pragma once

#include <algorithm>
#include <atomic>
#include <functional>
#include <cassert>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include "rive/refcnt.hpp"
#include "rive/renderer/render_canvas.hpp"
#include "rive/renderer/rive_render_image.hpp"
#include "rive/renderer/ore/ore_types.hpp"
#include "rive/renderer/ore/ore_buffer.hpp"
#include "rive/renderer/ore/ore_texture.hpp"
#include "rive/renderer/ore/ore_sampler.hpp"
#include "rive/renderer/ore/ore_shader_module.hpp"
#include "rive/renderer/ore/ore_pipeline.hpp"
#include "rive/renderer/ore/ore_bind_group.hpp"
#include "rive/renderer/ore/ore_render_pass.hpp"
#include "rive/renderer/ore/ore_compute_pass.hpp"
#include "rive/renderer/ore/ore_draw_bounds.hpp"
#include "rive/renderer/ore/cmd/ore_command_buffer.hpp"

namespace rive
{
class RenderImage;
}

namespace rive::gpu
{
class RenderCanvas;
class RenderTarget;
class Texture;
} // namespace rive::gpu

namespace rive::ore
{

// RSTB asset target ID. Wire format, must match editor export. 4 is unused.
enum class ShaderTarget : uint8_t
{
  wgsl = 0,
  glsl = 1,
  msl = 2,
  hlsl = 3,
  spirv = 5,
};

// That the device behind a context is gone, for whoever made things on it.
// Noted once from any thread. What records for a device follows the device's.
class DeviceLoss
{
public:
  void note(DeviceLostReason reason, std::string message)
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    noteLocked(reason, std::move(message));
  }

  // Lost once `source` is, as well as when noted itself. Null follows none.
  void follow(std::shared_ptr<DeviceLoss> source)
  {
    assert(source.get() != this);
    std::lock_guard<std::mutex> lock(m_mutex);
    // A loss of the one let go of still counts.
    latchLocked();
    m_source = std::move(source);
  }

  bool lost()
  {
    if (m_lost.load(std::memory_order_acquire))
      return true;
    std::lock_guard<std::mutex> lock(m_mutex);
    latchLocked();
    return m_lost.load(std::memory_order_relaxed);
  }
  // Once lost. The message is for a person, and empty outside tools.
  DeviceLostReason reason() const { return m_reason; }
  const std::string& message() const { return m_message; }

private:
  void latchLocked()
  {
    if (m_source != nullptr && m_source->lost())
      noteLocked(m_source->m_reason, m_source->m_message);
  }

  void noteLocked(DeviceLostReason reason, std::string message)
  {
    if (m_lost.load(std::memory_order_relaxed))
      return;
    m_reason = reason;
#ifdef WITH_RIVE_TOOLS
    m_message = std::move(message);
#endif
    m_lost.store(true, std::memory_order_release);
  }

  std::mutex m_mutex;
  std::shared_ptr<DeviceLoss> m_source;
  std::atomic<bool> m_lost{false};
  DeviceLostReason m_reason = DeviceLostReason::unknown;
  std::string m_message;
};

// Backend-agnostic Ore graphics context.
//
// Held only via std::unique_ptr<Context>. Concrete subclasses live in
// per-backend headers and own the GPU-API state and dispatch:
//
//   ore_context_metal.hpp    → ContextMetal::Make(id<MTLDevice>,
//                                                 id<MTLCommandQueue>)
//   ore_context_gl.hpp       → ContextGL::Make()
//   ore_context_d3d11.hpp    → ContextD3D11::Make(ID3D11Device*,
//                                                 ID3D11DeviceContext*)
//   ore_context_d3d12.hpp    → ContextD3D12::Make(ID3D12Device*,
//                                                 ID3D12CommandQueue*)
//   ore_context_wgpu.hpp     → ContextWGPU::Make(wgpu::Device, wgpu::Queue,
//                                                wgpu::BackendType, bool)
//   ore_context_vulkan.hpp   → ContextVulkan::Make(VkInstance, ...,
//   VmaAllocator,
//                                                  PFN_vkGetInstanceProcAddr)
//
// Backend-specific public methods (the typed external-CL beginFrame
// overloads, Vulkan render-pass cache lookup, WGPU GLES detection, etc.)
// live on the per-backend subclasses, not on this base — so this header
// pulls in no GPU-API headers and stays free of #ifdef branches.
//
// To call a backend-specific method, hold the subclass type at the call
// site (the subclass `Make` factory returns std::unique_ptr<Subclass>,
// which converts implicitly to std::unique_ptr<Context> for cross-backend
// use). Code that only needs the cross-backend API takes Context*.
class Context
{
public:
  // A pass still open has nothing left to record into, so it reads as
  // finished and its finish and destructor stay quiet.
  virtual ~Context()
  {
    for (const OpenPass& open : m_openPasses)
    {
      open.pass->m_finished = true;
      open.pass->m_context = nullptr;
    }
  }

  // Resource factories.
  virtual rcp<Buffer> makeBuffer(const BufferDesc& desc) = 0;
  virtual rcp<Texture> makeTexture(const TextureDesc& desc) = 0;
  // Checked here so scripts get the error at record time on every backend.
  rcp<TextureView> makeTextureView(TextureViewDesc desc)
  {
    std::string error;
    if (!validateTextureViewDesc(&desc, &error))
    {
      setLastError("%s", error.c_str());
      return nullptr;
    }
    return makeTextureViewImpl(desc);
  }
  virtual rcp<Sampler> makeSampler(const SamplerDesc& desc) = 0;
  virtual rcp<ShaderModule> makeShaderModule(const ShaderModuleDesc& desc) = 0;
  virtual rcp<BindGroupLayout> makeBindGroupLayout(
      const BindGroupLayoutDesc& desc) = 0;
  virtual rcp<Pipeline> makePipeline(
      const PipelineDesc& desc,
      std::string* outError = nullptr) = 0;
  virtual rcp<BindGroup> makeBindGroup(const BindGroupDesc& desc) = 0;

  virtual std::unique_ptr<RenderPass> beginRenderPass(
      const RenderPassDesc& desc,
      std::string* outError = nullptr) = 0;

  // Compute, where features().computeShaders. `desc` is checked here, so a
  // backend only builds.
  rcp<ComputePipeline> makeComputePipeline(
      const ComputePipelineDesc& desc,
      std::string* outError = nullptr)
  {
    std::string error;
    if (!validateComputePipelineDesc(this, desc, &error))
    {
      refuse("GPUComputePipeline.new", error.c_str(), outError);
      return nullptr;
    }
    return makeComputePipelineImpl(desc, outError);
  }

  virtual std::unique_ptr<ComputePass> beginComputePass(
      const ComputePassDesc& /*desc*/,
      std::string* outError = nullptr)
  {
    refuse("beginComputePass", kNoCompute, outError);
    return nullptr;
  }

  // Copies a box of texels between two texture levels as they are, where
  // features().textureCopy. Checked here, so a backend only copies. False
  // with the reason reported when it is refused.
  bool copyTextureToTexture(
      const TextureCopySide& source,
      const TextureCopySide& destination,
      const TextureCopySize& size,
      std::string* outError = nullptr)
  {
    std::string error;
    if (featuresKnown() && !features().textureCopy)
    {
      error = kNoTextureCopy;
    }
    else if (
        !validateTextureCopy(source, destination, size, &error) ||
        refusesTextureCopy(
            "GPUTexture.copyTo",
            source.texture,
            destination.texture,
            &error))
    {
    }
    else if (
        featuresKnown() && !features().textureCopyPastLevelEdge &&
        textureCopyPassesLevelEdge(source, destination, size))
    {
      error = "GPUTexture.copyTo: this backend copies compressed blocks that "
              "reach past a mip level's edge only between levels that end "
              "alike";
    }
    else if (size.empty() || copyTextureImpl(source, destination, size, &error))
    {
      return true;
    }
    return reportRefusal(error, outError);
  }

  // Copies a box of texels into a readback buffer as they are, row after
  // row, where features().textureReadback. Checked here, so a backend only
  // copies. False with the reason reported when it is refused.
  bool copyTextureToBuffer(
      const TextureCopySide& source,
      const TextureCopySize& size,
      Buffer* destination,
      const TextureBufferLayout& layout,
      std::string* outError = nullptr)
  {
    std::string error;
    if (featuresKnown() && !features().textureReadback)
    {
      error = kNoTextureReadback;
    }
    else if (
        !validateTextureToBufferCopy(
            source,
            size,
            destination,
            layout,
            &error) ||
        refusesTextureCopy(
            "GPUTexture.copyToBuffer",
            source.texture,
            nullptr,
            &error))
    {
    }
    else if (
        size.empty() ||
        copyTextureToBufferImpl(source, size, destination, layout, &error))
    {
      return true;
    }
    return reportRefusal(error, outError);
  }

  // Copies bytes from one buffer to another, where features().bufferReadback.
  // Checked here, so a backend only copies. False with the reason reported
  // when it is refused.
  bool copyBufferToBuffer(
      Buffer* source,
      uint32_t sourceOffset,
      Buffer* destination,
      uint32_t destinationOffset,
      uint32_t size,
      std::string* outError = nullptr)
  {
    std::string error;
    if (featuresKnown() && !features().bufferReadback)
    {
      error = kNoBufferReadback;
    }
    else if (
        !validateBufferCopy(
            source,
            sourceOffset,
            destination,
            destinationOffset,
            size,
            &error) ||
        refusesBufferCopy(source, destination, &error))
    {
    }
    else if (
        size == 0 || copyBufferImpl(
                         source,
                         sourceOffset,
                         destination,
                         destinationOffset,
                         size,
                         &error))
    {
      return true;
    }
    return reportRefusal(error, outError);
  }

  // Hands `read` the bytes a readback buffer holds once every copy written
  // before this has run, where features().bufferReadback. The buffer takes
  // no copy from here until the read is taken. False with the reason
  // reported when it is refused, and `read` is then left untouched.
  bool readBuffer(
      Buffer* buffer,
      uint32_t offset,
      uint32_t size,
      rcp<BufferRead> read,
      std::string* outError = nullptr)
  {
    std::string error;
    if (featuresKnown() && !features().bufferReadback)
    {
      error = kNoBufferReadback;
    }
    else if (!validateBufferRead(buffer, offset, size, &error))
    {
    }
    else if (readBufferImpl(buffer, offset, size, read, &error))
    {
      buffer->m_read = std::move(read);
      return true;
    }
    return reportRefusal(error, outError);
  }

  // The handle a recorder gave `buffer`, none anywhere else.
  virtual cmd::ResourceHandle recordedHandle(Buffer* /*buffer*/)
  {
    return cmd::kInvalidHandle;
  }

  // Where open `pass` reads arguments a shader may have written once they
  // are checked against `limits`. Only a recorder can run the check ahead of
  // the pass; any other context refuses, with the last error set.
  virtual IndirectDrawBounds::Checked boundIndirectDraw(
      const Pass* /*pass*/,
      Buffer* /*args*/,
      uint32_t /*offset*/,
      const DrawLimits& /*limits*/)
  {
    setLastError("this context cannot check arguments a shader may write");
    return {};
  }

  // As boundIndirectDraw, for a draw of indices a shader may have written
  // too. The arguments are as IndirectDrawBounds::reserveIndexed takes them.
  virtual IndirectDrawBounds::Clamped boundIndexedDraw(
      const Pass* /*pass*/,
      const IndexRange& /*indices*/,
      Buffer* /*args*/,
      uint32_t /*offset*/,
      const uint32_t* /*given*/,
      const DrawLimits& /*limits*/)
  {
    setLastError("this context cannot check indices a shader may write");
    return {};
  }

  // Receives a desc whose ranges are already checked and non-zero.
  virtual rcp<TextureView> makeTextureViewImpl(const TextureViewDesc& desc) = 0;

  // Receives a copy validateTextureCopy accepted, of at least one texel and
  // with no pass open.
  virtual bool copyTextureImpl(
      const TextureCopySide& /*source*/,
      const TextureCopySide& /*destination*/,
      const TextureCopySize& /*size*/,
      std::string* outError)
  {
    *outError = kNoTextureCopy;
    return false;
  }

  // Receives a copy validateBufferCopy accepted, of at least four bytes.
  virtual bool copyBufferImpl(
      Buffer* /*source*/,
      uint32_t /*sourceOffset*/,
      Buffer* /*destination*/,
      uint32_t /*destinationOffset*/,
      uint32_t /*size*/,
      std::string* outError)
  {
    *outError = kNoBufferReadback;
    return false;
  }

  // Receives a copy validateTextureToBufferCopy accepted, of at least one
  // texel.
  virtual bool copyTextureToBufferImpl(
      const TextureCopySide& /*source*/,
      const TextureCopySize& /*size*/,
      Buffer* /*destination*/,
      const TextureBufferLayout& /*layout*/,
      std::string* outError)
  {
    *outError = kNoTextureReadback;
    return false;
  }

  // Receives a read validateBufferRead accepted, of at least four bytes.
  // Finishes or fails `read` later, on any thread.
  virtual bool readBufferImpl(
      Buffer* /*buffer*/,
      uint32_t /*offset*/,
      uint32_t /*size*/,
      const rcp<BufferRead>& /*read*/,
      std::string* outError)
  {
    *outError = kNoBufferReadback;
    return false;
  }

  // Receives a desc validateComputePipelineDesc accepted.
  virtual rcp<ComputePipeline> makeComputePipelineImpl(
      const ComputePipelineDesc& /*desc*/,
      std::string* outError)
  {
    refuse("GPUComputePipeline.new", kNoCompute, outError);
    return nullptr;
  }

  struct FrameDescriptor
  {
    // Because ore is currently imidiate mode, the command buffer must be
    // passed in on begin frame instead of end frame.
    void* externalCommandBuffer = nullptr;
    uint64_t safeFrameNumber;
    uint64_t currentFrameNumber;
  };

  virtual void beginFrame(const FrameDescriptor&) = 0;
  virtual void endFrame() = 0;

  // A host calls this once every frame encoded so far has been submitted,
  // as a frame with no Ore content opens no Ore frame to learn it from.
  virtual void earlierFramesSubmitted() {}

  // Block until the most recent endFrame() submission completes on the
  // GPU. Call this before destroying Ore resources (textures, views,
  // pipelines) that were used in the current frame. Not needed if
  // resources stay alive until the next beginFrame(), which waits
  // automatically.
  virtual void waitForGPU() = 0;

  virtual rcp<TextureView> wrapCanvasTexture(gpu::RenderCanvas* canvas) = 0;

  // Whether a copy of that layer stays inside both images.
  static bool layerFitsCanvas(
      const Texture* source,
      uint32_t layer,
      gpu::RenderCanvas* canvas)
  {
    return source != nullptr && canvas->renderTarget() != nullptr &&
           layer < source->arrayLayers() && source->sampleCount() == 1 &&
           source->width() <= canvas->width() &&
           source->height() <= canvas->height();
  }

  // Copies one layer of an array texture made here over a canvas of its
  // size, for a host that shows a multiview image an eye at a time.
  virtual bool copyLayerToCanvas(
      Texture* /*source*/,
      uint32_t /*layer*/,
      gpu::RenderCanvas* /*canvas*/)
  {
    return false;
  }

  // What a script sees of the host's render target; it builds its
  // pipelines against these. Zero width means no target is exposed.
  struct TargetDesc
  {
    uint32_t width = 0;
    uint32_t height = 0;
    TextureFormat format = TextureFormat::rgba8unorm;
    uint32_t sampleCount = 1;
    // More than one makes it a 2D array, for a multiview pass.
    uint32_t layers = 1;

    bool operator==(const TargetDesc& o) const
    {
      return width == o.width && height == o.height && format == o.format &&
             sampleCount == o.sampleCount && layers == o.layers;
    }
    bool operator!=(const TargetDesc& o) const { return !(*this == o); }

    // The single sampled 8 bit target a window host exposes.
    static TargetDesc color8(uint32_t width, uint32_t height, bool bgra)
    {
      return {
          width,
          height,
          bgra ? TextureFormat::bgra8unorm : TextureFormat::rgba8unorm,
          1};
    }
  };

  // Backends that cannot render into a host's own render target return
  // null, which drops the passes into it.
  virtual rcp<TextureView> wrapRenderTarget(gpu::RenderTarget*)
  {
    return nullptr;
  }

  // The host render target scripts draw into under Rive's content. Only the
  // recording context hands one out, wrapped again each frame at replay.
  virtual rcp<TextureView> targetView() { return nullptr; }

  // A numbered image the host hands scripts to draw into beside its target,
  // such as one eye, with a depth image of the same size where it has one.
  struct OutputDesc
  {
    TargetDesc color;
    bool hasDepth = false;
    TextureFormat depthFormat = TextureFormat::depth24plusStencil8;

    bool operator==(const OutputDesc& o) const
    {
      return color == o.color && hasDepth == o.hasDepth &&
             (!hasDepth || depthFormat == o.depthFormat);
    }
    bool operator!=(const OutputDesc& o) const { return !(*this == o); }
  };

  // Null past outputCount and for the depth of an output with none. Only the
  // recording context hands these out.
  virtual rcp<TextureView> outputView(uint32_t /*slot*/) { return nullptr; }
  virtual rcp<TextureView> outputDepthView(uint32_t /*slot*/)
  {
    return nullptr;
  }
  virtual uint32_t outputCount() const { return 0; }

  // False where the host can never expose its target, so scripts get nil
  // and keep a gpuCanvas instead.
  virtual bool exposesTarget() const { return false; }

  // The target a recording context was told of, zero wide while it is
  // hidden: what a second recorder that draws into this one's frame tells
  // its own scripts.
  virtual TargetDesc declaredTarget() const { return {0, 0}; }

  // Set by the host around each Ore frame it replays.
  void setRenderTarget(gpu::RenderTarget* target) { m_renderTarget = target; }
  gpu::RenderTarget* renderTarget() const { return m_renderTarget; }

  // Color format makeRenderCanvas allocates. A backend that allocates
  // anything other than rgba8 must override or canvas draws fail the
  // pipeline compat check at replay.
  //
  // An override also has to reach the recorder before any pass records
  // against a canvas, which a host that binds its real context late cannot
  // do. DeferredOreContext tripwires on a late bind whose override
  // disagrees with the default it already recorded.
  virtual TextureFormat canvasTargetFormat() const
  {
    return TextureFormat::rgba8unorm;
  }

  // True only for the deferred recording context. Callers that would touch
  // the driver immediately take a recording path instead.
  virtual bool isRecording() const { return false; }

  // Recording form of Image:view on a canvas backed image. Only the
  // deferred context implements this, gated by isRecording.
  virtual rcp<TextureView> recordWrapCanvasImage(
      gpu::RenderCanvas* /*canvas*/,
      uint32_t /*width*/,
      uint32_t /*height*/)
  {
    return nullptr;
  }

  // Recording form of Image:view on a decoded image. Only the deferred
  // context implements this.
  virtual rcp<TextureView> recordWrapImageView(
      uint32_t /*imageId*/,
      uint32_t /*width*/,
      uint32_t /*height*/)
  {
    return nullptr;
  }

  // Recording form of Image:view on a foreign image — one this recorder did
  // not create, such as a file asset decoded through the immediate factory.
  // It has no mint id, so the registry assigns one and the consumer resolves
  // it there at replay. Only the deferred context implements this.
  virtual rcp<TextureView> recordWrapForeignImageView(
      RenderImage* /*image*/,
      uint32_t /*width*/,
      uint32_t /*height*/)
  {
    return nullptr;
  }

  // Sampling wrap of a 2D canvas for Image:view.
  virtual rcp<TextureView> wrapCanvasSampleView(gpu::RenderCanvas* canvas)
  {
    auto* image = canvas->renderImage();
    return wrapRiveTexture(
        image->getTexture(),
        canvas->width(),
        canvas->height());
  }

  virtual rcp<TextureView> wrapRiveTexture(
      gpu::Texture* gpuTex,
      uint32_t width,
      uint32_t height) = 0;

  // Which RSTB shader variant this backend consumes.
  virtual ShaderTarget shaderTarget() const = 0;

  // Whether makeShaderModule accepts RSTB bytes that belong to no file asset,
  // such as the shaders the runtime embeds for its own passes.
  virtual bool runsEmbeddedShaders() const { return true; }

  // Whether features() describes a device that will actually run the work.
  // Only a recording context with no replay device bound yet answers false:
  // its m_features still holds Features' own initializers, which read as a
  // real low end device and are indistinguishable from one. A caller that
  // would branch on a capability must ask this first, because a recorded
  // branch replays on the device it guessed wrong about.
  virtual bool featuresKnown() const { return true; }

  // Whether makes with deferBuildCheck can return before the driver is done.
  virtual bool defersBuildChecks() const { return false; }

  // No status read waits for the driver, so replay holds a frame whose passes
  // bind a pipeline still building instead.
  virtual bool neverWaitsOnBuilds() const { return false; }

  // Deletes what died mid-build once its build has finished.
  virtual void reapParkedBuilds() {}
  virtual bool hasParkedBuilds() const { return false; }

  // Settles a deferBuildCheck pipeline, blocking on the driver if wait and
  // the context may wait.
  virtual BuildStatus pipelineStatus(
      Pipeline* /*pipeline*/,
      bool /*wait*/,
      std::string* /*outError*/)
  {
    return BuildStatus::ready;
  }

  // ------------------------------------------------------------------------
  // Cross-cutting state and accessors. Non-virtual; live on this base
  // because they are uniform across backends.
  // ------------------------------------------------------------------------

  // Only meaningful when featuresKnown().
  const Features& features() const { return m_features; }

  // When on, the render pass entry point records and replays instead of
  // issuing immediately. Seeded from the RIVE_ORE_DEFER env var.
  bool deferredRecording() const { return m_deferredRecording; }
  void setDeferredRecording(bool deferred) { m_deferredRecording = deferred; }

  // Per pass GPU timing, off by default and free while off. Seeded from the
  // RIVE_ORE_GPU_PROFILE env var. WebGPU and WebGL do not measure, nor does
  // a GL with no timer queries, so those never publish rows.
  bool gpuProfiling() const
  {
    return m_gpuProfiling.load(std::memory_order_relaxed);
  }
  void setGpuProfiling(bool on)
  {
    m_gpuProfiling.store(on, std::memory_order_relaxed);
  }

  struct GpuPassTiming
  {
    std::string label;
    double milliseconds;
  };
  // Hears each measured frame's passes in place of the printed report, with
  // the tag the frame began under. Runs where the backend resolves them, a
  // frame or more after the passes ran. Set before profiling is turned on.
  using GpuPassTimingSink = std::function<
      void(uint64_t tag, const std::vector<GpuPassTiming>&)>;
  void setGpuPassTimingSink(GpuPassTimingSink sink)
  {
    m_gpuPassTimingSink = std::move(sink);
  }
  // Names the frames begun from here on, so a sink can tell them apart.
  void setGpuProfileTag(uint64_t tag)
  {
    m_gpuProfileTag.store(tag, std::memory_order_relaxed);
  }
  // Waits on the GPU for the measured frames and publishes them. The host
  // has to have submitted them all by now.
  virtual void flushGpuPassTimings() {}

  // True when the backend replays the accumulated pendingFrame at endFrame.
  // False falls back to per pass inline replay, which is byte identical.
  virtual bool usesDeferredFrameReplay() const { return false; }

  // Per frame stream deferred passes record into; the backend drains it at
  // endFrame.
  cmd::OreCommandBuffer& pendingFrame() { return m_pendingFrame; }

  // Recorded passes begun and not finished, outermost first. A nested pass
  // finishes on its own and moves ahead of the pass around it on its stream.
  struct OpenPass
  {
    uint64_t token; // lets a script call reclaim only what it began
    Pass* pass;
    cmd::OreCommandBuffer* stream;
    size_t beginOffset;
    // The GPU owned buffers it uses, held from an update until it finishes.
    std::vector<rcp<Buffer>> storage;
    // The textures it draws to or binds, which no copy can touch meanwhile.
    std::vector<rcp<Texture>> textures;
    // The recorded buffers updated in it, each update between the draws it
    // was made between.
    std::vector<cmd::ResourceHandle> updated;
    // Those it reads, and those a pass that ran ahead from inside it read or
    // updated.
    std::vector<cmd::ResourceHandle> reads;

    bool binds(const Buffer* buffer) const
    {
      for (const rcp<Buffer>& bound : storage)
      {
        if (bound.get() == buffer)
        {
          return true;
        }
      }
      return false;
    }

    bool uses(const Texture* texture) const
    {
      for (const rcp<Texture>& used : textures)
      {
        if (used.get() == texture)
        {
          return true;
        }
      }
      return false;
    }
  };
  // Tokens start at 1, so 0 reclaims every pass.
  uint64_t nextPassToken() const { return m_nextPassToken; }
  bool hasOpenPasses() const { return !m_openPasses.empty(); }

  // Call before the pass appends its begin.
  void beginOpenPass(Pass* pass, cmd::OreCommandBuffer& stream)
  {
    m_openPasses.push_back(
        {m_nextPassToken++,
         pass,
         &stream,
         stream.commandBytes().size(),
         {},
         {},
         {},
         {}});
  }

  // Call when open `pass` draws to or binds `texture`.
  void noteUsedTexture(const Pass* pass, const Texture* texture)
  {
    for (size_t i = m_openPasses.size(); i-- > 0 && texture != nullptr;)
    {
      OpenPass& open = m_openPasses[i];
      if (open.pass != pass)
      {
        continue;
      }
      if (!open.uses(texture))
        open.textures.push_back(ref_rcp(const_cast<Texture*>(texture)));
      return;
    }
  }
  void noteUsedTexture(const Pass* pass, TextureView* view)
  {
    if (view != nullptr)
      noteUsedTexture(pass, view->texture());
  }

  void noteUsedBuffer(OpenPass& open, Buffer* buffer)
  {
    if (!buffer->gpuOwned())
    {
      const cmd::ResourceHandle handle = recordedHandle(buffer);
      if (handle != cmd::kInvalidHandle)
        noteHandle(open.reads, handle);
    }
    else if (!open.binds(buffer))
    {
      open.storage.push_back(ref_rcp(buffer));
    }
  }

  // Call when open `pass` binds `group`.
  void noteBoundStorage(const Pass* pass, const BindGroup* group)
  {
    for (size_t i = m_openPasses.size(); i-- > 0;)
    {
      OpenPass& open = m_openPasses[i];
      if (open.pass != pass)
      {
        continue;
      }
      for (const rcp<Buffer>& buffer : group->m_retainedBuffers)
      {
        noteUsedBuffer(open, buffer.get());
      }
      for (const rcp<TextureView>& view : group->m_retainedViews)
      {
        noteUsedTexture(pass, view.get());
      }
      return;
    }
  }

  static void noteHandle(
      std::vector<cmd::ResourceHandle>& handles,
      cmd::ResourceHandle handle)
  {
    if (std::find(handles.begin(), handles.end(), handle) == handles.end())
      handles.push_back(handle);
  }

  // Call when `stream` records an update of a buffer only updates write.
  void noteBufferUpdate(
      const cmd::OreCommandBuffer& stream,
      cmd::ResourceHandle handle)
  {
    for (size_t i = m_openPasses.size(); i-- > 0;)
    {
      if (m_openPasses[i].stream == &stream)
      {
        noteHandle(m_openPasses[i].updated, handle);
        return;
      }
    }
  }

  // Call when open `pass` draws with arguments, vertices or indices from
  // `buffer`.
  void noteReadBuffer(const Pass* pass, Buffer* buffer)
  {
    for (size_t i = m_openPasses.size(); i-- > 0;)
    {
      if (m_openPasses[i].pass == pass)
      {
        noteUsedBuffer(m_openPasses[i], buffer);
        return;
      }
    }
  }

  // No pass can take a storage copy inside: moves the one `stream` recorded
  // at `offset`, of buffer `handle`, ahead of the innermost pass open there.
  void hoistAheadOfOpenPass(
      cmd::OreCommandBuffer& stream,
      size_t offset,
      cmd::ResourceHandle handle)
  {
    hoistBuffersAheadOfOpenPass(stream, offset, handle, cmd::kInvalidHandle);
  }

  // The same for a command that names two buffers, or one and no `other`.
  void hoistBuffersAheadOfOpenPass(
      cmd::OreCommandBuffer& stream,
      size_t offset,
      cmd::ResourceHandle handle,
      cmd::ResourceHandle other)
  {
    for (size_t i = m_openPasses.size(); i-- > 0;)
    {
      OpenPass& open = m_openPasses[i];
      if (open.stream != &stream)
      {
        continue;
      }
      // With a buffer made inside the pass, the copy takes what a nested
      // pass would: every command there but the pass's own, in order. The
      // passes around take the copy ahead as this one finishes.
      const bool
          madeInside = stream.makesBuffer(open.beginOffset, offset, handle) ||
                       (other != cmd::kInvalidHandle &&
                        stream.makesBuffer(open.beginOffset, offset, other));
      open.beginOffset = madeInside ? stream.hoistNestedPass(
                                          open.beginOffset,
                                          offset,
                                          open.updated)
                                    : open.beginOffset + stream.moveTailAhead(
                                                             open.beginOffset,
                                                             offset);
      return;
    }
  }

  // A pass takes no copy inside either, nor an upload, which runs in call
  // order: moves what `stream` recorded at `offset` ahead of the innermost
  // pass open there, with the makes of the two textures recorded since that
  // pass began.
  // A copy into `buffer` made inside that pass takes what a nested pass
  // would, as a storage copy does.
  void hoistAheadOfOpenPass(
      cmd::OreCommandBuffer& stream,
      size_t offset,
      cmd::ResourceHandle first,
      cmd::ResourceHandle second,
      cmd::ResourceHandle buffer = cmd::kInvalidHandle)
  {
    for (size_t i = m_openPasses.size(); i-- > 0;)
    {
      OpenPass& open = m_openPasses[i];
      if (open.stream == &stream)
      {
        const bool nested = buffer != cmd::kInvalidHandle &&
                            stream.makesBuffer(
                                open.beginOffset,
                                offset,
                                buffer);
        open.beginOffset = nested ? stream.hoistNestedPass(
                                        open.beginOffset,
                                        offset,
                                        open.updated)
                                  : stream.hoistWithTextures(
                                        open.beginOffset,
                                        offset,
                                        first,
                                        second);
        return;
      }
    }
  }

  // Innermost first, before the caller records its own finish. With
  // `stream`, from the first one inside `pass` that records there, since a
  // command would land in its range.
  void finishNestedPasses(
      Pass* pass,
      const cmd::OreCommandBuffer* stream = nullptr)
  {
    size_t first = m_openPasses.size();
    for (size_t i = m_openPasses.size();
         i-- > 0 && m_openPasses[i].pass != pass;)
    {
      if (stream == nullptr || m_openPasses[i].stream == stream)
      {
        first = i;
      }
    }
    while (m_openPasses.size() > first)
    {
      finishInnermostPass();
    }
  }

  // Call after the pass appended its finish.
  void finishOpenPass(Pass* pass)
  {
    for (size_t i = m_openPasses.size(); i-- > 0;)
    {
      if (m_openPasses[i].pass != pass)
      {
        continue;
      }
      OpenPass entry = m_openPasses[i];
      m_openPasses.erase(m_openPasses.begin() + i);
      // The pass around it on its stream, past any on other streams.
      for (size_t j = i; j-- > 0;)
      {
        OpenPass& outer = m_openPasses[j];
        if (outer.stream == entry.stream)
        {
          // Its own updates of a buffer follow the earlier ones.
          for (cmd::ResourceHandle written : entry.updated)
            noteHandle(entry.reads, written);
          outer.beginOffset = entry.stream->hoistNestedPass(
              outer.beginOffset,
              entry.beginOffset,
              outer.updated,
              entry.reads);
          for (cmd::ResourceHandle read : entry.reads)
            noteHandle(outer.reads, read);
          break;
        }
      }
      return;
    }
  }

  // Innermost first. Returns how many were finished.
  size_t finishOpenPassesFrom(uint64_t token)
  {
    size_t count = 0;
    while (!m_openPasses.empty() && m_openPasses.back().token >= token)
    {
      finishInnermostPass();
      count++;
    }
    return count;
  }

  // True, with the last error set, while an open pass binds `buffer`: its
  // update runs ahead of the open passes, out of order for one that uses it.
  bool refusesStorageUpdate(const Buffer* buffer)
  {
    for (const OpenPass& open : m_openPasses)
    {
      if (open.binds(buffer))
      {
        setLastError("GPUBuffer.update: a storage buffer cannot be updated "
                     "while a pass that binds it is open");
        return true;
      }
    }
    return false;
  }

  // True, with the reason in `outError`, while an open pass uses either
  // texture: the copy runs ahead of the open passes, out of order for one
  // that draws to or reads what it copies.
  bool refusesTextureCopy(
      const char* call,
      const Texture* source,
      const Texture* destination,
      std::string* outError)
  {
    for (const OpenPass& open : m_openPasses)
    {
      if (open.uses(source) ||
          (destination != nullptr && open.uses(destination)))
      {
        *outError = std::string(call) + ": a texture cannot be copied while "
                                        "a pass that uses it is open";
        return true;
      }
    }
    return false;
  }

  // True, with the reason in `outError`, while an open pass binds either
  // buffer: the copy runs ahead of the open passes, out of order for one
  // that reads or writes what it copies.
  bool refusesBufferCopy(
      const Buffer* source,
      const Buffer* destination,
      std::string* outError)
  {
    for (const OpenPass& open : m_openPasses)
    {
      if (open.binds(source) || open.binds(destination))
      {
        *outError = "GPUBuffer.copyTo: a buffer cannot be copied while a "
                    "pass that binds it is open";
        return true;
      }
    }
    return false;
  }

  // Last validation error — set by setPipeline() / setBindGroup() when
  // format or layout checks fail. Cleared at beginFrame(). The Lua layer
  // reads this after native calls and fires luaL_error() if non-empty.
  const std::string& lastError() const { return m_lastError; }
  void clearLastError() { m_lastError.clear(); }

  // Whether the last error opens with the call it came from, as
  // "GPUBuffer.new: ", so a caller adds no name of its own.
  bool lastErrorNamesCall() const
  {
    size_t colon = m_lastError.find(": ");
    if (colon == std::string::npos || colon == 0)
      return false;
    for (size_t i = 0; i < colon; i++)
    {
      if (!isalpha((unsigned char)m_lastError[i]) && m_lastError[i] != '.')
        return false;
    }
    return true;
  }

  // Shared so a host can note a loss from the thread that finds it.
  const std::shared_ptr<DeviceLoss>& deviceLoss() const { return m_deviceLoss; }
  // Before anything holds the one it was made with.
  void adoptDeviceLoss(std::shared_ptr<DeviceLoss> loss)
  {
    m_deviceLoss = std::move(loss);
  }
  void noteDeviceLost(DeviceLostReason reason, std::string message = {})
  {
    m_deviceLoss->note(reason, std::move(message));
  }
  bool deviceLost() const { return m_deviceLoss->lost(); }

  // Counts updates that moved a buffer to a fresh backing, so a render pass
  // can tell when a group it has bound holds one.
  uint32_t bufferMoves() const { return m_bufferMoves; }
  void noteBufferMoved(Buffer* buffer)
  {
    ++buffer->m_moves;
    ++m_bufferMoves;
  }

  // Populate m_lastError with a printf-style message. Used by factory
  // methods to report construction failures to the Lua layer in lieu of
  // fprintf(stderr) / assert — which either spam the console or abort
  // the process.
  void setLastError(const char* fmt, ...)
#if defined(__GNUC__) || defined(__clang__)
      __attribute__((format(printf, 2, 3)))
#endif
  {
    // Sized to the message: shader compiler logs overflow any fixed
    // buffer, and a truncated error is what the author reads.
    va_list args;
    va_start(args, fmt);
    va_list sizing;
    va_copy(sizing, args);
    int size = vsnprintf(nullptr, 0, fmt, sizing);
    va_end(sizing);
    if (size < 0)
    {
      va_end(args);
      m_lastError = fmt;
      return;
    }
    std::vector<char> buf(static_cast<size_t>(size) + 1);
    vsnprintf(buf.data(), buf.size(), fmt, args);
    va_end(args);
    m_lastError.assign(buf.data(), static_cast<size_t>(size));
  }

  // Shared by baked id, so one bind group does not cost two descriptor
  // sets on Vulkan and D3D12. Strong refs, released with the context.
  rcp<BindGroupLayout> findInternedBindGroupLayout(uint64_t layoutId) const
  {
    auto it = m_internedLayouts.find(layoutId);
    return it == m_internedLayouts.end() ? nullptr : it->second;
  }

  void internBindGroupLayout(uint64_t layoutId, rcp<BindGroupLayout> layout)
  {
    m_internedLayouts[layoutId] = std::move(layout);
  }

  Context(const Context&) = delete;
  Context& operator=(const Context&) = delete;
  Context(Context&&) = delete;
  Context& operator=(Context&&) = delete;

protected:
  Context(rcp<rive::gpu::GPUResourceManager> manager)
      : m_manager(std::move(manager))
  {
#ifndef NO_GETENV
    m_deferredRecording = getenv("RIVE_ORE_DEFER") != nullptr;
    m_gpuProfiling.store(
        getenv("RIVE_ORE_GPU_PROFILE") != nullptr,
        std::memory_order_relaxed);
#endif
  }

  Features m_features;
  uint32_t m_bufferMoves = 0;
  // Emptied by a backend's destructor while its device still lives.
  DispatchBounds m_dispatchBounds;
  // Textures made since a pass last ran, zeroed before the next reads them.
  std::vector<rcp<Texture>> m_newTextures;
  void zeroNewTextures();
  // The same, but for what the clears of a pass fill when they reach the
  // `whole` of each attachment.
  void zeroNewTextures(const RenderPassDesc& desc, bool whole = true);
  // Only a copy's source, and what it leaves of the mips it writes.
  static void zeroForCopy(
      const TextureCopySide& source,
      const TextureCopySide* destination,
      const TextureCopySize& size);
  // Lets go of the ones nothing else holds.
  void dropUnheldNewTextures();

  static constexpr const char*
      kNoCompute = "this backend does not run compute shaders";
  static constexpr const char*
      kNoTextureCopy = "GPUTexture.copyTo: this backend does not copy "
                       "textures";
  static constexpr const char*
      kNoBufferReadback = "this backend does not copy or read back buffers";
  static constexpr const char*
      kNoTextureReadback = "GPUTexture.copyToBuffer: this backend does not "
                           "copy textures to buffers";

  // False, with `error` left as the last error and in `outError`.
  bool reportRefusal(const std::string& error, std::string* outError)
  {
    setLastError("%s", error.c_str());
    if (outError != nullptr)
      *outError = error;
    return false;
  }

  // True, with the last error set, for a buffer this device cannot make.
  bool refusesBuffer(const BufferDesc& desc)
  {
    const uint16_t usages = bufferUsages(desc);
    const uint16_t storage = bufferUsageBit(BufferUsage::storage);
    const uint16_t indirect = bufferUsageBit(BufferUsage::indirect);
    const uint16_t geometry = bufferUsageBit(BufferUsage::vertex) |
                              bufferUsageBit(BufferUsage::index);
    const char* problem = nullptr;
    // Backends make one of several usages in the form of the one named
    // first, which a vertex or index buffer's is not.
    if (desc.extraUsage != 0 &&
        ((usages & storage) == 0 ||
         (usages & ~(storage | indirect | geometry)) != 0 ||
         (bufferUsageBit(desc.usage) & geometry) != 0))
      problem = "storage usage combines only with indirect, vertex and index "
                "usage";
    // Direct3D 11 makes no smaller one, and no draw's arguments fit.
    else if ((usages & indirect) != 0 && desc.size < 16)
      problem = "an indirect buffer holds at least 16 bytes";
    else if (desc.size > kWebGpuMaxBufferSize)
      problem = "a buffer holds at most 268435456 bytes";
    else if (desc.usage == BufferUsage::readback && desc.data != nullptr)
      problem = "a readback buffer takes no data";
    else if (!featuresKnown())
      return false; // A recorder's device says so at replay.
    else if (desc.usage == BufferUsage::readback && !features().bufferReadback)
      problem = "this device reads no buffers back";
    else if ((usages & storage) != 0 && !features().storageBuffers)
      problem = "this device has no storage buffers";
    else if (
        (usages & indirect) != 0 && !features().indirectDraw &&
        !features().indirectDispatch)
      problem = "this device has no indirect draws or dispatches";
    if (problem == nullptr)
      return false;
    setLastError("GPUBuffer.new: %s", problem);
    return true;
  }

  // To the caller when it asked for the text, else the last error.
  void refuse(const char* call, const char* why, std::string* outError)
  {
    if (outError != nullptr)
      *outError = why;
    else
      setLastError("%s: %s", call, why);
  }

  // True, with the reason reported, when a pass cannot begin.
  bool refusesPass(
      const char* call,
      bool frameOpen,
      bool passOpen,
      std::string* outError)
  {
    if (frameOpen && !passOpen)
      return false;
    refuse(
        call,
        frameOpen ? "another pass is still open" : "no frame is open",
        outError);
    return true;
  }

  // Refuses a pass that names a slice this device cannot render.
  bool refusesDepthSlice(const RenderPassDesc& desc, std::string* outError);

  uint64_t gpuProfileTag() const
  {
    return m_gpuProfileTag.load(std::memory_order_relaxed);
  }

  // The pass's label, or its attachment shape when the script gave none.
  static std::string gpuPassLabel(const RenderPassDesc& desc);
  static std::string gpuPassLabel(const ComputePassDesc& desc)
  {
    return desc.label != nullptr && desc.label[0] != '\0' ? desc.label
                                                          : "compute";
  }

  // Backends hand in each resolved frame's passes here, in any order and
  // with repeated labels, with the tag the frame began under. Without a
  // sink, prints the per label average once every kGpuProfileReportFrames
  // frames.
  static constexpr uint32_t kGpuProfileReportFrames = 120;
  void publishGpuPassTimings(
      const std::vector<GpuPassTiming>& rows,
      uint64_t tag);

  // A finish that fails to unregister would loop forever, so pop it.
  void finishInnermostPass()
  {
    Pass* pass = m_openPasses.back().pass;
    pass->finish();
    if (!m_openPasses.empty() && m_openPasses.back().pass == pass)
    {
      m_openPasses.pop_back();
    }
  }

  std::vector<OpenPass> m_openPasses;
  uint64_t m_nextPassToken = 1;

  // Last validation error from setPipeline() / setBindGroup().
  std::string m_lastError;
  std::shared_ptr<DeviceLoss> m_deviceLoss = std::make_shared<DeviceLoss>();

  bool m_deferredRecording = false;

  gpu::RenderTarget* m_renderTarget = nullptr;
  // Replay reads it on a worker while the host may toggle it.
  std::atomic<bool> m_gpuProfiling{false};
  std::atomic<uint64_t> m_gpuProfileTag{0};
  GpuPassTimingSink m_gpuPassTimingSink;
  std::unordered_map<std::string, double> m_gpuProfileTotals;
  uint32_t m_gpuProfileFrames = 0;

  std::unordered_map<uint64_t, rcp<BindGroupLayout>> m_internedLayouts;

  cmd::OreCommandBuffer m_pendingFrame;

  // Back-pointer to the GPUResourceManager for GPUResource lifecycle
  // this is actually owned by the render context impl that created the given
  // ore context (WebGPU's makes its own) but its held here for convenience of
  // ore resources that need to defer cleanup until a safe frame is reached.
  rcp<rive::gpu::GPUResourceManager> m_manager;
};

// The replay device's capabilities carried as data, so a recording thread can
// answer scripts truthfully without holding the device. A host with the real
// context in hand captures it with from(); a host whose device lives on
// another thread or process ships these values across once instead.
struct ReplayCaps
{
  Features features{};
  bool featuresKnown = false;
  ShaderTarget shaderTarget = ShaderTarget::glsl;
  TextureFormat canvasTargetFormat = TextureFormat::rgba8unorm;
  bool embeddedShaders = true;
  // Replay holds frames for builds, so the session reports pending ones.
  bool neverWaitsOnBuilds = false;

  static ReplayCaps from(const Context& real)
  {
    ReplayCaps caps;
    caps.features = real.features();
    caps.featuresKnown = real.featuresKnown();
    caps.shaderTarget = real.shaderTarget();
    caps.canvasTargetFormat = real.canvasTargetFormat();
    caps.embeddedShaders = real.runsEmbeddedShaders();
    caps.neverWaitsOnBuilds = real.neverWaitsOnBuilds();
    return caps;
  }

  // Whether the device about to replay is the one this recording was
  // declared for. A stream recorded against other caps replays the wrong
  // shader variant and canvas format, wrong in ways replay cannot detect.
  bool matchesReplayDevice(const Context& real) const
  {
    return shaderTarget == real.shaderTarget() &&
           canvasTargetFormat == real.canvasTargetFormat();
  }
};

// Pipelines the content made whose builds haven't finished. The recording
// thread counts made; replay stores the rest after each frame, resolved last.
struct PendingBuilds
{
  uint32_t made = 0;
  std::atomic<uint32_t> resolved{0};
  // The last replayed frame skipped its GPU passes.
  std::atomic<bool> owed{false};
  // GL names deleted mid-build wait for a poll.
  std::atomic<bool> parked{false};

  uint32_t count() const
  {
    const uint32_t building = made - resolved.load(std::memory_order_acquire);
    return std::max(building, owed.load(std::memory_order_relaxed) ? 1u : 0u);
  }
  bool needsFrames() const
  {
    return count() > 0 || parked.load(std::memory_order_relaxed);
  }
};

// What replay could not do, for the recording thread to report.
class ReplayFailures
{
public:
  // Says the ones a session ended before its recording thread took.
  ~ReplayFailures()
  {
    for (const std::string& failure : m_waiting)
    {
      say(failure);
    }
  }

  static void say(const std::string& failure)
  {
    fprintf(stderr, "rive ore replay: %s\n", failure.c_str());
  }

  // Recording thread. Until a host listens a failure is said as it happens.
  void listen() { m_heard.store(true, std::memory_order_release); }

  // Replay thread.
  void add(std::string failure)
  {
    if (!m_heard.load(std::memory_order_acquire))
    {
      say(failure);
      return;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_waiting.size() < kMost)
    {
      m_waiting.push_back(std::move(failure));
      m_count.store(
          static_cast<uint32_t>(m_waiting.size()),
          std::memory_order_release);
    }
  }

  // Recording thread.
  std::vector<std::string> take()
  {
    std::vector<std::string> taken;
    if (m_count.load(std::memory_order_acquire) != 0)
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      taken.swap(m_waiting);
      m_count.store(0, std::memory_order_release);
    }
    return taken;
  }

private:
  // A recording thread that stopped taking leaves no more than this waiting.
  static constexpr size_t kMost = 256;
  std::mutex m_mutex;
  std::vector<std::string> m_waiting;
  std::atomic<uint32_t> m_count{0};
  std::atomic<bool> m_heard{false};
};

// ============================================================================
// RenderPass inline helpers — defined here rather than in ore_render_pass.hpp
// because they depend on Pipeline::desc() / TextureView::texture()->format(),
// which are pulled in by this header's full set of Ore includes.
// ============================================================================

inline void RenderPass::populateAttachmentMetadata(const RenderPassDesc& desc)
{
  m_multiview = desc.multiview;
  m_colorCount = desc.colorCount;
  for (uint32_t i = 0; i < desc.colorCount; ++i)
  {
    TextureView* view = desc.colorAttachments[i].view;
    if (!view || !view->texture())
      continue;
    m_colorFormats[i] = view->texture()->format();
    m_sampleCount = view->texture()->sampleCount();
  }
  if (desc.depthStencil.view && desc.depthStencil.view->texture())
  {
    m_depthFormat = desc.depthStencil.view->texture()->format();
    m_hasDepth = true;
    // If no colour attachments drove sampleCount, take it from depth.
    if (desc.colorCount == 0)
    {
      m_sampleCount = desc.depthStencil.view->texture()->sampleCount();
    }
  }
}

inline void RenderPass::storeBindGroup(
    uint32_t groupIndex,
    BindGroup* group,
    const uint32_t* offsets,
    uint32_t offsetCount)
{
  m_boundGroups[groupIndex] = ref_rcp(group);
  m_groupBufferMoves[groupIndex] = group != nullptr ? group->bufferMoves() : 0;
  const uint32_t count = std::min(offsetCount, kMaxDynamicOffsets);
  m_groupOffsetCounts[groupIndex] = count;
  std::copy_n(offsets, count, m_groupOffsets[groupIndex]);
  m_unappliedGroups |= static_cast<uint8_t>(1u << groupIndex);
}

inline void RenderPass::rebindAfterBufferMoves()
{
  if (m_context == nullptr || m_seenBufferMoves == m_context->bufferMoves())
    return;
  m_seenBufferMoves = m_context->bufferMoves();
  for (uint32_t g = 0; g < kMaxBindGroups; ++g)
  {
    const BindGroup* group = m_boundGroups[g].get();
    const uint32_t moves = group != nullptr ? group->bufferMoves() : 0;
    if (moves != m_groupBufferMoves[g])
    {
      m_groupBufferMoves[g] = moves;
      m_unappliedGroups |= static_cast<uint8_t>(1u << g);
    }
  }
}

inline uint8_t RenderPass::movedGroups(
    const Pipeline* previous,
    const Pipeline* next) const
{
  uint8_t moved = 0;
  if (previous == next)
    return moved;
  for (uint32_t g = 0; g < kMaxBindGroups; ++g)
  {
    if (m_boundGroups[g] != nullptr &&
        (previous == nullptr ||
         previous->m_groupSlots[g] != next->m_groupSlots[g]))
      moved |= static_cast<uint8_t>(1u << g);
  }
  return moved;
}

inline bool RenderPass::checkPipelineCompat(const Pipeline* pipeline) const
{
  if (!pipeline)
    return true;
  const PipelineDesc& pd = pipeline->desc();

  if (pd.colorCount != m_colorCount)
  {
    if (m_context)
      m_context->setLastError(
          "setPipeline: pipeline has %u color targets but render pass "
          "was begun with %u",
          pd.colorCount,
          m_colorCount);
    return false;
  }
  for (uint32_t i = 0; i < m_colorCount; ++i)
  {
    if (pd.colorTargets[i].format != m_colorFormats[i])
    {
      if (m_context)
        m_context->setLastError(
            "setPipeline: color target %u format mismatch "
            "(pipeline=%u, pass=%u)",
            i,
            static_cast<unsigned>(pd.colorTargets[i].format),
            static_cast<unsigned>(m_colorFormats[i]));
      return false;
    }
  }
  if (pd.sampleCount != m_sampleCount)
  {
    if (m_context)
      m_context->setLastError(
          "setPipeline: sample count mismatch (pipeline=%u, pass=%u)",
          pd.sampleCount,
          m_sampleCount);
    return false;
  }
  if (pd.multiview != m_multiview)
  {
    if (m_context)
      m_context->setLastError(
          "setPipeline: multiview mismatch (pipeline=%u, pass=%u)",
          pd.multiview,
          m_multiview);
    return false;
  }
  // DepthStencilState::format == rgba8unorm is the "no depth" sentinel
  // (see ore_types.hpp:443). Treat that as "pipeline has no depth."
  const bool pipelineHasDepth = pd.depthStencil.format !=
                                TextureFormat::rgba8unorm;
  if (pipelineHasDepth != m_hasDepth)
  {
    if (m_context)
      m_context->setLastError(
          "setPipeline: depth attachment %s (pipeline=%d, pass=%d)",
          pipelineHasDepth ? "pipeline expects depth but pass has none"
                           : "pipeline has no depth but pass provides it",
          (int)pipelineHasDepth,
          (int)m_hasDepth);
    return false;
  }
  if (pipelineHasDepth && pd.depthStencil.format != m_depthFormat)
  {
    if (m_context)
      m_context->setLastError(
          "setPipeline: depth format mismatch (pipeline=%u, pass=%u)",
          static_cast<unsigned>(pd.depthStencil.format),
          static_cast<unsigned>(m_depthFormat));
    return false;
  }
  return true;
}

inline void ComputePass::setPipeline(ComputePipeline* pipeline)
{
  if (m_finished)
    return;
  // Null leaves the pass with no pipeline, which a dispatch refuses.
  m_pipeline = ref_rcp(pipeline);
  if (pipeline != nullptr)
    applyPipeline(pipeline);
}

inline void ComputePass::setBindGroup(
    uint32_t groupIndex,
    BindGroup* group,
    const uint32_t* offsets,
    uint32_t offsetCount)
{
  if (m_finished || groupIndex >= kMaxBindGroups)
    return;
  m_groups[groupIndex] = ref_rcp(group);
  const uint32_t count = std::min(offsetCount, kMaxDynamicOffsets);
  m_groupOffsetCounts[groupIndex] = count;
  std::copy_n(offsets, count, m_groupOffsets[groupIndex]);
}

inline void RenderPass::drawIndirect(
    Buffer* args,
    uint32_t offset,
    bool indexed)
{
  if (m_finished || m_context == nullptr)
    return;
  if (std::string error;
      !validateDrawIndirect(m_context, args, offset, indexed, &error))
  {
    m_context->setLastError(
        "%s: %s",
        indexed ? "drawIndexedIndirect" : "drawIndirect",
        error.c_str());
    return;
  }
  drawIndirectImpl(args, offset, indexed);
}

inline void RenderPass::drawIndirectImpl(Buffer*, uint32_t, bool)
{
  m_context->setLastError("drawIndirect: this backend has no indirect draws");
}

inline void ComputePass::dispatchWorkgroups(uint32_t x, uint32_t y, uint32_t z)
{
  if (m_finished || m_context == nullptr)
    return;
  std::string error;
  if (m_pipeline == nullptr)
    error = "no pipeline is set";
  else
    validateDispatch(m_context, x, y, z, &error);
  if (!error.empty())
  {
    m_context->setLastError("dispatchWorkgroups: %s", error.c_str());
    return;
  }
  // A zero count runs nothing on WebGPU, and Metal refuses it.
  if (x != 0 && y != 0 && z != 0)
    dispatch(x, y, z);
}

inline void ComputePass::dispatchWorkgroupsIndirect(
    Buffer* counts,
    uint32_t offset)
{
  if (m_finished || m_context == nullptr)
    return;
  std::string error;
  if (m_pipeline == nullptr)
    error = "no pipeline is set";
  else
    validateDispatchIndirect(m_context, counts, offset, &error);
  if (!error.empty())
  {
    m_context->setLastError("dispatchWorkgroupsIndirect: %s", error.c_str());
    return;
  }
  dispatchIndirect(counts, offset);
}

inline void ComputePass::dispatchIndirect(Buffer*, uint32_t)
{
  m_context->setLastError(
      "dispatchWorkgroupsIndirect: this backend has no indirect dispatches");
}

inline void ComputePass::finish()
{
  if (m_finished)
    return;
  m_finished = true;
  end();
  m_pipeline.reset();
  for (rcp<BindGroup>& group : m_groups)
    group.reset();
}

} // namespace rive::ore

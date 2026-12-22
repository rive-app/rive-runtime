/*
 * Copyright 2023 Rive
 */

#pragma once

#include "rive/renderer/render_context_helper_impl.hpp"
#include "rive/rive_types.hpp"
#include "rive/shapes/paint/image_sampler.hpp"
#include <unordered_map>
#include <mutex>

#ifndef RIVE_OBJC_NOP
#import <Metal/Metal.h>
#endif

namespace rive::gpu
{
class BackgroundShaderCompiler;
class DSIndexRangeChunker;

// Metal backend implementation of RenderTarget.
class RenderTargetMetal : public RenderTarget
{
public:
  ~RenderTargetMetal() override {}

  MTLPixelFormat pixelFormat() const { return m_pixelFormat; }

  bool compatibleWith(id<MTLTexture> texture) const
  {
    assert(texture.usage & MTLTextureUsageRenderTarget);
    return width() == texture.width && height() == texture.height &&
           m_pixelFormat == texture.pixelFormat;
  }

  void setTargetTexture(id<MTLTexture> texture);
  id<MTLTexture> targetTexture() const { return m_targetTexture; }
  id<MTLTexture> depthStencilTexture();
  id<MTLTexture> dstColorTexture();

private:
  friend class RenderContextMetalImpl;

  RenderTargetMetal(
      id<MTLDevice>,
      MTLPixelFormat,
      uint32_t width,
      uint32_t height,
      const PlatformFeatures&);

  // Lazily-allocated buffers for atomic mode. Unlike the memoryless textures,
  // these buffers have actual physical storage that gets allocated the first
  // time they're accessed.
  id<MTLBuffer> colorAtomicBuffer()
  {
    return m_colorAtomicBuffer != nil
               ? m_colorAtomicBuffer
               : m_colorAtomicBuffer = makeAtomicBuffer();
  }
  id<MTLBuffer> coverageAtomicBuffer()
  {
    return m_coverageAtomicBuffer != nil
               ? m_coverageAtomicBuffer
               : m_coverageAtomicBuffer = makeAtomicBuffer();
  }
  id<MTLBuffer> clipAtomicBuffer()
  {
    return m_clipAtomicBuffer != nil ? m_clipAtomicBuffer
                                     : m_clipAtomicBuffer = makeAtomicBuffer();
  }
  id<MTLBuffer> makeAtomicBuffer()
  {
    return [m_gpu newBufferWithLength:height() * width() * sizeof(uint32_t)
                              options:MTLResourceStorageModePrivate];
  }

  const id<MTLDevice> m_gpu;
  const MTLPixelFormat m_pixelFormat;
  const bool m_supportsMemorylessStorage;

  id<MTLTexture> m_targetTexture = nil;

  id<MTLTexture> m_depthStencilTexture = nil;
  id<MTLTexture> m_dstColorTexture = nil;

  id<MTLTexture> m_coverageMemorylessTexture = nil;
  id<MTLTexture> m_clipMemorylessTexture = nil;
  id<MTLTexture> m_scratchColorMemorylessTexture = nil;

  id<MTLBuffer> m_colorAtomicBuffer = nil;
  id<MTLBuffer> m_coverageAtomicBuffer = nil;
  id<MTLBuffer> m_clipAtomicBuffer = nil;
};

// Metal backend implementation of RenderContextImpl.
class RenderContextMetalImpl : public RenderContextHelperImpl
{
public:
  struct ContextOptions
  {
    // Wait for shaders to compile inline with rendering (causing jank),
    // instead of compiling asynchronously in a background thread.
    // (Primarily for testing.)
    ShaderCompilationMode
        shaderCompilationMode = ShaderCompilationMode::standard;

    // (macOS only -- ignored on iOS). Override
    // m_platformFeatures.supportsRasterOrdering to false, forcing us to
    // always render in atomic mode.
    bool disableFramebufferReads = false;

#ifdef WITH_RIVE_TOOLS
    SynthesizedFailureType
        synthesizedFailureType = SynthesizedFailureType::none;
#endif
  };

  static std::unique_ptr<RenderContext> MakeContext(
      id<MTLDevice>, const ContextOptions&);

  static std::unique_ptr<RenderContext> MakeContext(id<MTLDevice> gpu)
  {
    return MakeContext(gpu, ContextOptions());
  }

  ~RenderContextMetalImpl() override;

  id<MTLDevice> gpu() const { return m_gpu; }

  // Set the command queue used by makeCommandBuffer(). Must be called
  // before any ScriptedCanvas flush if canvas support is needed.
  void setCommandQueue(id<MTLCommandQueue> queue) { m_commandQueue = queue; }

  void* makeCommandBuffer() override;
  void commitCommandBuffer(void* commandBuffer) override;

  rcp<RenderTargetMetal> makeRenderTarget(
      MTLPixelFormat, uint32_t width, uint32_t height);

  rcp<RenderBuffer> makeRenderBuffer(
      RenderBufferType, RenderBufferFlags, size_t) override;

  rcp<Texture> makeImageTexture(
      uint32_t width,
      uint32_t height,
      uint32_t mipLevelCount,
      GPUTextureFormat format,
      const uint8_t imageData[],
      uint8_t blockWidth = 1,
      uint8_t blockHeight = 1,
      bool srgb = false,
      bool generateRemainingMips = false) override;

  // Wrap an externally-owned MTLTexture as a Rive Texture for sampling.
  // No upload, no allocation; the wrapper retains the MTLTexture via ARC.
  rcp<Texture> adoptImageTexture(
      id<MTLTexture> texture, uint32_t width, uint32_t height);

#ifdef RIVE_CANVAS
  void ensureCanvasBacking(gpu::RenderCanvas* canvas) override;

  std::unique_ptr<rive::ore::Context> makeOreContext() override;
#endif

  // Draws that read and write the same pixels through device memory require a
  // barrier between overlapping draws. We have to implement this barrier in
  // various different ways, depending on which hardware we're on.
  enum class PipelineBarrierType
  {
    // The hardware supports a normal fragment-fragment memory barrier. (Not
    // supported on Apple-Silicon).
    memoryBarrier,

    // Apple Silicon is very fast at raster ordering, and doesn't support
    // fragment-fragment memory barriers anyway, so on this hardware we just
    // use raster order groups.
    rasterOrderGroup,

    // On very old hardware that can't support barriers, we just take a
    // sledge hammer and break the entire render pass between overlapping
    // draws.
    // TODO: Is there a lighter way to accomplish this?
    renderPassBreak,
  };

  struct MetalFeatures
  {
    PipelineBarrierType
        pipelineBarrierType = PipelineBarrierType::renderPassBreak;
    bool supportsProgrammableBlending = false;

    bool depthStencilRendersColorToBuffer(bool fixedFunctionColorOutput) const
    {
      return !supportsProgrammableBlending &&
             pipelineBarrierType == PipelineBarrierType::rasterOrderGroup &&
             !fixedFunctionColorOutput;
    }

    bool depthStencilReadsDstFromTexture() const
    {
      return !supportsProgrammableBlending &&
             pipelineBarrierType != PipelineBarrierType::rasterOrderGroup;
    }
  };

  const MetalFeatures& metalFeatures() const { return m_metalFeatures; }

protected:
  RenderContextMetalImpl(id<MTLDevice>, const ContextOptions&);

  std::unique_ptr<BufferRing> makeUniformBufferRing(
      size_t capacityInBytes) override;
  std::unique_ptr<BufferRing> makeStorageBufferRing(
      size_t capacityInBytes, StorageBufferStructure) override;
  std::unique_ptr<BufferRing> makeVertexBufferRing(
      size_t capacityInBytes) override;
  std::unique_ptr<BufferRing> makeTessSpanBufferRing(
      size_t capacityInBytes) override;

private:
  class DrawShader;
  // Renders paths to the main render target.
  class DrawPipeline;

  void resizeGradientTexture(uint32_t width, uint32_t height) override;
  void resizeTessellationStorage(uint32_t spokeCount) override;
  void resizeFeatherAtlasTexture(uint32_t width, uint32_t height) override;

  // Obtains an exclusive lock on the next buffer ring index, potentially
  // blocking until the GPU has finished rendering with it. This ensures it is
  // safe for the CPU to begin modifying the next buffers in our rings.
  void prepareToFlush(
      uint64_t nextFrameNumber, uint64_t safeFrameNumber) override;

  // Creates a MTLRenderCommandEncoder and sets the common state for PLS
  // draws.
  id<MTLRenderCommandEncoder> makeRenderPassForDraws(
      const gpu::FlushDescriptor&,
      MTLRenderPassDescriptor*,
      id<MTLCommandBuffer>,
      gpu::ShaderMiscFlags baselineMiscFlags);

  // Copies the renderTarget's contents within the given bounds into its
  // color buffer.
  void copyTargetToColorBuffer(
      id<MTLCommandBuffer>, RenderTargetMetal*, const IAABB& bounds);

  // Sets every byte of the color buffer's rows within the given bounds to
  // value.
  void fillColorBuffer(
      id<MTLCommandBuffer>,
      RenderTargetMetal*,
      const IAABB& bounds,
      uint8_t value);

  // The inverse of copyTargetToColorBuffer().
  void copyColorBufferToTarget(
      id<MTLCommandBuffer>, RenderTargetMetal*, const IAABB& bounds);

  // Ends the render pass, copies the target into its dstColorTexture
  // wherever the batch's draws read the destination color, and restarts the
  // render pass.
  id<MTLRenderCommandEncoder> copyDstReadsAndRestart(
      id<MTLRenderCommandEncoder>,
      const gpu::DrawBatch&,
      const gpu::FlushDescriptor&,
      MTLRenderPassDescriptor*,
      id<MTLCommandBuffer>,
      gpu::ShaderMiscFlags baselineMiscFlags);

  // Orders the fragments of overlapping draws using this hardware's
  // PipelineBarrierType. Returns the encoder to continue drawing with, which
  // is a new one if the barrier had to break the render pass.
  id<MTLRenderCommandEncoder> issuePipelineBarrier(
      id<MTLRenderCommandEncoder>,
      const gpu::FlushDescriptor&,
      MTLRenderPassDescriptor*,
      id<MTLCommandBuffer>,
      gpu::ShaderMiscFlags baselineMiscFlags);

  // Returns the specific DrawPipeline for the given feature set, if it has
  // been compiled. If it has not finished compiling yet, this method may
  // return a (potentially slower) DrawPipeline that can draw a superset of
  // the given features.
  const DrawPipeline* findCompatibleDrawPipeline(
      gpu::DrawType,
      gpu::ShaderFeatures,
      const gpu::FlushDescriptor&,
      gpu::ShaderMiscFlags,
      MTLPixelFormat,
      bool colorWriteEnabled);

  // Returns the DrawPipeline that draws the given shader to the given
  // pixelFormat, building it if it doesn't exist yet.
  const DrawPipeline* findOrCreateDrawPipeline(
      uint32_t shaderKey,
      const DrawShader&,
      MTLPixelFormat,
      bool colorWriteEnabled);

  id<MTLDepthStencilState> findOrCreateDepthStencilState(
      const gpu::PipelineState&);

  void drawDepthStencilIndexRanges(
      id<MTLRenderCommandEncoder>,
      const DrawBatch&,
      const gpu::DSIndexRangeChunker&);

  void flush(const FlushDescriptor&) override;

  void postFlush(const RenderContext::FlushResources&) override;

#ifdef WITH_RIVE_TOOLS
  ContextOptions m_contextOptions;

  ShaderCompilationMode testingOnly_setShaderCompilationMode(
      ShaderCompilationMode mode) override
  {
    ShaderCompilationMode oldMode = m_contextOptions.shaderCompilationMode;
    m_contextOptions.shaderCompilationMode = mode;
    return oldMode;
  }
#else
  const ContextOptions m_contextOptions;
#endif

  const id<MTLDevice> m_gpu;
  id<MTLCommandQueue> m_commandQueue = nil;

  MetalFeatures m_metalFeatures;
  std::unique_ptr<BackgroundShaderCompiler> m_backgroundShaderCompiler;
  id<MTLLibrary> m_plsPrecompiledLibrary; // Many shaders come precompiled in
                                          // a static library.

  // Renders color ramps to the gradient texture.
  class ColorRampPipeline;
  std::unique_ptr<ColorRampPipeline> m_colorRampPipeline;
  id<MTLTexture> m_gradientTexture = nullptr;

  // Gaussian integral table for feathering.
  id<MTLTexture> m_gaussianIntegralTexture = nullptr;

  // Renders tessellated spokes to the tessellation texture.
  class TessellatePipeline;
  std::unique_ptr<TessellatePipeline> m_tessPipeline;
  id<MTLBuffer> m_tessSpanIndexBuffer = nullptr;
  id<MTLTexture> m_tessSpokeTexture = nullptr;

  // Atlas rendering.
  class FeatherAtlasPipeline;
  std::unique_ptr<FeatherAtlasPipeline> m_featherAtlasFillPipeline;
  std::unique_ptr<FeatherAtlasPipeline> m_featherAtlasStrokePipeline;
  id<MTLTexture> m_featherAtlasTexture = nullptr;

  id<MTLSamplerState> m_imageSamplers[ImageSampler::MAX_SAMPLER_PERMUTATIONS];

  std::unordered_map<uint32_t, std::unique_ptr<DrawShader>> m_drawShaders;
  std::unordered_map<uint64_t, std::unique_ptr<DrawPipeline>> m_drawPipelines;

  // Depth/stencil states for InterlockMode::depthStencil, keyed by the
  // depth/stencil portion of gpu::PipelineState.
  std::unordered_map<uint64_t, id<MTLDepthStencilState>> m_depthStencilStates;

  // Vertex/index buffers for drawing path patches.
  id<MTLBuffer> m_pathPatchVertexBuffer;
  id<MTLBuffer> m_pathPatchIndexBuffer;

  // Vertex/index buffers for drawing image rects.
  // (gpu::InterlockMode::atomics only.)
  id<MTLBuffer> m_imageRectVertexBuffer;
  id<MTLBuffer> m_imageRectIndexBuffer;

  // Locks buffer contents until the GPU has finished rendering with them.
  // Prevents the CPU from overriding data before the GPU is done with it.
  std::mutex m_bufferRingLocks[kBufferRingSize];
  int m_bufferRingIdx = 0;
};
} // namespace rive::gpu

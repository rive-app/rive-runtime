/*
 * Copyright 2023 Rive
 */

#pragma once

#include "rive/renderer/render_context_helper_impl.hpp"
#include "rive/renderer/texture.hpp"
#include <array>
#include <map>
#include <memory>
#include <webgpu/webgpu_cpp.h>

namespace rive::gpu
{
class DepthFormatProbe;
class RenderTargetWebGPU;

namespace wgsl
{
struct Shader;
}

class RenderContextWebGPUImpl : public RenderContextHelperImpl
{
public:
  struct ContextOptions
  {
    // True when the adapter/device were created in WebGPU compatibility
    // mode. The embedder knows this (it requests the feature level at
    // adapter creation); the renderer can't query it back.
    bool compatibilityMode = false;

    // True when the device rejects a viewport that reaches past its render
    // target. Newer versions of the spec allow one, but a device can't be
    // asked, so the embedder probes it.
    bool viewportMustFitTarget = false;
  };

  enum class PixelLocalStorageType
  {
    // Pixel local storage cannot be supported; make a best reasonable
    // effort to draw shapes.
    none,

#ifdef RIVE_WAGYU
    // Backend is OpenGL ES 3.1+ and has GL_EXT_shader_pixel_local_storage.
    // Use "raw-glsl" shaders that take advantage of the extension.
    GL_EXT_shader_pixel_local_storage,

    // Backend is Vulkan with VK_EXT_rasterization_order_attachment_access.
    // Use nonstandard WebGPU APIs to set up vulkan input attachments and
    // subpassLoad() in shaders.
    VK_EXT_rasterization_order_attachment_access,
#endif
  };

  struct Capabilities
  {
    wgpu::BackendType backendType = wgpu::BackendType::Undefined;

    // Rive uses storage buffers in the vertex shader. We polyfill them via
    // textures if the device doesn't support a sufficient number of
    // vertex-stage storage buffers (specifically in WebGPU compatibility
    // mode).
    bool polyfillVertexStorageBuffers = false;

    // Only Wagyu's adapter is asked.
    bool isPowerVR = false;

#ifdef RIVE_WAGYU
    // Driver extensions.
    bool VK_EXT_rasterization_order_attachment_access = false;
    bool GL_EXT_shader_pixel_local_storage = false;
    bool GL_EXT_shader_pixel_local_storage2 = false;

    PixelLocalStorageType plsType = PixelLocalStorageType::none;
#endif
  };

  static std::unique_ptr<RenderContext> MakeContext(
      wgpu::Adapter,
      wgpu::Device,
      wgpu::Queue,
      const ContextOptions&);

  virtual ~RenderContextWebGPUImpl();

  wgpu::Device device() const { return m_device; }
  wgpu::Queue queue() const { return m_queue; }

  void* makeCommandBuffer() override;
  void commitCommandBuffer(void* commandBuffer) override;

  const ContextOptions& contextOptions() const { return m_contextOptions; }
  const Capabilities& capabilities() const { return m_capabilities; }

  // WebGPU doesn't say whether Depth24PlusStencil8 is 24-bit unorm or 32-bit
  // float, so:
  //  - The first call to pollDepthFormat() launches a probe that creates a new
  //    1x1 Depth24PlusStencil8 and infers its internal format.
  //  - The same call or a subsequent call updates
  //    PlatformFeatures::depthBufferIsFloat32 once the probe's (asynchronous)
  //    readback arrives.
  // Returns true once the format is known.
  bool pollDepthFormat();

  virtual rcp<RenderTargetWebGPU> makeRenderTarget(
      wgpu::TextureFormat,
      uint32_t width,
      uint32_t height);

  rcp<RenderBuffer> makeRenderBuffer(
      RenderBufferType,
      RenderBufferFlags,
      size_t) override;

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

  // Fills every mip after the first from the one above it. The texture
  // needs RenderAttachment usage (CopySrc on Wagyu).
  void generateMipmaps(wgpu::Texture);

#ifdef RIVE_CANVAS
  void ensureCanvasBacking(gpu::RenderCanvas* canvas) override;

  std::unique_ptr<rive::ore::Context> makeOreContext() override;
#endif

private:
  RenderContextWebGPUImpl(
      wgpu::Adapter,
      wgpu::Device,
      wgpu::Queue,
      const ContextOptions&);

  // Create a standard PLS "draw" pipeline for the current implementation.
  // vertexShader / fragmentShader carry information about which override
  // constants are actually used by the shader (WebGPU doesn't allow
  // overriding a constant that is declared but not used via the main
  // entrypoint). Pass nullptr for non-WGSL (e.g. WAGYU/GLSL) shader paths,
  // where permutations are baked in via #defines and there are no overrides.
  wgpu::RenderPipeline makeDrawPipeline(
      rive::gpu::DrawType,
      gpu::ShaderFeatures,
      gpu::InterlockMode,
      gpu::ShaderMiscFlags,
      wgpu::TextureFormat framebufferFormat,
      wgpu::ShaderModule vertexShaderModule,
      wgpu::ShaderModule fragmentShaderModule,
      const wgsl::Shader* vertexShader,
      const wgsl::Shader* fragmentShader,
      const gpu::PipelineState&,
      bool msaa);

  // Specifies how to store MSAA color/depth/stencil attachments when ending
  // an MSAA render pass.
  enum class DepthStencilEndType : bool
  {
    finish,
    breakForDstCopy,
  };

  // A Rive draw render pass for a single flush. Owns the live
  // wgpu::RenderPassEncoder and knows how to (re)start itself in response to
  // the barriers encountered while walking the DrawList. Subclasses implement
  // the InterlockMode-specific begin/barrier behavior.
  class DrawRenderPass;
  class PLSDrawRenderPass;
  class AtomicDrawRenderPass;
  class DepthStencilDrawRenderPass;

  // Construct the DrawRenderPass for the flush's InterlockMode and begin it
  // (the MSAA pass may defer its begin until the first barrier).
  std::unique_ptr<DrawRenderPass> makeDrawRenderPass(
      const FlushDescriptor&,
      wgpu::CommandEncoder);

  // Lazily-built wgpu::PipelineLayouts for Rive draw pipelines. The PLS
  // bindings in the layout differ based on the interlockMode, so these are
  // keyed off interlockMode.
  class DrawPipelineLayout;
  const DrawPipelineLayout& drawPipelineLayout(gpu::InterlockMode);

  // Called outside the constructor so we can use virtual methods.
  void initGPUObjects();

  void preBeginFrame(RenderContext*) override { pollDepthFormat(); }

  std::unique_ptr<BufferRing> makeUniformBufferRing(
      size_t capacityInBytes) override;
  std::unique_ptr<BufferRing> makeStorageBufferRing(
      size_t capacityInBytes,
      gpu::StorageBufferStructure) override;
  std::unique_ptr<BufferRing> makeVertexBufferRing(
      size_t capacityInBytes) override;
  std::unique_ptr<BufferRing> makeTessSpanBufferRing(
      size_t capacityInBytes) override;

  void resizeGradientTexture(uint32_t width, uint32_t height) override;
  void resizeTessellationStorage(uint32_t spokeCount) override;
  void resizeFeatherAtlasTexture(uint32_t width, uint32_t height) override;
  void resizeAtomicCoverageBacking(uint32_t width, uint32_t height) override;

  // Lazy allocators for PLS backing buffers in atomic mode.
  wgpu::Buffer atomicPLSColorBuffer();
  wgpu::Buffer atomicPLSClipBuffer();
  wgpu::Buffer atomicPLSCoverageBuffer();

  void flush(const FlushDescriptor&) override;

  const wgpu::Device m_device;
  const wgpu::Queue m_queue;
  const ContextOptions m_contextOptions;
  Capabilities m_capabilities;

  // The gradient, tessellate, and atlas passes only bind the first few bindings
  // of the full flush's layout. (Only the bindings they need.)
  constexpr static int COLOR_RAMP_BINDINGS_COUNT = 1;
  constexpr static int TESS_BINDINGS_COUNT = 4;
  constexpr static int FEATHER_ATLAS_BINDINGS_COUNT = 5;
  constexpr static int DRAW_BINDINGS_COUNT = 9;
  std::array<std::unique_ptr<DrawPipelineLayout>, gpu::INTERLOCK_MODE_COUNT>
      m_drawPipelineLayouts;

#ifdef RIVE_WAGYU
  // Draws emulated render-pass load/store actions for
  // EXT_shader_pixel_local_storage.
  class LoadStoreEXTPipeline;
  std::map<uint32_t, LoadStoreEXTPipeline> m_loadStoreEXTPipelines;
  wgpu::ShaderModule m_loadStoreEXTVertexShader;
  std::unique_ptr<BufferRing> m_loadStoreEXTUniforms;
#endif

#ifndef RIVE_WAGYU
  // Blits texture-to-texture using a draw command.
  class BlitTextureAsDrawPipeline;
  std::unique_ptr<BlitTextureAsDrawPipeline> m_blitTextureAsDrawPipeline;
#endif

  // Renders color ramps to the gradient texture.
  class ColorRampPipeline;
  std::unique_ptr<ColorRampPipeline> m_colorRampPipeline;
  wgpu::Texture m_gradientTexture;
  wgpu::TextureView m_gradientTextureView;

  // Renders tessellated spokes to the tessellation texture.
  class TessellatePipeline;
  std::unique_ptr<TessellatePipeline> m_tessellatePipeline;
  wgpu::Buffer m_tessSpanIndexBuffer;
  wgpu::Texture m_tessSpokeTexture;
  wgpu::TextureView m_tessSpokeTextureView;

  // Renders feathers to the atlas.
  class FeatherAtlasPipeline;
  std::unique_ptr<FeatherAtlasPipeline> m_featherAtlasPipeline;
  wgpu::Texture m_featherAtlasTexture;
  wgpu::TextureView m_featherAtlasTextureView;

  // Draw paths and image meshes using the gradient and tessellation textures.
  class DrawPipeline;
  std::map<uint64_t, DrawPipeline> m_drawPipelines;
  wgpu::Sampler m_imageSamplers[ImageSampler::MAX_SAMPLER_PERMUTATIONS];
  wgpu::BindGroup m_samplerBindings;

  // Probe that resolves PlatformFeatures::depthBufferIsFloat32.
  std::unique_ptr<DepthFormatProbe> m_depthFormatProbe;
  bool m_depthFormatKnown = false;

  wgpu::BindGroupLayout m_emptyBindingsLayout; // For when a set is unused.
  wgpu::Buffer m_pathPatchVertexBuffer;
  wgpu::Buffer m_pathPatchIndexBuffer;
  wgpu::Buffer m_imageRectVertexBuffer;
  wgpu::Buffer m_imageRectIndexBuffer;

  // Gaussian integral table for feathering.
  wgpu::Texture m_gaussianIntegralTexture;
  wgpu::TextureView m_gaussianIntegralTextureView;

  // PLS backing buffers for atomic mode.
  uint64_t m_atomicPLSBackingBufferSize = 0;
  wgpu::Buffer m_atomicPLSColorBuffer;
  wgpu::Buffer m_atomicPLSClipBuffer;
  wgpu::Buffer m_atomicPLSCoverageBuffer;

  // "Layout satisfiers" bound when texture/buffer bindings are unused.
  wgpu::Texture m_nullTexture;
  wgpu::TextureView m_nullTextureView;
  wgpu::Buffer m_nullStorageBuffer;
};

class RenderTargetWebGPU : public RenderTarget
{
public:
  wgpu::TextureFormat framebufferFormat() const { return m_framebufferFormat; }

  wgpu::Texture targetTexture() const { return m_targetTexture; };
  wgpu::TextureView targetTextureView() const { return m_targetTextureView; };
  void setTargetTextureView(wgpu::TextureView, wgpu::Texture);

protected:
  RenderTargetWebGPU(
      wgpu::Device device,
      const gpu::PlatformFeatures&,
      const RenderContextWebGPUImpl::Capabilities&,
      wgpu::TextureFormat framebufferFormat,
      uint32_t width,
      uint32_t height);

  // Lazily loaded render pass resources.
  wgpu::TextureView coverageTextureView();
  wgpu::TextureView clipTextureView();
  wgpu::TextureView scratchColorTextureView();
  wgpu::TextureView msaaColorTextureView();
  wgpu::TextureView depthStencilTextureView(bool msaa);
  wgpu::Texture dstColorTexture();
  wgpu::TextureView dstColorTextureView();

  // Copies a sub-rectangle of the targetTexture to the dstColorTexture for
  // shader blending. Shaders can't read from the targetTexture itself because
  // it's also the resolveTarget.
  void copyTargetToDstColorTexture(wgpu::CommandEncoder, IAABB dstReadBounds);

private:
  friend class RenderContextWebGPUImpl;

  const wgpu::Device m_device;
  const wgpu::TextureFormat m_framebufferFormat;
  wgpu::TextureUsage m_transientPLSUsage;
  wgpu::TextureUsage m_transientMSAAColorUsage;
  wgpu::TextureUsage m_transientDepthStencilUsage;

  wgpu::Texture m_targetTexture;
  wgpu::Texture m_coverageTexture;
  wgpu::Texture m_clipTexture;
  wgpu::Texture m_scratchColorTexture;
  wgpu::Texture m_msaaColorTexture;
  wgpu::Texture m_depthStencilTexture;
  wgpu::Texture m_msaaDepthStencilTexture;
  wgpu::Texture m_dstColorTexture;

  wgpu::TextureView m_targetTextureView;
  wgpu::TextureView m_coverageTextureView;
  wgpu::TextureView m_clipTextureView;
  wgpu::TextureView m_scratchColorTextureView;
  wgpu::TextureView m_msaaColorTextureView;
  wgpu::TextureView m_depthStencilTextureView;
  wgpu::TextureView m_msaaDepthStencilTextureView;
  wgpu::TextureView m_dstColorTextureView;
};

class TextureWebGPUImpl : public Texture
{
public:
  TextureWebGPUImpl(uint32_t width, uint32_t height, wgpu::Texture texture)
      : Texture(width, height)
      , m_texture(std::move(texture))
      , m_textureView(m_texture.CreateView())
  {}

  wgpu::Texture texture() const { return m_texture; }
  wgpu::TextureView textureView() const { return m_textureView; }
  void* nativeHandle() const override
  {
    // Return the raw WGPUTexture handle.
    return m_texture.Get();
  }

private:
  wgpu::Texture m_texture;
  wgpu::TextureView m_textureView;
};
} // namespace rive::gpu

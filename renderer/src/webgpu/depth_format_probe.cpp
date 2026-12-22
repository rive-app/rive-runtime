/*
 * Copyright 2026 Rive
 */

#include "depth_format_probe.hpp"

#include "shaders/constants.glsl"
#include <cassert>

namespace rive::gpu
{
DepthFormatProbe::DepthFormatProbe(
    wgpu::Device device,
    wgpu::Queue queue,
    wgpu::TextureFormat depthFormat)
    : m_state(std::make_shared<State>())
{
#if !((defined(RIVE_WEBGPU) && RIVE_WEBGPU > 1) || defined(RIVE_DAWN))
  // Without the newer async API there is no probe. Assume 24-bit, which only
  // costs a faint fringe if it's wrong.
  m_state->complete = true;
#else
  // Clear a 1x1 depth buffer to 0 and draw with "Greater" at the smallest depth
  // our float32 packing ever writes (DEPTH_FLOAT32_MIN_BITS == 2^-64, see
  // packNormalizedDepth()). The draw only passes if the buffer is float32 AND
  // tiny depths survive. Unorm buffers round 2^-64 to 0, and so does Dawn's GL
  // backend, which feeds depth to GL as 2z - 1 (rounding away everything below
  // about 2^-25) on a float32 buffer.
#define PROBE_STRINGIFY(X) #X
#define PROBE_EXPAND_AND_STRINGIFY(X) PROBE_STRINGIFY(X)
  constexpr static float ProbeClearDepth = 0;
  constexpr static char ProbeWGSL[] = R"(
@vertex fn vs(@builtin(vertex_index) i : u32) -> @builtin(position) vec4f {
  let xy = vec2f(f32((i << 1u) & 2u), f32(i & 2u)) * 2.0 - 1.0;
  return vec4f(xy, bitcast<f32>()" PROBE_EXPAND_AND_STRINGIFY(
      DEPTH_FLOAT32_MIN_BITS) R"(), 1.0);
}
@fragment fn fs() -> @location(0) vec4f {
  return vec4f(1.0);
}
)";

  wgpu::TextureDescriptor colorTextureDesc = {
      .usage = wgpu::TextureUsage::RenderAttachment |
               wgpu::TextureUsage::CopySrc,
      .size = {1, 1},
      .format = wgpu::TextureFormat::RGBA8Unorm,
  };
  wgpu::Texture colorTexture = device.CreateTexture(&colorTextureDesc);

  wgpu::TextureDescriptor depthTextureDesc = {
      .usage = wgpu::TextureUsage::RenderAttachment,
      .size = {1, 1},
      .format = depthFormat,
  };
  wgpu::Texture depthTexture = device.CreateTexture(&depthTextureDesc);

  wgpu::ShaderSourceWGSL shaderSource;
  shaderSource.code = ProbeWGSL;
  wgpu::ShaderModuleDescriptor shaderModuleDesc = {
      .nextInChain = &shaderSource,
  };
  wgpu::ShaderModule shaderModule = device.CreateShaderModule(
      &shaderModuleDesc);

  wgpu::PipelineLayoutDescriptor pipelineLayoutDesc = {};
  wgpu::PipelineLayout pipelineLayout = device.CreatePipelineLayout(
      &pipelineLayoutDesc);

  wgpu::ColorTargetState colorTargetState = {
      .format = wgpu::TextureFormat::RGBA8Unorm,
  };
  wgpu::FragmentState fragmentState = {
      .module = shaderModule,
      .entryPoint = "fs",
      .targetCount = 1,
      .targets = &colorTargetState,
  };
  wgpu::DepthStencilState depthStencilState = {
      .format = depthFormat,
      .depthWriteEnabled = wgpu::OptionalBool::False,
      .depthCompare = wgpu::CompareFunction::Greater,
  };
  wgpu::RenderPipelineDescriptor pipelineDesc = {
      .label = "RIVE_DepthFormatProbe",
      .layout = pipelineLayout,
      .vertex =
          {
              .module = shaderModule,
              .entryPoint = "vs",
          },
      .primitive =
          {
              .topology = wgpu::PrimitiveTopology::TriangleList,
              .cullMode = wgpu::CullMode::None,
          },
      .depthStencil = &depthStencilState,
      .fragment = &fragmentState,
  };
  wgpu::RenderPipeline pipeline = device.CreateRenderPipeline(&pipelineDesc);

  // Rows of a texture-to-buffer copy are 256-byte aligned.
  wgpu::BufferDescriptor readBufferDesc = {
      .usage = wgpu::BufferUsage::MapRead | wgpu::BufferUsage::CopyDst,
      .size = 256,
  };
  m_state->readBuffer = device.CreateBuffer(&readBufferDesc);

  wgpu::RenderPassColorAttachment colorAttachment = {
      .view = colorTexture.CreateView(),
      .loadOp = wgpu::LoadOp::Clear,
      .storeOp = wgpu::StoreOp::Store,
      .clearValue = {0, 0, 0, 0},
  };
  wgpu::RenderPassDepthStencilAttachment depthStencilAttachment = {
      .view = depthTexture.CreateView(),
      .depthLoadOp = wgpu::LoadOp::Clear,
      .depthStoreOp = wgpu::StoreOp::Discard,
      .depthClearValue = ProbeClearDepth,
  };
  // If our depth buffer has joint stencil, we also need stencil load/store ops.
  if (depthFormat == wgpu::TextureFormat::Depth24PlusStencil8 ||
      depthFormat == wgpu::TextureFormat::Depth32FloatStencil8)
  {
    depthStencilAttachment.stencilLoadOp = wgpu::LoadOp::Clear;
    depthStencilAttachment.stencilStoreOp = wgpu::StoreOp::Discard;
  }
  wgpu::RenderPassDescriptor renderPassDesc = {
      .label = "RIVE_DepthFormatProbe",
      .colorAttachmentCount = 1,
      .colorAttachments = &colorAttachment,
      .depthStencilAttachment = &depthStencilAttachment,
  };

  wgpu::CommandEncoder encoder = device.CreateCommandEncoder();
  wgpu::RenderPassEncoder pass = encoder.BeginRenderPass(&renderPassDesc);
  pass.SetPipeline(pipeline);
  pass.Draw(3);
  pass.End();

  wgpu::TexelCopyTextureInfo copySrc = {.texture = colorTexture};
  wgpu::TexelCopyBufferInfo copyDst = {
      .layout = {.bytesPerRow = 256},
      .buffer = m_state->readBuffer,
  };
  wgpu::Extent3D copySize = {1, 1};
  encoder.CopyTextureToBuffer(&copySrc, &copyDst, &copySize);

  wgpu::CommandBuffer commands = encoder.Finish();
  queue.Submit(1, &commands);

  // The callback owns its own reference to the probe's internal state, in case
  // the MapAsync callback outlives the probe.
  m_state->readBuffer.MapAsync(
      wgpu::MapMode::Read,
      0,
      4,
      wgpu::CallbackMode::AllowSpontaneous,
      [](wgpu::MapAsyncStatus status,
         wgpu::StringView message,
         std::shared_ptr<State>* stateRef) {
        std::unique_ptr<std::shared_ptr<State>> state(stateRef);
        // On failure, stay on the 24-bit assumption.
        if (status == wgpu::MapAsyncStatus::Success)
        {
          auto pixel = static_cast<const uint8_t*>(
              (*state)->readBuffer.GetConstMappedRange(0, 4));
          (*state)->depthBufferIsFloat32 = pixel != nullptr && pixel[0] != 0;
          (*state)->readBuffer.Unmap();
        }
        (*state)->complete = true;
      },
      new std::shared_ptr<State>(m_state));
#endif
}

bool DepthFormatProbe::isComplete() const { return m_state->complete; }

bool DepthFormatProbe::depthBufferIsFloat32() const
{
  assert(isComplete());
  return m_state->depthBufferIsFloat32;
}
} // namespace rive::gpu

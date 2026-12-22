/*
 * Copyright 2026 Rive
 */

#include "offscreen_render_target.hpp"

#include "rive/renderer/metal/render_context_metal_impl.h"
#include "rive/renderer/rive_render_image.hpp"
#import <Metal/Metal.h>

namespace rive_tests
{
class OffscreenRenderTargetMetal : public OffscreenRenderTarget
{
public:
  OffscreenRenderTargetMetal(
      rive::rcp<rive::gpu::RenderTargetMetal> target,
      rive::rcp<rive::RiveRenderImage> image)
      : m_renderTarget(std::move(target))
      , m_renderImage(std::move(image))
  {}

  rive::RenderImage* asRenderImage() override { return m_renderImage.get(); }

  rive::gpu::RenderTarget* asRenderTarget() override
  {
    return m_renderTarget.get();
  }

private:
  rive::rcp<rive::gpu::RenderTargetMetal> m_renderTarget;
  rive::rcp<rive::RiveRenderImage> m_renderImage;
};

rive::rcp<OffscreenRenderTarget> OffscreenRenderTarget::MakeMetal(
    rive::gpu::RenderContextMetalImpl* impl,
    uint32_t width,
    uint32_t height,
    bool riveRenderable)
{
  // Metal has no render target usages to withhold, so test both color formats
  // instead, using RGBA for the riveRenderable case (like Vulkan).
  MTLPixelFormat format = riveRenderable ? MTLPixelFormatRGBA8Unorm
                                         : MTLPixelFormatBGRA8Unorm;
  MTLTextureDescriptor* desc = [[MTLTextureDescriptor alloc] init];
  desc.pixelFormat = format;
  desc.width = width;
  desc.height = height;
  desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
  desc.textureType = MTLTextureType2D;
  desc.mipmapLevelCount = 1;
  desc.storageMode = MTLStorageModePrivate;
  id<MTLTexture> texture = [impl->gpu() newTextureWithDescriptor:desc];
  if (texture == nil)
    return nullptr;

  auto renderTarget = impl->makeRenderTarget(format, width, height);
  renderTarget->setTargetTexture(texture);
  auto renderImage = rive::make_rcp<rive::RiveRenderImage>(
      impl->adoptImageTexture(texture, width, height));
  return rive::make_rcp<OffscreenRenderTargetMetal>(
      std::move(renderTarget), std::move(renderImage));
}
} // namespace rive_tests

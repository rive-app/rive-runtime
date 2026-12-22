/*
 * Copyright 2023 Rive
 */

#pragma once

#include "rive/renderer/gpu.hpp"
#include "rive/renderer/render_target.hpp"
#include "rive/renderer/gl/gles3.hpp"
#include "rive/renderer/gl/gl_utils.hpp"
#include "utils/lite_rtti.hpp"

namespace rive::gpu
{
class RenderContextGLImpl;

class RenderTargetGL : public RenderTarget,
                       public ENABLE_LITE_RTTI(RenderTargetGL)
{
public:
  // Bind a framebuffer whose color attachment is the final rendering
  // destination. When rendering to an external framebuffer, this is that same
  // framebuffer. When rendering to a texture, it's an internal framebuffer
  // that targets the texture.
  virtual void bindDestinationFramebuffer(GLenum target) = 0;

  // GL decides per target, so the framebuffer default never applies.
  virtual bool bottomUp() const = 0;
  bool bottomUp(const PlatformFeatures&) const final { return bottomUp(); }

  // Returns a texture handle that can be rendered to (e.g., for rendering via
  // shader images, ANGLE_shader_pixel_local_storage, or
  // EXT_multisampled_render_to_texture). When rendering to an external
  // framebuffer, this is an internal texture allocation that the caller must
  // blit back to the main framebuffer at the end of a render pass. Otherwise,
  // this is the same target texture provided by the client.
  virtual GLuint renderTexture() = 0;

  // Binds a framebuffer with renderTexture() attached. When rendering to an
  // external framebuffer, this is an internal FBO that the caller must blit
  // back to the main framebuffer at the end of a render pass. Otherwise, it's
  // the main framebuffer we render to normally.
  virtual void bindTextureFramebuffer(GLenum target) = 0;

  // Binds a "headless" framebuffer to GL_DRAW_FRAMEBUFFER with no color
  // attachments and no enabled draw buffers.
  //
  // If ARB_shader_image_load_store is supported,
  // GL_FRAMEBUFFER_DEFAULT_WIDTH/HEIGHT will be the render target's
  // dimensions.
  //
  // If ANGLE_shader_pixel_local_storage is supported, the allocated textures
  // will also be bound to their corresponding pixel local storage planes.
  virtual void bindHeadlessFramebuffer(const GLCapabilities&) = 0;

  // Returns any explicit manual MSAA resolve that the caller is responsible
  // for after bindFramebufferForDepthStencilMode().
  enum class MSAAResolveAction
  {
    none,            // No explicit resolve step is needed.
    framebufferBlit, // Caller must call glBlitFramebuffer() to resolve the
                     // MSAA framebuffer.
  };

  // Binds a framebuffer for rendering with InterlockMode::depthStencil.
  //
  // If ANY of the following conditions are met, the destination framebuffer
  // is bound for the caller to render to it directly:
  //
  //   * desiredSampleCount == 1
  //   * The destination framebuffer is already multisampled (regardless of
  //     desiredSampleCount)
  //   * EXT_multisampled_render_to_texture is supported on the destination
  //
  // Otherwise, an offscreen texture is bound for rendering and we return
  // MSAAResolveAction::framebufferBlit.
  virtual MSAAResolveAction bindFramebufferForDepthStencilMode(
      RenderContextGLImpl*,
      int desiredSampleCount,
      const IAABB* preserveBounds = nullptr,
      bool* isFBO0 = nullptr) = 0;

  // Returns false if bindFramebufferForDepthStencilMode() would render into a
  // client depth buffer that isn't 24-bit unorm. The GL shaders are built for
  // 24-bit depth, so we refuse to draw instead of rendering incorrectly.
  // NOTE: This is always true for TextureRenderTargetGL, where we create our
  // own depth buffer. It can only be false for FramebufferRenderTargetGL, where
  // the client provides depth.
  virtual bool depthBufferIs24BitUnorm(int desiredSampleCount) = 0;

#ifdef GL_ANGLE_shader_pixel_local_storage
  // ANGLE_shader_pixel_local_storage requires all backing textures in a
  // render pass to have identical dimensions, so we can't use the context's
  // "TransientPLSBacking" resource. Instead, this method ensures backing
  // textures of identical width & height to the render target are allocated.
  virtual void allocateWebGLPLSBacking(const GLCapabilities&) = 0;
#endif

  // Returns a texture that may be used in the absence of
  // KHR_blend_equation_advanced to make a copy of the render target for
  // blending.
  GLuint dstColorTexture();
  void bindDstColorFramebuffer(GLenum target);

protected:
  RenderTargetGL(uint32_t width, uint32_t height) : RenderTarget(width, height)
  {}

private:
  glutils::Texture m_dstColorTexture = glutils::Texture::Zero();
  glutils::Framebuffer m_dstColorFramebuffer = glutils::Framebuffer::Zero();
};

// GL render target that draws to an external texture provided by the client.
//
// Client must call setTargetTexture() before using this render target.
class TextureRenderTargetGL
    : public LITE_RTTI_OVERRIDE(RenderTargetGL, TextureRenderTargetGL)
{
public:
  TextureRenderTargetGL(uint32_t width, uint32_t height)
      : lite_rtti_override(width, height)
  {}
  ~TextureRenderTargetGL();

  GLuint externalTextureID() const { return m_externalTextureID; }

  // External textures keep GL's bottom up rows for whoever consumes them.
  // Canvases opt out so their rows match every other backend.
  void setBottomUp(bool bottomUp) { m_bottomUp = bottomUp; }
  bool bottomUp() const override { return m_bottomUp; }

  // Set the texture being rendered to. Ownership of this object is not
  // assumed; the caller must delete it when done.
  void setTargetTexture(GLuint externalTextureID)
  {
    m_externalTextureID = externalTextureID;
    m_externalTextureAttachmentDirty = true;
    m_dsFBOExternalTextureAttachmentDirty = true;
    m_webglPLSBindingsDirty = true;
  }

  void bindDestinationFramebuffer(GLenum target) final
  {
    bindTextureFramebuffer(target);
  }
  GLuint renderTexture() final { return externalTextureID(); }
  void bindTextureFramebuffer(GLenum target) final;
  void bindHeadlessFramebuffer(const GLCapabilities&) final;
  MSAAResolveAction bindFramebufferForDepthStencilMode(
      RenderContextGLImpl*,
      int desiredSampleCount,
      const IAABB* preserveBounds,
      bool* isFBO0) final;
  bool depthBufferIs24BitUnorm(int /*desiredSampleCount*/) final
  {
    // Texture render targets allocate their own depth/stencil.
    return true;
  }

#ifdef GL_ANGLE_shader_pixel_local_storage
  void allocateWebGLPLSBacking(const GLCapabilities&) final;
#endif

private:
  // Not owned or deleted by us.
  GLuint m_externalTextureID = 0;
  bool m_bottomUp = true;

  glutils::Framebuffer m_framebufferID = glutils::Framebuffer::Zero();
  glutils::Framebuffer m_headlessFramebuffer = glutils::Framebuffer::Zero();

  // Has m_externalTextureID been invalidated since the last time we used
  // m_framebufferID?
  bool m_externalTextureAttachmentDirty = false;

  // For ANGLE_shader_pixel_local_storage attachments.
  glutils::Texture m_webglPLSBackingR32UI = glutils::Texture::Zero();
  // Fallback for when backing PLS planes with GL_TEXTURE_2D_ARRAY is broken
  // (i.e., on ANGLE's d3d11 renderer).
  glutils::Texture m_webglPLSBackingR32UIFallback = glutils::Texture::Zero();
  glutils::Texture m_webglPLSBackingRGBA8 = glutils::Texture::Zero();
  bool m_webglPLSBindingsDirty = false;

  // For InterlockMode::depthStencil: Separate FBO which is equipped with
  // a depth/stencil buffer and optional MSAA.
  glutils::Framebuffer m_dsFBO = glutils::Framebuffer::Zero();
  glutils::Renderbuffer m_dsFBOColorBuffer = glutils::Renderbuffer::Zero();
  glutils::Renderbuffer
      m_dsFBODepthStencilBuffer = glutils::Renderbuffer::Zero();
  int m_dsFBOSampleCount = 0;

  // Has m_externalTextureID been invalidated since the last time we used
  // m_dsFBO?
  bool m_dsFBOExternalTextureAttachmentDirty = false;
};

// GL render target that draws to an external, immutable FBO provided by the
// client. Since the external FBO is immutable and usually not readable either,
// it is almost always better to use TextureRenderTargetGL if possible.
class FramebufferRenderTargetGL
    : public LITE_RTTI_OVERRIDE(RenderTargetGL, FramebufferRenderTargetGL)
{
public:
  FramebufferRenderTargetGL(
      uint32_t width,
      uint32_t height,
      GLuint externalFramebufferID,
      uint32_t sampleCount)
      : lite_rtti_override(width, height)
      , m_externalFramebufferID(externalFramebufferID)
      , m_sampleCount(sampleCount)
      , m_textureRenderTarget(width, height)
  {}

  ~FramebufferRenderTargetGL();

  uint32_t sampleCount() const { return m_sampleCount; }

  bool bottomUp() const override { return true; }

  // Ensures a texture is allocated that mirrors our external FBO. (We can't
  // modify the external FBO and usually can't read it either, so we often
  // have no choice but to render to an offscreen texture first.)
  void allocateOffscreenTargetTexture();

  void bindDestinationFramebuffer(GLenum target) final;
  GLuint renderTexture() final;
  void bindTextureFramebuffer(GLenum target) final;
  void bindHeadlessFramebuffer(const GLCapabilities&) final;
  MSAAResolveAction bindFramebufferForDepthStencilMode(
      RenderContextGLImpl*,
      int desiredSampleCount,
      const IAABB* preserveBounds,
      bool* isFBO0) final;
  bool depthBufferIs24BitUnorm(int desiredSampleCount) final;

#ifdef GL_ANGLE_shader_pixel_local_storage
  void allocateWebGLPLSBacking(const GLCapabilities&) final;
#endif

private:
  // Warns if the client's framebuffer has inadequate depth/stencil precision.
  // Returns false if its depth isn't 24-bit unorm.
  bool validateDepthStencilPrecisionOnce();

  // Ownership of this object is not assumed; the client must delete it when
  // done.
  const GLuint m_externalFramebufferID;
  const uint32_t m_sampleCount;
  bool m_didValidateDepthStencilPrecision = false;
  bool m_depthIs24BitUnorm = false;

  // Holds the PLS textures we might need.
  TextureRenderTargetGL m_textureRenderTarget;

  // Created for m_textureRenderTarget if/when we can't render directly to the
  // framebuffer.
  glutils::Texture m_offscreenTargetTexture = glutils::Texture::Zero();
};
} // namespace rive::gpu

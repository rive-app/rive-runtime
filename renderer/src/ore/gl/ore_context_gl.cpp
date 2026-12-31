/*
 * Copyright 2025 Rive
 */

#include "rive/renderer/gl/load_gles_extensions.hpp"
#include "rive/renderer/gl/render_target_gl.hpp"
#include "rive/math/math_types.hpp"
#include "rive/renderer/ore/ore_context_gl.hpp"
#include "rive/renderer/ore/ore_script_guards.hpp"
#include "ore_bind_group_gl.hpp"
#include "ore_buffer_gl.hpp"
#include "ore_compute_gl.hpp"
#include "ore_pipeline_gl.hpp"
#include "ore_render_pass_gl.hpp"
#include "ore_sampler_gl.hpp"
#include "ore_shader_module_gl.hpp"
#include "ore_texture_gl.hpp"
#include "rive/renderer/render_canvas.hpp"
#include "rive/rive_types.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <string>
#ifdef RIVE_ANDROID
#include <EGL/egl.h>
typedef void(GL_APIENTRY* PFNGLTEXTUREVIEWRIVEPROC)(
    GLuint texture,
    GLenum target,
    GLuint origtexture,
    GLenum internalformat,
    GLuint minlevel,
    GLuint numlevels,
    GLuint minlayer,
    GLuint numlayers);
// GLES names it only through OES_texture_view or EXT_texture_view.
static PFNGLTEXTUREVIEWRIVEPROC glTextureViewRIVE = nullptr;
#endif
#ifdef __EMSCRIPTEN__
#include <emscripten/html5.h>
#include <webgl/webgl2.h>
#include <cstdio>
#endif

// From GL_EXT_texture_filter_anisotropic, which the core GLES3 headers omit.
#ifndef GL_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_TEXTURE_MAX_ANISOTROPY_EXT 0x84FE
#endif
#ifndef GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT 0x84FF
#endif

namespace rive::ore
{

// ============================================================================
// Enum → GL conversion helpers (used by factory methods)
// ============================================================================

static GLenum oreFormatToGLInternal(TextureFormat fmt)
{
  switch (fmt)
  {
    case TextureFormat::r8unorm:
      return GL_R8;
    case TextureFormat::rg8unorm:
      return GL_RG8;
    case TextureFormat::rgba8unorm:
      return GL_RGBA8;
    case TextureFormat::rgba8snorm:
      return GL_RGBA8_SNORM;
    case TextureFormat::bgra8unorm:
      return GL_RGBA8;
    case TextureFormat::rgba16float:
      return GL_RGBA16F;
    case TextureFormat::rg16float:
      return GL_RG16F;
    case TextureFormat::r16float:
      return GL_R16F;
    case TextureFormat::rgba32float:
      return GL_RGBA32F;
    case TextureFormat::rg32float:
      return GL_RG32F;
    case TextureFormat::r32float:
      return GL_R32F;
    case TextureFormat::rgb10a2unorm:
      return GL_RGB10_A2;
    case TextureFormat::r11g11b10float:
      return GL_R11F_G11F_B10F;
    case TextureFormat::depth16unorm:
      return GL_DEPTH_COMPONENT16;
    case TextureFormat::depth24plusStencil8:
      return GL_DEPTH24_STENCIL8;
    case TextureFormat::depth32float:
      return GL_DEPTH_COMPONENT32F;
    case TextureFormat::depth32floatStencil8:
      return GL_DEPTH32F_STENCIL8;
    case TextureFormat::etc2rgb8:
      return GL_COMPRESSED_RGB8_ETC2;
    case TextureFormat::etc2rgba8:
      return GL_COMPRESSED_RGBA8_ETC2_EAC;
#ifdef GL_COMPRESSED_RGBA_S3TC_DXT1_EXT
    case TextureFormat::bc1unorm:
      return GL_COMPRESSED_RGBA_S3TC_DXT1_EXT;
    case TextureFormat::bc3unorm:
      return GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
#else
    case TextureFormat::bc1unorm:
    case TextureFormat::bc3unorm:
      RIVE_UNREACHABLE();
#endif
#ifdef GL_COMPRESSED_RGBA_BPTC_UNORM
    case TextureFormat::bc7unorm:
      return GL_COMPRESSED_RGBA_BPTC_UNORM;
#else
    case TextureFormat::bc7unorm:
      RIVE_UNREACHABLE();
#endif
    case TextureFormat::astc4x4:
      return GL_COMPRESSED_RGBA_ASTC_4x4_KHR;
    case TextureFormat::astc6x6:
      return GL_COMPRESSED_RGBA_ASTC_6x6_KHR;
    case TextureFormat::astc8x8:
      return GL_COMPRESSED_RGBA_ASTC_8x8_KHR;
    case TextureFormat::r32uint:
      return GL_R32UI;
    case TextureFormat::rg32uint:
      return GL_RG32UI;
    case TextureFormat::rgba8uint:
      return GL_RGBA8UI;
  }
  RIVE_UNREACHABLE();
}

// static bool isDepthFormat(TextureFormat fmt)
//{
//     return fmt == TextureFormat::depth16unorm ||
//            fmt == TextureFormat::depth24plusStencil8 ||
//            fmt == TextureFormat::depth32float ||
//            fmt == TextureFormat::depth32floatStencil8;
// }

static GLenum oreTextureTypeToGLTarget(TextureType type)
{
  switch (type)
  {
    case TextureType::texture2D:
      return GL_TEXTURE_2D;
    case TextureType::cube:
      return GL_TEXTURE_CUBE_MAP;
    case TextureType::texture3D:
      return GL_TEXTURE_3D;
    case TextureType::array2D:
      return GL_TEXTURE_2D_ARRAY;
  }
  RIVE_UNREACHABLE();
}

static GLenum oreFilterToGL(Filter f)
{
  return (f == Filter::linear) ? GL_LINEAR : GL_NEAREST;
}

static GLenum oreMipmapFilterToGL(Filter min, Filter mip)
{
  if (min == Filter::linear)
  {
    return (mip == Filter::linear) ? GL_LINEAR_MIPMAP_LINEAR
                                   : GL_LINEAR_MIPMAP_NEAREST;
  }
  return (mip == Filter::linear) ? GL_NEAREST_MIPMAP_LINEAR
                                 : GL_NEAREST_MIPMAP_NEAREST;
}

static GLenum oreWrapToGL(WrapMode mode)
{
  switch (mode)
  {
    case WrapMode::repeat:
      return GL_REPEAT;
    case WrapMode::mirrorRepeat:
      return GL_MIRRORED_REPEAT;
    case WrapMode::clampToEdge:
      return GL_CLAMP_TO_EDGE;
  }
  RIVE_UNREACHABLE();
}

static GLenum oreCompareFunctionToGL(CompareFunction fn)
{
  switch (fn)
  {
    case CompareFunction::none:
    case CompareFunction::never:
      return GL_NEVER;
    case CompareFunction::less:
      return GL_LESS;
    case CompareFunction::equal:
      return GL_EQUAL;
    case CompareFunction::lessEqual:
      return GL_LEQUAL;
    case CompareFunction::greater:
      return GL_GREATER;
    case CompareFunction::notEqual:
      return GL_NOTEQUAL;
    case CompareFunction::greaterEqual:
      return GL_GEQUAL;
    case CompareFunction::always:
      return GL_ALWAYS;
  }
  RIVE_UNREACHABLE();
}

// ============================================================================
// Context lifecycle
// ============================================================================

ContextGL::~ContextGL()
{
  for (const GLWaitingRead& waiting : m_glWaitingReads)
    waiting.read->failOnDevice();
  // Every pass this context handed a scratch object to is finished by now:
  // a pass cannot outlive the context it validates against. The caller
  // still owes us a current GL context here, same as every other ore GL
  // object destructor.
  if (m_scratchFBO != 0)
  {
    glDeleteFramebuffers(1, &m_scratchFBO);
  }
  if (m_scratchResolveFBO != 0)
  {
    glDeleteFramebuffers(1, &m_scratchResolveFBO);
  }
  if (m_scratchVAO != 0)
  {
    glDeleteVertexArrays(1, &m_scratchVAO);
  }
  // Timer queries, wherever a frame left them.
  for (const GLProfileFrame& frame : m_glProfileSubmitted)
  {
    for (const auto& pass : frame.passes)
      m_glProfileIdle.push_back(pass.first);
  }
  for (const auto& pass : m_glProfileFrame.passes)
    m_glProfileIdle.push_back(pass.first);
  if (!m_glProfileIdle.empty())
  {
    glDeleteQueries(
        static_cast<GLsizei>(m_glProfileIdle.size()),
        m_glProfileIdle.data());
  }
  // In Emscripten's GL tables these keep the context alive; deleting can block.
  for (unsigned int program : m_parked->programs)
    glDeleteProgram(program);
  for (unsigned int shader : m_parked->shaders)
    glDeleteShader(shader);
  m_parked->contextAlive = false;
}

// ============================================================================
// Scratch pass objects
// ============================================================================

GLuint ContextGL::acquireScratchFBO()
{
  if (m_scratchFBOLent)
  {
    // A pass is already holding it; the caller mints its own.
    return 0;
  }
  m_scratchFBOLent = true;
  if (m_scratchFBO == 0)
  {
    glGenFramebuffers(1, &m_scratchFBO);
    return m_scratchFBO;
  }
  // Hand it over as empty as a fresh one: a pass with fewer attachments
  // than the last would otherwise render into that one's leftovers, and a
  // detached texture cannot dangle here once its owner is freed.
  glBindFramebuffer(GL_FRAMEBUFFER, m_scratchFBO);
  for (uint32_t i = 0; i < m_scratchFBOColorCount; ++i)
  {
    glFramebufferTexture2D(
        GL_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0 + i,
        GL_TEXTURE_2D,
        0,
        0);
  }
  if (m_scratchFBODepthAttachment != 0)
  {
    glFramebufferTexture2D(
        GL_FRAMEBUFFER,
        m_scratchFBODepthAttachment,
        GL_TEXTURE_2D,
        0,
        0);
  }
  // READ_BUFFER is per FBO state and finish()'s MSAA resolve moves it off
  // the default, so restore what a freshly minted FBO would have.
  glReadBuffer(GL_COLOR_ATTACHMENT0);
  m_scratchFBOColorCount = 0;
  m_scratchFBODepthAttachment = 0;
  return m_scratchFBO;
}

void ContextGL::invalidateScratchFramebuffers()
{
  // A borrower owns the attachments and expects finish() to restore its
  // previous FBO. Deleting either scratch FBO while a pass is live would
  // violate both assumptions.
  assert(!m_scratchFBOLent);

  if (m_scratchFBO != 0)
  {
    glDeleteFramebuffers(1, &m_scratchFBO);
    m_scratchFBO = 0;
  }
  if (m_scratchResolveFBO != 0)
  {
    glDeleteFramebuffers(1, &m_scratchResolveFBO);
    m_scratchResolveFBO = 0;
  }
  m_scratchFBOColorCount = 0;
  m_scratchFBODepthAttachment = 0;
}

void ContextGL::releaseScratchFBO(uint32_t colorCount, GLuint depthAttachment)
{
  m_scratchFBOColorCount = colorCount;
  m_scratchFBODepthAttachment = depthAttachment;
  m_scratchFBOLent = false;
}

GLuint ContextGL::acquireScratchVAO()
{
  if (m_scratchVAOLent)
  {
    return 0;
  }
  m_scratchVAOLent = true;
  if (m_scratchVAO == 0)
  {
    glGenVertexArrays(1, &m_scratchVAO);
  }
  // Nothing to scrub: finish() disables every attrib array it enabled and
  // drops the element buffer before it hands the VAO back.
  return m_scratchVAO;
}

void ContextGL::releaseScratchVAO() { m_scratchVAOLent = false; }

GLuint ContextGL::scratchResolveFBO()
{
  // The resolve blit's destination is rebuilt attachment by attachment on
  // every use, and it is never live across a pass boundary, so it needs no
  // lending state.
  if (m_scratchResolveFBO == 0)
  {
    glGenFramebuffers(1, &m_scratchResolveFBO);
  }
  return m_scratchResolveFBO;
}

void ContextGL::resolveAttachment(
    unsigned int point,
    unsigned int texture,
    uint32_t width,
    uint32_t height)
{
  const bool color = point != GL_DEPTH_ATTACHMENT &&
                     point != GL_DEPTH_STENCIL_ATTACHMENT;
  const GLenum to = color ? GL_COLOR_ATTACHMENT0 : point;
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, scratchResolveFBO());
  glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, to, GL_TEXTURE_2D, texture, 0);
  GLbitfield mask = GL_COLOR_BUFFER_BIT;
  const GLenum none = GL_NONE;
  if (color)
  {
    glReadBuffer(point);
  }
  else
  {
    // Draw buffers are FBO state and default to color attachment zero,
    // which a framebuffer of depth alone does not have.
    glDrawBuffers(1, &none);
    mask = point == GL_DEPTH_ATTACHMENT
               ? GL_DEPTH_BUFFER_BIT
               : GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT;
  }
  glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, mask, GL_NEAREST);
  // A kept resolve FBO would otherwise name this texture until the next
  // resolve overwrites it.
  glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, to, GL_TEXTURE_2D, 0, 0);
  if (!color)
  {
    const GLenum first = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &first);
  }
}

static GLenum attachmentPoint(TextureFormat format)
{
  switch (format)
  {
    case TextureFormat::depth16unorm:
    case TextureFormat::depth32float:
      return GL_DEPTH_ATTACHMENT;
    case TextureFormat::depth24plusStencil8:
    case TextureFormat::depth32floatStencil8:
      return GL_DEPTH_STENCIL_ATTACHMENT;
    default:
      return GL_COLOR_ATTACHMENT0;
  }
}

static bool sameSize(const TextureView* a, const TextureView* b)
{
  return b == nullptr ||
         (a->width() == b->width() && a->height() == b->height());
}

void ContextGL::glZeroNewTextures(const RenderPassDesc& desc, bool complete)
{
  if (m_newTextures.empty())
    return;
  // A clear reaches only where every attachment does.
  const TextureView* first = desc.depthStencil.view;
  bool whole = complete;
  for (uint32_t i = 0; i < desc.colorCount; ++i)
  {
    const TextureView* view = desc.colorAttachments[i].view;
    if (view == nullptr)
      continue;
    whole = whole && sameSize(view, first);
    first = view;
  }
  zeroNewTextures(desc, whole);
}

#ifndef RIVE_WEBGL
void ContextGL::glZeroRenderbuffer(TextureGL* texture)
{
  // A texture can be made inside a pass, which keeps what it had set.
  GLint draw = 0, stencilMask = 0, stencilBackMask = 0;
  GLboolean colorMask[4], depthMask;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  // The first draw buffer's, the only one the clear below goes through.
  glGetBooleanv(GL_COLOR_WRITEMASK, colorMask);
  const bool apart = m_features.perTargetWriteMask;
  glGetBooleanv(GL_DEPTH_WRITEMASK, &depthMask);
  glGetIntegerv(GL_STENCIL_WRITEMASK, &stencilMask);
  glGetIntegerv(GL_STENCIL_BACK_WRITEMASK, &stencilBackMask);
  const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
  glDisable(GL_SCISSOR_TEST);

  const GLenum point = attachmentPoint(texture->format());
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, scratchResolveFBO());
  glFramebufferRenderbuffer(
      GL_DRAW_FRAMEBUFFER,
      point,
      GL_RENDERBUFFER,
      texture->m_glRenderbuffer);
  if (point == GL_COLOR_ATTACHMENT0)
  {
    const GLboolean all[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
    glFirstTargetWriteMask(apart, all);
    const GLuint none[4] = {};
    const GLfloat clear[4] = {};
    if (textureFormatIsUint(texture->format()))
      glClearBufferuiv(GL_COLOR, 0, none);
    else
      glClearBufferfv(GL_COLOR, 0, clear);
  }
  else
  {
    // As resolveAttachment does for depth alone.
    const GLenum none = GL_NONE, first = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &none);
    glDepthMask(GL_TRUE);
    glStencilMask(~0u);
    const GLfloat zero = 0;
    if (point == GL_DEPTH_STENCIL_ATTACHMENT)
      glClearBufferfi(GL_DEPTH_STENCIL, 0, zero, 0);
    else
      glClearBufferfv(GL_DEPTH, 0, &zero);
    glDrawBuffers(1, &first);
  }
  glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, point, GL_RENDERBUFFER, 0);

  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
  glFirstTargetWriteMask(apart, colorMask);
  glDepthMask(depthMask);
  glStencilMaskSeparate(GL_FRONT, stencilMask);
  glStencilMaskSeparate(GL_BACK, stencilBackMask);
  if (scissor)
  {
    glEnable(GL_SCISSOR_TEST);
  }
}
#endif

TextureGL* ContextGL::resolvedCopy(TextureGL* texture)
{
  if (texture->m_resolved != nullptr)
  {
    return texture->m_resolved.get();
  }
  // A bind group can be made inside a pass, which keeps the texture unit,
  // framebuffers and scissor it had.
  GLint unit = 0, bound = 0, read = 0, draw = 0;
  glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
  glActiveTexture(GL_TEXTURE0);
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
  glDisable(GL_SCISSOR_TEST);

  TextureDesc desc;
  desc.width = texture->width();
  desc.height = texture->height();
  desc.format = texture->format();
  desc.renderTarget = true;
  texture->m_resolved = static_rcp_cast<TextureGL>(makeTexture(desc));

  // What passes drew before a shader asked to read it.
  GLuint source = 0;
  glGenFramebuffers(1, &source);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, source);
  const GLenum point = attachmentPoint(texture->format());
  glFramebufferRenderbuffer(
      GL_READ_FRAMEBUFFER,
      point,
      GL_RENDERBUFFER,
      texture->m_glRenderbuffer);
  resolveAttachment(
      point,
      texture->m_resolved->m_glTexture,
      desc.width,
      desc.height);
  glDeleteFramebuffers(1, &source);
  texture->m_resolved->m_unfilled.clear();

  glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
  if (scissor)
  {
    glEnable(GL_SCISSOR_TEST);
  }
  glBindTexture(GL_TEXTURE_2D, bound);
  glActiveTexture(unit);
  return texture->m_resolved.get();
}

#ifndef RIVE_WEBGL
static GLint glInteger(GLenum name)
{
  GLint value = 0;
  glGetIntegerv(name, &value);
  return value;
}

static uint32_t glIndexedInteger(GLenum name, GLuint index)
{
  GLint value = 0;
  glGetIntegeri_v(name, index, &value);
  return static_cast<uint32_t>(std::max(value, 0));
}

// Our compute GLSL is ES 3.10, which desktop GL compiles from 4.5.
static void glEnableCompute(
    Features& f,
    GLBindingPoints& points,
    const GLCapabilities& caps,
    bool imageFormats,
    bool textureViews)
{
  const bool es31 = caps.isGLES ? caps.isContextVersionAtLeast(3, 1)
                                : caps.isContextVersionAtLeast(4, 5);
  // Not the renderer's storage buffer flag, which is off where a vertex stage
  // binds fewer than it needs. These versions have storage buffers in core.
  if (!es31 || !caps.ARB_compute_shader)
    return;
  // Both or neither, as on Vulkan: where they are on, a compute stage binds
  // WebGPU's eight storage buffers.
  const GLint programBlocks = glInteger(GL_MAX_COMBINED_SHADER_STORAGE_BLOCKS);
  const GLint stageBlocks = std::min(
      glInteger(GL_MAX_COMPUTE_SHADER_STORAGE_BLOCKS),
      programBlocks);
  // A compute entry counts its storage buffers from 0, so eight points too.
  const GLint storagePoints = glInteger(GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS);
  if (stageBlocks < 8 || storagePoints < 8)
    return;
  points.storageBuffers = storagePoints;
  points.imageUnits = glInteger(GL_MAX_IMAGE_UNITS);
  f.computeShaders = true;
  f.storageBuffers = true;
  f.indirectDispatch = true;
  // WebGPU stores to four textures in a fragment or compute stage, and GLSL
  // ES names rg32f and rg32ui only with NV_image_formats. An image binds all
  // layers from the first or one, so other layers of an array take a view.
  f.storageTextures = imageFormats && textureViews &&
                      std::min(
                          glInteger(GL_MAX_FRAGMENT_IMAGE_UNIFORMS),
                          glInteger(GL_MAX_COMPUTE_IMAGE_UNIFORMS)) >= 4;
  // A vertex stage may read them too.
  f.storageTextureRead = f.storageTextures &&
                         glInteger(GL_MAX_VERTEX_IMAGE_UNIFORMS) >= 4;
  fillDrawStageStorage(f);
  // Mali gives a vertex stage no storage blocks and older Adreno four. A
  // draw's two stages share the program's count, the fragment stage first.
  const GLint fragmentBlocks = std::clamp(
      glInteger(GL_MAX_FRAGMENT_SHADER_STORAGE_BLOCKS),
      0,
      8);
  const GLint vertexBlocks = std::clamp(
      glInteger(GL_MAX_VERTEX_SHADER_STORAGE_BLOCKS),
      0,
      std::min(8, programBlocks - fragmentBlocks));
  f.maxStorageBuffersInVertexStage = static_cast<uint32_t>(vertexBlocks);
  f.maxStorageBuffersInFragmentStage = static_cast<uint32_t>(fragmentBlocks);
  f.maxComputeWorkgroupSizeX = glIndexedInteger(
      GL_MAX_COMPUTE_WORK_GROUP_SIZE,
      0);
  f.maxComputeWorkgroupSizeY = glIndexedInteger(
      GL_MAX_COMPUTE_WORK_GROUP_SIZE,
      1);
  f.maxComputeWorkgroupSizeZ = glIndexedInteger(
      GL_MAX_COMPUTE_WORK_GROUP_SIZE,
      2);
  f.maxComputeInvocationsPerWorkgroup = glInteger(
      GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS);
  f.maxComputeWorkgroupStorageSize = glInteger(
      GL_MAX_COMPUTE_SHARED_MEMORY_SIZE);
  f.maxComputeWorkgroupsPerDimension = std::min(
      {glIndexedInteger(GL_MAX_COMPUTE_WORK_GROUP_COUNT, 0),
       glIndexedInteger(GL_MAX_COMPUTE_WORK_GROUP_COUNT, 1),
       glIndexedInteger(GL_MAX_COMPUTE_WORK_GROUP_COUNT, 2)});
  clampComputeLimits(f);
}
#endif

std::unique_ptr<ContextGL> ContextGL::Make(const GLCapabilities* capabilities)
{
  auto ctx = std::unique_ptr<ContextGL>(new ContextGL());

  Features& f = ctx->m_features;

#if defined(RIVE_WEBGL) && !defined(RIVE_WAGYU)
  // A browser keeps WebGL's draws inside their buffers. Native GLES does
  // not, and a Wagyu host is not known to.
  f.boundsDraws = true;
#endif
#ifdef RIVE_WEBGL
  // A wait blocks the browser's GPU thread, and with it every tab.
  ctx->m_neverWaitsOnBuilds = true;
#endif
#ifdef RIVE_DESKTOP_GL
  // Desktop GL renders to r11g11b10float with no extension. A desktop build
  // can be handed a GLES context, which needs the one scanned for below.
  f.colorBufferPackedFloat = !GLAD_GL_version_es;
  // No fallback where the context has no glCopyImageSubData.
  f.textureCopy = GLAD_RIVE_copy_image;
  // Core in desktop GL. GLES and WebGL have them as extensions.
  f.depthClipControl = !GLAD_GL_version_es;
  f.float32Filterable = !GLAD_GL_version_es;
#endif
  // GLES3 / WebGL2 baseline capabilities.
  f.perTargetBlend = f.perTargetWriteMask = glEnableTargetState();
  f.textureViewSampling = false; // No glTextureView on GLES3.
  f.drawBaseInstance = false;
  f.depthBiasClamp = false; // GLES3 glPolygonOffset has no clamp param.
  f.anisotropicFiltering = false;
  f.texture3D = true;
  // PowerVR loads a slice's pixels from other slices.
  const char* renderer = reinterpret_cast<const char*>(
      glGetString(GL_RENDERER));
  f.depthSlice = renderer == nullptr || strstr(renderer, "PowerVR") == nullptr;
  f.bufferReadback = true;
  f.textureReadback = true;
  f.textureArrays = true;
  f.integerTextures = true;
  // GL ES 3.0 binds no multisampled texture, so a shader reads its resolved
  // copy, where every sample is the same.
  f.multisampledTextureRead = false;
  f.bc = false;
  f.etc2 = true; // GLES3 mandates ETC2.
  f.astc = false;

  // Query limits.
  GLint maxTexSize = 0, maxCubeSize = 0, max3DSize = 0, maxUBOSize = 0;
  GLint maxDrawBuffers = 0, maxVertexAttribs = 0, maxTexUnits = 0;
  GLint maxSamples = 0, uboOffsetAlignment = 0, uniformBufferBindings = 0;
  glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTexSize);
  glGetIntegerv(GL_MAX_CUBE_MAP_TEXTURE_SIZE, &maxCubeSize);
  glGetIntegerv(GL_MAX_3D_TEXTURE_SIZE, &max3DSize);
  glGetIntegerv(GL_MAX_UNIFORM_BLOCK_SIZE, &maxUBOSize);
  glGetIntegerv(GL_MAX_DRAW_BUFFERS, &maxDrawBuffers);
  glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &maxVertexAttribs);
  glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &maxTexUnits);
  glGetIntegerv(GL_MAX_SAMPLES, &maxSamples);
  glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &uboOffsetAlignment);
  glGetIntegerv(GL_MAX_UNIFORM_BUFFER_BINDINGS, &uniformBufferBindings);

  f.maxTextureSize2D = maxTexSize;
  f.maxTextureSizeCube = maxCubeSize;
  f.maxTextureSize3D = max3DSize;
  f.maxUniformBufferSize = maxUBOSize;
  f.maxColorAttachments = std::min(
      static_cast<uint32_t>(maxDrawBuffers),
      kMaxColorAttachments);
  f.maxVertexAttributes = maxVertexAttribs;
  f.maxSamplers = maxTexUnits;
  ctx->m_bindingPoints.textureUnits = maxTexUnits;
  ctx->m_bindingPoints.uniformBuffers = uniformBufferBindings;
  // One of the counts every backend reports, the only ones a script may ask.
  f.maxSamples = maxSamples >= 8   ? 8
                 : maxSamples >= 4 ? 4
                 : maxSamples >= 2 ? 2
                                   : 1;
#ifndef RIVE_WEBGL
  // GL and GLES render to every float format with no extension from 3.2.
  GLint major = 0, minor = 0;
  glGetIntegerv(GL_MAJOR_VERSION, &major);
  glGetIntegerv(GL_MINOR_VERSION, &minor);
  if (major > 3 || (major == 3 && minor >= 2))
  {
    f.colorBufferFloat = true;
    f.colorBufferHalfFloat = true;
    f.colorBufferPackedFloat = true;
  }
#endif
  // Never below the default so scripts stay portable to D3D11.
  f.minUniformBufferOffsetAlignment = std::max(
      f.minUniformBufferOffsetAlignment,
      static_cast<uint32_t>(uboOffsetAlignment));

  // Check extensions.
  bool imageFormats = false;
  [[maybe_unused]] const char* textureView = nullptr;
#ifdef RIVE_DESKTOP_GL
  bool s3tc = false;
  // bc7. Core in desktop GL 4.2.
  bool bptc = !GLAD_GL_version_es && GLAD_IS_GL_VERSION_AT_LEAST(4, 2);
#endif
  GLint numExtensions = 0;
  glGetIntegerv(GL_NUM_EXTENSIONS, &numExtensions);
  for (GLint i = 0; i < numExtensions; ++i)
  {
    const char* ext = reinterpret_cast<const char*>(
        glGetStringi(GL_EXTENSIONS, i));
    if (!ext)
      continue;
    if (strcmp(ext, "GL_EXT_color_buffer_float") == 0)
    {
      // Full-float renderability implies half-float renderability.
      f.colorBufferFloat = true;
      f.colorBufferHalfFloat = true;
      f.colorBufferPackedFloat = true;
    }
    else if (strcmp(ext, "GL_EXT_color_buffer_half_float") == 0)
      f.colorBufferHalfFloat = true;
    else if (strcmp(ext, "GL_EXT_texture_filter_anisotropic") == 0)
      f.anisotropicFiltering = true;
    else if (strcmp(ext, "GL_KHR_texture_compression_astc_ldr") == 0)
      f.astc = true;
    else if (strcmp(ext, "GL_KHR_parallel_shader_compile") == 0)
      ctx->m_parallelShaderCompile = true;
    else if (strcmp(ext, "GL_EXT_depth_clamp") == 0)
      f.depthClipControl = true;
    else if (strcmp(ext, "GL_OES_texture_float_linear") == 0)
      f.float32Filterable = true;
    else if (strcmp(ext, "GL_NV_image_formats") == 0)
      imageFormats = true;
    else if (strcmp(ext, "GL_OES_texture_view") == 0)
      textureView = "glTextureViewOES";
    else if (strcmp(ext, "GL_EXT_texture_view") == 0 && textureView == nullptr)
      textureView = "glTextureViewEXT";
#ifndef RIVE_WEBGL
    else if (strcmp(ext, "GL_EXT_disjoint_timer_query") == 0)
    {
      ctx->m_glTimerQueries = true;
      ctx->m_glTimerDisjoint = true;
    }
    else if (strcmp(ext, "GL_ARB_timer_query") == 0)
      ctx->m_glTimerQueries = true;
#endif
#ifdef RIVE_DESKTOP_GL
    else if (strcmp(ext, "GL_EXT_texture_compression_s3tc") == 0)
      s3tc = true;
    else if (
        strcmp(ext, "GL_ARB_texture_compression_bptc") == 0 ||
        strcmp(ext, "GL_EXT_texture_compression_bptc") == 0)
      bptc = true;
#endif
  }
#ifdef RIVE_DESKTOP_GL
  f.bc = s3tc && bptc;
  // Core since desktop GL 3.3.
  if (!GLAD_GL_version_es && GLAD_IS_GL_VERSION_AT_LEAST(3, 3))
    ctx->m_glTimerQueries = true;
#endif
#if defined(RIVE_DESKTOP_GL)
  const bool textureViews = GLAD_RIVE_texture_view;
#elif defined(RIVE_ANDROID)
  if (textureView != nullptr)
    glTextureViewRIVE = reinterpret_cast<PFNGLTEXTUREVIEWRIVEPROC>(
        eglGetProcAddress(textureView));
  const bool textureViews = glTextureViewRIVE != nullptr;
#else
  const bool textureViews = false;
#endif
#ifndef RIVE_WEBGL
  if (capabilities != nullptr)
    glEnableCompute(
        f,
        ctx->m_bindingPoints,
        *capabilities,
        imageFormats || !capabilities->isGLES,
        textureViews);
#else
  (void)capabilities;
  (void)imageFormats;
  (void)textureViews;
#endif

  // drawBaseInstance stays false: the GL render pass does not yet wire
  // baseVertex/firstInstance through the base-vertex-base-instance draw
  // call, so reporting it true would silently drop those args.

#ifdef RIVE_WEBGL
  // On WebGL an extension must be enabled before its functionality (and
  // sometimes its name in the extension list) is available, so the scan
  // above misses it. Enable returns whether the browser supports it.
  // The two extensions are independent: half-float gates 16-bit float
  // targets, full-float gates 32-bit, and full-float implies half-float.
  auto webglCtx = emscripten_webgl_get_current_context();
  if (emscripten_webgl_enable_extension(webglCtx, "EXT_color_buffer_float"))
  {
    f.colorBufferFloat = true;
    f.colorBufferHalfFloat = true;
    f.colorBufferPackedFloat = true;
  }
  if (emscripten_webgl_enable_extension(
          webglCtx,
          "EXT_color_buffer_half_float"))
    f.colorBufferHalfFloat = true;
  if (emscripten_webgl_enable_extension(
          webglCtx,
          "EXT_texture_filter_anisotropic"))
    f.anisotropicFiltering = true;
  if (emscripten_webgl_enable_extension(
          webglCtx,
          "KHR_parallel_shader_compile"))
    ctx->m_parallelShaderCompile = true;
  if (emscripten_webgl_enable_extension(webglCtx, "EXT_depth_clamp"))
    f.depthClipControl = true;
  if (emscripten_webgl_enable_extension(webglCtx, "OES_texture_float_linear"))
    f.float32Filterable = true;
#endif
  f.multiview = glEnableMultiview();

  return ctx;
}

template <typename Status, typename Destroy>
static void deleteBuilt(
    std::vector<unsigned int>& names,
    Status status,
    Destroy destroy)
{
  names.erase(
      std::remove_if(
          names.begin(),
          names.end(),
          [&](unsigned int name) {
            GLint done = 0;
            status(name, GL_COMPLETION_STATUS_KHR, &done);
            if (done)
              destroy(name);
            return done != 0;
          }),
      names.end());
}

void ContextGL::reapParkedBuilds()
{
  deleteBuilt(m_parked->programs, glGetProgramiv, glDeleteProgram);
  deleteBuilt(m_parked->shaders, glGetShaderiv, glDeleteShader);
}

// Not in the GLES 3.0 headers: the timer query extensions' names, which
// desktop GL 3.3 shares.
static constexpr GLenum kGLTimeElapsed = 0x88BF;
static constexpr GLenum kGLGpuDisjoint = 0x8FBB;

void ContextGL::glBeginProfileFrame()
{
  if (!gpuProfiling())
  {
    // Frames left waiting when profiling stops would publish stale rows
    // once it resumes.
    for (GLProfileFrame& frame : m_glProfileSubmitted)
    {
      for (auto& pass : frame.passes)
        m_glProfileIdle.push_back(pass.first);
    }
    m_glProfileSubmitted.clear();
    m_glProfileFrameOpen = false;
    return;
  }
  if (!m_glTimerQueries)
  {
    if (!m_glProfileUnavailableWarned)
    {
      m_glProfileUnavailableWarned = true;
      fprintf(
          stderr,
          "[ore gpu] this device cannot time passes, so no profile "
          "will print\n");
    }
    return;
  }
  glResolveProfileFrames(/*wait=*/false);
  m_glProfileFrame.tag = gpuProfileTag();
  m_glProfileFrame.passes.clear();
  m_glProfileFrameOpen = true;
}

unsigned int ContextGL::glBeginProfilePass(std::string label)
{
  if (!m_glProfileFrameOpen || m_glProfileQueryActive)
  {
    return 0;
  }
  GLuint query = 0;
  if (!m_glProfileIdle.empty())
  {
    query = m_glProfileIdle.back();
    m_glProfileIdle.pop_back();
  }
  else
  {
    glGenQueries(1, &query);
  }
  if (query == 0)
  {
    return 0;
  }
  glBeginQuery(kGLTimeElapsed, query);
  m_glProfileQueryActive = true;
  m_glProfileFrame.passes.emplace_back(query, std::move(label));
  return query;
}

void ContextGL::glEndProfilePass(unsigned int query)
{
  if (query != 0 && m_glProfileQueryActive)
  {
    glEndQuery(kGLTimeElapsed);
    m_glProfileQueryActive = false;
  }
}

void ContextGL::glResolveProfileFrames(bool wait)
{
  if (wait && !m_glProfileSubmitted.empty())
  {
    glFinish();
  }
  size_t resolved = 0;
  for (GLProfileFrame& frame : m_glProfileSubmitted)
  {
    GLuint landed = GL_TRUE;
    for (size_t i = 0; i < frame.passes.size() && landed == GL_TRUE; ++i)
    {
      glGetQueryObjectuiv(
          frame.passes[i].first,
          GL_QUERY_RESULT_AVAILABLE,
          &landed);
    }
    if (landed != GL_TRUE)
    {
      break;
    }
    // The driver says when something, such as a power state change, came
    // between the stamps of any query read since the flag was last read.
    GLint disjoint = 0;
    if (m_glTimerDisjoint)
    {
      glGetIntegerv(kGLGpuDisjoint, &disjoint);
    }
    std::vector<GpuPassTiming> rows;
    for (auto& pass : frame.passes)
    {
      GLuint nanoseconds = 0;
      glGetQueryObjectuiv(pass.first, GL_QUERY_RESULT, &nanoseconds);
      if (disjoint == 0)
      {
        rows.push_back(
            {std::move(pass.second), static_cast<double>(nanoseconds) * 1e-6});
      }
      m_glProfileIdle.push_back(pass.first);
    }
    publishGpuPassTimings(rows, frame.tag);
    ++resolved;
  }
  m_glProfileSubmitted.erase(
      m_glProfileSubmitted.begin(),
      m_glProfileSubmitted.begin() + resolved);
}

void ContextGL::flushGpuPassTimings() { glResolveProfileFrames(/*wait=*/true); }

void ContextGL::beginFrame(const FrameDescriptor&)
{
  m_glFrameOpen = true;
  glSettleReads();
  dropUnheldNewTextures();
  glBeginProfileFrame();
  // Save GL state that Ore will modify, so Rive's PLS renderer state is
  // preserved across an Ore render pass.
  glGetIntegerv(GL_CURRENT_PROGRAM, &m_savedState.program);
  glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &m_savedState.arrayBuffer);
  glGetIntegerv(GL_UNIFORM_BUFFER_BINDING, &m_savedState.uniformBuffer);
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &m_savedState.framebuffer);
  glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &m_savedState.vertexArray);
  // NOTE: GL_ELEMENT_ARRAY_BUFFER is intentionally NOT saved here because
  // it is part of VAO state — restoring the VAO implicitly restores the
  // element buffer that was associated with it.
}

// Emscripten binds a deleted name as null, and there each probe is a GPU sync.
template <typename Probe> static bool savedNameAlive(Probe probe, int name)
{
#ifdef RIVE_WEBGL
  (void)probe;
  (void)name;
  return true;
#else
  return name == 0 || probe(static_cast<GLuint>(name)) == GL_TRUE;
#endif
}

void ContextGL::waitForGPU() {} // GL is synchronous after glFinish/flush.

void ContextGL::endFrame()
{
  if (m_glProfileFrameOpen)
  {
    // A pass left open would hold its query, and the frame, forever.
    if (m_glProfileQueryActive)
    {
      glEndQuery(kGLTimeElapsed);
      m_glProfileQueryActive = false;
    }
    m_glProfileSubmitted.push_back(std::move(m_glProfileFrame));
    m_glProfileFrame = {};
    m_glProfileFrameOpen = false;
  }
  // GL uses per pass inline replay, so no whole frame buffer to drain here.

  // Every pass hands its lend back in finish(), so with no pass open both
  // flags are clear here. Clear them anyway: a lend stranded by some future
  // early return between acquire and release would otherwise disable the
  // scratch objects for the life of the context.
  assert(!m_scratchFBOLent);
  assert(!m_scratchVAOLent);
  m_glFrameOpen = false;
  m_scratchFBOLent = false;
  m_scratchVAOLent = false;
  m_glComputeOpen = false;

  // Restore saved state. Each `RenderPass::finish()` already restores
  // its own captured VAO in-place, so by the time we get here only the
  // program / array-buffer / framebuffer bindings need restoring —
  // and only if they still exist. Mac ANGLE (GL-ES-3 over Metal)
  // strictly validates non-zero object IDs via GL_KHR_debug and will
  // abort if the host renderer has deleted a program or buffer
  // between our `beginFrame` save and this restore. Guard each bind
  // with the matching `glIs*` probe; name == 0 always refers to the
  // default object (no validation error).
  if (savedNameAlive(glIsProgram, m_savedState.program))
  {
    glUseProgram(m_savedState.program);
  }
  if (savedNameAlive(glIsVertexArray, m_savedState.vertexArray))
  {
    glBindVertexArray(m_savedState.vertexArray);
  }
  if (savedNameAlive(glIsBuffer, m_savedState.arrayBuffer))
  {
    glBindBuffer(GL_ARRAY_BUFFER, m_savedState.arrayBuffer);
  }
  if (savedNameAlive(glIsBuffer, m_savedState.uniformBuffer))
  {
    glBindBuffer(GL_UNIFORM_BUFFER, m_savedState.uniformBuffer);
  }
  // NOTE: GL_ELEMENT_ARRAY_BUFFER is intentionally NOT restored here.
  // It is VAO state — binding the saved VAO above already restored the
  // element buffer association. Explicitly binding it here would modify
  // the active VAO's element buffer, which can corrupt the host
  // renderer's VAO state if the saved value doesn't match.
  if (savedNameAlive(glIsFramebuffer, m_savedState.framebuffer))
  {
    glBindFramebuffer(GL_FRAMEBUFFER, m_savedState.framebuffer);
  }
}

// ============================================================================
// makeBuffer
// ============================================================================

rcp<Buffer> ContextGL::makeBuffer(const BufferDesc& desc)
{
  if (refusesBuffer(desc))
    return nullptr;
  auto buffer = rcp<BufferGL>(new BufferGL(desc.size, desc.usage));
  buffer->m_usages |= desc.extraUsage;
  buffer->m_glOreContext = this;
  if (desc.usage == BufferUsage::readback)
  {
    buffer->m_glShadow.resize(desc.size);
    return buffer;
  }

  glGenBuffers(1, &buffer->m_glBuffer);

  switch (desc.usage)
  {
    case BufferUsage::vertex:
      buffer->m_glTarget = GL_ARRAY_BUFFER;
      break;
    case BufferUsage::index:
      buffer->m_glTarget = GL_ELEMENT_ARRAY_BUFFER;
      break;
    case BufferUsage::uniform:
      buffer->m_glTarget = GL_UNIFORM_BUFFER;
      break;
#ifndef RIVE_WEBGL
    case BufferUsage::storage:
      buffer->m_glTarget = GL_SHADER_STORAGE_BUFFER;
      break;
    case BufferUsage::indirect:
      buffer->m_glTarget = GL_DRAW_INDIRECT_BUFFER;
      break;
#endif
    default:
      RIVE_UNREACHABLE();
      break;
  }

  // WebGL forbids binding a buffer to GL_ELEMENT_ARRAY_BUFFER if it was ever
  // bound to a different target, so index buffers must use their native
  // target. GL_ELEMENT_ARRAY_BUFFER is VAO state, so we save/restore the
  // current binding to avoid clobbering the host renderer's VAO.
  // Shaders write a storage buffer, and scripts update one with data too.
  GLenum glUsage = desc.data != nullptr &&
                           !buffer->hasUsage(BufferUsage::storage)
                       ? GL_STATIC_DRAW
                       : GL_DYNAMIC_DRAW;
  if (desc.usage == BufferUsage::index)
  {
    GLint prevEBO;
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &prevEBO);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffer->m_glBuffer);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, desc.size, desc.data, glUsage);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, prevEBO);
  }
  else
  {
    // std140 rounds a block up to 16 bytes, past the WGSL struct size, and
    // WebGL refuses to draw with a buffer shorter than the block.
    uint32_t size = desc.usage == BufferUsage::uniform
                        ? math::round_up_to_multiple_of<16>(desc.size)
                        : desc.size;
    // A storage buffer nothing wrote reads zeros, which GL leaves undefined.
    std::vector<uint8_t> zeros;
    if (desc.data == nullptr && buffer->hasUsage(BufferUsage::storage))
      zeros.resize(size);
    glBindBuffer(GL_COPY_WRITE_BUFFER, buffer->m_glBuffer);
    glBufferData(
        GL_COPY_WRITE_BUFFER,
        size,
        zeros.empty() ? nullptr : zeros.data(),
        glUsage);
    if (desc.data != nullptr)
    {
      glBufferSubData(GL_COPY_WRITE_BUFFER, 0, desc.size, desc.data);
    }
    glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
  }

  return buffer;
}

// ============================================================================
// makeTexture
// ============================================================================

rcp<Texture> ContextGL::makeTexture(const TextureDesc& desc)
{
  auto texture = rcp<TextureGL>(new TextureGL(desc));
  texture->m_glOreContext = this;

  glGenTextures(1, &texture->m_glTexture);
  texture->m_glTarget = oreTextureTypeToGLTarget(desc.type);

  GLenum internalFormat = oreFormatToGLInternal(desc.format);

  // Force the active unit to GL_TEXTURE0 before a transient bind. The host
  // renderer (Rive PLS) reserves units 8..14 for its own textures and
  // assumes those bindings persist between flushes. If the caller entered
  // with one of those units active (common after a flush), a naked
  // glBindTexture() here would overwrite Rive's binding on that unit.
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(texture->m_glTarget, texture->m_glTexture);

  switch (desc.type)
  {
    case TextureType::texture2D:
      if (desc.sampleCount > 1)
      {
        // MSAA render targets use renderbuffers — they can't be
        // sampled anyway, and renderbuffers work on all
        // GL/GLES3/WebGL2 (unlike GL_TEXTURE_2D_MULTISAMPLE).
        glDeleteTextures(1, &texture->m_glTexture);
        texture->m_glTexture = 0;
        texture->m_glTarget = 0;

        glGenRenderbuffers(1, &texture->m_glRenderbuffer);
        glBindRenderbuffer(GL_RENDERBUFFER, texture->m_glRenderbuffer);
        glRenderbufferStorageMultisample(
            GL_RENDERBUFFER,
            desc.sampleCount,
            internalFormat,
            desc.width,
            desc.height);
        glBindRenderbuffer(GL_RENDERBUFFER, 0);
      }
      else
      {
        glTexStorage2D(
            GL_TEXTURE_2D,
            desc.numMipmaps,
            internalFormat,
            desc.width,
            desc.height);
      }
      break;

    case TextureType::cube:
      glTexStorage2D(
          GL_TEXTURE_CUBE_MAP,
          desc.numMipmaps,
          internalFormat,
          desc.width,
          desc.height);
      break;

    case TextureType::texture3D:
      glTexStorage3D(
          GL_TEXTURE_3D,
          desc.numMipmaps,
          internalFormat,
          desc.width,
          desc.height,
          desc.depthOrArrayLayers);
      break;

    case TextureType::array2D:
      glTexStorage3D(
          GL_TEXTURE_2D_ARRAY,
          desc.numMipmaps,
          internalFormat,
          desc.width,
          desc.height,
          desc.depthOrArrayLayers);
      break;
  }

  // Renderbuffer-backed MSAA textures don't have sampler parameters.
  if (texture->m_glRenderbuffer == 0)
  {
    // texelFetch above the base level needs a mip filter. Only integer
    // textures get one: under it WebGL refuses a draw into any of their mips.
    const bool mipFiltered = desc.numMipmaps > 1 &&
                             textureFormatIsUint(desc.format);
    glTexParameteri(
        texture->m_glTarget,
        GL_TEXTURE_MIN_FILTER,
        mipFiltered ? GL_NEAREST_MIPMAP_NEAREST : GL_NEAREST);
    glTexParameteri(texture->m_glTarget, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(texture->m_glTarget, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(texture->m_glTarget, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    texture->m_glMaxLevel = std::max(desc.numMipmaps, 1u) - 1;
    glTexParameteri(
        texture->m_glTarget,
        GL_TEXTURE_MAX_LEVEL,
        texture->m_glMaxLevel);
    glBindTexture(texture->m_glTarget, 0);
  }

#ifndef RIVE_WEBGL
  // A browser zeroes a new texture itself.
  if (texture->m_glRenderbuffer != 0)
  {
    glZeroRenderbuffer(texture.get());
  }
  else
  {
    texture->nothingFilled();
    // An open pass may read it at once.
    if (glPassOpen())
      texture->zeroUnfilled();
    else
      m_newTextures.push_back(texture);
  }
#endif
  return texture;
}

// ============================================================================
// makeTextureView
// ============================================================================

rcp<TextureView> ContextGL::makeTextureViewImpl(const TextureViewDesc& desc)
{
  Texture* tex = desc.texture;
  if (!tex)
    return nullptr;

  // GLES3 has no texture views, so bind groups carry the view's mip range.
  return rcp<TextureViewGL>(new TextureViewGL(ref_rcp(tex), desc));
}

// ============================================================================
// makeSampler
// ============================================================================

rcp<Sampler> ContextGL::makeSampler(const SamplerDesc& desc)
{
  auto sampler = rcp<SamplerGL>(new SamplerGL());

  glGenSamplers(1, &sampler->m_glSampler);
  GLuint s = sampler->m_glSampler;

  // Min filter includes mipmap mode.
  if (desc.maxLod > 0.0f)
  {
    glSamplerParameteri(
        s,
        GL_TEXTURE_MIN_FILTER,
        oreMipmapFilterToGL(desc.minFilter, desc.mipmapFilter));
  }
  else
  {
    glSamplerParameteri(
        s,
        GL_TEXTURE_MIN_FILTER,
        oreFilterToGL(desc.minFilter));
  }
  glSamplerParameteri(s, GL_TEXTURE_MAG_FILTER, oreFilterToGL(desc.magFilter));

  glSamplerParameteri(s, GL_TEXTURE_WRAP_S, oreWrapToGL(desc.wrapU));
  glSamplerParameteri(s, GL_TEXTURE_WRAP_T, oreWrapToGL(desc.wrapV));
  glSamplerParameteri(s, GL_TEXTURE_WRAP_R, oreWrapToGL(desc.wrapW));

  glSamplerParameterf(s, GL_TEXTURE_MIN_LOD, desc.minLod);
  glSamplerParameterf(s, GL_TEXTURE_MAX_LOD, desc.maxLod);

  // Every other backend honors maxAnisotropy.
  if (m_features.anisotropicFiltering && desc.maxAnisotropy > 1)
  {
    GLfloat maxSupported = 1.f;
    glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &maxSupported);
    glSamplerParameterf(
        s,
        GL_TEXTURE_MAX_ANISOTROPY_EXT,
        std::min(static_cast<GLfloat>(desc.maxAnisotropy), maxSupported));
  }

  if (desc.compare != CompareFunction::none)
  {
    glSamplerParameteri(s, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
    glSamplerParameteri(
        s,
        GL_TEXTURE_COMPARE_FUNC,
        oreCompareFunctionToGL(desc.compare));
  }
  sampler->recordDesc(desc);

  return sampler;
}

// ============================================================================
// makeShaderModule
// ============================================================================

static std::string shaderCompileError(GLuint shader)
{
  char log[1024] = {};
  GLint logLen = 0;
  glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &logLen);
  if (logLen > 0)
  {
    glGetShaderInfoLog(
        shader,
        std::min(logLen, (GLint)sizeof(log)),
        nullptr,
        log);
  }
  return std::string("Ore GL shader compile error: ") + log;
}

rcp<ShaderModule> ContextGL::makeShaderModule(const ShaderModuleDesc& desc)
{
  auto module = rcp<ShaderModuleGL>(new ShaderModuleGL());

  const char* source = static_cast<const char*>(desc.code);

  bool isVertex;
  if (desc.stage == ShaderStage::compute)
  {
    if (!m_features.computeShaders)
    {
      setLastError("makeShaderModule: %s", kNoCompute);
      return nullptr;
    }
    isVertex = false;
  }
  else if (desc.stage != ShaderStage::autoDetect)
  {
    isVertex = (desc.stage == ShaderStage::vertex);
  }
  else
  {
    // Legacy fallback: detect shader type from gl_Position presence.
    // Use bounded search — RSTB blobs are NOT null-terminated.
    const char* needle = "gl_Position";
    const size_t needleLen = 11; // strlen("gl_Position")
    isVertex = false;
    if (desc.codeSize >= needleLen)
    {
      const char* end = source + desc.codeSize - needleLen + 1;
      for (const char* p = source; p < end; ++p)
      {
        if (memcmp(p, needle, needleLen) == 0)
        {
          isVertex = true;
          break;
        }
      }
    }
  }
#ifndef RIVE_WEBGL
  if (desc.stage == ShaderStage::compute)
    module->m_glShaderType = GL_COMPUTE_SHADER;
  else
#endif
    module->m_glShaderType = isVertex ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER;

  module->m_glShader = glCreateShader(module->m_glShaderType);

  static const char kES310[] = "#version 310 es";
  module->m_glES310 = desc.codeSize >= sizeof(kES310) - 1 &&
                      memcmp(source, kES310, sizeof(kES310) - 1) == 0;
  GLint length = static_cast<GLint>(desc.codeSize);
  glShaderSource(module->m_glShader, 1, &source, &length);
  glCompileShader(module->m_glShader);

  GLint status = 1;
  if (!desc.deferBuildCheck || !m_parallelShaderCompile)
  {
    glGetShaderiv(module->m_glShader, GL_COMPILE_STATUS, &status);
  }
  else if (neverWaitsOnBuilds())
  {
    module->m_parked = m_parked;
  }
  if (!status)
  {
    setLastError("%s", shaderCompileError(module->m_glShader).c_str());
    glDeleteShader(module->m_glShader);
    return nullptr;
  }

  module->applyBindingMapFromDesc(desc);
  return module;
}

// ============================================================================
// GL uniform fixup (shared by pure GL and VK+GL backends)
// ============================================================================

/// Fix up UBO block bindings and sampler texture unit assignments for a
/// linked GL program. Driven entirely by the RSTB-baked fixup tables
/// carried on each `ShaderModule` (sidecar targets 14 = VS, 15 = FS).
/// The runtime never parses the emitted GLSL names — a row carries the
/// allocator's slot for the file, which each pipeline maps to its own.
///
/// Calls `glUniformBlockBinding` / `glUniform1i` by name: redundant
/// calls (a UBO declared in both VS and FS, which shows up in both
/// stages' fixup tables with the same slot) are harmless — the GL
/// driver overwrites with the same value.
// Depth-only pipelines have no user-supplied fragment shader, but GLES 3.0
// won't link a non-separable program object that lacks a fragment stage.
// Mirror Dawn's GL backend (its
// `UsePlaceholderFragmentInVertexOnlyPipeline` toggle, enabled on GLES):
// synthesize a no-op FS, attach + immediately glDeleteShader. The shader
// stays alive via GL refcount until the program is destroyed.
static void attachNoOpGLFragmentShader(GLuint program, bool es310)
{
  const char* src = es310 ? "#version 310 es\nvoid main() {}\n"
                          : "#version 300 es\nvoid main() {}\n";
  GLuint fs = glCreateShader(GL_FRAGMENT_SHADER);
  glShaderSource(fs, 1, &src, nullptr);
  glCompileShader(fs);
  glAttachShader(program, fs);
  glDeleteShader(fs);
}

// GLSL ES links only stages of one version, so upgrade compiles a 3.00 stage
// again as 3.10. OVR_multiview2 has the vertex shader declare its views, though
// any pipeline may draw in a multiview pass. Returns the compiler's error.
static std::string attachGLShader(
    GLuint program,
    GLuint compiled,
    GLenum type,
    bool upgrade,
    uint32_t views)
{
  if (!upgrade && views == 0)
  {
    glAttachShader(program, compiled);
    return {};
  }
  GLint length = 0;
  glGetShaderiv(compiled, GL_SHADER_SOURCE_LENGTH, &length);
  std::string source(static_cast<size_t>(std::max(length, 1)), '\0');
  glGetShaderSource(compiled, length, nullptr, source.data());
  source.resize(strlen(source.c_str()));
  // Any other version is left for the link to refuse.
  if (const size_t at = source.find("#version 300 es");
      upgrade && at != std::string::npos)
    source.replace(at, 15, "#version 310 es");
  if (views != 0)
  {
    if (source.find("GL_OVR_multiview2") == std::string::npos)
    {
      source.insert(
          source.find('\n', source.find("#version")) + 1,
          "#extension GL_OVR_multiview2 : require\n");
    }
    // Directives come before anything else, so it goes after the last one.
    source.insert(
        source.find('\n', source.rfind("#extension ")) + 1,
        "layout(num_views = " + std::to_string(views) + ") in;\n");
  }

  GLuint shader = glCreateShader(type);
  const char* text = source.c_str();
  glShaderSource(shader, 1, &text, nullptr);
  glCompileShader(shader);
  GLint status = 0;
  glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
  std::string error = status ? std::string() : shaderCompileError(shader);
  glAttachShader(program, shader);
  glDeleteShader(shader);
  return error;
}

// Puts each uniform `module`'s table names on the number `pipeline` gives its
// binding, which the table knows by the number it has in the module's file.
static void applyGLFixup(
    GLuint program,
    const Pipeline& pipeline,
    const ShaderModule* module)
{
  if (module == nullptr)
    return;
  for (const ShaderModule::GLFixupEntry& e : module->m_glFixup)
  {
    // GLSamplerUnits::pairSamplers gives each a unit of its own.
    if (e.kind == ShaderModule::GLFixupEntry::Kind::SamplerTwin)
      continue;
    const bool block = e.kind == ShaderModule::GLFixupEntry::Kind::UBOBlock;
    const ResourceKind kind = block ? ResourceKind::UniformBuffer
                                    : ResourceKind::SampledTexture;
    const BindingMap::Entry* baked = module->m_bindingMap.entryAtSlot(
        kind,
        e.slot);
    // A malformed map may name a group the pipeline has no table for.
    if (baked == nullptr || baked->group >= kMaxBindGroups)
      continue;
    const Pipeline::StageSlots slots = pipeline.slots(
        baked->group,
        baked->binding,
        slotSpace(kind));
    const uint16_t slot = glUnit(slots);
    if (slot == BindingMap::kAbsent)
      continue;
    if (block)
    {
      GLuint idx = glGetUniformBlockIndex(program, e.name.c_str());
      if (idx != GL_INVALID_INDEX)
        glUniformBlockBinding(program, idx, slot);
    }
    else
    {
      GLint loc = glGetUniformLocation(program, e.name.c_str());
      if (loc >= 0)
        glUniform1i(loc, slot);
    }
  }
}

static void oreGLFixupProgramBindings(
    GLuint program,
    const Pipeline& pipeline,
    const ShaderModule* vsModule,
    const ShaderModule* fsModule)
{
  glUseProgram(program);
  applyGLFixup(program, pipeline, vsModule);
  if (fsModule != vsModule)
    applyGLFixup(program, pipeline, fsModule);
  glUseProgram(0);
}

// ============================================================================
// makePipeline
// ============================================================================

rcp<Pipeline> ContextGL::makePipeline(
    const PipelineDesc& desc,
    std::string* outError)
{
  auto pipeline = rcp<PipelineGL>(new PipelineGL(desc));

  // --- Validate user-supplied layouts against shader binding map ---
  {
    std::string err;
    bool valid = validatePipelineDesc(
        desc,
        pipeline->m_bindingMap,
        NativeSlotScope::perKind,
        LayoutSlots::ignored,
        &err);
    if (valid)
    {
      pipeline->numberPerProgram();
      // A bake that does not say what its entries bind maps its whole file.
      valid = validateGLBindingPoints(
                  pipeline->m_bindingMap,
                  m_bindingPoints,
                  stagesNarrowedToEntries(
                      desc.vertexModule,
                      desc.vertexEntryPoint,
                      desc.fragmentModule,
                      desc.fragmentEntryPoint),
                  &err) &&
              validateDrawStageStorage(
                  this,
                  desc.bindGroupLayouts,
                  desc.bindGroupLayoutCount,
                  &err) &&
              validateUnclippedDepth(this, desc, &err);
    }
    if (!valid)
    {
      if (outError)
        *outError = err;
      else
        setLastError("GPUPipeline.new: %s", err.c_str());
      return nullptr;
    }
  }

  pipeline->m_glProgram = glCreateProgram();
  auto* vertMod = lite_rtti_cast<ShaderModuleGL*>(desc.vertexModule);
  assert(vertMod);
  auto* fragMod = lite_rtti_cast<ShaderModuleGL*>(desc.fragmentModule);
  assert(fragMod != nullptr || desc.fragmentModule == nullptr);
  const bool es310 = vertMod->m_glES310 ||
                     (fragMod != nullptr && fragMod->m_glES310);
  std::string error = attachGLShader(
      pipeline->m_glProgram,
      vertMod->m_glShader,
      GL_VERTEX_SHADER,
      es310 && !vertMod->m_glES310,
      desc.multiview);
  if (fragMod != nullptr && error.empty())
    error = attachGLShader(
        pipeline->m_glProgram,
        fragMod->m_glShader,
        GL_FRAGMENT_SHADER,
        es310 && !fragMod->m_glES310,
        0);
  else if (fragMod == nullptr)
    attachNoOpGLFragmentShader(pipeline->m_glProgram, es310);
  if (!error.empty())
  {
    if (outError)
      *outError = error;
    else
      setLastError("GPUPipeline.new: %s", error.c_str());
    return nullptr;
  }

  // Bind vertex attribute locations before linking (matches shaderSlot).
  for (uint32_t bufIdx = 0; bufIdx < desc.vertexBufferCount; ++bufIdx)
  {
    const auto& layout = desc.vertexBuffers[bufIdx];
    for (uint32_t attrIdx = 0; attrIdx < layout.attributeCount; ++attrIdx)
    {
      const auto& attr = layout.attributes[attrIdx];
      char name[32];
      snprintf(name, sizeof(name), "a_attr%u", attr.shaderSlot);
      glBindAttribLocation(pipeline->m_glProgram, attr.shaderSlot, name);
    }
  }

  glLinkProgram(pipeline->m_glProgram);

  if (desc.deferBuildCheck && m_parallelShaderCompile)
  {
    pipeline->m_status = BuildStatus::pending;
    pipeline->m_linkingVS = ref_rcp(desc.vertexModule);
    pipeline->m_linkingFS = ref_rcp(desc.fragmentModule);
    if (neverWaitsOnBuilds())
      pipeline->m_parked = m_parked;
    return pipeline;
  }

  std::string linkError;
  if (finishLink(
          pipeline.get(),
          desc.vertexModule,
          desc.fragmentModule,
          &linkError) == BuildStatus::failed)
  {
    setLastError("Ore GL program link error: %s", linkError.c_str());
    if (outError)
      *outError = std::move(linkError);
    return nullptr;
  }

  // (Removed: a `m_glState` cache that was populated here but never
  // consulted by `setPipeline`. Re-add when an actual delta-tracking
  // path lands.)

  return pipeline;
}

// Why `program` did not link. A deferred compile failure reads as a link
// failure, so a shader's compile log comes first.
static std::string glLinkError(
    GLuint program,
    std::initializer_list<GLuint> shaders)
{
  for (GLuint shader : shaders)
  {
    GLint compiled = 1;
    if (shader != 0)
      glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (!compiled)
      return shaderCompileError(shader);
  }
  std::string linkLog = "GL program link failed";
  GLint logLen = 0;
  glGetProgramiv(program, GL_INFO_LOG_LENGTH, &logLen);
  if (logLen > 0)
  {
    char log[1024];
    glGetProgramInfoLog(
        program,
        std::min(logLen, (GLint)sizeof(log)),
        nullptr,
        log);
    linkLog = log;
  }
  return linkLog;
}

BuildStatus ContextGL::finishLink(
    PipelineGL* pipeline,
    ShaderModule* vsModule,
    ShaderModule* fsModule,
    std::string* outError)
{
  const GLuint program = pipeline->m_glProgram;
  GLint status = 0;
  glGetProgramiv(program, GL_LINK_STATUS, &status);
  if (status)
  {
    oreGLFixupProgramBindings(program, *pipeline, vsModule, fsModule);
    GLSamplerUnits& units = pipeline->m_units;
    const BindingMap& map = pipeline->m_bindingMap;
    return units.separateStages(
               program,
               *pipeline,
               pipeline->m_fragmentPairsAt,
               fsModule,
               outError) &&
                   units.pairSamplers(
                       program,
                       map,
                       {{vsModule, BindingMap::Stage::VS},
                        {fsModule, BindingMap::Stage::FS}},
                       outError) &&
                   units.separate(program, map, outError)
               ? BuildStatus::ready
               : BuildStatus::failed;
  }
  const auto* vs = lite_rtti_cast<ShaderModuleGL*>(vsModule);
  const auto* fs = lite_rtti_cast<ShaderModuleGL*>(fsModule);
  *outError = glLinkError(
      program,
      {vs != nullptr ? vs->m_glShader : 0u,
       fs != nullptr ? fs->m_glShader : 0u});
  return BuildStatus::failed;
}

BuildStatus ContextGL::pipelineStatus(
    Pipeline* pipeline,
    bool wait,
    std::string* outError)
{
  auto* glPipeline = lite_rtti_cast<PipelineGL*>(pipeline);
  if (glPipeline == nullptr)
    return BuildStatus::ready;
  if (glPipeline->m_status == BuildStatus::pending)
  {
    // Another context's build reads as running here forever; that context
    // frees its names.
    if (glPipeline->m_parked != nullptr && glPipeline->m_parked != m_parked)
    {
      if (outError != nullptr)
        *outError = "built under another GL context";
      return BuildStatus::failed;
    }
    if (!wait || m_neverWaitsOnBuilds)
    {
      GLint done = 0;
      glGetProgramiv(glPipeline->m_glProgram, GL_COMPLETION_STATUS_KHR, &done);
      if (!done)
        return BuildStatus::pending;
    }
    glPipeline->m_status = finishLink(
        glPipeline,
        glPipeline->m_linkingVS.get(),
        glPipeline->m_linkingFS.get(),
        &glPipeline->m_linkError);
    glPipeline->m_linkingVS = nullptr;
    glPipeline->m_linkingFS = nullptr;
  }
  if (glPipeline->m_status == BuildStatus::failed && outError != nullptr)
    *outError = glPipeline->m_linkError;
  return glPipeline->m_status;
}

// ============================================================================
// makeBindGroup
// ============================================================================

// GL binds an image a level at a time, all its layers or one.
static BindGroupGL::GLImageBinding glImageBinding(
    const TextureView& view,
    uint32_t access,
    uint32_t binding,
    std::vector<unsigned int>& views)
{
  const auto* texture = static_cast<const TextureGL*>(view.texture());
  BindGroupGL::GLImageBinding image;
  image.texture = texture->glTexture();
  image.binding = binding;
  image.level = view.baseMipLevel();
  image.layered = view.dimension() != TextureViewDimension::texture2D;
  image.layer = image.layered ? 0 : view.baseLayer();
#ifndef RIVE_WEBGL
  // An image binds every layer from the first, so other layers, or a cube's
  // as an array, are a view of their own. So is a level of several, which
  // binds to nothing once the levels the texture samples leave it out.
  const bool array = view.dimension() == TextureViewDimension::array2D;
  if (texture->numMipmaps() > 1 ||
      (array &&
       (texture->type() != TextureType::array2D || view.baseLayer() != 0 ||
        view.layerCount() != texture->arrayLayers())))
  {
    const bool volume = texture->type() == TextureType::texture3D;
    glGenTextures(1, &image.texture);
    glTextureViewRIVE(
        image.texture,
        volume  ? GL_TEXTURE_3D
        : array ? GL_TEXTURE_2D_ARRAY
                : GL_TEXTURE_2D,
        texture->glTexture(),
        oreFormatToGLInternal(texture->format()),
        view.baseMipLevel(),
        1,
        volume ? 0 : view.baseLayer(),
        array ? view.layerCount() : 1);
    image.level = 0;
    if (!volume)
      image.layer = 0;
    views.push_back(image.texture);
  }
  image.access = !storageTextureStores(access) ? GL_READ_ONLY
                 : storageTextureLoads(access) ? GL_READ_WRITE
                                               : GL_WRITE_ONLY;
#endif
  image.format = oreFormatToGLInternal(texture->format());
  return image;
}

rcp<BindGroup> ContextGL::makeBindGroup(const BindGroupDesc& desc)
{
  if (desc.layout == nullptr)
  {
    setLastError("GPUBindGroup.new: BindGroupDesc::layout is null");
    return nullptr;
  }
  if (std::string err; !validateBindGroupDesc(
          desc,
          &err,
          m_features.storageBuffers ? StorageBinding::bound
                                    : StorageBinding::refused,
          m_features.storageTextures ? StorageBinding::bound
                                     : StorageBinding::refused,
          m_features.float32Filterable,
          m_features.maxUniformBufferSize))
  {
    setLastError("GPUBindGroup.new: %s", err.c_str());
    return nullptr;
  }
  BindGroupLayout* layout = desc.layout;
  const uint32_t groupIndex = layout->groupIndex();
  if (groupIndex >= kMaxBindGroups)
  {
    setLastError(
        "GPUBindGroup.new: layout->groupIndex %u out of range",
        groupIndex);
    return nullptr;
  }
  auto bg = rcp<BindGroupGL>(new BindGroupGL());
  bg->m_context = this;
  bg->m_layoutRef = ref_rcp(layout);
  bg->recordBindings(desc);

  // UBO bindings.
  uint32_t nBufs = std::min(desc.uboCount, 8u);
  bg->m_glUBOs.reserve(nBufs);
  for (uint32_t i = 0; i < nBufs; ++i)
  {
    const auto& entry = desc.ubos[i];
    BindGroupGL::GLUBOBinding binding{};
    auto* buf = lite_rtti_cast<BufferGL*>(entry.buffer);
    assert(buf);
    binding.buffer = buf->m_glBuffer;
    binding.offset = entry.offset;
    uint32_t size = entry.size != 0 ? entry.size
                                    : static_cast<uint32_t>(
                                          entry.buffer->size() - entry.offset);
    // GL aligns offsets to at least 16, so the rounded range stays inside
    // the padded allocation from makeBuffer.
    binding.size = math::round_up_to_multiple_of<16>(size);
    binding.binding = entry.slot;
    binding.hasDynamicOffset = layout->hasDynamicOffset(entry.slot);
    if (binding.hasDynamicOffset)
      bg->m_dynamicOffsetCount++;
    bg->m_glUBOs.push_back(binding);
    bg->m_retainedBuffers.push_back(ref_rcp(entry.buffer));
  }
  std::sort(
      bg->m_glUBOs.begin(),
      bg->m_glUBOs.end(),
      [](const BindGroupGL::GLUBOBinding& a,
         const BindGroupGL::GLUBOBinding& b) { return a.binding < b.binding; });

  for (uint32_t i = 0; i < desc.storageBufferCount; ++i)
  {
    const auto& entry = desc.storageBuffers[i];
    BindGroupGL::GLStorageBinding binding;
    binding.buffer = static_cast<BufferGL*>(entry.buffer)->m_glBuffer;
    binding.offset = entry.offset;
    binding.size = entry.size != 0 ? entry.size
                                   : entry.buffer->size() - entry.offset;
    binding.binding = entry.slot;
    bg->m_glStorage.push_back(binding);
    bg->m_retainedBuffers.push_back(ref_rcp(entry.buffer));
  }

  bg->m_glTextures.reserve(desc.textureCount);
  for (uint32_t i = 0; i < desc.textureCount; ++i)
  {
    const auto& entry = desc.textures[i];
    auto* texGL = lite_rtti_cast<TextureGL*>(entry.view->texture());
    assert(texGL);
    const BindGroupLayoutEntry* declared = layout->findEntry(entry.slot);
    if (declared != nullptr && declared->kind == BindingKind::storageTexture)
    {
      bg->m_glImages.push_back(glImageBinding(
          *entry.view,
          declared->minBindingSize,
          entry.slot,
          bg->m_glImageViews));
      bg->m_retainedViews.push_back(ref_rcp(entry.view));
      continue;
    }
    BindGroupGL::GLTexBinding binding{};
    if (texGL->m_glRenderbuffer != 0)
    {
      texGL = resolvedCopy(texGL);
    }
    binding.texture = texGL->m_glTexture;
    binding.target = texGL->m_glTarget;
    binding.binding = entry.slot;
    if (texGL->m_glOwnsTexture)
    {
      binding.owned = texGL;
      binding.baseLevel = entry.view->baseMipLevel();
      binding.maxLevel = binding.baseLevel + entry.view->mipCount() - 1;
    }
    bg->m_glTextures.push_back(binding);
    bg->m_retainedViews.push_back(ref_rcp(entry.view));
  }

  bg->m_glSamplers.reserve(desc.samplerCount);
  for (uint32_t i = 0; i < desc.samplerCount; ++i)
  {
    const auto& entry = desc.samplers[i];
    BindGroupGL::GLSamplerBinding binding{};
    auto* samp = lite_rtti_cast<SamplerGL*>(entry.sampler);
    assert(samp);
    binding.sampler = samp;
    binding.binding = entry.slot;
    bg->m_glSamplers.push_back(binding);
    bg->m_retainedSamplers.push_back(ref_rcp(entry.sampler));
  }

  return bg;
}

// ============================================================================
// makeBindGroupLayout
// ============================================================================

rcp<BindGroupLayout> ContextGL::makeBindGroupLayout(
    const BindGroupLayoutDesc& desc)
{
  if (desc.groupIndex >= kMaxBindGroups)
  {
    setLastError(
        "GPUBindGroupLayout: groupIndex %u out of range [0, %u)",
        desc.groupIndex,
        kMaxBindGroups);
    return nullptr;
  }
  auto layout = rcp<BindGroupLayout>(new BindGroupLayout(nullptr));
  layout->m_context = this;
  layout->m_groupIndex = desc.groupIndex;
  layout->m_entries.reserve(desc.entryCount);
  for (uint32_t i = 0; i < desc.entryCount; ++i)
    layout->m_entries.push_back(desc.entries[i]);
  // GL has no native layout object — entries-only suffices.
  return layout;
}

// ============================================================================
// copyTexture
// ============================================================================

#ifdef RIVE_DESKTOP_GL
bool ContextGL::copyTextureImpl(
    const TextureCopySide& source,
    const TextureCopySide& destination,
    const TextureCopySize& size,
    std::string* outError)
{
  auto* from = static_cast<TextureGL*>(source.texture);
  auto* to = static_cast<TextureGL*>(destination.texture);
  // A wrapped texture is its owner's to write, and another context's names
  // may not be this one's.
  if (from->m_glOreContext != this || to->m_glOreContext != this)
  {
    *outError = "GPUTexture.copyTo: only a texture made here can be copied";
    return false;
  }
  if (glPassOpen())
  {
    *outError = "GPUTexture.copyTo: a texture cannot be copied while a pass "
                "is open";
    return false;
  }
  zeroForCopy(source, &destination, size);
  // A compressed level's last block reaches past its texels, and the box is
  // counted in the source's.
  const GLsizei width = std::min(
      size.width,
      std::max(1u, from->width() >> source.mipLevel) - source.x);
  const GLsizei height = std::min(
      size.height,
      std::max(1u, from->height() >> source.mipLevel) - source.y);
  // A multisampled texture is a renderbuffer.
  const bool buffers = from->m_glRenderbuffer != 0;
  glCopyImageSubDataRIVE(
      buffers ? from->m_glRenderbuffer : from->m_glTexture,
      buffers ? GL_RENDERBUFFER : from->m_glTarget,
      source.mipLevel,
      source.x,
      source.y,
      source.z,
      buffers ? to->m_glRenderbuffer : to->m_glTexture,
      buffers ? GL_RENDERBUFFER : to->m_glTarget,
      destination.mipLevel,
      destination.x,
      destination.y,
      destination.z,
      width,
      height,
      size.depthOrArrayLayers);
  // A shader reads a multisampled texture through its resolved copy.
  if (to->m_resolved != nullptr)
  {
    glCopyImageSubDataRIVE(
        resolvedCopy(from)->m_glTexture,
        GL_TEXTURE_2D,
        0,
        0,
        0,
        0,
        to->m_resolved->m_glTexture,
        GL_TEXTURE_2D,
        0,
        0,
        0,
        0,
        width,
        height,
        1);
  }
  return true;
}
#endif

static GLReadForm glReadForm(TextureFormat format)
{
  switch (format)
  {
    case TextureFormat::r8unorm:
      return {GL_RGBA, GL_UNSIGNED_BYTE, 4, 1, 1, 1};
    case TextureFormat::rg8unorm:
      return {GL_RGBA, GL_UNSIGNED_BYTE, 4, 1, 2, 1};
    case TextureFormat::rgba8unorm:
      return {GL_RGBA, GL_UNSIGNED_BYTE, 4, 1, 4, 1};
    case TextureFormat::bgra8unorm:
      // Stored as rgba8.
      return {GL_RGBA, GL_UNSIGNED_BYTE, 4, 1, 4, 1, false, true};
    case TextureFormat::rgb10a2unorm:
      return {GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, 4, 4, 1, 4};
    case TextureFormat::r16float:
      return {GL_RGBA, GL_FLOAT, 16, 4, 1, 2, true};
    case TextureFormat::rg16float:
      return {GL_RGBA, GL_FLOAT, 16, 4, 2, 2, true};
    case TextureFormat::rgba16float:
      return {GL_RGBA, GL_FLOAT, 16, 4, 4, 2, true};
    case TextureFormat::r32float:
      return {GL_RGBA, GL_FLOAT, 16, 4, 1, 4};
    case TextureFormat::rg32float:
      return {GL_RGBA, GL_FLOAT, 16, 4, 2, 4};
    case TextureFormat::rgba32float:
      return {GL_RGBA, GL_FLOAT, 16, 4, 4, 4};
    case TextureFormat::r32uint:
      return {GL_RGBA_INTEGER, GL_UNSIGNED_INT, 16, 4, 1, 4};
    case TextureFormat::rg32uint:
      return {GL_RGBA_INTEGER, GL_UNSIGNED_INT, 16, 4, 2, 4};
    case TextureFormat::rgba8uint:
      return {GL_RGBA_INTEGER, GL_UNSIGNED_INT, 16, 4, 4, 1};
    default:
      return {};
  }
}

// Exact for a float that was a half, which is all GL hands back of one.
static uint16_t halfOf(float value)
{
  uint32_t bits;
  memcpy(&bits, &value, sizeof(bits));
  const uint16_t sign = (bits >> 16) & 0x8000;
  const uint32_t mantissa = bits & 0x7fffff;
  const int32_t exponent = int32_t((bits >> 23) & 0xff) - 127 + 15;
  uint32_t rest = 0;
  if (exponent == 0xff - 127 + 15)
    rest = 0x7c00 | (mantissa != 0 ? 0x200 | (mantissa >> 13) : 0);
  else if (exponent >= 31)
    rest = 0x7c00;
  else if (exponent > 0)
    rest = (uint32_t(exponent) << 10) | (mantissa >> 13);
  else if (exponent >= -10)
    rest = (mantissa | 0x800000) >> (14 - exponent);
  return static_cast<uint16_t>(sign | rest);
}

// Writes a row as its format lays it out from the row GL read.
static void glKeepRow(
    const GLReadForm& form,
    const uint8_t* from,
    uint8_t* to,
    uint32_t width)
{
  const uint32_t texelBytes = form.channels * form.channelBytes;
  if (texelBytes == form.readTexelBytes && !form.swapsRedAndBlue)
  {
    memcpy(to, from, size_t(width) * texelBytes);
    return;
  }
  for (uint32_t x = 0; x < width; ++x, from += form.readTexelBytes)
  {
    for (uint32_t c = 0; c < form.channels; ++c, to += form.channelBytes)
    {
      const uint8_t* channel = from + c * form.readChannelBytes;
      if (form.halves)
      {
        float value;
        memcpy(&value, channel, sizeof(value));
        const uint16_t half = halfOf(value);
        memcpy(to, &half, sizeof(half));
      }
      else if (form.channelBytes == 1)
      {
        // The low byte, which comes first.
        *to = *channel;
      }
      else
      {
        memcpy(to, channel, 4);
      }
    }
    if (form.swapsRedAndBlue)
      std::swap(to[-4], to[-2]);
  }
}

// Reads rows back tight whatever packing the host left, then restores it.
struct GLPackTight
{
  static constexpr GLenum kNames[] = {
      GL_PACK_ALIGNMENT,
      GL_PACK_ROW_LENGTH,
      GL_PACK_SKIP_PIXELS,
      GL_PACK_SKIP_ROWS,
  };
  static constexpr GLint kTight[] = {1, 0, 0, 0};
  GLPackTight()
  {
    for (size_t i = 0; i < std::size(kNames); ++i)
    {
      glGetIntegerv(kNames[i], &m_host[i]);
      glPixelStorei(kNames[i], kTight[i]);
    }
  }
  ~GLPackTight()
  {
    for (size_t i = 0; i < std::size(kNames); ++i)
      glPixelStorei(kNames[i], m_host[i]);
  }
  GLint m_host[std::size(kNames)] = {};
};

bool ContextGL::copyTextureToBufferImpl(
    const TextureCopySide& source,
    const TextureCopySize& size,
    Buffer* destination,
    const TextureBufferLayout& layout,
    std::string* outError)
{
  auto* from = static_cast<TextureGL*>(source.texture);
  auto* to = static_cast<BufferGL*>(destination);
  if (from->m_glOreContext != this || to->m_glOreContext != this)
  {
    *outError = "GPUTexture.copyToBuffer: only a texture and a buffer made "
                "here can be copied";
    return false;
  }
  if (glPassOpen())
  {
    *outError = "GPUTexture.copyToBuffer: a texture cannot be copied while a "
                "pass is open";
    return false;
  }
  const GLReadForm form = glReadForm(from->format());
  if (form.format == 0)
  {
    *outError = "GPUTexture.copyToBuffer: GL does not read this format back";
    return false;
  }
  // GL reads up to 16 bytes a texel, whatever the format keeps of them.
  const uint64_t imageBytes = uint64_t(size.width) * form.readTexelBytes *
                              size.height;
  if (imageBytes * size.depthOrArrayLayers > INT32_MAX)
  {
    *outError = "GPUTexture.copyToBuffer: GL reads this box back through "
                "more than 2 GiB";
    return false;
  }
#ifndef RIVE_WEBGL
  // A read that fails leaves the pack buffer what its memory held, where a
  // browser zeroes one. Errors the host left are not this copy's.
  for (int left = 16; left > 0 && glGetError() != GL_NO_ERROR; --left)
  {
  }
#endif
  zeroForCopy(source, nullptr, size);

  GLint read = 0;
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, scratchResolveFBO());
  GLuint pack = 0;
  glGenBuffers(1, &pack);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, pack);
  glBufferData(
      GL_PIXEL_PACK_BUFFER,
      static_cast<GLsizeiptr>(imageBytes * size.depthOrArrayLayers),
      nullptr,
      GL_STREAM_READ);
  const uint64_t formatBit = 1ull << static_cast<uint32_t>(from->format());
  bool readable = (m_glReadableFormats & formatBit) != 0;
  const GLPackTight packTight;
  for (uint32_t image = 0; image < size.depthOrArrayLayers; ++image)
  {
    glAttachTextureLayer(
        GL_READ_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0,
        from->type(),
        from->m_glTexture,
        source.mipLevel,
        source.z + image);
    if (!readable)
    {
      if (glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) !=
          GL_FRAMEBUFFER_COMPLETE)
      {
        break;
      }
      readable = true;
      m_glReadableFormats |= formatBit;
    }
    glReadPixels(
        source.x,
        source.y,
        size.width,
        size.height,
        form.format,
        form.type,
        reinterpret_cast<void*>(static_cast<size_t>(image * imageBytes)));
  }
#ifndef RIVE_WEBGL
  readable = readable && glGetError() == GL_NO_ERROR;
#endif
  // A kept framebuffer would otherwise name this texture.
  glFramebufferTexture2D(
      GL_READ_FRAMEBUFFER,
      GL_COLOR_ATTACHMENT0,
      GL_TEXTURE_2D,
      0,
      0);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
  if (!readable)
  {
    glDeleteBuffers(1, &pack);
    *outError = "GPUTexture.copyToBuffer: GL could not read the texture "
                "back, which it can only in a format it renders to";
    return false;
  }

  // Zeros are tight, as in WebGPU.
  const uint32_t stride = layout.bytesPerRow != 0
                              ? layout.bytesPerRow
                              : size.width * form.channels * form.channelBytes;
  const uint32_t rows = layout.rowsPerImage != 0 ? layout.rowsPerImage
                                                 : size.height;
  GLArriving copy;
  copy.pack = pack;
  copy.fence.insert();
  copy.form = form;
  copy.offset = layout.offset;
  copy.width = size.width;
  copy.rows = size.height;
  copy.images = size.depthOrArrayLayers;
  copy.stride = stride;
  copy.imageBytes = uint64_t(stride) * rows;
  glArrive(to, std::move(copy));
  return true;
}

void ContextGL::glArrive(BufferGL* to, GLArriving&& copy)
{
  if (to->m_glArriving.empty())
    m_glLanding.push_back(ref_rcp<Buffer>(to));
  to->m_glArriving.push_back(std::move(copy));
}

bool ContextGL::copyBufferImpl(
    Buffer* source,
    uint32_t sourceOffset,
    Buffer* destination,
    uint32_t destinationOffset,
    uint32_t size,
    std::string* outError)
{
  auto* from = static_cast<BufferGL*>(source);
  auto* to = static_cast<BufferGL*>(destination);
  if (from->m_glOreContext != this || to->m_glOreContext != this)
  {
    *outError = "GPUBuffer.copyTo: only a buffer made here can be copied";
    return false;
  }
  // A copy here would land inside the open pass, or ahead of one still
  // recording.
  if (glPassOpen() || hasOpenPasses())
  {
    *outError = "GPUBuffer.copyTo: a buffer cannot be copied while a pass is "
                "open";
    return false;
  }
  // A readback buffer is memory, which the bytes reach once the GPU has
  // copied them out.
  GLArriving copy;
  if (to->m_glBuffer == 0)
  {
    glGenBuffers(1, &copy.pack);
    glBindBuffer(GL_COPY_WRITE_BUFFER, copy.pack);
    glBufferData(GL_COPY_WRITE_BUFFER, size, nullptr, GL_STREAM_READ);
  }
  else
  {
    glBindBuffer(GL_COPY_WRITE_BUFFER, to->m_glBuffer);
  }
  glBindBuffer(GL_COPY_READ_BUFFER, from->m_glBuffer);
  glCopyBufferSubData(
      GL_COPY_READ_BUFFER,
      GL_COPY_WRITE_BUFFER,
      sourceOffset,
      to->m_glBuffer == 0 ? 0 : destinationOffset,
      size);
  glBindBuffer(GL_COPY_READ_BUFFER, 0);
  glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
  if (to->m_glBuffer != 0)
    return true;
  copy.fence.insert();
  // Bytes as they are, one row of them.
  copy.form = {0, 0, 1, 1, 1, 1};
  copy.offset = destinationOffset;
  copy.width = size;
  copy.rows = 1;
  copy.images = 1;
  copy.stride = size;
  copy.imageBytes = size;
  glArrive(to, std::move(copy));
  return true;
}

bool ContextGL::glLand(BufferGL* buffer)
{
  auto& arriving = buffer->m_glArriving;
  while (!arriving.empty())
  {
    GLArriving& copy = arriving.front();
    if (!copy.fence.poll())
      return false;
    const size_t rowBytes = size_t(copy.width) * copy.form.readTexelBytes;
    const size_t bytes = rowBytes * copy.rows * copy.images;
    glBindBuffer(GL_PIXEL_PACK_BUFFER, copy.pack);
#ifdef RIVE_WEBGL
    std::vector<uint8_t> texels(bytes);
    glGetBufferSubData(GL_PIXEL_PACK_BUFFER, 0, bytes, texels.data());
    const uint8_t* from = texels.data();
#else
    const auto* from = static_cast<const uint8_t*>(
        glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, bytes, GL_MAP_READ_BIT));
#endif
    if (from == nullptr)
      buffer->m_glLost = true;
    for (uint32_t row = 0; from != nullptr && row < copy.rows * copy.images;
         ++row)
    {
      glKeepRow(
          copy.form,
          from + row * rowBytes,
          buffer->m_glShadow.data() + copy.offset +
              (row / copy.rows) * copy.imageBytes +
              size_t(row % copy.rows) * copy.stride,
          copy.width);
    }
#ifndef RIVE_WEBGL
    if (from != nullptr)
      glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
#endif
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    glDeleteBuffers(1, &copy.pack);
    arriving.erase(arriving.begin());
  }
  return true;
}

bool ContextGL::readBufferImpl(
    Buffer* buffer,
    uint32_t offset,
    uint32_t size,
    const rcp<BufferRead>& read,
    std::string* outError)
{
  if (static_cast<BufferGL*>(buffer)->m_glOreContext != this)
  {
    *outError = "GPUBuffer.read: only a buffer made here can be read";
    return false;
  }
  m_glWaitingReads.push_back({ref_rcp(buffer), offset, size, read});
  // A fence may not signal until its commands are flushed.
  glFlush();
  return true;
}

static bool glWaits(const rcp<Buffer>& buffer)
{
  return !static_cast<BufferGL*>(buffer.get())->m_glArriving.empty();
}

void ContextGL::glSettleReads()
{
  for (const rcp<Buffer>& buffer : m_glLanding)
    glLand(static_cast<BufferGL*>(buffer.get()));
  m_glLanding.erase(
      std::partition(m_glLanding.begin(), m_glLanding.end(), glWaits),
      m_glLanding.end());
  size_t kept = 0;
  for (GLWaitingRead& waiting : m_glWaitingReads)
  {
    auto* from = static_cast<BufferGL*>(waiting.buffer.get());
    if (glWaits(waiting.buffer))
    {
      // Moved onto itself when nothing ahead of it has settled.
      if (&m_glWaitingReads[kept] != &waiting)
        m_glWaitingReads[kept] = std::move(waiting);
      ++kept;
      continue;
    }
    if (std::exchange(from->m_glLost, false))
      waiting.read->failOnDevice();
    else
      waiting.read->finish(
          from->m_glShadow.data() + waiting.offset,
          waiting.size);
  }
  m_glWaitingReads.resize(kept);
}

void ContextGL::earlierFramesSubmitted() { glSettleReads(); }

// ============================================================================
// beginRenderPass
// ============================================================================

std::unique_ptr<RenderPass> ContextGL::beginRenderPass(
    const RenderPassDesc& desc,
    std::string* outError)
{
  if (refusesDepthSlice(desc, outError))
    return nullptr;
  if (m_glComputeOpen)
  {
    refuse("beginRenderPass", "another pass is still open", outError);
    return nullptr;
  }
  auto pass = std::make_unique<RenderPassGL>(this);
  pass->populateAttachmentMetadata(desc);

  // Save the host renderer's VAO and FBO so we can restore them in finish().
  GLint prevVAO = 0, prevFBO = 0;
  glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVAO);
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFBO);
  pass->m_prevVAO = static_cast<unsigned int>(prevVAO);
  pass->m_prevFBO = static_cast<unsigned int>(prevFBO);

  // Borrow this context's scratch FBO; 0 means another pass is still
  // holding it, so this one mints and owns its own.
  pass->m_glFBO = acquireScratchFBO();
  if (pass->m_glFBO == 0)
  {
    glGenFramebuffers(1, &pass->m_glFBO);
    pass->m_ownsFBO = true;
  }
  glBindFramebuffer(GL_FRAMEBUFFER, pass->m_glFBO);
  if (gpuProfiling())
  {
    pass->m_glProfileQuery = glBeginProfilePass(gpuPassLabel(desc));
  }
  // The host's flush can leave a scissor enabled.
  glDisable(GL_SCISSOR_TEST);
  // Its advanced blend equation would fail a draw to several targets.
  glBlendEquation(GL_FUNC_ADD);

  // Hashes what decides completeness. A stale match only skips the report.
  uint64_t attachmentKey = 14695981039346656037ull;
  auto mixKey = [&attachmentKey](uint64_t v) {
    attachmentKey = (attachmentKey ^ v) * 1099511628211ull;
  };
  auto mixAttachment =
      [&mixKey](GLenum point, const TextureGL* tex, const TextureView& view) {
        mixKey(point);
        mixKey(tex->m_glTexture);
        mixKey(tex->m_glRenderbuffer);
        mixKey(static_cast<uint64_t>(tex->type()));
        mixKey(static_cast<uint64_t>(tex->format()));
        mixKey((uint64_t(tex->width()) << 32) | tex->height());
        mixKey(tex->sampleCount());
        mixKey((uint64_t(view.baseMipLevel()) << 32) | view.baseLayer());
      };
  mixKey(desc.colorCount);
  mixKey(desc.multiview);

  // Attach color targets.
  GLenum drawBuffers[4] = {};
  for (uint32_t i = 0; i < desc.colorCount; ++i)
  {
    const auto& ca = desc.colorAttachments[i];
    if (ca.view)
    {
      auto* texGL = lite_rtti_cast<TextureGL*>(ca.view->texture());
      assert(texGL);
      GLenum attachment = GL_COLOR_ATTACHMENT0 + i;
      mixAttachment(attachment, texGL, *ca.view);
      const uint32_t layer = attachmentLayer(ca);
      mixKey(layer);

      if (texGL->m_glRenderbuffer != 0)
      {
        glFramebufferRenderbuffer(
            GL_FRAMEBUFFER,
            attachment,
            GL_RENDERBUFFER,
            texGL->m_glRenderbuffer);
        pass->m_glMultisampled.push_back({ref_rcp(texGL), attachment});
      }
      else
      {
        glAttachTextureLayer(
            GL_FRAMEBUFFER,
            attachment,
            texGL->type(),
            texGL->m_glTexture,
            ca.view->baseMipLevel(),
            layer,
            desc.multiview);
      }

      // Record resolve target for MSAA blit in finish().
      if (ca.resolveTarget)
      {
        auto* resolveTexGL = lite_rtti_cast<TextureGL*>(
            ca.resolveTarget->texture());
        assert(resolveTexGL);
        auto& r = pass->m_glResolves[pass->m_glResolveCount++];
        r.colorIndex = i;
        r.resolveTex = resolveTexGL->m_glTexture;
        r.resolveType = resolveTexGL->type();
        r.resolveMipLevel = ca.resolveTarget->baseMipLevel();
        r.resolveLayer = ca.resolveTarget->baseLayer();
        r.width = texGL->width();
        r.height = texGL->height();
      }

      drawBuffers[i] = attachment;
    }
  }

  if (desc.colorCount > 0)
  {
    glDrawBuffers(desc.colorCount, drawBuffers);
  }
  else
  {
    // A depth-only framebuffer has no color attachment to draw into.
    // Draw and read buffers are FBO state and default to color attachment
    // zero, so explicitly disable both for a depth-only pass.
    GLenum noDrawBuffer = GL_NONE;
    glDrawBuffers(1, &noDrawBuffer);
    glReadBuffer(GL_NONE);
  }

  // Attach depth/stencil.
  GLenum depthAttachment = 0;
  if (desc.depthStencil.view)
  {
    auto* depthTexGL = lite_rtti_cast<TextureGL*>(
        desc.depthStencil.view->texture());
    assert(depthTexGL);

    TextureFormat depthFmt = depthTexGL->format();
    bool hasStencil =
        (depthFmt == TextureFormat::depth24plusStencil8 ||
         depthFmt == TextureFormat::depth32floatStencil8);
    depthAttachment = hasStencil ? GL_DEPTH_STENCIL_ATTACHMENT
                                 : GL_DEPTH_ATTACHMENT;
    mixAttachment(depthAttachment, depthTexGL, *desc.depthStencil.view);

    if (depthTexGL->m_glRenderbuffer != 0)
    {
      glFramebufferRenderbuffer(
          GL_FRAMEBUFFER,
          depthAttachment,
          GL_RENDERBUFFER,
          depthTexGL->m_glRenderbuffer);
      pass->m_glMultisampled.push_back({ref_rcp(depthTexGL), depthAttachment});
    }
    else
    {
      glAttachTextureLayer(
          GL_FRAMEBUFFER,
          depthAttachment,
          depthTexGL->type(),
          depthTexGL->m_glTexture,
          desc.depthStencil.view->baseMipLevel(),
          desc.depthStencil.view->baseLayer(),
          desc.multiview);
    }
  }
  // What finish() has to hand back with the scratch FBO, so the next
  // borrower can strip it. The color count is already on the pass.
  pass->m_glDepthAttachment = depthAttachment;

  // An incomplete FBO drops every draw of the pass with no other signal
  // (WebGL2, unlike Metal, also rejects attachments of differing sizes),
  // so report it instead of silently rendering nothing.
  // A stale match must not count a new texture's clear as filling it.
  bool knownComplete = m_newTextures.empty() &&
                       m_completeAttachmentKeys.count(attachmentKey) != 0;
  GLenum fboStatus = knownComplete ? GL_FRAMEBUFFER_COMPLETE
                                   : glCheckFramebufferStatus(GL_FRAMEBUFFER);
  if (fboStatus == GL_FRAMEBUFFER_COMPLETE && !knownComplete)
  {
    // Bounds the set when a script churns through transient targets.
    if (m_completeAttachmentKeys.size() >= 256)
    {
      m_completeAttachmentKeys.clear();
    }
    m_completeAttachmentKeys.insert(attachmentKey);
  }
  else if (fboStatus != GL_FRAMEBUFFER_COMPLETE)
  {
    setLastError(
        "beginRenderPass: GL framebuffer incomplete (0x%x); "
        "color/depth attachments must share size and "
        "sampleCount",
        static_cast<unsigned>(fboStatus));
    if (lastError() != m_lastReportedError)
    {
      m_lastReportedError = lastError();
      fprintf(stderr, "rive ore: %s\n", lastError().c_str());
    }
  }
  glZeroNewTextures(desc, fboStatus == GL_FRAMEBUFFER_COMPLETE);
  // Handle clear ops.
  for (uint32_t i = 0; i < desc.colorCount; ++i)
  {
    const auto& ca = desc.colorAttachments[i];
    if (ca.loadOp == LoadOp::clear)
    {
      glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
      std::array<uint32_t, 4> whole;
      if (integerClearColor(ca, whole))
      {
        glClearBufferuiv(GL_COLOR, i, whole.data());
      }
      else
      {
        GLfloat clearColor[4] = {
            ca.clearColor.r,
            ca.clearColor.g,
            ca.clearColor.b,
            ca.clearColor.a};
        glClearBufferfv(GL_COLOR, i, clearColor);
      }
    }
  }

  if (desc.depthStencil.view)
  {
    TextureFormat depthFmt = desc.depthStencil.view->texture()->format();
    bool hasStencil =
        (depthFmt == TextureFormat::depth24plusStencil8 ||
         depthFmt == TextureFormat::depth32floatStencil8);

    if (desc.depthStencil.depthLoadOp == LoadOp::clear && hasStencil &&
        desc.depthStencil.stencilLoadOp == LoadOp::clear)
    {
      glDepthMask(GL_TRUE);
      glStencilMask(0xFF);
      GLfloat depth = desc.depthStencil.depthClearValue;
      GLint stencil = static_cast<GLint>(desc.depthStencil.stencilClearValue);
      glClearBufferfi(GL_DEPTH_STENCIL, 0, depth, stencil);
    }
    else
    {
      if (desc.depthStencil.depthLoadOp == LoadOp::clear)
      {
        glDepthMask(GL_TRUE);
        GLfloat depth = desc.depthStencil.depthClearValue;
        glClearBufferfv(GL_DEPTH, 0, &depth);
      }
      if (hasStencil && desc.depthStencil.stencilLoadOp == LoadOp::clear)
      {
        glStencilMask(0xFF);
        GLint stencil = static_cast<GLint>(desc.depthStencil.stencilClearValue);
        glClearBufferiv(GL_STENCIL, 0, &stencil);
      }
    }
  }

  // Ore's vertex attrib state must not contaminate the host renderer's VAO
  // (e.g., Rive's draw VAO), so a pass renders through a VAO of its own.
  // Borrow this context's; 0 means another pass still holds it.
  pass->m_glVAO = acquireScratchVAO();
  if (pass->m_glVAO == 0)
  {
    glGenVertexArrays(1, &pass->m_glVAO);
    pass->m_ownsVAO = true;
  }
  glBindVertexArray(pass->m_glVAO);

  // Set a default viewport from the first color or depth attachment so
  // scripts that omit setViewport() still render correctly. Metal infers
  // this automatically; GL does not.
  uint32_t defaultW = 0, defaultH = 0;
  if (desc.colorCount > 0 && desc.colorAttachments[0].view)
  {
    defaultW = desc.colorAttachments[0].view->width();
    defaultH = desc.colorAttachments[0].view->height();
  }
  else if (desc.depthStencil.view)
  {
    defaultW = desc.depthStencil.view->width();
    defaultH = desc.depthStencil.view->height();
  }
  if (defaultW > 0 && defaultH > 0)
  {
    glViewport(0, 0, defaultW, defaultH);
    pass->m_viewportWidth = defaultW;
    pass->m_viewportHeight = defaultH;
  }

  return pass;
}

// ============================================================================
// Compute
// ============================================================================

rcp<ComputePipeline> ContextGL::makeComputePipelineImpl(
    const ComputePipelineDesc& desc,
    std::string* outError)
{
#ifdef RIVE_WEBGL
  return Context::makeComputePipelineImpl(desc, outError);
#else
  auto* module = lite_rtti_cast<ShaderModuleGL*>(desc.module);
  if (module == nullptr || module->m_glShaderType != GL_COMPUTE_SHADER)
  {
    refuse(
        "makeComputePipeline",
        "the module is not a compute shader",
        outError);
    return nullptr;
  }
  auto pipeline = rcp<ComputePipelineGL>(new ComputePipelineGL(desc));
  std::string error;
  if (!validateGLBindingPoints(
          pipeline->m_bindingMap,
          m_bindingPoints,
          BindingMap::kStageCompute,
          &error))
  {
    refuse("makeComputePipeline", error.c_str(), outError);
    return nullptr;
  }
  pipeline->m_glProgram = glCreateProgram();
  glAttachShader(pipeline->m_glProgram, module->m_glShader);
  glLinkProgram(pipeline->m_glProgram);
  GLint linked = 0;
  glGetProgramiv(pipeline->m_glProgram, GL_LINK_STATUS, &linked);
  if (!linked)
    error = glLinkError(pipeline->m_glProgram, {module->m_glShader});
  else if (pipeline->m_units.pairSamplers(
               pipeline->m_glProgram,
               pipeline->m_bindingMap,
               {{module, BindingMap::Stage::CS}},
               &error))
    pipeline->m_units.separate(
        pipeline->m_glProgram,
        pipeline->m_bindingMap,
        &error);
  if (!error.empty())
  {
    refuse("makeComputePipeline", error.c_str(), outError);
    return nullptr;
  }
  pipeline->m_textureSamplerPairs = module->samplerPairs(desc.entryPoint);
  return pipeline;
#endif
}

std::unique_ptr<ComputePass> ContextGL::beginComputePass(
    const ComputePassDesc& desc,
    std::string* outError)
{
#ifdef RIVE_WEBGL
  return Context::beginComputePass(desc, outError);
#else
  if (!m_features.computeShaders)
    return Context::beginComputePass(desc, outError);
  if (refusesPass("beginComputePass", m_glFrameOpen, glPassOpen(), outError))
    return nullptr;
  zeroNewTextures();
  m_glComputeOpen = true;
  auto pass = std::make_unique<ComputePassGL>(this);
  pass->m_glProfileQuery = glBeginProfilePass(gpuPassLabel(desc));
  return pass;
#endif
}

// ============================================================================
// wrapCanvasTexture
// ============================================================================

rcp<TextureView> ContextGL::glWrapTarget(gpu::TextureRenderTargetGL* target)
{
  GLuint texID = target->externalTextureID();
  if (texID == 0)
  {
    return nullptr;
  }
  TextureDesc texDesc{};
  texDesc.width = target->width();
  texDesc.height = target->height();
  texDesc.format = TextureFormat::rgba8unorm;
  texDesc.type = TextureType::texture2D;
  texDesc.renderTarget = true;
  texDesc.numMipmaps = 1;
  texDesc.sampleCount = 1;

  auto texture = rcp<TextureGL>(new TextureGL(texDesc));
  texture->m_glTexture = texID; // Borrow — the host owns it.
  texture->m_glTarget = GL_TEXTURE_2D;
  texture->m_glOwnsTexture = false;

  TextureViewDesc viewDesc{};
  viewDesc.texture = texture.get();
  viewDesc.dimension = TextureViewDimension::texture2D;
  viewDesc.baseMipLevel = 0;
  viewDesc.mipCount = 1;
  viewDesc.baseLayer = 0;
  viewDesc.layerCount = 1;

  return rcp<TextureViewGL>(new TextureViewGL(std::move(texture), viewDesc));
}

rcp<TextureView> ContextGL::wrapCanvasTexture(gpu::RenderCanvas* canvas)
{
  assert(canvas != nullptr);
  return glWrapTarget(
      static_cast<gpu::TextureRenderTargetGL*>(canvas->renderTarget()));
}

bool ContextGL::copyLayerToCanvas(
    Texture* source,
    uint32_t layer,
    gpu::RenderCanvas* canvas)
{
  auto* from = lite_rtti_cast<TextureGL*>(source);
  auto* to = lite_rtti_cast<gpu::TextureRenderTargetGL*>(
      static_cast<gpu::RenderTargetGL*>(canvas->renderTarget()));
  if (from == nullptr || to == nullptr ||
      !layerFitsCanvas(source, layer, canvas))
  {
    return false;
  }
  const GLuint texture2D = to->externalTextureID();
  if (texture2D == 0)
  {
    return false;
  }
  GLuint framebuffers[2] = {};
  glGenFramebuffers(2, framebuffers);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffers[0]);
  glFramebufferTextureLayer(
      GL_READ_FRAMEBUFFER,
      GL_COLOR_ATTACHMENT0,
      from->m_glTexture,
      0,
      layer);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffers[1]);
  glFramebufferTexture2D(
      GL_DRAW_FRAMEBUFFER,
      GL_COLOR_ATTACHMENT0,
      GL_TEXTURE_2D,
      texture2D,
      0);
  glDisable(GL_SCISSOR_TEST);
  glBlitFramebuffer(
      0,
      0,
      from->width(),
      from->height(),
      0,
      0,
      from->width(),
      from->height(),
      GL_COLOR_BUFFER_BIT,
      GL_NEAREST);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDeleteFramebuffers(2, framebuffers);
  return true;
}

rcp<TextureView> ContextGL::wrapRenderTarget(gpu::RenderTarget* target)
{
  // Our GLSL flips Y at bake time, so passes land upright only in top down
  // textures. Framebuffers and bottom up textures wait for an offscreen copy.
  auto* glTarget = lite_rtti_cast<gpu::TextureRenderTargetGL*>(
      static_cast<gpu::RenderTargetGL*>(target));
  return glTarget != nullptr && !glTarget->bottomUp() ? glWrapTarget(glTarget)
                                                      : nullptr;
}

rcp<TextureView> ContextGL::wrapRiveTexture(
    gpu::Texture* gpuTex,
    uint32_t w,
    uint32_t h)
{
  if (!gpuTex)
    return nullptr;

  GLuint texID = static_cast<GLuint>(
      reinterpret_cast<uintptr_t>(gpuTex->nativeHandle()));
  if (texID == 0)
    return nullptr;

  TextureDesc texDesc{};
  texDesc.width = w;
  texDesc.height = h;
  texDesc.format = TextureFormat::rgba8unorm; // Images decode to RGBA8.
  texDesc.type = TextureType::texture2D;
  texDesc.renderTarget = false;
  texDesc.numMipmaps = 1;
  texDesc.sampleCount = 1;

  auto texture = rcp<TextureGL>(new TextureGL(texDesc));
  texture->m_glTexture = texID; // Borrow — caller owns via RenderImage.
  texture->m_glTarget = GL_TEXTURE_2D;
  texture->m_glOwnsTexture = false;

  TextureViewDesc viewDesc{};
  viewDesc.texture = texture.get();
  viewDesc.dimension = TextureViewDimension::texture2D;
  viewDesc.baseMipLevel = 0;
  viewDesc.mipCount = 1;
  viewDesc.baseLayer = 0;
  viewDesc.layerCount = 1;

  return rcp<TextureViewGL>(new TextureViewGL(std::move(texture), viewDesc));
}

} // namespace rive::ore

/*
 * Copyright 2025 Rive
 */

#include "rive/renderer/gl/load_gles_extensions.hpp"
#include "ore_render_pass_gl.hpp"
#include "ore_buffer_gl.hpp"
#include "ore_pipeline_gl.hpp"
#include "ore_bind_group_gl.hpp"
#include "ore_texture_gl.hpp"
#include "rive/renderer/ore/ore_context_gl.hpp"
#include "rive/rive_types.hpp"
#include <algorithm>

#if defined(RIVE_WEBGL)
#include <emscripten/emscripten.h>
#include <emscripten/html5.h>
#elif defined(RIVE_ANDROID)
#include <EGL/egl.h>
#include <string>
#endif

// Core in desktop GL 3.2, EXT_depth_clamp elsewhere.
#ifndef GL_DEPTH_CLAMP
#define GL_DEPTH_CLAMP 0x864F
#endif

namespace rive::ore
{

#if defined(RIVE_WEBGL)
// Emscripten binds neither the extension nor its calls.
EM_JS(
    bool,
    enable_OES_draw_buffers_indexed,
    (EMSCRIPTEN_WEBGL_CONTEXT_HANDLE gl),
    {
      gl = GL.getContext(gl).GLctx;
      gl.indexed = gl["getExtension"]("OES_draw_buffers_indexed");
      return Boolean(gl.indexed);
    });

EM_JS(
    void,
    targetStateOES,
    (EMSCRIPTEN_WEBGL_CONTEXT_HANDLE gl,
     GLuint index,
     bool blendEnabled,
     GLenum srcColor,
     GLenum dstColor,
     GLenum srcAlpha,
     GLenum dstAlpha,
     GLenum colorOp,
     GLenum alphaOp,
     uint32_t writeMask),
    {
      gl = GL.getContext(gl).GLctx.indexed;
      if (blendEnabled)
      {
        gl["enableiOES"](0x0BE2, index);
        gl["blendFuncSeparateiOES"](
            index,
            srcColor,
            dstColor,
            srcAlpha,
            dstAlpha);
        gl["blendEquationSeparateiOES"](index, colorOp, alphaOp);
      }
      else
      {
        gl["disableiOES"](0x0BE2, index);
      }
      gl["colorMaskiOES"](
          index,
          (writeMask & 1) != 0,
          (writeMask & 2) != 0,
          (writeMask & 4) != 0,
          (writeMask & 8) != 0);
    });
#elif defined(RIVE_ANDROID)
static void (*glEnableiRIVE)(GLenum, GLuint) = nullptr;
static void (*glDisableiRIVE)(GLenum, GLuint) = nullptr;
static void (
    *glBlendFuncSeparateiRIVE)(GLuint, GLenum, GLenum, GLenum, GLenum) =
    nullptr;
static void (*glBlendEquationSeparateiRIVE)(GLuint, GLenum, GLenum) = nullptr;
static void (
    *glColorMaskiRIVE)(GLuint, GLboolean, GLboolean, GLboolean, GLboolean) =
    nullptr;

template <typename Call>
static bool loadSuffixed(Call& call, const char* name, const char* suffix)
{
  call = reinterpret_cast<Call>(
      eglGetProcAddress((std::string(name) + suffix).c_str()));
  return call != nullptr;
}

static bool loadDrawBuffersIndexed(const char* suffix)
{
  return loadSuffixed(glEnableiRIVE, "glEnablei", suffix) &&
         loadSuffixed(glDisableiRIVE, "glDisablei", suffix) &&
         loadSuffixed(
             glBlendFuncSeparateiRIVE,
             "glBlendFuncSeparatei",
             suffix) &&
         loadSuffixed(
             glBlendEquationSeparateiRIVE,
             "glBlendEquationSeparatei",
             suffix) &&
         loadSuffixed(glColorMaskiRIVE, "glColorMaski", suffix);
}

// Core in GLES 3.2, OES_draw_buffers_indexed or EXT_draw_buffers_indexed
// below it.
static bool findDrawBuffersIndexed()
{
  GLint major = 0;
  GLint minor = 0;
  glGetIntegerv(GL_MAJOR_VERSION, &major);
  glGetIntegerv(GL_MINOR_VERSION, &minor);
  bool found = (major > 3 || (major == 3 && minor >= 2)) &&
               loadDrawBuffersIndexed("");
  GLint extensionCount = 0;
  glGetIntegerv(GL_NUM_EXTENSIONS, &extensionCount);
  for (GLint i = 0; i < extensionCount && !found; ++i)
  {
    const char* ext = reinterpret_cast<const char*>(
        glGetStringi(GL_EXTENSIONS, i));
    if (ext == nullptr)
      continue;
    if (strcmp(ext, "GL_OES_draw_buffers_indexed") == 0)
      found = loadDrawBuffersIndexed("OES");
    else if (strcmp(ext, "GL_EXT_draw_buffers_indexed") == 0)
      found = loadDrawBuffersIndexed("EXT");
  }
  return found;
}
#endif

bool glEnableTargetState()
{
#if defined(RIVE_WEBGL)
  return enable_OES_draw_buffers_indexed(
      emscripten_webgl_get_current_context());
#elif defined(RIVE_ANDROID)
  // Once for the process, as another context's thread may be drawing.
  static const bool found = findDrawBuffersIndexed();
  return found;
#else
  return GLAD_RIVE_draw_buffers_indexed;
#endif
}

#ifndef RIVE_WEBGL
void glFirstTargetWriteMask(bool apart, const GLboolean mask[4])
{
  if (apart)
    glColorMaskiRIVE(0, mask[0], mask[1], mask[2], mask[3]);
  else
    glColorMask(mask[0], mask[1], mask[2], mask[3]);
}
#endif

static GLenum oreTopologyToGL(PrimitiveTopology topo)
{
  switch (topo)
  {
    case PrimitiveTopology::pointList:
      return GL_POINTS;
    case PrimitiveTopology::lineList:
      return GL_LINES;
    case PrimitiveTopology::lineStrip:
      return GL_LINE_STRIP;
    case PrimitiveTopology::triangleList:
      return GL_TRIANGLES;
    case PrimitiveTopology::triangleStrip:
      return GL_TRIANGLE_STRIP;
  }
  RIVE_UNREACHABLE();
}

static GLenum oreBlendFactorToGL(BlendFactor f)
{
  switch (f)
  {
    case BlendFactor::zero:
      return GL_ZERO;
    case BlendFactor::one:
      return GL_ONE;
    case BlendFactor::srcColor:
      return GL_SRC_COLOR;
    case BlendFactor::oneMinusSrcColor:
      return GL_ONE_MINUS_SRC_COLOR;
    case BlendFactor::srcAlpha:
      return GL_SRC_ALPHA;
    case BlendFactor::oneMinusSrcAlpha:
      return GL_ONE_MINUS_SRC_ALPHA;
    case BlendFactor::dstColor:
      return GL_DST_COLOR;
    case BlendFactor::oneMinusDstColor:
      return GL_ONE_MINUS_DST_COLOR;
    case BlendFactor::dstAlpha:
      return GL_DST_ALPHA;
    case BlendFactor::oneMinusDstAlpha:
      return GL_ONE_MINUS_DST_ALPHA;
    case BlendFactor::srcAlphaSaturated:
      return GL_SRC_ALPHA_SATURATE;
    case BlendFactor::blendColor:
      return GL_CONSTANT_COLOR;
    case BlendFactor::oneMinusBlendColor:
      return GL_ONE_MINUS_CONSTANT_COLOR;
  }
  RIVE_UNREACHABLE();
}

static GLenum oreBlendOpToGL(BlendOp op)
{
  switch (op)
  {
    case BlendOp::add:
      return GL_FUNC_ADD;
    case BlendOp::subtract:
      return GL_FUNC_SUBTRACT;
    case BlendOp::reverseSubtract:
      return GL_FUNC_REVERSE_SUBTRACT;
    case BlendOp::min:
      return GL_MIN;
    case BlendOp::max:
      return GL_MAX;
  }
  RIVE_UNREACHABLE();
}

// Blend and write mask of draw buffer `index` alone.
static void applyTargetState(GLuint index, const ColorTargetState& target)
{
  const BlendState& b = target.blend;
  const ColorWriteMask mask = target.writeMask;
#ifdef RIVE_WEBGL
  targetStateOES(
      emscripten_webgl_get_current_context(),
      index,
      target.blendEnabled,
      oreBlendFactorToGL(b.srcColor),
      oreBlendFactorToGL(b.dstColor),
      oreBlendFactorToGL(b.srcAlpha),
      oreBlendFactorToGL(b.dstAlpha),
      oreBlendOpToGL(b.colorOp),
      oreBlendOpToGL(b.alphaOp),
      static_cast<uint32_t>(mask));
#else
  if (target.blendEnabled)
  {
    glEnableiRIVE(GL_BLEND, index);
    glBlendFuncSeparateiRIVE(
        index,
        oreBlendFactorToGL(b.srcColor),
        oreBlendFactorToGL(b.dstColor),
        oreBlendFactorToGL(b.srcAlpha),
        oreBlendFactorToGL(b.dstAlpha));
    glBlendEquationSeparateiRIVE(
        index,
        oreBlendOpToGL(b.colorOp),
        oreBlendOpToGL(b.alphaOp));
  }
  else
  {
    glDisableiRIVE(GL_BLEND, index);
  }
  glColorMaskiRIVE(
      index,
      (mask & ColorWriteMask::red) != ColorWriteMask::none,
      (mask & ColorWriteMask::green) != ColorWriteMask::none,
      (mask & ColorWriteMask::blue) != ColorWriteMask::none,
      (mask & ColorWriteMask::alpha) != ColorWriteMask::none);
#endif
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

static GLenum oreStencilOpToGL(StencilOp op)
{
  switch (op)
  {
    case StencilOp::keep:
      return GL_KEEP;
    case StencilOp::zero:
      return GL_ZERO;
    case StencilOp::replace:
      return GL_REPLACE;
    case StencilOp::incrementClamp:
      return GL_INCR;
    case StencilOp::decrementClamp:
      return GL_DECR;
    case StencilOp::invert:
      return GL_INVERT;
    case StencilOp::incrementWrap:
      return GL_INCR_WRAP;
    case StencilOp::decrementWrap:
      return GL_DECR_WRAP;
  }
  RIVE_UNREACHABLE();
}

struct GLVertexInfo
{
  GLenum type;
  GLint count;
  GLboolean normalized;
};

static GLVertexInfo oreVertexFormatToGL(VertexFormat fmt)
{
  switch (fmt)
  {
    case VertexFormat::float1:
      return {GL_FLOAT, 1, GL_FALSE};
    case VertexFormat::float2:
      return {GL_FLOAT, 2, GL_FALSE};
    case VertexFormat::float3:
      return {GL_FLOAT, 3, GL_FALSE};
    case VertexFormat::float4:
      return {GL_FLOAT, 4, GL_FALSE};
    case VertexFormat::uint8x4:
      return {GL_UNSIGNED_BYTE, 4, GL_FALSE};
    case VertexFormat::sint8x4:
      return {GL_BYTE, 4, GL_FALSE};
    case VertexFormat::unorm8x4:
      return {GL_UNSIGNED_BYTE, 4, GL_TRUE};
    case VertexFormat::snorm8x4:
      return {GL_BYTE, 4, GL_TRUE};
    case VertexFormat::uint16x2:
      return {GL_UNSIGNED_SHORT, 2, GL_FALSE};
    case VertexFormat::sint16x2:
      return {GL_SHORT, 2, GL_FALSE};
    case VertexFormat::unorm16x2:
      return {GL_UNSIGNED_SHORT, 2, GL_TRUE};
    case VertexFormat::snorm16x2:
      return {GL_SHORT, 2, GL_TRUE};
    case VertexFormat::uint16x4:
      return {GL_UNSIGNED_SHORT, 4, GL_FALSE};
    case VertexFormat::sint16x4:
      return {GL_SHORT, 4, GL_FALSE};
    case VertexFormat::float16x2:
      return {GL_HALF_FLOAT, 2, GL_FALSE};
    case VertexFormat::float16x4:
      return {GL_HALF_FLOAT, 4, GL_FALSE};
    case VertexFormat::uint32:
      return {GL_UNSIGNED_INT, 1, GL_FALSE};
  }
  RIVE_UNREACHABLE();
}

// ============================================================================
// RenderPassGL
// ============================================================================

// When both Metal and GL are compiled (macOS), ore_render_pass_metal_gl.mm
// provides all RenderPassGL method bodies with runtime dispatch. This file
// only contributes the static helper functions in that case.
#if defined(ORE_BACKEND_GL)

RenderPassGL::~RenderPassGL()
{
  if (!m_finished && m_context != nullptr)
  {
    finish();
  }
}

void RenderPassGL::validate() const
{
  assert(!m_finished && "RenderPass already finished");
  assert(m_context != nullptr);
}

static void disableGLAttribs(uint32_t mask)
{
  for (uint32_t location = 0; mask != 0; ++location, mask >>= 1)
  {
    if (mask & 1)
      glDisableVertexAttribArray(location);
  }
}

void RenderPassGL::setPipeline(Pipeline* pipeline)
{
  validate();
  if (!checkPipelineCompat(pipeline))
    return;
  // Finishes a deferred link, or drops draws while it builds if nothing waits.
  std::string linkError;
  switch (m_context->pipelineStatus(pipeline, true, &linkError))
  {
    case BuildStatus::ready:
      break;
    case BuildStatus::failed:
      m_context->setLastError(
          "Ore GL program link error: %s",
          linkError.c_str());
      [[fallthrough]];
    case BuildStatus::pending:
      m_currentPipeline = nullptr;
      m_dropDraws = true;
      return;
  }
  m_dropDraws = false;
  auto* glPipeline = lite_rtti_cast<PipelineGL*>(pipeline);
  assert(glPipeline);
  auto* previous = lite_rtti_cast<PipelineGL*>(m_currentPipeline.get());
  m_unappliedGroups |= movedGroups(previous, pipeline);
  // A twin unit takes its texture when the group applies.
  if (previous != nullptr &&
      previous->m_units.twins != glPipeline->m_units.twins)
    m_unappliedGroups |= movedGroups(nullptr, pipeline);
  m_currentPipeline = ref_rcp(pipeline);
  m_samplerBindingsDirty = true;
  m_sampledLevelsDirty = true;
  const auto& desc = pipeline->desc();

  glUseProgram(glPipeline->m_glProgram);

  // Every bound vertex buffer takes this pipeline's layout at the next draw.
  m_dirtyVertexSlots = kAllVertexSlotsDirty;

  if (desc.cullMode == CullMode::none)
  {
    glDisable(GL_CULL_FACE);
  }
  else
  {
    glEnable(GL_CULL_FACE);
    glCullFace(desc.cullMode == CullMode::front ? GL_FRONT : GL_BACK);
  }

  // Face winding — inverted to compensate for the WGSL→GLSL Y-flip
  // baked into every vertex shader at compile time.
  glFrontFace(desc.winding == FaceWinding::counterClockwise ? GL_CW : GL_CCW);

  if (m_context->features().depthClipControl)
  {
    if (desc.unclippedDepth)
      glEnable(GL_DEPTH_CLAMP);
    else
      glDisable(GL_DEPTH_CLAMP);
  }

  if (desc.depthStencil.depthCompare != CompareFunction::always ||
      desc.depthStencil.depthWriteEnabled)
  {
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(oreCompareFunctionToGL(desc.depthStencil.depthCompare));
    glDepthMask(desc.depthStencil.depthWriteEnabled ? GL_TRUE : GL_FALSE);
  }
  else
  {
    glDisable(GL_DEPTH_TEST);
  }

  if (desc.depthStencil.depthBias != 0 ||
      desc.depthStencil.depthBiasSlopeScale != 0.0f)
  {
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(
        desc.depthStencil.depthBiasSlopeScale,
        static_cast<float>(desc.depthStencil.depthBias));
  }
  else
  {
    glDisable(GL_POLYGON_OFFSET_FILL);
  }

  bool hasStencil =
      (desc.stencilFront.compare != CompareFunction::always ||
       desc.stencilFront.failOp != StencilOp::keep ||
       desc.stencilFront.depthFailOp != StencilOp::keep ||
       desc.stencilFront.passOp != StencilOp::keep ||
       desc.stencilBack.compare != CompareFunction::always ||
       desc.stencilBack.failOp != StencilOp::keep ||
       desc.stencilBack.depthFailOp != StencilOp::keep ||
       desc.stencilBack.passOp != StencilOp::keep);

  if (hasStencil)
  {
    glEnable(GL_STENCIL_TEST);
    glStencilMaskSeparate(GL_FRONT, desc.stencilWriteMask);
    glStencilMaskSeparate(GL_BACK, desc.stencilWriteMask);
    glStencilFuncSeparate(
        GL_FRONT,
        oreCompareFunctionToGL(desc.stencilFront.compare),
        static_cast<GLint>(m_glStencilRef),
        desc.stencilReadMask);
    glStencilFuncSeparate(
        GL_BACK,
        oreCompareFunctionToGL(desc.stencilBack.compare),
        static_cast<GLint>(m_glStencilRef),
        desc.stencilReadMask);
    glStencilOpSeparate(
        GL_FRONT,
        oreStencilOpToGL(desc.stencilFront.failOp),
        oreStencilOpToGL(desc.stencilFront.depthFailOp),
        oreStencilOpToGL(desc.stencilFront.passOp));
    glStencilOpSeparate(
        GL_BACK,
        oreStencilOpToGL(desc.stencilBack.failOp),
        oreStencilOpToGL(desc.stencilBack.depthFailOp),
        oreStencilOpToGL(desc.stencilBack.passOp));
  }
  else
  {
    glDisable(GL_STENCIL_TEST);
  }

  if (m_context->features().perTargetBlend)
  {
    for (uint32_t i = 0; i < desc.colorCount; ++i)
      applyTargetState(i, desc.colorTargets[i]);
  }
  else
  {
    // GLES 3.0 has one blend state, which an integer target ignores, so it is
    // the first other target's.
    const ColorTargetState* blended = nullptr;
    for (uint32_t i = 0; i < desc.colorCount && blended == nullptr; ++i)
    {
      if (!textureFormatIsUint(desc.colorTargets[i].format))
        blended = &desc.colorTargets[i];
    }
    if (blended != nullptr && blended->blendEnabled)
    {
      glEnable(GL_BLEND);
      const auto& b = blended->blend;
      glBlendFuncSeparate(
          oreBlendFactorToGL(b.srcColor),
          oreBlendFactorToGL(b.dstColor),
          oreBlendFactorToGL(b.srcAlpha),
          oreBlendFactorToGL(b.dstAlpha));
      glBlendEquationSeparate(
          oreBlendOpToGL(b.colorOp),
          oreBlendOpToGL(b.alphaOp));
    }
    else
    {
      glDisable(GL_BLEND);
    }

    if (desc.colorCount > 0)
    {
      auto mask = desc.colorTargets[0].writeMask;
      glColorMask(
          (mask & ColorWriteMask::red) != ColorWriteMask::none,
          (mask & ColorWriteMask::green) != ColorWriteMask::none,
          (mask & ColorWriteMask::blue) != ColorWriteMask::none,
          (mask & ColorWriteMask::alpha) != ColorWriteMask::none);
    }
  }
}

void RenderPassGL::setVertexBuffer(
    uint32_t slot,
    Buffer* buffer,
    uint32_t offset)
{
  validate();
  setVertexBufferSlot(slot, buffer, offset);
}

// A pipeline change dirties every slot, so the enabled set is rebuilt and
// arrays the new layout no longer covers are disabled: they would keep
// sourcing the old buffer, which WebGL rejects at draw time.
void RenderPassGL::flushVertexBuffers()
{
  uint32_t previousAttribs = m_enabledAttribs;
  if (m_dirtyVertexSlots == kAllVertexSlotsDirty)
    m_enabledAttribs = 0;
  flushVertexBufferSlots([this](uint32_t slot) { applyVertexBuffer(slot); });
  disableGLAttribs(previousAttribs & ~m_enabledAttribs);
}

void RenderPassGL::applyVertexBuffer(uint32_t slot)
{
  assert(m_currentPipeline != nullptr);
  const auto& slotState = m_vertexBufferSlots[slot];
  if (slotState.buffer == nullptr ||
      slot >= m_currentPipeline->desc().vertexBufferCount)
  {
    return;
  }
  const uint32_t offset = slotState.offset;

  const auto& layout = m_currentPipeline->desc().vertexBuffers[slot];
  auto* glBuffer = lite_rtti_cast<BufferGL*>(slotState.buffer.get());
  assert(glBuffer);

  glBindBuffer(GL_ARRAY_BUFFER, glBuffer->m_glBuffer);

  for (uint32_t i = 0; i < layout.attributeCount; ++i)
  {
    const auto& attr = layout.attributes[i];
    GLVertexInfo info = oreVertexFormatToGL(attr.format);

    glEnableVertexAttribArray(attr.shaderSlot);

    bool isIntType = (info.type == GL_UNSIGNED_INT || info.type == GL_INT ||
                      info.type == GL_UNSIGNED_BYTE || info.type == GL_BYTE ||
                      info.type == GL_UNSIGNED_SHORT ||
                      info.type == GL_SHORT) &&
                     !info.normalized;

    if (isIntType)
    {
      glVertexAttribIPointer(
          attr.shaderSlot,
          info.count,
          info.type,
          layout.stride,
          reinterpret_cast<const void*>(
              static_cast<uintptr_t>(attr.offset + offset)));
    }
    else
    {
      glVertexAttribPointer(
          attr.shaderSlot,
          info.count,
          info.type,
          info.normalized,
          layout.stride,
          reinterpret_cast<const void*>(
              static_cast<uintptr_t>(attr.offset + offset)));
    }

    if (layout.stepMode == VertexStepMode::instance)
      glVertexAttribDivisor(attr.shaderSlot, 1);
    else
      glVertexAttribDivisor(attr.shaderSlot, 0);

    assert(attr.shaderSlot < 32);
    m_enabledAttribs |= 1u << attr.shaderSlot;
  }
}

void RenderPassGL::setIndexBuffer(
    Buffer* buffer,
    IndexFormat format,
    uint32_t offset)
{
  validate();
  auto* glBuffer = lite_rtti_cast<BufferGL*>(buffer);
  assert(glBuffer);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, glBuffer->m_glBuffer);
  m_glIndexFormat = format;
  m_glIndexOffset = offset;
}

// GL numbers each kind once per program, so either stage's slot is the unit.
static uint16_t glUnit(Pipeline::StageSlots slots)
{
  return slots.vs != BindingMap::kAbsent ? slots.vs : slots.fs;
}

void RenderPassGL::setBindGroup(
    uint32_t groupIndex,
    BindGroup* bg,
    const uint32_t* dynamicOffsets,
    uint32_t dynamicOffsetCount)
{
  validate();
  assert(bg != nullptr);
  storeBindGroup(groupIndex, bg, dynamicOffsets, dynamicOffsetCount);
  m_samplerBindingsDirty = true;
  m_sampledLevelsDirty = true;
}

void RenderPassGL::applyBindGroup(uint32_t groupIndex)
{
  auto* glBg = lite_rtti_cast<BindGroupGL*>(m_boundGroups[groupIndex].get());
  assert(glBg);
  auto* pipeline = lite_rtti_cast<PipelineGL*>(m_currentPipeline.get());
  const uint32_t* dynamicOffsets = m_groupOffsets[groupIndex];
  const uint32_t dynamicOffsetCount = m_groupOffsetCounts[groupIndex];
  uint32_t dynIdx = 0;

  for (const auto& ubo : glBg->m_glUBOs)
  {
    uint32_t offset = ubo.offset;
    if (ubo.hasDynamicOffset && dynIdx < dynamicOffsetCount)
    {
      offset += dynamicOffsets[dynIdx];
      ++dynIdx;
    }
    const uint16_t unit = glUnit(
        pipeline->slots(groupIndex, ubo.binding, SlotSpace::buffer));
    if (unit == BindingMap::kAbsent)
      continue;
    glBindBufferRange(GL_UNIFORM_BUFFER, unit, ubo.buffer, offset, ubo.size);
  }

#ifndef RIVE_WEBGL
  for (const auto& storage : glBg->m_glStorage)
  {
    const uint16_t unit = glUnit(
        pipeline->slots(groupIndex, storage.binding, SlotSpace::buffer));
    if (unit == BindingMap::kAbsent)
      continue;
    glBindBufferRange(
        GL_SHADER_STORAGE_BUFFER,
        unit,
        storage.buffer,
        storage.offset,
        storage.size);
    m_boundStorage = true;
  }
  for (const auto& image : glBg->m_glImages)
  {
    const uint16_t unit = glUnit(
        pipeline->slots(groupIndex, image.binding, SlotSpace::texture));
    if (unit == BindingMap::kAbsent)
      continue;
    glBindImageTexture(
        unit,
        image.texture,
        image.level,
        image.layered,
        image.layer,
        image.access,
        image.format);
    m_boundStorage = true;
  }
#endif

  for (const auto& tex : glBg->m_glTextures)
  {
    const uint16_t unit = glUnit(
        pipeline->slots(groupIndex, tex.binding, SlotSpace::texture));
    if (unit == BindingMap::kAbsent)
      continue;
    bindUnitTexture(unit, tex.target, tex.texture);
    const uint16_t twin = pipeline->twinOf(unit);
    if (twin != BindingMap::kAbsent)
      bindUnitTexture(twin, tex.target, tex.texture);
  }
}

void RenderPassGL::bindUnitTexture(
    uint16_t unit,
    unsigned int target,
    unsigned int texture)
{
  glActiveTexture(GL_TEXTURE0 + unit);
  glBindTexture(target, texture);
  if (!m_usedSamplers || unit > m_maxSamplerSlot)
    m_maxSamplerSlot = unit;
  m_usedSamplers = true;
}

void RenderPassGL::bindUnitSampler(uint16_t unit, SamplerGL* sampler)
{
  if (unit >= m_unitSamplers.size())
    m_unitSamplers.resize(unit + 1u);
  UnitSampler& held = m_unitSamplers[unit];
  if (held.known && held.bound.get() == sampler)
    return;
  glBindSampler(unit, sampler != nullptr ? sampler->m_glSampler : 0);
  held.bound = ref_rcp(sampler);
  held.known = true;
}

// GLSL folds a texture and its sampler into one uniform at the texture's unit,
// so a sampler binds to every unit whose texture it serves.
void RenderPassGL::applySamplerBindings()
{
  if (!m_samplerBindingsDirty)
    return;
  m_samplerBindingsDirty = false;

  auto* pipeline = lite_rtti_cast<PipelineGL*>(m_currentPipeline.get());
  for (uint32_t group = 0; group < kMaxBindGroups; ++group)
  {
    auto* glBg = lite_rtti_cast<BindGroupGL*>(m_boundGroups[group].get());
    if (glBg == nullptr)
      continue;
    for (const auto& tex : glBg->m_glTextures)
    {
      const uint16_t unit = glUnit(
          pipeline->slots(group, tex.binding, SlotSpace::texture));
      if (unit == BindingMap::kAbsent)
        continue;
      // A unit takes a sampler of the type its uniform has after link, or none,
      // since WebGL rejects a depth read through a sampler of the other type.
      const auto& pairs = pipeline->m_textureSamplerPairs;
      bindUnitSampler(
          unit,
          glPairedSampler(
              pairs,
              m_boundGroups,
              group,
              tex.binding,
              pipeline->comparesAt(unit)));
      const uint16_t twin = pipeline->twinOf(unit);
      if (twin != BindingMap::kAbsent)
        bindUnitSampler(
            twin,
            glPairedSampler(pairs, m_boundGroups, group, tex.binding, false));
    }
  }
}

void RenderPassGL::applySampledLevels()
{
  if (!m_sampledLevelsDirty)
    return;
  m_sampledLevelsDirty = false;

  m_sampledLevels.clear();
  for (uint32_t group = 0; group < kMaxBindGroups; ++group)
  {
    auto* glBg = lite_rtti_cast<BindGroupGL*>(m_boundGroups[group].get());
    if (glBg == nullptr)
      continue;
    for (const auto& tex : glBg->m_glTextures)
    {
      const uint16_t unit = glUnit(
          m_currentPipeline->slots(group, tex.binding, SlotSpace::texture));
      if (tex.owned == nullptr || unit == BindingMap::kAbsent)
        continue;
      auto it = std::find_if(
          m_sampledLevels.begin(),
          m_sampledLevels.end(),
          [&](const auto& l) { return l.texture == tex.owned; });
      if (it == m_sampledLevels.end())
      {
        m_sampledLevels.push_back(
            {tex.owned, unit, tex.baseLevel, tex.maxLevel});
      }
      else if (it->base != tex.baseLevel || it->max != tex.maxLevel)
      {
        // Conflicting views sample the whole chain, as every view did before.
        it->base = 0;
        it->max = tex.owned->numMipmaps() - 1;
      }
    }
  }
  for (const auto& l : m_sampledLevels)
  {
    l.texture->setSampledLevels(l.unit, l.base, l.max);
    const bool narrowed =
        l.base != 0 || l.max + 1 < std::max(l.texture->numMipmaps(), 1u);
    if (narrowed &&
        std::none_of(m_narrowedTextures.begin(),
                     m_narrowedTextures.end(),
                     [&](const auto& t) { return t.get() == l.texture; }))
    {
      m_narrowedTextures.push_back(ref_rcp(l.texture));
    }
  }
}

void RenderPassGL::setViewport(
    float x,
    float y,
    float width,
    float height,
    float minDepth,
    float maxDepth)
{
  validate();
  m_viewportWidth = static_cast<uint32_t>(width);
  m_viewportHeight = static_cast<uint32_t>(height);
  glViewport(
      static_cast<GLint>(x),
      static_cast<GLint>(y),
      static_cast<GLsizei>(width),
      static_cast<GLsizei>(height));
  glDepthRangef(minDepth, maxDepth);
}

void RenderPassGL::setScissorRect(
    uint32_t x,
    uint32_t y,
    uint32_t width,
    uint32_t height)
{
  validate();
  glEnable(GL_SCISSOR_TEST);
  glScissor(x, y, width, height);
}

void RenderPassGL::setStencilReference(uint32_t ref)
{
  validate();
  m_glStencilRef = ref;
  if (m_currentPipeline)
  {
    const auto& desc = m_currentPipeline->desc();
    glStencilFuncSeparate(
        GL_FRONT,
        oreCompareFunctionToGL(desc.stencilFront.compare),
        static_cast<GLint>(ref),
        desc.stencilReadMask);
    glStencilFuncSeparate(
        GL_BACK,
        oreCompareFunctionToGL(desc.stencilBack.compare),
        static_cast<GLint>(ref),
        desc.stencilReadMask);
  }
}

void RenderPassGL::setBlendColor(float r, float g, float b, float a)
{
  validate();
  glBlendColor(r, g, b, a);
}

void RenderPassGL::draw(
    uint32_t vertexCount,
    uint32_t instanceCount,
    uint32_t firstVertex,
    uint32_t firstInstance)
{
  validate();
  if (m_dropDraws)
    return;
  assert(m_currentPipeline != nullptr);
  flushBindGroups([this](uint32_t g) { applyBindGroup(g); });
  applySamplerBindings();
  applySampledLevels();
  flushVertexBuffers();
  GLenum mode = oreTopologyToGL(m_currentPipeline->desc().topology);

  // drawBaseInstance=false on GL, so the script guards reject
  // firstInstance>0. Wiring needs glDrawArraysInstancedBaseInstance (ANGLE).
  (void)firstInstance;

  if (instanceCount > 1)
    glDrawArraysInstanced(mode, firstVertex, vertexCount, instanceCount);
  else
    glDrawArrays(mode, firstVertex, vertexCount);
}

void RenderPassGL::drawIndexed(
    uint32_t indexCount,
    uint32_t instanceCount,
    uint32_t firstIndex,
    int32_t baseVertex,
    uint32_t firstInstance)
{
  validate();
  if (m_dropDraws)
    return;
  assert(m_currentPipeline != nullptr);
  flushBindGroups([this](uint32_t g) { applyBindGroup(g); });
  applySamplerBindings();
  applySampledLevels();
  flushVertexBuffers();
  GLenum mode = oreTopologyToGL(m_currentPipeline->desc().topology);
  GLenum indexType = (m_glIndexFormat == IndexFormat::uint32)
                         ? GL_UNSIGNED_INT
                         : GL_UNSIGNED_SHORT;
  uint32_t indexSize = (indexType == GL_UNSIGNED_INT) ? sizeof(uint32_t)
                                                      : sizeof(uint16_t);
  const void* offset = reinterpret_cast<const void*>(
      static_cast<uintptr_t>(m_glIndexOffset + firstIndex * indexSize));

  // drawBaseInstance=false on GL, so the script guards reject baseVertex!=0
  // and firstInstance>0. Wiring needs
  // glDrawElementsInstancedBaseVertexBaseInstance (ANGLE).
  (void)baseVertex;
  (void)firstInstance;

  if (instanceCount > 1)
    glDrawElementsInstanced(mode, indexCount, indexType, offset, instanceCount);
  else
    glDrawElements(mode, indexCount, indexType, offset);
}

void RenderPassGL::finish()
{
  if (m_finished)
    return;
  m_finished = true;

  m_currentPipeline = nullptr;
  releaseBoundResources();
#ifndef RIVE_WEBGL
  // As Vulkan's barrier after a pass that bound storage.
  if (m_boundStorage)
    glMemoryBarrier(GL_ALL_BARRIER_BITS);
#endif

  for (const auto& texture : m_narrowedTextures)
    texture->restoreSampledLevels();
  m_narrowedTextures.clear();

  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_BLEND);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_STENCIL_TEST);
  glDisable(GL_CULL_FACE);
  glDisable(GL_POLYGON_OFFSET_FILL);
  if (m_context->features().depthClipControl)
    glDisable(GL_DEPTH_CLAMP);
  glDepthMask(GL_TRUE);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

  if (m_usedSamplers)
  {
    for (uint32_t i = 0; i <= m_maxSamplerSlot; ++i)
    {
      glActiveTexture(GL_TEXTURE0 + i);
      glBindTexture(GL_TEXTURE_2D, 0);
      glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
      glBindSampler(i, 0);
    }
    glActiveTexture(GL_TEXTURE0);
  }
  m_unitSamplers.clear();

  // Disabling an array leaves its buffer binding on the VAO until the next
  // borrower overwrites the slot: deliberate, since a disabled array cannot
  // source from it.
  disableGLAttribs(m_enabledAttribs);
  m_enabledAttribs = 0;

  glBindBuffer(GL_ARRAY_BUFFER, 0);

  // The context lends this pass its FBO and VAO unless another pass already
  // had them, so most passes hand them back here rather than deleting: GL
  // names are never recycled on WebGL, and a per pass pair ratchets the
  // browser's tables for the life of the page.
  auto* ctx = static_cast<ContextGL*>(m_context);

  if (m_ownsVAO && m_glVAO != 0)
  {
    glDeleteVertexArrays(1, &m_glVAO);
    m_glVAO = 0;
  }
  else if (m_glVAO != 0 && ctx != nullptr)
  {
    // Element buffer bindings are VAO state and outlive the buffer they
    // name, so a borrowed VAO must not carry one past its owner.
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    ctx->releaseScratchVAO();
    m_glVAO = 0;
  }
  glBindVertexArray(m_prevVAO);

  if (m_glResolveCount > 0)
  {
    GLuint resolveFBO = ctx != nullptr ? ctx->scratchResolveFBO() : 0;
    const bool ownsResolveFBO = resolveFBO == 0;
    if (ownsResolveFBO)
    {
      glGenFramebuffers(1, &resolveFBO);
    }
    for (uint32_t i = 0; i < m_glResolveCount; ++i)
    {
      const auto& r = m_glResolves[i];
      glBindFramebuffer(GL_READ_FRAMEBUFFER, m_glFBO);
      glReadBuffer(GL_COLOR_ATTACHMENT0 + r.colorIndex);

      glBindFramebuffer(GL_DRAW_FRAMEBUFFER, resolveFBO);
      glAttachTextureLayer(
          GL_DRAW_FRAMEBUFFER,
          GL_COLOR_ATTACHMENT0,
          r.resolveType,
          r.resolveTex,
          r.resolveMipLevel,
          r.resolveLayer);

      glBlitFramebuffer(
          0,
          0,
          r.width,
          r.height,
          0,
          0,
          r.width,
          r.height,
          GL_COLOR_BUFFER_BIT,
          GL_NEAREST);
    }
    if (ownsResolveFBO)
    {
      glDeleteFramebuffers(1, &resolveFBO);
    }
    else
    {
      // A kept resolve FBO would otherwise name this frame's resolve
      // texture until the next resolve overwrites it.
      glFramebufferTexture2D(
          GL_DRAW_FRAMEBUFFER,
          GL_COLOR_ATTACHMENT0,
          GL_TEXTURE_2D,
          0,
          0);
    }
  }

  for (const GLMultisampled& drawn : m_glMultisampled)
  {
    const TextureGL* copy = drawn.texture->m_resolved.get();
    if (copy == nullptr || ctx == nullptr)
      continue;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, m_glFBO);
    ctx->resolveAttachment(
        drawn.point,
        copy->m_glTexture,
        copy->width(),
        copy->height());
  }
  m_glMultisampled.clear();

  if (m_ownsFBO && m_glFBO != 0)
  {
    glDeleteFramebuffers(1, &m_glFBO);
    m_glFBO = 0;
  }
  else if (m_glFBO != 0 && ctx != nullptr)
  {
    ctx->releaseScratchFBO(m_colorCount, m_glDepthAttachment);
    m_glFBO = 0;
  }
  glBindFramebuffer(GL_FRAMEBUFFER, m_prevFBO);
  if (ctx != nullptr)
  {
    ctx->glEndProfilePass(m_glProfileQuery);
  }

  m_context = nullptr;
}

#endif // ORE_BACKEND_GL

} // namespace rive::ore

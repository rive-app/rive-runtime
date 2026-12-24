/*
 * Copyright 2025 Rive
 */

#include "rive/renderer/gl/load_gles_extensions.hpp"
#include "ore_texture_gl.hpp"
#include "rive/renderer/ore/ore_context_gl.hpp"
#include "rive/rive_types.hpp"
#include <cstring>
#include <vector>

#ifdef RIVE_WEBGL
#include <emscripten/emscripten.h>
#include <emscripten/html5.h>
#endif

namespace rive::ore
{

// GL internal format for a given ore TextureFormat.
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
      // GLES3 doesn't have GL_BGRA8; use RGBA8 (swizzle in shader).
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
      // Compressed formats — internal format constants.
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
    case TextureFormat::etc2rgb8:
      return GL_COMPRESSED_RGB8_ETC2;
    case TextureFormat::etc2rgba8:
      return GL_COMPRESSED_RGBA8_ETC2_EAC;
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

// GL format + type for upload.
static GLenum oreFormatToGLFormat(TextureFormat fmt)
{
  switch (fmt)
  {
    case TextureFormat::r8unorm:
    case TextureFormat::r16float:
    case TextureFormat::r32float:
      return GL_RED;
    case TextureFormat::rg8unorm:
    case TextureFormat::rg16float:
    case TextureFormat::rg32float:
      return GL_RG;
    case TextureFormat::rgba8unorm:
    case TextureFormat::rgba8snorm:
    case TextureFormat::bgra8unorm:
    case TextureFormat::rgba16float:
    case TextureFormat::rgba32float:
      return GL_RGBA;
    case TextureFormat::rgb10a2unorm:
      return GL_RGBA;
    case TextureFormat::r11g11b10float:
      return GL_RGB;
    case TextureFormat::depth16unorm:
    case TextureFormat::depth32float:
      return GL_DEPTH_COMPONENT;
    case TextureFormat::depth24plusStencil8:
    case TextureFormat::depth32floatStencil8:
      return GL_DEPTH_STENCIL;
    case TextureFormat::r32uint:
      return GL_RED_INTEGER;
    case TextureFormat::rg32uint:
      return GL_RG_INTEGER;
    case TextureFormat::rgba8uint:
      return GL_RGBA_INTEGER;
    default:
      RIVE_UNREACHABLE();
  }
}

static GLenum oreFormatToGLType(TextureFormat fmt)
{
  switch (fmt)
  {
    case TextureFormat::r8unorm:
    case TextureFormat::rg8unorm:
    case TextureFormat::rgba8unorm:
    case TextureFormat::bgra8unorm:
    case TextureFormat::rgba8uint:
      return GL_UNSIGNED_BYTE;
    case TextureFormat::r32uint:
    case TextureFormat::rg32uint:
      return GL_UNSIGNED_INT;
    case TextureFormat::rgba8snorm:
      return GL_BYTE;
    case TextureFormat::rgba16float:
    case TextureFormat::rg16float:
    case TextureFormat::r16float:
      return GL_HALF_FLOAT;
    case TextureFormat::rgba32float:
    case TextureFormat::rg32float:
    case TextureFormat::r32float:
    case TextureFormat::depth32float:
      return GL_FLOAT;
    case TextureFormat::rgb10a2unorm:
      return GL_UNSIGNED_INT_2_10_10_10_REV;
    case TextureFormat::r11g11b10float:
      return GL_UNSIGNED_INT_10F_11F_11F_REV;
    case TextureFormat::depth16unorm:
      return GL_UNSIGNED_SHORT;
    case TextureFormat::depth24plusStencil8:
      return GL_UNSIGNED_INT_24_8;
    case TextureFormat::depth32floatStencil8:
      return GL_FLOAT_32_UNSIGNED_INT_24_8_REV;
    default:
      RIVE_UNREACHABLE();
  }
}

// static bool isDepthFormat(TextureFormat fmt)
//{
//     return fmt == TextureFormat::depth16unorm ||
//            fmt == TextureFormat::depth24plusStencil8 ||
//            fmt == TextureFormat::depth32float ||
//            fmt == TextureFormat::depth32floatStencil8;
// }

// static GLenum oreTextureTypeToGLTarget(TextureType type)
//{
//     switch (type)
//     {
//         case TextureType::texture2D:
//             return GL_TEXTURE_2D;
//         case TextureType::cube:
//             return GL_TEXTURE_CUBE_MAP;
//         case TextureType::texture3D:
//             return GL_TEXTURE_3D;
//         case TextureType::array2D:
//             return GL_TEXTURE_2D_ARRAY;
//     }
//     RIVE_UNREACHABLE();
// }

#ifdef RIVE_WEBGL
// Emscripten binds neither the extension nor its one call.
EM_JS(bool, enable_OVR_multiview2, (EMSCRIPTEN_WEBGL_CONTEXT_HANDLE gl), {
  gl = GL.getContext(gl).GLctx;
  gl.multiview = gl["getExtension"]("OVR_multiview2");
  return Boolean(gl.multiview);
});

EM_JS(
    void,
    framebufferTextureMultiviewOVR,
    (EMSCRIPTEN_WEBGL_CONTEXT_HANDLE gl,
     GLenum target,
     GLenum attachment,
     GLuint texture,
     GLint level,
     GLint baseViewIndex,
     GLsizei numViews),
    {
      gl = GL.getContext(gl).GLctx;
      gl.multiview["framebufferTextureMultiviewOVR"](
          target,
          attachment,
          GL.textures[texture],
          level,
          baseViewIndex,
          numViews);
    });
#endif

bool glEnableMultiview()
{
#ifdef RIVE_WEBGL
  return enable_OVR_multiview2(emscripten_webgl_get_current_context());
#else
  return false;
#endif
}

void glAttachTextureLayer(
    unsigned int framebuffer,
    unsigned int attachment,
    TextureType type,
    unsigned int texture,
    uint32_t mipLevel,
    uint32_t layer,
    uint32_t views)
{
#ifdef RIVE_WEBGL
  if (views != 0)
  {
    framebufferTextureMultiviewOVR(
        emscripten_webgl_get_current_context(),
        framebuffer,
        attachment,
        texture,
        mipLevel,
        layer,
        views);
    return;
  }
#endif
  if (type == TextureType::array2D || type == TextureType::texture3D)
  {
    glFramebufferTextureLayer(
        framebuffer,
        attachment,
        texture,
        mipLevel,
        layer);
    return;
  }
  glFramebufferTexture2D(
      framebuffer,
      attachment,
      type == TextureType::cube ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + layer
                                : GL_TEXTURE_2D,
      texture,
      mipLevel);
}

// Block-compressed format detection.
static bool isCompressedFormat(TextureFormat fmt)
{
  switch (fmt)
  {
    case TextureFormat::bc1unorm:
    case TextureFormat::bc3unorm:
    case TextureFormat::bc7unorm:
    case TextureFormat::etc2rgb8:
    case TextureFormat::etc2rgba8:
    case TextureFormat::astc4x4:
    case TextureFormat::astc6x6:
    case TextureFormat::astc8x8:
      return true;
    default:
      return false;
  }
}

#if defined(ORE_BACKEND_GL)

// Steps through uploaded rows as told, zeros for tight, then as the host had.
struct GLUnpackRows
{
  GLUnpackRows(GLint rowLength, GLint imageHeight)
  {
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &m_rowLength);
    glGetIntegerv(GL_UNPACK_IMAGE_HEIGHT, &m_imageHeight);
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &m_alignment);
    // GL starts each row on a multiple of this; ours sit bytesPerRow apart.
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, rowLength);
    glPixelStorei(GL_UNPACK_IMAGE_HEIGHT, imageHeight);
  }
  ~GLUnpackRows()
  {
    glPixelStorei(GL_UNPACK_ROW_LENGTH, m_rowLength);
    glPixelStorei(GL_UNPACK_IMAGE_HEIGHT, m_imageHeight);
    glPixelStorei(GL_UNPACK_ALIGNMENT, m_alignment);
  }
  GLint m_rowLength = 0, m_imageHeight = 0, m_alignment = 4;
};

void TextureGL::zeroImpl(uint32_t mip, uint32_t layer)
{
  const GLsizei width = std::max(1u, m_width >> mip);
  const GLsizei height = std::max(1u, m_height >> mip);
  const GLsizei depth = mipDepth(mip);
  const bool stacked = m_glTarget == GL_TEXTURE_3D ||
                       m_glTarget == GL_TEXTURE_2D_ARRAY;
  const GLenum face = m_glTarget == GL_TEXTURE_CUBE_MAP
                          ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + layer
                          : m_glTarget;
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(m_glTarget, m_glTexture);
  if (isCompressedFormat(m_format))
  {
    const uint32_t side = textureFormatBlockSide(m_format);
    const GLsizei bytes = (width + side - 1) / side *
                          ((height + side - 1) / side) *
                          textureFormatBlockBytes(m_format) * depth;
    const std::vector<uint8_t> zeros(bytes);
    const GLenum internal = oreFormatToGLInternal(m_format);
    if (stacked)
    {
      glCompressedTexSubImage3D(
          m_glTarget,
          mip,
          0,
          0,
          layer,
          width,
          height,
          depth,
          internal,
          bytes,
          zeros.data());
    }
    else
    {
      glCompressedTexSubImage2D(
          face,
          mip,
          0,
          0,
          width,
          height,
          internal,
          bytes,
          zeros.data());
    }
  }
  else
  {
    const GLenum format = oreFormatToGLFormat(m_format);
    const GLenum texel = oreFormatToGLType(m_format);
    const std::vector<uint8_t> zeros(
        size_t(width) * height * depth * textureFormatBytesPerTexel(m_format));
    const GLUnpackRows rows(0, 0);
    if (stacked)
    {
      glTexSubImage3D(
          m_glTarget,
          mip,
          0,
          0,
          layer,
          width,
          height,
          depth,
          format,
          texel,
          zeros.data());
    }
    else
    {
      glTexSubImage2D(
          face,
          mip,
          0,
          0,
          width,
          height,
          format,
          texel,
          zeros.data());
    }
  }
  glBindTexture(m_glTarget, 0);
}

void TextureGL::uploadImpl(const TextureDataDesc& data)
{
  assert(m_glTexture != 0);
  assert(data.data != nullptr);

  assert(
      m_format != TextureFormat::bgra8unorm &&
      "GLES3 cannot upload BGRA pixels — "
      "pre-swizzle to rgba8unorm or use a different format");
  if (m_glOreContext != nullptr && m_glOreContext->glPassOpen())
  {
    failUpload(kUploadInsidePass);
    return;
  }

  glActiveTexture(GL_TEXTURE0);
  glBindTexture(m_glTarget, m_glTexture);

  GLenum internalFmt = oreFormatToGLInternal(m_format);
  // A 3D texture's third coordinate is its depth, and it has one layer.
  const uint32_t zOffset = m_glTarget == GL_TEXTURE_3D ? data.z : data.layer;

  if (isCompressedFormat(m_format))
  {
    // GL takes the blocks with nothing between their rows, in a box that
    // stops at the mip's own edge.
    const uint32_t rowBytes = textureDataRowBytes(data, m_format);
    const uint32_t rows = textureDataRows(data, m_format);
    const uint32_t imageSize = rowBytes * rows * data.depth;
    const uint32_t width = uploadWidth(data);
    const uint32_t height = uploadHeight(data);
    const auto* blocks = static_cast<const uint8_t*>(data.data);
    std::vector<uint8_t> packed;
    if (data.bytesPerRow != rowBytes || data.rowsPerImage != rows)
    {
      packed.resize(imageSize);
      for (uint32_t z = 0; z < data.depth; ++z)
      {
        for (uint32_t y = 0; y < rows; ++y)
        {
          memcpy(
              packed.data() + (size_t(z) * rows + y) * rowBytes,
              blocks + (size_t(z) * data.rowsPerImage + y) * data.bytesPerRow,
              rowBytes);
        }
      }
      blocks = packed.data();
    }
    if (m_glTarget == GL_TEXTURE_3D || m_glTarget == GL_TEXTURE_2D_ARRAY)
    {
      glCompressedTexSubImage3D(
          m_glTarget,
          data.mipLevel,
          data.x,
          data.y,
          zOffset,
          width,
          height,
          data.depth,
          internalFmt,
          imageSize,
          blocks);
    }
    else if (m_glTarget == GL_TEXTURE_CUBE_MAP)
    {
      glCompressedTexSubImage2D(
          GL_TEXTURE_CUBE_MAP_POSITIVE_X + data.layer,
          data.mipLevel,
          data.x,
          data.y,
          width,
          height,
          internalFmt,
          imageSize,
          blocks);
    }
    else
    {
      glCompressedTexSubImage2D(
          m_glTarget,
          data.mipLevel,
          data.x,
          data.y,
          width,
          height,
          internalFmt,
          imageSize,
          blocks);
    }
    glBindTexture(m_glTarget, 0);
    return;
  }

  GLenum format = oreFormatToGLFormat(m_format);
  GLenum type = oreFormatToGLType(m_format);

  const uint32_t bpt = textureFormatBytesPerTexel(m_format);
  const bool apart = data.bytesPerRow != 0 && bpt != 0 &&
                     (data.bytesPerRow % bpt) == 0;
  const GLUnpackRows rows(
      apart ? static_cast<GLint>(data.bytesPerRow / bpt) : 0,
      static_cast<GLint>(data.rowsPerImage));

  if (m_glTarget == GL_TEXTURE_3D || m_glTarget == GL_TEXTURE_2D_ARRAY)
  {
    glTexSubImage3D(
        m_glTarget,
        data.mipLevel,
        data.x,
        data.y,
        zOffset,
        data.width,
        data.height,
        data.depth,
        format,
        type,
        data.data);
  }
  else if (m_glTarget == GL_TEXTURE_CUBE_MAP)
  {
    glTexSubImage2D(
        GL_TEXTURE_CUBE_MAP_POSITIVE_X + data.layer,
        data.mipLevel,
        data.x,
        data.y,
        data.width,
        data.height,
        format,
        type,
        data.data);
  }
  else
  {
    glTexSubImage2D(
        m_glTarget,
        data.mipLevel,
        data.x,
        data.y,
        data.width,
        data.height,
        format,
        type,
        data.data);
  }

  glBindTexture(m_glTarget, 0);
}

void TextureGL::setSampledLevels(uint32_t unit, uint32_t base, uint32_t max)
{
  if (base == m_glBaseLevel && max == m_glMaxLevel)
    return;
  glActiveTexture(GL_TEXTURE0 + unit);
  if (base != m_glBaseLevel)
    glTexParameteri(m_glTarget, GL_TEXTURE_BASE_LEVEL, base);
  if (max != m_glMaxLevel)
    glTexParameteri(m_glTarget, GL_TEXTURE_MAX_LEVEL, max);
  m_glBaseLevel = base;
  m_glMaxLevel = max;
}

void TextureGL::restoreSampledLevels()
{
  const uint32_t max = std::max(numMipmaps(), 1u) - 1;
  if (m_glBaseLevel == 0 && m_glMaxLevel == max)
    return;
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(m_glTarget, m_glTexture);
  setSampledLevels(0, 0, max);
  glBindTexture(m_glTarget, 0);
}

TextureGL::~TextureGL()
{
  if (m_glRenderbuffer != 0 && m_glOwnsTexture)
  {
    GLuint rb = m_glRenderbuffer;
    glDeleteRenderbuffers(1, &rb);
  }
  if (m_glTexture != 0 && m_glOwnsTexture)
  {
    GLuint tex = m_glTexture;
    glDeleteTextures(1, &tex);
  }
}

#endif // ORE_BACKEND_GL

} // namespace rive::ore

/*
 * Copyright 2025 Rive
 */

// Bridge header for Ore GL backend — includes the platform-appropriate GL
// headers via gles3.hpp so ore headers can use GL types (GLuint, GLenum, etc.).

#pragma once

#include "rive/renderer/gl/gles3.hpp"

// From EXT_texture_compression_s3tc and ARB_texture_compression_bptc, which
// the GLES3 headers omit.
#ifndef GL_COMPRESSED_RGBA_S3TC_DXT1_EXT
#define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT 0x83F1
#endif
#ifndef GL_COMPRESSED_RGBA_S3TC_DXT5_EXT
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3
#endif
#ifndef GL_COMPRESSED_RGBA_BPTC_UNORM
#define GL_COMPRESSED_RGBA_BPTC_UNORM 0x8E8C
#endif

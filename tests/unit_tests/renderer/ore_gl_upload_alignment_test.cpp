/*
 * Copyright 2026 Rive
 */

// GL starts each row it unpacks on a multiple of the unpack alignment, four
// in our renderer, so rows of another length must still land row for row.

#include "ore_test_backends.hpp"

#if defined(ORE_BACKEND_GL)
#include "rive/renderer/gl/gles3.hpp"
#include "rive/renderer/render_context.hpp"
#include "rive/renderer/ore/ore_texture.hpp"
#include "ore/gl/ore_texture_gl.hpp"
#include <array>
#include <string>

using namespace rive;
using namespace rive::ore;

namespace
{
void uploadKeepsUnalignedRows(TestingWindow* window)
{
  auto* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  auto& ctx = *renderContext->getOreContext();

  constexpr uint32_t kEdge = 3;
  TextureDesc desc{};
  desc.width = kEdge;
  desc.height = kEdge;
  desc.format = TextureFormat::r8unorm;
  auto texture = ctx.makeTexture(desc);
  REQUIRE(texture != nullptr);

  // Three byte rows, in an array long enough for rows read four bytes apart.
  const std::array<uint8_t, 12> texels = {10, 20, 30, 40, 50, 60, 70, 80, 90};
  TextureDataDesc data{};
  data.data = texels.data();
  data.dataSize = kEdge * kEdge;
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glPixelStorei(GL_PACK_ALIGNMENT, 4);
  std::string error;
  const bool uploaded = texture->upload(data, &error);
  INFO("upload: " << error);
  REQUIRE(uploaded);
  GLint alignment = 0;
  glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
  CHECK(alignment == 4);

  GLint boundFramebuffer = 0;
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &boundFramebuffer);
  GLuint framebuffer = 0;
  glGenFramebuffers(1, &framebuffer);
  glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
  glFramebufferTexture2D(
      GL_FRAMEBUFFER,
      GL_COLOR_ATTACHMENT0,
      GL_TEXTURE_2D,
      static_cast<TextureGL*>(texture.get())->glTexture(),
      0);
  const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
  std::array<uint8_t, kEdge * kEdge * 4> read = {};
  if (status == GL_FRAMEBUFFER_COMPLETE)
  {
    glReadPixels(0, 0, kEdge, kEdge, GL_RGBA, GL_UNSIGNED_BYTE, read.data());
  }
  glBindFramebuffer(GL_FRAMEBUFFER, boundFramebuffer);
  glDeleteFramebuffers(1, &framebuffer);
  REQUIRE(status == GL_FRAMEBUFFER_COMPLETE);

  for (uint32_t i = 0; i < kEdge * kEdge; ++i)
  {
    INFO("texel " << i);
    CHECK(+read[i * 4] == +texels[i]);
  }
}
} // namespace

TEST_CASE(
    "ore GL uploads rows that are not a multiple of four bytes",
    "[ore][gl]")
{
  if (ore_test::runOnBackends(
          ore_test::kGLBackends,
          &uploadKeepsUnalignedRows) == 0)
    WARN("no Ore GL backend available headless; skipping");
}
#endif // ORE_BACKEND_GL

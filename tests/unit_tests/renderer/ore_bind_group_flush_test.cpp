/*
 * Copyright 2026 Rive
 *
 * A bind group that fails to apply holds its draws back until it applies.
 */

#include "rive/renderer/ore/ore_context.hpp"
#include <catch.hpp>
#include <vector>

using namespace rive;
using namespace rive::ore;

namespace
{
class Group : public BindGroup
{};

// Applies its groups at the draw, as the Vulkan and WebGPU passes do, and
// fails the ones in `failing`.
class FlushPass : public RenderPass
{
public:
  uint8_t failing = 0;
  std::vector<uint32_t> applied;
  uint32_t drawn = 0;

  void setPipeline(Pipeline*) override {}
  void setVertexBuffer(uint32_t, Buffer*, uint32_t) override {}
  void setIndexBuffer(Buffer*, IndexFormat, uint32_t) override {}
  void setBindGroup(
      uint32_t index,
      BindGroup* group,
      const uint32_t* offsets,
      uint32_t offsetCount) override
  {
    storeBindGroup(index, group, offsets, offsetCount);
  }
  void setViewport(float, float, float, float, float, float) override {}
  void setScissorRect(uint32_t, uint32_t, uint32_t, uint32_t) override {}
  void setStencilReference(uint32_t) override {}
  void setBlendColor(float, float, float, float) override {}
  void draw(uint32_t, uint32_t, uint32_t, uint32_t) override
  {
    if (tryFlushBindGroups([this](uint32_t g) { return apply(g); }))
      drawn++;
  }
  void drawIndexed(uint32_t, uint32_t, uint32_t, int32_t, uint32_t) override {}
  void finish() override { m_finished = true; }

private:
  bool apply(uint32_t g)
  {
    if (failing & (1u << g))
      return false;
    applied.push_back(g);
    return true;
  }
};
} // namespace

TEST_CASE(
    "a bind group that fails to apply holds its draws until it applies",
    "[ore]")
{
  FlushPass pass;
  auto first = make_rcp<Group>();
  auto second = make_rcp<Group>();
  pass.setBindGroup(0, first.get(), nullptr, 0);
  pass.setBindGroup(2, second.get(), nullptr, 0);

  pass.failing = 1u << 2;
  pass.draw(3, 1, 0, 0);
  pass.draw(3, 1, 0, 0);
  CHECK(pass.drawn == 0);
  CHECK(pass.applied == std::vector<uint32_t>{0});

  // Only the group that failed applies again.
  pass.failing = 0;
  pass.draw(3, 1, 0, 0);
  CHECK(pass.drawn == 1);
  CHECK(pass.applied == std::vector<uint32_t>{0, 2});

  pass.draw(3, 1, 0, 0);
  CHECK(pass.drawn == 2);
  CHECK(pass.applied.size() == 2);
}

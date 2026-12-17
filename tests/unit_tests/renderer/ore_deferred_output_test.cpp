/*
 * Copyright 2026 Rive
 */

// Pins what a recording writes for each numbered host output and which image
// replay asks the host for. GPU free.

#include "rive/renderer/cmd/deferred_replayer.hpp"
#include "rive/renderer/cmd/deferred_session.hpp"
#include "rive/renderer/ore/cmd/ore_deferred_context.hpp"
#include "deferred_test_sink.hpp"

#include <catch.hpp>
#include <memory>
#include <vector>

using namespace rive;
using namespace rive::ore;
using namespace rive::ore::cmd;

namespace
{
Context::OutputDesc output(
    uint32_t width,
    uint32_t height,
    bool hasDepth = false)
{
  Context::OutputDesc desc;
  desc.color = {width, height, TextureFormat::rgba8unorm, 1};
  desc.hasDepth = hasDepth;
  desc.depthFormat = TextureFormat::depth32float;
  return desc;
}

void declare(
    DeferredOreContext& ctx,
    std::initializer_list<Context::OutputDesc> descs)
{
  std::vector<Context::OutputDesc> list(descs);
  ctx.setOutputs(Span<const Context::OutputDesc>(list.data(), list.size()));
}

// The output wraps this frame's stream records, in order.
std::vector<WrapCanvasViewPOD> outputWraps(const DeferredOreContext& ctx)
{
  std::vector<WrapCanvasViewPOD> wraps;
  OreCommandReader reader(
      ctx.stream().commandBytes(),
      ctx.stream().blobBytes());
  CommandType type;
  while (reader.next(type))
  {
    switch (type)
    {
      case CommandType::wrapCanvasView:
      {
        auto pod = reader.read<WrapCanvasViewPOD>();
        if (isOutputWrap(pod.mode))
        {
          wraps.push_back(pod);
        }
        break;
      }
      case CommandType::beginRenderPass:
        reader.read<BeginRenderPassCmd>();
        break;
      case CommandType::finish:
        break;
      case CommandType::destroyResource:
        reader.read<DestroyResourcePOD>();
        break;
      default:
        FAIL("unexpected command in an output only stream");
    }
  }
  return wraps;
}

bool drawInto(
    Context& ctx,
    std::initializer_list<TextureView*> views,
    LoadOp loadOp = LoadOp::clear,
    TextureView* depth = nullptr)
{
  RenderPassDesc rp{};
  rp.colorCount = 0;
  rp.depthStencil.view = depth;
  rp.depthStencil.depthLoadOp = loadOp;
  rp.depthStencil.depthClearValue = 0.25f;
  for (TextureView* view : views)
  {
    ColorAttachment& c = rp.colorAttachments[rp.colorCount++];
    c.view = view;
    c.loadOp = loadOp;
    c.storeOp = StoreOp::store;
    c.clearColor = {1, 1, 1, 1};
  }
  auto pass = ctx.beginRenderPass(rp);
  if (pass == nullptr)
  {
    return false;
  }
  pass->finish();
  return true;
}

// Each pass this frame's stream records.
std::vector<BeginRenderPassCmd> passes(const DeferredOreContext& ctx)
{
  std::vector<BeginRenderPassCmd> colors;
  OreCommandReader reader(
      ctx.stream().commandBytes(),
      ctx.stream().blobBytes());
  CommandType type;
  while (reader.next(type))
  {
    if (type == CommandType::beginRenderPass)
    {
      colors.push_back(reader.read<BeginRenderPassCmd>());
    }
    else
    {
      skipOreCommand(type, reader);
    }
  }
  return colors;
}

// The first color attachment of each of those passes.
std::vector<ColorAttachmentPOD> passColors(const DeferredOreContext& ctx)
{
  std::vector<ColorAttachmentPOD> colors;
  for (const BeginRenderPassCmd& pass : passes(ctx))
  {
    colors.push_back(pass.colors[0]);
  }
  return colors;
}

ResourceHandle idOf(const rcp<TextureView>& view)
{
  return static_cast<DeferredTextureView*>(view.get())->clientHandle();
}

class SizedTarget : public gpu::RenderTarget
{
public:
  SizedTarget(uint32_t width, uint32_t height)
      : gpu::RenderTarget(width, height)
  {}
};

// Stands in for the replay device, noting which host images it was handed.
class WrapNotingOre : public DeferredOreContext
{
public:
  using DeferredOreContext::DeferredOreContext;
  std::vector<gpu::RenderTarget*> wrapped;
  // Set to hand back a view, so the passes drawing a wrapped image begin.
  bool givesViews = false;
  rcp<TextureView> wrapRenderTarget(gpu::RenderTarget* target) override
  {
    wrapped.push_back(target);
    if (!givesViews)
    {
      return nullptr;
    }
    OutputDesc desc;
    desc.color =
        {target->width(), target->height(), TextureFormat::rgba8unorm, 1};
    m_given.push_back(desc);
    setOutputs(Span<const OutputDesc>(m_given.data(), m_given.size()));
    return outputView(static_cast<uint32_t>(m_given.size() - 1));
  }

private:
  std::vector<OutputDesc> m_given;
};

class OutputSink : public deferred_test::TestSink
{
public:
  std::vector<std::unique_ptr<SizedTarget>> outputs;
  std::vector<bool> preserved;
  std::vector<rcp<TextureView>> depths;
  std::vector<uint32_t> depthsAsked;
  WrapNotingOre ore{nullptr};

  Context* oreContext() override { return &ore; }
  rcp<TextureView> outputDepthView(uint32_t slot) override
  {
    depthsAsked.push_back(slot);
    return slot < depths.size() ? depths[slot] : nullptr;
  }
  gpu::RenderTarget* outputRenderTarget(uint32_t slot) override
  {
    return slot < outputs.size() ? outputs[slot].get() : nullptr;
  }
  void setTargetPreserved(bool value) override { preserved.push_back(value); }
};
} // namespace

TEST_CASE(
    "outputs of one size still get a view and a wrap each",
    "[ore][cmd][output]")
{
  DeferredOreContext ctx(nullptr);
  declare(ctx, {output(64, 32), output(64, 32)});
  CHECK(ctx.outputCount() == 2u);

  auto left = ctx.outputView(0);
  auto right = ctx.outputView(1);
  REQUIRE(left != nullptr);
  REQUIRE(right != nullptr);
  CHECK(left != right);
  CHECK(ctx.outputView(2) == nullptr);

  auto wraps = outputWraps(ctx);
  REQUIRE(wraps.size() == 2);
  CHECK(wraps[0].id == idOf(left));
  CHECK(outputWrapSlot(wraps[0].mode) == 0u);
  CHECK(wraps[1].id == idOf(right));
  CHECK(outputWrapSlot(wraps[1].mode) == 1u);
  CHECK(wraps[0].canvasId == packTargetSize(64, 32));

  // Asking again hands back the same views without claiming more slots.
  CHECK(ctx.outputView(0) == left);
  CHECK(ctx.outputView(1) == right);
  CHECK(outputWraps(ctx).size() == 2);
}

TEST_CASE(
    "outputs differ in size and one resizing leaves the other its view",
    "[ore][cmd][output]")
{
  DeferredOreContext ctx(nullptr);
  declare(ctx, {output(64, 32), output(128, 96)});
  auto small = ctx.outputView(0);
  auto large = ctx.outputView(1);
  REQUIRE(small != nullptr);
  REQUIRE(large != nullptr);
  CHECK(small->width() == 64u);
  CHECK(large->width() == 128u);
  CHECK(large->height() == 96u);

  declare(ctx, {output(64, 32), output(256, 96)});
  CHECK(ctx.outputView(0) == small);
  auto resized = ctx.outputView(1);
  REQUIRE(resized != nullptr);
  CHECK(resized != large);
  CHECK(resized->width() == 256u);

  // The view of the size that went away names an image that may be gone.
  CHECK_FALSE(drawInto(ctx, {large.get()}));
  CHECK_FALSE(ctx.lastError().empty());
}

TEST_CASE(
    "a frame wraps only the outputs drawn, once each",
    "[ore][cmd][output]")
{
  DeferredOreContext ctx(nullptr);
  declare(ctx, {output(64, 64), output(32, 32)});
  auto first = ctx.outputView(0);
  auto second = ctx.outputView(1);
  ctx.resetFrame();

  for (int i = 0; i < 3; ++i)
  {
    REQUIRE(drawInto(ctx, {second.get()}));
  }
  auto wraps = outputWraps(ctx);
  REQUIRE(wraps.size() == 1);
  CHECK(wraps[0].id == idOf(second));
  CHECK(outputWrapSlot(wraps[0].mode) == 1u);
  CHECK(ctx.outputDrawn(1));
  CHECK_FALSE(ctx.outputDrawn(0));
  // Outputs sit beside the target, so Rive's own frame still clears.
  CHECK_FALSE(ctx.targetDrawn());

  // One pass may draw several.
  ctx.resetFrame();
  REQUIRE(drawInto(ctx, {first.get(), second.get()}));
  CHECK(outputWraps(ctx).size() == 2);
  CHECK(ctx.outputDrawn(0));
  CHECK(ctx.outputDrawn(1));

  ctx.resetFrame();
  CHECK(outputWraps(ctx).empty());
  CHECK_FALSE(ctx.outputDrawn(0));
}

TEST_CASE(
    "a withdrawn output drops its passes and returns with its view",
    "[ore][cmd][output]")
{
  DeferredOreContext ctx(nullptr);
  CHECK(ctx.outputView(0) == nullptr);

  declare(ctx, {output(64, 64), output(64, 64)});
  auto kept = ctx.outputView(0);
  auto withdrawn = ctx.outputView(1);
  ctx.resetFrame();

  declare(ctx, {output(64, 64)});
  CHECK(ctx.outputCount() == 1u);
  CHECK(ctx.outputView(1) == nullptr);
  // No error: the script could not have known the host took it away.
  CHECK_FALSE(drawInto(ctx, {withdrawn.get()}));
  CHECK(ctx.lastError().empty());
  CHECK(outputWraps(ctx).empty());
  CHECK(drawInto(ctx, {kept.get()}));

  ctx.resetFrame();
  declare(ctx, {output(64, 64), output(64, 64)});
  CHECK(ctx.outputView(1) == withdrawn);
  CHECK(drawInto(ctx, {withdrawn.get()}));
}

TEST_CASE(
    "the first pass into an output each frame clears it and the rest keep it",
    "[ore][cmd][output]")
{
  DeferredOreContext ctx(nullptr);
  declare(ctx, {output(64, 64), output(32, 32)});
  auto first = ctx.outputView(0);
  auto second = ctx.outputView(1);
  ctx.resetFrame();

  // Whatever each pass asks for.
  REQUIRE(drawInto(ctx, {first.get()}, LoadOp::load));
  REQUIRE(drawInto(ctx, {first.get()}, LoadOp::clear));
  REQUIRE(drawInto(ctx, {second.get()}, LoadOp::load));
  auto colors = passColors(ctx);
  REQUIRE(colors.size() == 3);
  CHECK(colors[0].loadOp == LoadOp::clear);
  CHECK(colors[0].clearR == 0.0f);
  CHECK(colors[0].clearA == 0.0f);
  CHECK(colors[1].loadOp == LoadOp::load);
  CHECK(colors[2].loadOp == LoadOp::clear);
  CHECK(colors[2].clearA == 0.0f);

  ctx.resetFrame();
  REQUIRE(drawInto(ctx, {first.get()}, LoadOp::load));
  colors = passColors(ctx);
  REQUIRE(colors.size() == 1);
  CHECK(colors[0].loadOp == LoadOp::clear);
}

TEST_CASE(
    "a pass into the host's target keeps the clear it asked for",
    "[ore][cmd][output]")
{
  DeferredOreContext ctx(nullptr);
  ctx.setTarget(output(64, 64).color);
  auto target = ctx.targetView();
  ctx.resetFrame();

  REQUIRE(drawInto(ctx, {target.get()}, LoadOp::load));
  REQUIRE(drawInto(ctx, {target.get()}, LoadOp::clear));
  auto colors = passColors(ctx);
  REQUIRE(colors.size() == 2);
  CHECK(colors[0].loadOp == LoadOp::load);
  CHECK(colors[1].loadOp == LoadOp::clear);
  CHECK(colors[1].clearA == 1.0f);
}

TEST_CASE("an output view cannot be sampled", "[ore][cmd][output]")
{
  DeferredOreContext ctx(nullptr);
  declare(ctx, {output(64, 64)});
  auto view = ctx.outputView(0);
  REQUIRE(view != nullptr);

  BindGroupDesc bg{};
  BindGroupDesc::TexEntry tex{};
  tex.view = view.get();
  bg.textures = &tex;
  bg.textureCount = 1;
  CHECK(ctx.makeBindGroup(bg) == nullptr);
  CHECK_FALSE(ctx.lastError().empty());
}

TEST_CASE(
    "replay asks the host for each output drawn, by slot",
    "[ore][cmd][output]")
{
  rive::cmd::DeferredSession session(ReplayCaps{});
  auto& ctx = session.oreContext();
  declare(ctx, {output(64, 32), output(128, 96)});
  auto small = ctx.outputView(0);
  auto large = ctx.outputView(1);

  OutputSink sink;
  sink.outputs.push_back(std::make_unique<SizedTarget>(64, 32));
  sink.outputs.push_back(std::make_unique<SizedTarget>(128, 96));
  rive::cmd::DeferredReplayer replayer;

  REQUIRE(drawInto(ctx, {small.get()}));
  REQUIRE(drawInto(ctx, {large.get()}));
  replayer.replayFrame(rive::cmd::snapshotFrame(session), sink);
  CHECK(
      sink.ore.wrapped == std::vector<gpu::RenderTarget*>{
                              sink.outputs[0].get(),
                              sink.outputs[1].get()});
  CHECK(sink.preserved == std::vector<bool>{false});

  // A frame that draws one asks for that one.
  sink.ore.wrapped.clear();
  session.resetFrame();
  REQUIRE(drawInto(ctx, {large.get()}));
  replayer.replayFrame(rive::cmd::snapshotFrame(session), sink);
  CHECK(
      sink.ore.wrapped ==
      std::vector<gpu::RenderTarget*>{sink.outputs[1].get()});
}

TEST_CASE(
    "replay skips an output the host resized or no longer has",
    "[ore][cmd][output]")
{
  rive::cmd::DeferredSession session(ReplayCaps{});
  auto& ctx = session.oreContext();
  declare(ctx, {output(64, 32), output(128, 96)});
  auto small = ctx.outputView(0);
  auto large = ctx.outputView(1);
  REQUIRE(drawInto(ctx, {small.get()}));
  REQUIRE(drawInto(ctx, {large.get()}));
  rive::cmd::DeferredFrame frame = rive::cmd::snapshotFrame(session);

  OutputSink sink;
  sink.outputs.push_back(std::make_unique<SizedTarget>(32, 32));
  rive::cmd::DeferredReplayer replayer;
  replayer.replayFrame(frame, sink);

  CHECK(sink.ore.wrapped.empty());
}

TEST_CASE("a frame carries which outputs it drew", "[ore][cmd][output]")
{
  rive::cmd::DeferredSession session(ReplayCaps{});
  auto& ctx = session.oreContext();
  declare(ctx, {output(64, 64), output(64, 64)});
  auto right = ctx.outputView(1);

  REQUIRE(drawInto(ctx, {right.get()}));

  // A copy leaves the session as it was.
  rive::cmd::DeferredFrame copied = rive::cmd::snapshotFrame(session);
  CHECK(copied.outputsDrawn == 0b10u);

  rive::cmd::DeferredFrame taken = rive::cmd::takeFrame(session);
  CHECK(taken.outputsDrawn == 0b10u);

  rive::cmd::DeferredFrame next = rive::cmd::takeFrame(session);
  CHECK(next.outputsDrawn == 0u);
}

TEST_CASE(
    "an output hands out a depth view only where the host has one",
    "[ore][cmd][output]")
{
  DeferredOreContext ctx(nullptr);
  declare(ctx, {output(64, 32), output(128, 96, true)});
  CHECK(ctx.outputDepthView(0) == nullptr);
  CHECK(ctx.outputDepthView(2) == nullptr);

  auto depth = ctx.outputDepthView(1);
  REQUIRE(depth != nullptr);
  CHECK(depth->width() == 128u);
  CHECK(depth->height() == 96u);
  CHECK(depth->texture()->format() == TextureFormat::depth32float);
  CHECK(ctx.outputDepthView(1) == depth);

  auto wraps = outputWraps(ctx);
  REQUIRE(wraps.size() == 1);
  CHECK(wraps[0].id == idOf(depth));
  CHECK(outputWrapSlot(wraps[0].mode) == 1u);
  CHECK(outputWrapIsDepth(wraps[0].mode));

  // Its color is a view of its own.
  auto color = ctx.outputView(1);
  CHECK(color != depth);
  wraps = outputWraps(ctx);
  REQUIRE(wraps.size() == 2);
  CHECK_FALSE(outputWrapIsDepth(wraps[1].mode));

  // One will not pass for the other.
  CHECK_FALSE(drawInto(ctx, {depth.get()}));
  CHECK_FALSE(drawInto(ctx, {color.get()}, LoadOp::clear, color.get()));
}

TEST_CASE(
    "the first pass using an output's depth clears it and the rest keep it",
    "[ore][cmd][output]")
{
  DeferredOreContext ctx(nullptr);
  declare(ctx, {output(64, 64, true)});
  auto color = ctx.outputView(0);
  auto depth = ctx.outputDepthView(0);
  ctx.resetFrame();

  // A pass with no depth leaves the depth's first use still to come.
  REQUIRE(drawInto(ctx, {color.get()}));
  REQUIRE(drawInto(ctx, {color.get()}, LoadOp::load, depth.get()));
  REQUIRE(drawInto(ctx, {color.get()}, LoadOp::clear, depth.get()));
  auto recorded = passes(ctx);
  REQUIRE(recorded.size() == 3);
  CHECK(recorded[1].colors[0].loadOp == LoadOp::load);
  CHECK(recorded[1].depthStencil.depthLoadOp == LoadOp::clear);
  // The value stays the script's, which knows which way its depth runs.
  CHECK(recorded[1].depthStencil.depthClearValue == 0.25f);
  CHECK(recorded[2].depthStencil.depthLoadOp == LoadOp::load);
  // Kept for the passes after it and the host, whatever the script asked.
  CHECK(recorded[1].depthStencil.depthStoreOp == StoreOp::store);
  CHECK(recorded[1].depthStencil.stencilStoreOp == StoreOp::store);

  auto wraps = outputWraps(ctx);
  REQUIRE(wraps.size() == 2);
  CHECK(outputWrapIsDepth(wraps[1].mode));

  // Resizing the output retires its depth with it.
  ctx.resetFrame();
  declare(ctx, {output(128, 64, true)});
  REQUIRE(ctx.outputView(0) != nullptr);
  CHECK_FALSE(
      drawInto(ctx, {ctx.outputView(0).get()}, LoadOp::clear, depth.get()));
  CHECK_FALSE(ctx.lastError().empty());
}

TEST_CASE(
    "replay asks the host for the depth of each output that used it",
    "[ore][cmd][output]")
{
  rive::cmd::DeferredSession session(ReplayCaps{});
  auto& ctx = session.oreContext();
  declare(ctx, {output(64, 32, true), output(128, 96, true)});
  auto color = ctx.outputView(1);
  auto depth = ctx.outputDepthView(1);
  session.resetFrame();
  REQUIRE(drawInto(ctx, {color.get()}, LoadOp::clear, depth.get()));
  rive::cmd::DeferredFrame frame = rive::cmd::snapshotFrame(session);

  OutputSink sink;
  sink.outputs.push_back(std::make_unique<SizedTarget>(64, 32));
  sink.outputs.push_back(std::make_unique<SizedTarget>(128, 96));
  rive::cmd::DeferredReplayer replayer;
  replayer.replayFrame(frame, sink);

  CHECK(sink.depthsAsked == std::vector<uint32_t>{1});
}

TEST_CASE(
    "replay says which outputs a pass actually began on",
    "[ore][cmd][output]")
{
  rive::cmd::DeferredSession session(ReplayCaps{});
  auto& ctx = session.oreContext();
  declare(ctx, {output(64, 32, true), output(128, 96), output(32, 32)});
  session.resetFrame();
  auto depth = ctx.outputDepthView(0);
  REQUIRE(drawInto(ctx, {ctx.outputView(0).get()}, LoadOp::clear, depth.get()));
  REQUIRE(drawInto(ctx, {ctx.outputView(1).get()}));
  REQUIRE(drawInto(ctx, {ctx.outputView(2).get()}));
  rive::cmd::DeferredFrame frame = rive::cmd::snapshotFrame(session);
  CHECK(frame.outputsDrawn == 0b111u);

  // The host has no depth for the first and resized the second.
  OutputSink sink;
  sink.ore.givesViews = true;
  sink.outputs.push_back(std::make_unique<SizedTarget>(64, 32));
  sink.outputs.push_back(std::make_unique<SizedTarget>(64, 64));
  sink.outputs.push_back(std::make_unique<SizedTarget>(32, 32));
  rive::cmd::DeferredReplayer replayer;
  replayer.replayFrame(frame, sink);
  CHECK(replayer.replayedOutputs() == 0b100u);
}

TEST_CASE(
    "an output redeclared within a frame clears again",
    "[ore][cmd][output]")
{
  DeferredOreContext ctx(nullptr);
  declare(ctx, {output(64, 64)});
  ctx.resetFrame();
  REQUIRE(drawInto(ctx, {ctx.outputView(0).get()}));
  declare(ctx, {output(128, 64)});
  REQUIRE(drawInto(ctx, {ctx.outputView(0).get()}, LoadOp::load));
  auto colors = passColors(ctx);
  REQUIRE(colors.size() == 2);
  CHECK(colors[1].loadOp == LoadOp::clear);
}

TEST_CASE(
    "a view of a context with more outputs is stale in one with fewer",
    "[ore][cmd][output]")
{
  DeferredOreContext wide(nullptr);
  declare(wide, {output(64, 64), output(64, 64), output(64, 64, true)});
  DeferredOreContext narrow(nullptr);
  declare(narrow, {output(64, 64, true)});
  CHECK_FALSE(drawInto(narrow, {wide.outputView(2).get()}));
  CHECK_FALSE(narrow.lastError().empty());
  CHECK_FALSE(drawInto(
      narrow,
      {narrow.outputView(0).get()},
      LoadOp::clear,
      wide.outputDepthView(2).get()));
}

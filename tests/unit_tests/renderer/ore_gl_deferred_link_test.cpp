/*
 * Copyright 2026 Rive
 */

// Replay links scripted pipelines in the background on GL. The first pass
// that binds one waits for it, unless the context never waits (WebGL): then
// replay holds the frame's passes until it links.

#include "ore_test_backends.hpp"

#if defined(ORE_BACKEND_GL) && defined(RIVE_DESKTOP_GL)
#include "rive/renderer/gl/gles3.hpp"
#include "rive/renderer/render_context.hpp"
#include "rive/renderer/render_canvas.hpp"
#include "rive/renderer/ore/ore_bind_group.hpp"
#include "rive/renderer/ore/ore_buffer.hpp"
#include "rive/renderer/ore/ore_pipeline.hpp"
#include "rive/renderer/ore/ore_render_pass.hpp"
#include "rive/renderer/ore/cmd/ore_deferred_context.hpp"
#include "rive/renderer/ore/cmd/ore_deferred_render_pass.hpp"
#include "rive/renderer/ore/ore_context_gl.hpp"
#ifdef RIVE_CANVAS
#include "common/testing_window_deferred_sink.hpp"
#include "rive/renderer/cmd/deferred_host.hpp"
#include "rive/renderer/cmd/deferred_replayer.hpp"
#include "rive/renderer/cmd/deferred_session.hpp"
#endif
#include <array>
#include <cstdlib>
#include <cstring>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

using namespace rive;
using namespace rive::ore;

namespace
{
// What a completion poll hears: the driver, every build running as on a slow
// driver, or every build done.
enum class Link
{
  real,
  running,
  done,
};

// Counts the status reads that wait for a build and the deletes ANGLE would
// wait in, and answers completion polls as Link says. The `slow` program
// stays running whatever Link says.
struct StatusReads
{
  static inline int link = 0;
  static inline int compile = 0;
  static inline int deletes = 0;
  static inline Link mode = Link::real;
  static inline GLuint slow = 0;
  // Programs read as running this many more times, then done; -1 is off.
  static inline int falseLeft = -1;
  static inline int polls = 0;
  // Every program and shader made while hooked, oldest first.
  static inline std::vector<GLuint> programs;
  static inline std::vector<GLuint> shaders;
  // Above zero while the renderer flushes, whose own programs go unhooked.
  static inline int rendererFlushes = 0;
  struct RendererFlush
  {
    RendererFlush() { ++rendererFlushes; }
    ~RendererFlush() { --rendererFlushes; }
  };
  static inline PFNGLGETPROGRAMIVPROC realProgramiv = nullptr;
  static inline PFNGLGETSHADERIVPROC realShaderiv = nullptr;
  static inline PFNGLCREATEPROGRAMPROC realCreateProgram = nullptr;
  static inline PFNGLCREATESHADERPROC realCreateShader = nullptr;
  static inline PFNGLDELETEPROGRAMPROC realDeleteProgram = nullptr;
  static inline PFNGLDELETESHADERPROC realDeleteShader = nullptr;

  static bool answers(GLenum name) { return name == GL_COMPLETION_STATUS_KHR; }
  static GLint done() { return mode == Link::done ? GL_TRUE : GL_FALSE; }

  static void GLAD_API_PTR programiv(GLuint p, GLenum name, GLint* out)
  {
    if (rendererFlushes > 0)
      return realProgramiv(p, name, out);
    link += name == GL_LINK_STATUS;
    if (answers(name) && falseLeft >= 0)
    {
      ++polls;
      *out = falseLeft > 0 ? GL_FALSE : GL_TRUE;
      falseLeft -= falseLeft > 0;
    }
    else if (answers(name) && p == slow)
      *out = GL_FALSE;
    else if (answers(name) && mode != Link::real)
      *out = done();
    else
      realProgramiv(p, name, out);
  }
  static void GLAD_API_PTR shaderiv(GLuint s, GLenum name, GLint* out)
  {
    if (rendererFlushes > 0)
      return realShaderiv(s, name, out);
    compile += name == GL_COMPILE_STATUS;
    if (answers(name) && mode != Link::real)
      *out = done();
    else
      realShaderiv(s, name, out);
  }
  static GLuint GLAD_API_PTR createProgram()
  {
    if (rendererFlushes > 0)
      return realCreateProgram();
    programs.push_back(realCreateProgram());
    return programs.back();
  }
  static GLuint GLAD_API_PTR createShader(GLenum type)
  {
    if (rendererFlushes > 0)
      return realCreateShader(type);
    shaders.push_back(realCreateShader(type));
    return shaders.back();
  }
  static void GLAD_API_PTR deleteProgram(GLuint p)
  {
    if (rendererFlushes > 0)
      return realDeleteProgram(p);
    ++deletes;
    realDeleteProgram(p);
  }
  static void GLAD_API_PTR deleteShader(GLuint s)
  {
    if (rendererFlushes > 0)
      return realDeleteShader(s);
    ++deletes;
    realDeleteShader(s);
  }

  explicit StatusReads(Link answer)
  {
    link = compile = deletes = polls = 0;
    mode = answer;
    realProgramiv = std::exchange(glad_glGetProgramiv, programiv);
    realShaderiv = std::exchange(glad_glGetShaderiv, shaderiv);
    realCreateProgram = std::exchange(glad_glCreateProgram, createProgram);
    realCreateShader = std::exchange(glad_glCreateShader, createShader);
    realDeleteProgram = std::exchange(glad_glDeleteProgram, deleteProgram);
    realDeleteShader = std::exchange(glad_glDeleteShader, deleteShader);
  }
  ~StatusReads()
  {
    glad_glGetProgramiv = realProgramiv;
    glad_glGetShaderiv = realShaderiv;
    glad_glCreateProgram = realCreateProgram;
    glad_glCreateShader = realCreateShader;
    glad_glDeleteProgram = realDeleteProgram;
    glad_glDeleteShader = realDeleteShader;
  }
};

constexpr uint32_t kSize = 16;
constexpr ClearColor kGreen = {0, 1, 0, 1};
constexpr ClearColor kBlue = {0, 0, 1, 1};
constexpr ClearColor kBlack = {0, 0, 0, 1};
constexpr ClearColor kRed = {1, 0, 0, 1};

struct Frame
{
  ore_gm::OreGMContext* ore;
  TestingWindow* window;
  gpu::RenderContext* renderContext;
  gpu::RenderCanvas* canvas;
};

struct Drawn
{
  std::array<uint8_t, 4> center;
  std::vector<uint8_t> pixels;
  int linkReads;
  int compileReads;
  int deletes;
};

// Runs draw in an ore frame, then reads back the canvas drawn over the window.
template <typename Draw>
std::vector<uint8_t> canvasPixels(const Frame& f, Draw&& draw)
{
  auto renderer = f.window->beginFrame(
      {.name = "ore_gl_deferred_link", .clearColor = 0xff000000});
  f.ore->beginFrame(f.renderContext);
  draw();
  f.ore->endFrame(f.renderContext);
  ore_gm::invalidateGLStateAfterOre(f.renderContext);
  renderer->drawImage(
      f.canvas->renderImage(),
      {.filter = ImageFilter::nearest},
      BlendMode::srcOver,
      1);
  std::vector<uint8_t> pixels;
  f.window->endFrame(&pixels);
  REQUIRE(pixels.size() >= kSize * kSize * 4);
  return pixels;
}

std::array<uint8_t, 4> centerOf(const std::vector<uint8_t>& pixels)
{
  const size_t at = ((kSize / 2) * kSize + kSize / 2) * 4;
  return {pixels[at], pixels[at + 1], pixels[at + 2], pixels[at + 3]};
}

// Replays what dctx recorded into the canvas, counting only replay's reads.
Drawn drawFrame(
    const Frame& f,
    ore::cmd::DeferredOreContext& dctx,
    ore::cmd::OreResident& table,
    Link link = Link::real)
{
  Drawn drawn{};
  drawn.pixels = canvasPixels(f, [&] {
    {
      StatusReads reads(link);
      dctx.replayFrame(*f.renderContext->getOreContext(), table);
      drawn.linkReads = reads.link;
      drawn.compileReads = reads.compile;
      drawn.deletes = reads.deletes;
    }
    dctx.resetFrame();
  });
  drawn.center = centerOf(drawn.pixels);
  return drawn;
}

bool pixelNear(const std::array<uint8_t, 4>& px, int r, int g, int b)
{
  return std::abs(px[0] - r) <= 2 && std::abs(px[1] - g) <= 2 &&
         std::abs(px[2] - b) <= 2;
}

// The binding witness reads two UBOs whose GL block bindings only the
// post-link fixup assigns, so a bind that skipped it draws red, not olive.
struct WitnessScene
{
  rcp<Buffer> low, high;
  ore_gm::OreGMShaderResult shader;
  rcp<BindGroupLayout> layout;
  rcp<Pipeline> pipeline;
  rcp<BindGroup> group;

  explicit WitnessScene(Context& ctx)
  {
    const float lowColor[4] = {0.3f, 0, 0, 0};
    const float highColor[4] = {0, 0.6f, 0, 0};
    BufferDesc bd{};
    bd.usage = BufferUsage::uniform;
    bd.size = sizeof(lowColor);
    bd.data = lowColor;
    low = ctx.makeBuffer(bd);
    bd.data = highColor;
    high = ctx.makeBuffer(bd);
    shader = ore_gm::loadShader(ctx, ore_gm::kBindingWitness);
    REQUIRE(shader.vsModule);
    layout = ore_gm::makeLayoutFromShader(ctx, shader.vsModule.get(), 0);
    pipeline = makePipeline(ctx);
    REQUIRE(pipeline);
    BindGroupDesc::UBOEntry ubos[2]{};
    ubos[0].slot = 0;
    ubos[0].buffer = low.get();
    ubos[0].size = sizeof(lowColor);
    ubos[1].slot = 7;
    ubos[1].buffer = high.get();
    ubos[1].size = sizeof(highColor);
    BindGroupDesc gd{};
    gd.layout = layout.get();
    gd.ubos = ubos;
    gd.uboCount = 2;
    group = ctx.makeBindGroup(gd);
    REQUIRE(group);
  }

  rcp<Pipeline> makePipeline(Context& ctx) const
  {
    BindGroupLayout* layouts[] = {layout.get()};
    PipelineDesc pd{};
    pd.vertexModule = shader.vsModule.get();
    pd.fragmentModule = shader.psModule.get();
    pd.vertexEntryPoint = shader.vsEntryPoint;
    pd.fragmentEntryPoint = shader.fsEntryPoint;
    pd.colorTargets[0].format = TextureFormat::rgba8unorm;
    pd.colorCount = 1;
    pd.bindGroupLayouts = layouts;
    pd.bindGroupLayoutCount = 1;
    pd.label = "witness";
    return ctx.makePipeline(pd);
  }
};

// Interpolated vertex colors, so neighbouring pixels differ.
struct TriangleScene
{
  ore_gm::OreGMShaderResult shader;
  rcp<Buffer> vertices;
  rcp<Pipeline> pipeline;

  explicit TriangleScene(Context& ctx)
  {
    BufferDesc bd{};
    bd.usage = BufferUsage::vertex;
    bd.size = sizeof(ore_gm::kTriVertices);
    bd.data = ore_gm::kTriVertices;
    vertices = ctx.makeBuffer(bd);
    shader = ore_gm::loadShader(ctx, ore_gm::kTriangle);
    REQUIRE(shader.vsModule);
    ore_gm::TrianglePipeline tri(shader, TextureFormat::rgba8unorm, "tri");
    pipeline = ctx.makePipeline(tri.desc);
    REQUIRE(pipeline);
  }
};

RenderPassDesc clearing(TextureView* target, ClearColor color)
{
  RenderPassDesc rp{};
  rp.colorAttachments[0].view = target;
  rp.colorAttachments[0].loadOp = LoadOp::clear;
  rp.colorAttachments[0].clearColor = color;
  rp.colorCount = 1;
  return rp;
}

// Clears target, then draws 3 vertices with pipeline, if any. A pass binding
// no pipeline never holds, so it sets what the canvas shows.
void recordPass(
    Context& ctx,
    TextureView* target,
    ClearColor color,
    Pipeline* pipeline = nullptr,
    BindGroup* group = nullptr,
    Buffer* vertices = nullptr)
{
  auto pass = ctx.beginRenderPass(clearing(target, color));
  REQUIRE(pass);
  if (pipeline != nullptr)
  {
    pass->setPipeline(pipeline);
    if (group != nullptr)
      pass->setBindGroup(0, group);
    if (vertices != nullptr)
      pass->setVertexBuffer(0, vertices);
    pass->draw(3);
  }
  pass->finish();
}

// Compiles on its own but fails to link: the varying types disagree.
rcp<Pipeline> makeUnlinkablePipeline(
    Context& ctx,
    std::vector<rcp<ShaderModule>>& keep,
    bool deferBuildCheck = false)
{
  static const char kVS[] = "#version 300 es\nout vec3 v;\n"
                            "void main() { v = vec3(1.0); "
                            "gl_Position = vec4(0.0, 0.0, 0.0, 1.0); }\n";
  static const char kFS[] = "#version 300 es\nprecision mediump float;\n"
                            "in vec4 v;\nout vec4 o;\nvoid main() { o = v; }\n";
  BindingMap empty;
  empty.finalize();
  const std::vector<uint8_t> map = empty.toBlob();
  auto module = [&](const char* code, ShaderStage stage) {
    ShaderModuleDesc d{};
    d.code = code;
    d.codeSize = static_cast<uint32_t>(strlen(code));
    d.stage = stage;
    d.bindingMapBytes = map.data();
    d.bindingMapSize = static_cast<uint32_t>(map.size());
    keep.push_back(ctx.makeShaderModule(d));
    return keep.back().get();
  };
  PipelineDesc pd{};
  pd.vertexModule = module(kVS, ShaderStage::vertex);
  pd.fragmentModule = module(kFS, ShaderStage::fragment);
  pd.vertexEntryPoint = "main";
  pd.fragmentEntryPoint = "main";
  pd.colorTargets[0].format = TextureFormat::rgba8unorm;
  pd.colorCount = 1;
  pd.label = "unlinkable";
  pd.deferBuildCheck = deferBuildCheck;
  return ctx.makePipeline(pd);
}

// What the context under test does with a pipeline still building: hold the
// frame's passes (WebGL) or wait at the first bind (native).
enum class Builds
{
  hold,
  wait,
};

template <typename Scenario> void runOn(Builds builds, Scenario&& scenario)
{
  static std::remove_reference_t<Scenario>* s_scenario;
  static Builds s_builds;
  s_scenario = &scenario;
  s_builds = builds;
  if (ore_test::runOnBackends(ore_test::kGLBackends, [](TestingWindow* w) {
        auto* renderContext = w->renderContext();
        ore_gm::OreGMContext ore;
        REQUIRE(ore.ensureContext(renderContext));
        auto& real = static_cast<ContextGL&>(*renderContext->getOreContext());
        if (!real.defersBuildChecks())
        {
          WARN("no KHR_parallel_shader_compile; links stay synchronous");
          return;
        }
        struct Reset
        {
          ContextGL& ctx;
          ~Reset() { ctx.setNeverWaitsOnBuilds(false); }
        } reset{real};
        real.setNeverWaitsOnBuilds(s_builds == Builds::hold);
        w->resize(kSize, kSize);
        auto canvas = renderContext->makeRenderCanvas(kSize, kSize);
        REQUIRE(canvas);
        ore::cmd::DeferredOreContext dctx(&real);
        auto target = dctx.wrapCanvasTexture(canvas.get());
        REQUIRE(target);
        Frame f{&ore, w, renderContext, canvas.get()};
        (*s_scenario)(f, dctx, target.get());
      }) == 0)
    WARN("no Ore backend available headless; skipping");
}

template <typename Scenario> void runHolding(Scenario&& scenario)
{
  runOn(Builds::hold, scenario);
}

template <typename Scenario> void runWaiting(Scenario&& scenario)
{
  runOn(Builds::wait, scenario);
}

// Inline replay has no resident table, so RenderPassGL settles the link.
void inlineFailedLink(const Frame& f, Builds builds)
{
  Context& real = *f.renderContext->getOreContext();
  std::vector<rcp<ShaderModule>> modules;
  auto failing = makeUnlinkablePipeline(real, modules, true);
  REQUIRE(failing);
  WitnessScene scene(real);
  const uint32_t kIndices[] = {0, 1, 2};
  BufferDesc bd{};
  bd.usage = BufferUsage::index;
  bd.size = sizeof(kIndices);
  bd.data = kIndices;
  auto indices = real.makeBuffer(bd);
  REQUIRE(indices);
  auto target = real.wrapCanvasTexture(f.canvas);
  REQUIRE(target);
  int linkReads = 0;
  auto drawPass = [&](Pipeline* next, Link link) {
    return centerOf(canvasPixels(f, [&] {
      StatusReads reads(link);
      auto pass = ore::cmd::beginRecordedRenderPass(
          real,
          clearing(target.get(), kBlue));
      pass->setPipeline(failing.get());
      pass->setIndexBuffer(indices.get(), IndexFormat::uint32);
      pass->draw(3);
      pass->drawIndexed(3);
      if (next != nullptr)
      {
        pass->setPipeline(next);
        pass->setBindGroup(0, scene.group.get());
        pass->draw(3);
      }
      pass->finish();
      linkReads = reads.link;
    }));
  };
  real.clearLastError();
  if (builds == Builds::hold)
  {
    // Still linking: its draws drop and nothing waits.
    CHECK(pixelNear(drawPass(nullptr, Link::running), 0, 0, 255));
    CHECK(linkReads == 0);
    CHECK(real.lastError().empty());
  }
  // A context that may wait finishes the link at this first bind.
  const Link link = builds == Builds::hold ? Link::done : Link::running;
  CHECK(pixelNear(drawPass(nullptr, link), 0, 0, 255));
  CHECK(linkReads == 1);
  CHECK(real.lastError().rfind("Ore GL program link error: ", 0) == 0);
  CHECK(pixelNear(drawPass(scene.pipeline.get(), Link::done), 77, 153, 0));
}

#ifdef RIVE_CANVAS
// Makes 2D resources through real and counts ore() calls, answering null
// unless hasOre, as WebGL2Factory does.
struct CountingFactory : Factory
{
  CountingFactory(Factory* real, bool hasOre) : real(real), hasOre(hasOre) {}
  Factory* real;
  bool hasOre;
  int oreCalls = 0;

  Context* ore() override
  {
    ++oreCalls;
    return hasOre ? real->ore() : nullptr;
  }
  rcp<RenderBuffer> makeRenderBuffer(
      RenderBufferType type,
      RenderBufferFlags flags,
      size_t bytes) override
  {
    return real->makeRenderBuffer(type, flags, bytes);
  }
  rcp<ImageMeshInstances> makeImageMeshInstances(size_t count) override
  {
    return real->makeImageMeshInstances(count);
  }
  rcp<RenderShader> makeLinearGradient(
      float sx,
      float sy,
      float ex,
      float ey,
      const ColorInt colors[],
      const float stops[],
      size_t count) override
  {
    return real->makeLinearGradient(sx, sy, ex, ey, colors, stops, count);
  }
  rcp<RenderShader> makeRadialGradient(
      float cx,
      float cy,
      float radius,
      const ColorInt colors[],
      const float stops[],
      size_t count) override
  {
    return real->makeRadialGradient(cx, cy, radius, colors, stops, count);
  }
  rcp<RenderShader> makeAngularGradient(
      const ColorInt colors[],
      const float stops[],
      size_t count) override
  {
    return real->makeAngularGradient(colors, stops, count);
  }
  rcp<RenderPath> makeRenderPath(RawPath& path, FillRule rule) override
  {
    return real->makeRenderPath(path, rule);
  }
  rcp<RenderPath> makeEmptyRenderPath() override
  {
    return real->makeEmptyRenderPath();
  }
  rcp<RenderPaint> makeRenderPaint() override
  {
    return real->makeRenderPaint();
  }
  rcp<RenderImage> decodeImage(Span<const uint8_t> bytes) override
  {
    return real->decodeImage(bytes);
  }

protected:
  rcp<RenderImage> onMakeImageFromPixels(
      uint32_t width,
      uint32_t height,
      Span<const uint8_t> rgba) override
  {
    return real->makeImageFromPixels(width, height, rgba);
  }
};

// HostFrameSink's ore context is null in a frame that recorded no ore.
struct HostSink : rive_tests::TestingWindowFrameSink
{
  using TestingWindowFrameSink::TestingWindowFrameSink;
  bool replayOre = true;
  bool refuseScreen = false;
  gpu::RenderTarget* target = nullptr;
  bool preserved = false;
  CountingFactory* counting = nullptr;
  int* oreAsks = nullptr;
  // Another texture's context, as the host of a session moved there has.
  Context* otherOre = nullptr;
  bool oreBegan = false;
  int scrubsBeforeOre = 0;

  Factory* factory() override
  {
    return counting != nullptr ? counting : TestingWindowFrameSink::factory();
  }
  Context* oreContext() override
  {
    if (oreAsks != nullptr)
      ++*oreAsks;
    return replayOre ? renderContext()->ore() : nullptr;
  }
  Context* existingOreContext() override
  {
    return otherOre != nullptr ? otherOre : renderContext()->existingOre();
  }
  void beginOreFrame() override
  {
    oreBegan = true;
    TestingWindowFrameSink::beginOreFrame();
  }
  void afterOreFrame() override
  {
    scrubsBeforeOre += !oreBegan;
    TestingWindowFrameSink::afterOreFrame();
  }
  gpu::RenderTarget* targetRenderTarget() override { return target; }
  void setTargetPreserved(bool value) override { preserved = value; }
  Renderer* beginScreenFrame(uint64_t id) override
  {
    StatusReads::RendererFlush flush;
    return refuseScreen ? nullptr
                        : TestingWindowFrameSink::beginScreenFrame(id);
  }
  Renderer* beginCanvasContent(gpu::RenderCanvas* canvas, uint32_t clearColor)
      override
  {
    StatusReads::RendererFlush flush;
    return TestingWindowFrameSink::beginCanvasContent(canvas, clearColor);
  }
  void endCanvasContent() override
  {
    StatusReads::RendererFlush flush;
    TestingWindowFrameSink::endCanvasContent();
  }
};

// Frames through the session and replayer a host runs, drawing a content
// canvas a pass renders into across the screen.
struct SessionScene
{
  TestingWindow* window;
  gpu::RenderContext* rc;
  rive::cmd::DeferredSession session;
  rive::cmd::DeferredReplayer ownReplayer;
  rive::cmd::DeferredReplayer& replayer;
  rcp<gpu::RenderCanvas> canvas;
  rcp<TextureView> view;
  bool hostSink = false;
  bool refuseScreen = false;
  gpu::RenderTarget* hostTarget = nullptr;
  bool preserved = false;
  CountingFactory* counting = nullptr;
  Context* otherOre = nullptr;
  int scrubsBeforeOre = 0;

  SessionScene(
      const Frame& f,
      const ore::ReplayCaps& caps,
      rive::cmd::DeferredReplayer* shared = nullptr)
      : window(f.window)
      , rc(f.renderContext)
      , session(caps)
      , replayer(shared != nullptr ? *shared : ownReplayer)
  {
    session.bindRenderContext(rc);
    canvas = session.makeContentCanvas(kSize, kSize);
    REQUIRE(canvas);
    view = ore().wrapCanvasTexture(canvas.get());
  }
  explicit SessionScene(const Frame& f)
      : SessionScene(
            f,
            ore::ReplayCaps::from(*f.renderContext->getOreContext()))
  {}

  Context& ore() { return session.oreContext(); }

  std::vector<uint8_t> replay(
      RenderImage* left = nullptr,
      RenderImage* right = nullptr,
      Link link = Link::real)
  {
    window->beginFrame({.clearColor = 0xff000000});
    auto desc = rc->frameDescriptor();
    Renderer* screen = session.screenRenderer();
    float x = 0;
    for (RenderImage* image : {left, right})
    {
      if (image != nullptr)
      {
        screen->save();
        screen->transform(Mat2D(0.5f, 0, 0, 1, x, 0));
        screen->drawImage(
            image,
            {.filter = ImageFilter::nearest},
            BlendMode::srcOver,
            1);
        screen->restore();
      }
      x += kSize / 2;
    }
    const bool replaysOre = session.replaysOre();
    rive::cmd::DeferredFrame frame = rive::cmd::snapshotFrame(session);
    session.resetFrame();
    HostSink sink(window, rc, desc);
    sink.replayOre = !hostSink || replaysOre;
    sink.refuseScreen = refuseScreen;
    sink.target = hostTarget;
    sink.counting = counting;
    sink.otherOre = otherOre;
    {
      StatusReads reads(link);
      replayer.replayFrame(frame, sink);
    }
    preserved = sink.preserved;
    scrubsBeforeOre = sink.scrubsBeforeOre;
    std::vector<uint8_t> pixels;
    window->endFrame(&pixels);
    REQUIRE(pixels.size() >= kSize * kSize * 4);
    return pixels;
  }

  // A frame whose pass clears the canvas to green, then draws with pipeline.
  std::vector<uint8_t> frame(
      Link link = Link::real,
      Pipeline* pipeline = nullptr,
      BindGroup* group = nullptr)
  {
    recordPass(ore(), view.get(), kGreen, pipeline, group);
    return replay(
        session.contentCanvasImage(canvas.get()).get(),
        nullptr,
        link);
  }
};

std::array<uint8_t, 4> pixelAt(const std::vector<uint8_t>& pixels, uint32_t x)
{
  const size_t at = ((kSize / 2) * kSize + x) * 4;
  return {pixels[at], pixels[at + 1], pixels[at + 2], pixels[at + 3]};
}
#endif
} // namespace

// Browser builds (RIVE_WEBGL) turn it on in ContextGL::Make.
TEST_CASE("ore GL waits on builds natively", "[ore][gl]")
{
  ore_test::runOnBackends(ore_test::kGLBackends, [](TestingWindow*) {
    auto ctx = ContextGL::Make();
    REQUIRE(ctx);
    CHECK(!ctx->neverWaitsOnBuilds());
  });
}

TEST_CASE(
    "ore GL replay makes pipelines without waiting on the driver",
    "[ore][gl]")
{
  runHolding([](const Frame& f,
                ore::cmd::DeferredOreContext& dctx,
                TextureView* target) {
    ore::cmd::OreResident table;
    WitnessScene scene(dctx);
    const Drawn made = drawFrame(f, dctx, table);
    CHECK(made.linkReads == 0);
    CHECK(made.compileReads == 0);
    const auto id = dctx.handleFor(scene.pipeline.get());
    CHECK(table.getAs(id, ore::cmd::OreKind::pipeline) != nullptr);

    recordPass(dctx, target, kBlue, scene.pipeline.get(), scene.group.get());
    const Drawn bound = drawFrame(f, dctx, table, Link::done);
    CHECK(pixelNear(bound.center, 77, 153, 0));
    CHECK(bound.linkReads == 1);
  });
}

TEST_CASE(
    "ore GL replay draws a held pass as the blocking build would once linked",
    "[ore][gl]")
{
  runHolding([](const Frame& f,
                ore::cmd::DeferredOreContext& dctx,
                TextureView* target) {
    Context& real = *f.renderContext->getOreContext();
    TriangleScene blocking(real);
    auto realTarget = real.wrapCanvasTexture(f.canvas);
    REQUIRE(realTarget);
    const std::vector<uint8_t> expected = canvasPixels(f, [&] {
      recordPass(
          real,
          realTarget.get(),
          kBlack,
          blocking.pipeline.get(),
          nullptr,
          blocking.vertices.get());
    });

    ore::cmd::OreResident table;
    recordPass(dctx, target, kGreen);
    drawFrame(f, dctx, table);
    TriangleScene deferred(dctx);
    auto triangle = [&] {
      recordPass(
          dctx,
          target,
          kBlack,
          deferred.pipeline.get(),
          nullptr,
          deferred.vertices.get());
    };
    triangle();
    CHECK(
        pixelNear(drawFrame(f, dctx, table, Link::running).center, 0, 255, 0));
    triangle();
    const Drawn linked = drawFrame(f, dctx, table, Link::done);
    CHECK(linked.linkReads == 1);
    CHECK(linked.pixels == expected);
  });
}

TEST_CASE("ore GL replay applies a held frame's makes and writes", "[ore][gl]")
{
  runHolding([](const Frame& f,
                ore::cmd::DeferredOreContext& dctx,
                TextureView* target) {
    ore::cmd::OreResident table;
    recordPass(dctx, target, kGreen);
    drawFrame(f, dctx, table);
    WitnessScene scene(dctx);
    recordPass(dctx, target, kBlue, scene.pipeline.get(), scene.group.get());
    const float brighter[4] = {0.6f, 0, 0, 0};
    scene.low->update(brighter, sizeof(brighter), 0);
    CHECK(
        pixelNear(drawFrame(f, dctx, table, Link::running).center, 0, 255, 0));
    // Only the pass records again, so its draw shows the held frame's write.
    recordPass(dctx, target, kBlue, scene.pipeline.get(), scene.group.get());
    CHECK(pixelNear(drawFrame(f, dctx, table, Link::done).center, 153, 153, 0));
  });
}

TEST_CASE(
    "ore GL replay holds a frame whose pass binds a pipeline still linking",
    "[ore][gl]")
{
  runHolding([](const Frame& f,
                ore::cmd::DeferredOreContext& dctx,
                TextureView* target) {
    ore::cmd::OreResident table;
    recordPass(dctx, target, kGreen);
    CHECK(pixelNear(drawFrame(f, dctx, table).center, 0, 255, 0));
    WitnessScene scene(dctx);
    recordPass(dctx, target, kBlue, scene.pipeline.get(), scene.group.get());
    const Drawn held = drawFrame(f, dctx, table, Link::running);
    // Nothing waited on the link, and the pass's clear never ran.
    CHECK(held.linkReads == 0);
    CHECK(pixelNear(held.center, 0, 255, 0));
    // Made last frame and still linking at this frame's poll.
    recordPass(dctx, target, kBlue, scene.pipeline.get(), scene.group.get());
    const Drawn still = drawFrame(f, dctx, table, Link::running);
    CHECK(still.linkReads == 0);
    CHECK(pixelNear(still.center, 0, 255, 0));
  });
}

TEST_CASE(
    "ore GL replay doesn't hold a built pipeline behind a slow one",
    "[ore][gl]")
{
  runHolding([](const Frame& f,
                ore::cmd::DeferredOreContext& dctx,
                TextureView* target) {
    ore::cmd::OreResident table;
    recordPass(dctx, target, kGreen);
    drawFrame(f, dctx, table);
    WitnessScene scene(dctx);
    rcp<Pipeline> quick = scene.makePipeline(dctx);
    StatusReads::programs.clear();
    drawFrame(f, dctx, table, Link::running);
    REQUIRE(StatusReads::programs.size() == 2);
    // The poll stops at the older link, so only the bind asks about quick.
    StatusReads::slow = StatusReads::programs[0];
    recordPass(dctx, target, kBlue, quick.get(), scene.group.get());
    const Drawn drawn = drawFrame(f, dctx, table, Link::done);
    StatusReads::slow = 0;
    CHECK(pixelNear(drawn.center, 77, 153, 0));
    CHECK(table.pendingPipelines.size() == 1);
  });
}

TEST_CASE(
    "ore GL replay reports a failed link once and keeps dropping its draws",
    "[ore][gl]")
{
  runHolding([](const Frame& f,
                ore::cmd::DeferredOreContext& dctx,
                TextureView* target) {
    ore::cmd::OreResident table;
    recordPass(dctx, target, kGreen);
    drawFrame(f, dctx, table);
    std::vector<rcp<ShaderModule>> modules;
    auto pipeline = makeUnlinkablePipeline(dctx, modules);
    REQUIRE(pipeline);
    const auto id = dctx.handleFor(pipeline.get());
    recordPass(dctx, target, kBlue, pipeline.get());
    const Drawn held = drawFrame(f, dctx, table, Link::running);
    CHECK(held.linkReads == 0);
    CHECK(table.failureNote(id) == nullptr);
    CHECK(pixelNear(held.center, 0, 255, 0));

    // The poll finds the failure, and the pass keeps its clear.
    recordPass(dctx, target, kBlue, pipeline.get());
    const Drawn failed = drawFrame(f, dctx, table, Link::done);
    CHECK(failed.linkReads == 1);
    CHECK(pixelNear(failed.center, 0, 0, 255));
    CHECK(table.getAs(id, ore::cmd::OreKind::pipeline) == nullptr);
    REQUIRE(table.failureNote(id) != nullptr);
    const std::string note = table.failureNote(id);
    CHECK(note.rfind("pipeline 'unlinkable' failed: ", 0) == 0);

    recordPass(dctx, target, kBlue, pipeline.get());
    const Drawn later = drawFrame(f, dctx, table, Link::done);
    CHECK(later.linkReads == 0);
    CHECK(pixelNear(later.center, 0, 0, 255));
    CHECK(table.failureNote(id) == note);
  });
}

TEST_CASE("ore GL replay reports a failed link no pass binds", "[ore][gl]")
{
  runHolding([](const Frame& f,
                ore::cmd::DeferredOreContext& dctx,
                TextureView*) {
    ore::cmd::OreResident table;
    std::vector<rcp<ShaderModule>> modules;
    auto pipeline = makeUnlinkablePipeline(dctx, modules);
    REQUIRE(pipeline);
    const auto id = dctx.handleFor(pipeline.get());
    drawFrame(f, dctx, table);
    CHECK(table.getAs(id, ore::cmd::OreKind::pipeline) != nullptr);
    CHECK(table.failureNote(id) == nullptr);
    for (int i = 0; i < 200 && table.failureNote(id) == nullptr; ++i)
      drawFrame(f, dctx, table);
    CHECK(table.getAs(id, ore::cmd::OreKind::pipeline) == nullptr);
    const char* note = table.failureNote(id);
    REQUIRE(note != nullptr);
    CHECK(std::string(note).rfind("pipeline 'unlinkable' failed: ", 0) == 0);
  });
}

TEST_CASE("ore GL replay forgets links of destroyed pipelines", "[ore][gl]")
{
  runHolding([](const Frame& f,
                ore::cmd::DeferredOreContext& dctx,
                TextureView* target) {
    ore::cmd::OreResident table;
    WitnessScene scene(dctx);
    drawFrame(f, dctx, table);
    for (int frame = 0; frame < 4; ++frame)
    {
      // More than one poll can settle, each made and destroyed unbound.
      for (int i = 0; i < 12; ++i)
        scene.makePipeline(dctx);
      dctx.drainPendingDestroys();
      recordPass(dctx, target, kBlue, scene.pipeline.get(), scene.group.get());
      drawFrame(f, dctx, table, Link::done);
      CHECK(table.pendingPipelines.size() == 0);
    }
  });
}

TEST_CASE(
    "ore GL replay deletes what a destroy finds still building once it's built",
    "[ore][gl]")
{
  runHolding(
      [](const Frame& f, ore::cmd::DeferredOreContext& dctx, TextureView*) {
        ore::cmd::OreResident table;
        WitnessScene scene(dctx);
        StatusReads::programs.clear();
        StatusReads::shaders.clear();
        drawFrame(f, dctx, table, Link::running);
        REQUIRE(StatusReads::programs.size() == 1);
        REQUIRE(StatusReads::shaders.size() == 2);
        const GLuint program = StatusReads::programs[0];
        const GLuint shader = StatusReads::shaders[0];
        scene.pipeline = nullptr;
        scene.shader = {};
        dctx.drainPendingDestroys();
        // ANGLE's delete would wait for the build.
        const Drawn destroyed = drawFrame(f, dctx, table, Link::running);
        CHECK(destroyed.deletes == 0);
        CHECK(destroyed.linkReads == 0);
        CHECK(destroyed.compileReads == 0);
        CHECK(glIsProgram(program));
        CHECK(glIsShader(shader));
        for (int i = 0; i < 200 && glIsShader(shader); ++i)
          drawFrame(f, dctx, table);
        CHECK(!glIsProgram(program));
        CHECK(!glIsShader(shader));
      });
}

TEST_CASE("ore GL immediate makePipeline still fails at once", "[ore][gl]")
{
  runHolding([](const Frame& f, ore::cmd::DeferredOreContext&, TextureView*) {
    Context& real = *f.renderContext->getOreContext();
    std::vector<rcp<ShaderModule>> modules;
    real.clearLastError();
    CHECK(makeUnlinkablePipeline(real, modules) == nullptr);
    CHECK(real.lastError().rfind("Ore GL program link error: ", 0) == 0);
  });
}

TEST_CASE("ore GL pass drops draws after a failed deferred link", "[ore][gl]")
{
  runHolding([](const Frame& f, ore::cmd::DeferredOreContext&, TextureView*) {
    inlineFailedLink(f, Builds::hold);
  });
}

TEST_CASE(
    "ore GL pass that may wait reports a failed deferred link at its first bind",
    "[ore][gl]")
{
  runWaiting([](const Frame& f, ore::cmd::DeferredOreContext&, TextureView*) {
    inlineFailedLink(f, Builds::wait);
  });
}

// What the deferred-context parity GM checks on native GL.
TEST_CASE(
    "ore GL replay that may wait matches the immediate draw in the frame that "
    "makes it",
    "[ore][gl]")
{
  runWaiting([](const Frame& f,
                ore::cmd::DeferredOreContext& dctx,
                TextureView* target) {
    Context& real = *f.renderContext->getOreContext();
    TriangleScene immediate(real);
    auto realTarget = real.wrapCanvasTexture(f.canvas);
    REQUIRE(realTarget);
    const std::vector<uint8_t> expected = canvasPixels(f, [&] {
      recordPass(
          real,
          realTarget.get(),
          kBlack,
          immediate.pipeline.get(),
          nullptr,
          immediate.vertices.get());
    });
    ore::cmd::OreResident table;
    TriangleScene deferred(dctx);
    recordPass(
        dctx,
        target,
        kBlack,
        deferred.pipeline.get(),
        nullptr,
        deferred.vertices.get());
    // Still linking when bound, so the bind waits for it.
    const Drawn drawn = drawFrame(f, dctx, table, Link::running);
    CHECK(drawn.linkReads == 1);
    CHECK(drawn.pixels == expected);
  });
}

TEST_CASE(
    "ore GL replay that may wait reports a failed link at its first bind",
    "[ore][gl]")
{
  runWaiting([](const Frame& f,
                ore::cmd::DeferredOreContext& dctx,
                TextureView* target) {
    ore::cmd::OreResident table;
    std::vector<rcp<ShaderModule>> modules;
    auto pipeline = makeUnlinkablePipeline(dctx, modules);
    REQUIRE(pipeline);
    const auto id = dctx.handleFor(pipeline.get());
    CHECK(drawFrame(f, dctx, table).linkReads == 0);
    CHECK(table.failureNote(id) == nullptr);
    recordPass(dctx, target, kBlue, pipeline.get());
    // The poll sees the link still running, so only the bind can settle it.
    const Drawn bound = drawFrame(f, dctx, table, Link::running);
    CHECK(bound.linkReads == 1);
    // The pass's draws drop, so it keeps its clear.
    CHECK(pixelNear(bound.center, 0, 0, 255));
    CHECK(table.getAs(id, ore::cmd::OreKind::pipeline) == nullptr);
    const char* note = table.failureNote(id);
    REQUIRE(note != nullptr);
    CHECK(std::string(note).rfind("pipeline 'unlinkable' failed: ", 0) == 0);
  });
}

#ifdef RIVE_CANVAS
TEST_CASE(
    "ore GL replay holds every run of a frame that binds a pipeline still "
    "building",
    "[ore][gl]")
{
  runHolding([](const Frame& f, ore::cmd::DeferredOreContext&, TextureView*) {
    SessionScene s(f);
    // A canvas samples s.canvas, so only `late` replays with the screen.
    rcp<gpu::RenderCanvas> sampler = s.session.makeContentCanvas(kSize, kSize);
    rcp<gpu::RenderCanvas> late = s.session.makeContentCanvas(kSize, kSize);
    REQUIRE(sampler);
    REQUIRE(late);
    rcp<TextureView> lateView = s.ore().wrapCanvasTexture(late.get());
    auto frame = [&](const WitnessScene* scene, ClearColor lateColor) {
      recordPass(
          s.ore(),
          s.view.get(),
          kGreen,
          scene != nullptr ? scene->pipeline.get() : nullptr,
          scene != nullptr ? scene->group.get() : nullptr);
      recordPass(s.ore(), lateView.get(), lateColor);
      Renderer* content = s.session.beginCanvasContent(sampler.get(), 0);
      REQUIRE(content);
      content->drawImage(
          s.session.contentCanvasImage(s.canvas.get()).get(),
          {.filter = ImageFilter::nearest},
          BlendMode::srcOver,
          1);
      s.session.endCanvasContent(sampler.get());
      return s.replay(
          s.session.contentCanvasImage(sampler.get()).get(),
          s.session.contentCanvasImage(late.get()).get());
    };
    std::vector<uint8_t> shown = frame(nullptr, kGreen);
    CHECK(pixelNear(pixelAt(shown, 4), 0, 255, 0));
    CHECK(pixelNear(pixelAt(shown, 12), 0, 255, 0));

    WitnessScene scene(s.ore());
    shown = frame(&scene, kRed);
    CHECK(pixelNear(pixelAt(shown, 4), 0, 255, 0));
    CHECK(pixelNear(pixelAt(shown, 12), 0, 255, 0));
    for (int i = 0; i < 200 && s.session.pendingShaderBuilds() != 0; ++i)
      shown = frame(&scene, kRed);
    CHECK(s.session.pendingShaderBuilds() == 0);
    CHECK(pixelNear(pixelAt(shown, 4), 77, 153, 0));
    CHECK(pixelNear(pixelAt(shown, 12), 255, 0, 0));
  });
}

// A paused host re-records its frame while builds run; the next one draws.
TEST_CASE(
    "ore GL replay draws a paused scene's canvas once its builds finish",
    "[ore][gl]")
{
  runHolding([](const Frame& f, ore::cmd::DeferredOreContext&, TextureView*) {
    SessionScene s(f);
    s.frame();
    WitnessScene scene(s.ore());
    for (int i = 0; i < 3; ++i)
    {
      const auto shown = s.frame(
          Link::running,
          scene.pipeline.get(),
          scene.group.get());
      CHECK(pixelNear(pixelAt(shown, 4), 0, 255, 0));
      CHECK(s.session.pendingShaderBuilds() == 1);
    }
    const auto shown = s.frame(
        Link::done,
        scene.pipeline.get(),
        scene.group.get());
    CHECK(pixelNear(pixelAt(shown, 4), 77, 153, 0));
    CHECK(s.session.pendingShaderBuilds() == 0);
  });
}

TEST_CASE(
    "ore GL replay counts pipelines the content made until they build",
    "[ore][gl]")
{
  runHolding([](const Frame& f, ore::cmd::DeferredOreContext&, TextureView*) {
    SessionScene s(f);
    s.frame();
    CHECK(s.session.pendingShaderBuilds() == 0);
    WitnessScene scene(s.ore());
    rcp<Pipeline> second = scene.makePipeline(s.ore());
    // Counted as the content records them, before any replay.
    CHECK(s.session.pendingShaderBuilds() == 2);
    s.frame(Link::running);
    CHECK(s.session.pendingShaderBuilds() == 2);
    s.frame(Link::done);
    CHECK(s.session.pendingShaderBuilds() == 0);
  });
}

TEST_CASE(
    "ore GL replay counts pipelines made before the replay caps bound",
    "[ore][gl]")
{
  runHolding([](const Frame& f, ore::cmd::DeferredOreContext&, TextureView*) {
    SessionScene s(f, ore::ReplayCaps{});
    WitnessScene scene(s.ore());
    s.session.bindReplayCaps(
        ore::ReplayCaps::from(*f.renderContext->getOreContext()));
    CHECK(s.session.pendingShaderBuilds() == 1);
    s.frame(Link::running);
    CHECK(s.session.pendingShaderBuilds() == 1);
    s.frame(Link::done);
    CHECK(s.session.pendingShaderBuilds() == 0);
  });
}

TEST_CASE(
    "ore GL replay stops counting a pipeline destroyed while building",
    "[ore][gl]")
{
  runHolding([](const Frame& f, ore::cmd::DeferredOreContext&, TextureView*) {
    SessionScene s(f);
    WitnessScene scene(s.ore());
    rcp<Pipeline> doomed = scene.makePipeline(s.ore());
    s.frame(Link::running);
    CHECK(s.session.pendingShaderBuilds() == 2);
    doomed = nullptr;
    s.session.oreContext().drainPendingDestroys();
    s.frame(Link::running);
    CHECK(s.session.pendingShaderBuilds() == 1);
  });
}

TEST_CASE("ore GL replay stops counting a failed link", "[ore][gl]")
{
  runHolding([](const Frame& f, ore::cmd::DeferredOreContext&, TextureView*) {
    SessionScene s(f);
    std::vector<rcp<ShaderModule>> modules;
    auto failing = makeUnlinkablePipeline(s.ore(), modules);
    REQUIRE(failing);
    s.frame(Link::running);
    CHECK(s.session.pendingShaderBuilds() == 1);
    s.frame(Link::done);
    CHECK(s.session.pendingShaderBuilds() == 0);
  });
}

TEST_CASE("ore GL replay that may wait counts no builds", "[ore][gl]")
{
  runWaiting([](const Frame& f, ore::cmd::DeferredOreContext&, TextureView*) {
    SessionScene s(f);
    WitnessScene scene(s.ore());
    CHECK(s.session.pendingShaderBuilds() == 0);
    s.frame();
    CHECK(s.session.pendingShaderBuilds() == 0);
  });
}

TEST_CASE(
    "ore GL replay counts a held frame until a later frame draws",
    "[ore][gl]")
{
  runHolding([](const Frame& f, ore::cmd::DeferredOreContext&, TextureView*) {
    int raced = 0;
    for (int falseAnswers = 0; falseAnswers <= 3; ++falseAnswers)
    {
      SessionScene s(f);
      s.frame();
      WitnessScene scene(s.ore());
      s.frame(Link::running, scene.pipeline.get(), scene.group.get());
      // The build finishes after the hold check, within the same replay.
      StatusReads::falseLeft = falseAnswers;
      auto shown = s.frame(
          Link::running,
          scene.pipeline.get(),
          scene.group.get());
      StatusReads::falseLeft = -1;
      if (pixelNear(pixelAt(shown, 4), 0, 255, 0) &&
          StatusReads::polls > falseAnswers)
      {
        ++raced;
        CHECK(s.session.pendingShaderBuilds() == 1);
      }
      shown = s.frame(Link::done, scene.pipeline.get(), scene.group.get());
      CHECK(pixelNear(pixelAt(shown, 4), 77, 153, 0));
      CHECK(s.session.pendingShaderBuilds() == 0);
    }
    CHECK(raced > 0);
  });
}

TEST_CASE("ore GL replay redraws a frame a failed make held", "[ore][gl]")
{
  runHolding([](const Frame& f, ore::cmd::DeferredOreContext&, TextureView*) {
    SessionScene s(f);
    WitnessScene scene(s.ore());
    s.frame(Link::done);
    // Only the real context checks layouts, so this make fails as it replays.
    PipelineDesc pd{};
    pd.vertexModule = scene.shader.vsModule.get();
    pd.fragmentModule = scene.shader.psModule.get();
    pd.vertexEntryPoint = scene.shader.vsEntryPoint;
    pd.fragmentEntryPoint = scene.shader.fsEntryPoint;
    pd.colorTargets[0].format = TextureFormat::rgba8unorm;
    pd.colorCount = 1;
    rcp<Pipeline> broken = s.ore().makePipeline(pd);
    REQUIRE(broken);
    auto blue = [&] {
      recordPass(s.ore(), s.view.get(), kBlue, broken.get());
      return s.replay(
          s.session.contentCanvasImage(s.canvas.get()).get(),
          nullptr,
          Link::done);
    };
    CHECK(pixelNear(pixelAt(blue(), 4), 0, 255, 0));
    CHECK(s.session.pendingShaderBuilds() == 1);
    CHECK(pixelNear(pixelAt(blue(), 4), 0, 0, 255));
    CHECK(s.session.pendingShaderBuilds() == 0);
  });
}

TEST_CASE(
    "ore GL replay settles builds in frames with no ore commands",
    "[ore][gl]")
{
  runHolding([](const Frame& f, ore::cmd::DeferredOreContext&, TextureView*) {
    SessionScene s(f);
    CountingFactory factory(f.window->factory(), false);
    s.hostSink = true;
    s.counting = &factory;
    s.frame();
    WitnessScene scene(s.ore());
    s.frame(Link::running);
    CHECK(s.session.pendingShaderBuilds() == 1);
    const auto shown = s.replay(
        s.session.contentCanvasImage(s.canvas.get()).get(),
        nullptr,
        Link::done);
    CHECK(s.session.pendingShaderBuilds() == 0);
    CHECK(pixelNear(pixelAt(shown, 4), 0, 255, 0));
  });
}

TEST_CASE(
    "ore GL replay deletes parked builds in frames with no ore commands",
    "[ore][gl]")
{
  runHolding([](const Frame& f, ore::cmd::DeferredOreContext&, TextureView*) {
    SessionScene s(f);
    CountingFactory factory(f.window->factory(), false);
    s.hostSink = true;
    s.counting = &factory;
    WitnessScene scene(s.ore());
    StatusReads::programs.clear();
    s.frame(Link::running);
    REQUIRE(StatusReads::programs.size() == 1);
    const GLuint program = StatusReads::programs[0];
    scene.pipeline = nullptr;
    s.session.oreContext().drainPendingDestroys();
    s.frame(Link::running);
    CHECK(glIsProgram(program));
    // The host needs frames to delete it, but no content waits on it.
    CHECK(s.session.pendingShaderBuilds() == 0);
    CHECK(s.session.needsFrames());
    s.replay(
        s.session.contentCanvasImage(s.canvas.get()).get(),
        nullptr,
        Link::done);
    CHECK(!glIsProgram(program));
    CHECK(!s.session.needsFrames());
  });
}

TEST_CASE(
    "ore GL replay doesn't keep a host target whose pass a frame held",
    "[ore][gl]")
{
  runHolding([](const Frame& f, ore::cmd::DeferredOreContext&, TextureView*) {
    SessionScene s(f);
    rcp<gpu::RenderCanvas> screen = f.renderContext->makeRenderCanvas(
        kSize,
        kSize);
    REQUIRE(screen);
    s.hostTarget = screen->renderTarget();
    s.session.oreContext().setTarget({kSize, kSize});
    rcp<TextureView> target = s.session.oreContext().targetView();
    REQUIRE(target);
    WitnessScene scene(s.ore());
    auto draw = [&](Link link) {
      recordPass(
          s.ore(),
          target.get(),
          kGreen,
          scene.pipeline.get(),
          scene.group.get());
      s.replay(nullptr, nullptr, link);
    };
    // Kept, the screen would load the last frame and draw 2D over it.
    draw(Link::running);
    CHECK(!s.preserved);
    draw(Link::done);
    CHECK(s.preserved);
  });
}

TEST_CASE(
    "ore GL replay stops counting makes whose run never replayed",
    "[ore][gl]")
{
  runHolding([](const Frame& f, ore::cmd::DeferredOreContext&, TextureView*) {
    SessionScene s(f);
    s.frame();
    s.refuseScreen = true;
    WitnessScene scene(s.ore());
    s.frame(Link::running, scene.pipeline.get(), scene.group.get());
    s.refuseScreen = false;
    s.frame(Link::running, scene.pipeline.get(), scene.group.get());
    // The make went with its run, so nothing is left to build.
    CHECK(s.session.pendingShaderBuilds() == 0);
  });
}

TEST_CASE(
    "ore GL replay asks for no ore context for content with no GPU scripting",
    "[ore][gl]")
{
  runHolding([](const Frame& f, ore::cmd::DeferredOreContext&, TextureView*) {
    rive::cmd::DeferredSession session(
        ore::ReplayCaps::from(*f.renderContext->getOreContext()));
    session.bindRenderContext(f.renderContext);
    rive::cmd::DeferredReplayer replayer;
    // RenderContext::ore() makes the context on first call.
    CountingFactory factory(f.window->factory(), true);
    int asks = 0;
    for (int i = 0; i < 3; ++i)
    {
      f.window->beginFrame({.clearColor = 0xff000000});
      HostSink sink(
          f.window,
          f.renderContext,
          f.renderContext->frameDescriptor());
      // The Metal and Windows sinks keep replayOre true.
      sink.counting = &factory;
      sink.oreAsks = &asks;
      rive::cmd::DeferredFrame frame = rive::cmd::snapshotFrame(session);
      session.resetFrame();
      replayer.replayFrame(frame, sink);
      std::vector<uint8_t> pixels;
      f.window->endFrame(&pixels);
    }
    CHECK(asks == 0);
    CHECK(factory.oreCalls == 0);
  });
}

TEST_CASE(
    "ore GL replay holds a reset replayer's first frame like a fresh one",
    "[ore][gl]")
{
  runHolding([](const Frame& f, ore::cmd::DeferredOreContext&, TextureView*) {
    const auto caps = ore::ReplayCaps::from(*f.renderContext->getOreContext());
    rive::cmd::DeferredReplayer replayer;
    for (int usedBefore = 0; usedBefore <= 1; ++usedBefore)
    {
      // A detached session resets the replayer, then the same file reloads.
      replayer.reset();
      SessionScene s(f, caps, &replayer);
      WitnessScene scene(s.ore());
      auto shown = s.frame(
          Link::running,
          scene.pipeline.get(),
          scene.group.get());
      CHECK(pixelNear(pixelAt(shown, 4), 0, 0, 0));
    }
  });
}

TEST_CASE(
    "ore GL replay fixes GL state when the hold check finishes a link",
    "[ore][gl]")
{
  runHolding([](const Frame& f, ore::cmd::DeferredOreContext&, TextureView*) {
    SessionScene s(f);
    WitnessScene scene(s.ore());
    s.frame(Link::running, scene.pipeline.get(), scene.group.get());
    CHECK(s.scrubsBeforeOre == 0);
    // The link finishes in the poll ahead of every ore frame.
    s.frame(Link::done, scene.pipeline.get(), scene.group.get());
    CHECK(s.scrubsBeforeOre == 1);
  });
}

// The production sink, gated as runtime_wasm's: ore replays only in frames
// that recorded it.
struct GatedHostSink : rive::cmd::HostFrameSink
{
  explicit GatedHostSink(gpu::RenderContext* rc)
      : HostFrameSink(true, 0, 0, false)
      , rc(rc)
  {}
  gpu::RenderContext* rc;
  gpu::RenderContext* renderContext() override { return rc; }
  Renderer* beginScreen(uint64_t, bool, uint32_t) override { return nullptr; }
};

// Another never-waiting context on the same GL context, standing in for a
// second web texture's.
static std::unique_ptr<Context> makeOtherContext(const Frame& f)
{
  std::unique_ptr<Context> other = f.renderContext->impl()->makeOreContext();
  static_cast<ContextGL&>(*other).setNeverWaitsOnBuilds(true);
  return other;
}

TEST_CASE(
    "ore GL replay polls idle frames through the sink's context now",
    "[ore][gl]")
{
  runHolding([](const Frame& f, ore::cmd::DeferredOreContext&, TextureView*) {
    SessionScene s(f);
    s.hostSink = true;
    WitnessScene scene(s.ore());
    StatusReads::programs.clear();
    s.frame(Link::running);
    REQUIRE(StatusReads::programs.size() == 1);
    const GLuint program = StatusReads::programs[0];
    scene.pipeline = nullptr;
    s.session.oreContext().drainPendingDestroys();
    s.frame(Link::running);
    REQUIRE(glIsProgram(program));
    std::unique_ptr<Context> other = makeOtherContext(f);
    s.otherOre = other.get();
    s.replay(nullptr, nullptr, Link::done);
    // The program is parked with the context that made it.
    CHECK(glIsProgram(program));
    CHECK(!s.session.needsFrames());
    s.otherOre = nullptr;
    s.replay(nullptr, nullptr, Link::done);
    CHECK(!glIsProgram(program));
  });
}

TEST_CASE(
    "ore GL replay deletes names a reset parked in frames with no ore",
    "[ore][gl]")
{
  runHolding([](const Frame& f, ore::cmd::DeferredOreContext&, TextureView*) {
    const auto caps = ore::ReplayCaps::from(*f.renderContext->getOreContext());
    rive::cmd::DeferredReplayer replayer;
    GLuint program = 0;
    {
      SessionScene a(f, caps, &replayer);
      a.hostSink = true;
      WitnessScene scene(a.ore());
      StatusReads::programs.clear();
      a.frame(Link::running);
      REQUIRE(StatusReads::programs.size() == 1);
      program = StatusReads::programs[0];
      // A session detached mid-build resets the replayer.
      StatusReads reads(Link::running);
      replayer.reset();
    }
    REQUIRE(glIsProgram(program));
    // The next file has no GPU scripting.
    rive::cmd::DeferredSession session(caps);
    session.bindRenderContext(f.renderContext);
    GatedHostSink sink(f.renderContext);
    rive::cmd::DeferredFrame frame = rive::cmd::snapshotFrame(session);
    session.resetFrame();
    {
      StatusReads reads(Link::done);
      replayer.replayFrame(frame, sink);
    }
    CHECK(!glIsProgram(program));
    CHECK(!session.needsFrames());
  });
}

TEST_CASE(
    "ore GL replay stops counting a build another context made",
    "[ore][gl]")
{
  runHolding([](const Frame& f, ore::cmd::DeferredOreContext&, TextureView*) {
    SessionScene s(f);
    s.hostSink = true;
    WitnessScene scene(s.ore());
    s.frame(Link::running);
    CHECK(s.session.pendingShaderBuilds() == 1);
    // The session moved to another texture, whose context never sees this
    // build finish.
    std::unique_ptr<Context> other = makeOtherContext(f);
    s.otherOre = other.get();
    s.replay(nullptr, nullptr, Link::running);
    CHECK(s.session.pendingShaderBuilds() == 0);
    CHECK(!s.session.needsFrames());
    StatusReads reads(Link::done);
    f.renderContext->getOreContext()->reapParkedBuilds();
  });
}

static rcp<ShaderModule> makeDeferredShader(Context& ctx)
{
  static const char
      kVS[] = "#version 300 es\nvoid main() { gl_Position = vec4(0.0); }\n";
  BindingMap empty;
  empty.finalize();
  const std::vector<uint8_t> map = empty.toBlob();
  ShaderModuleDesc d{};
  d.code = kVS;
  d.codeSize = sizeof(kVS) - 1;
  d.stage = ShaderStage::vertex;
  d.bindingMapBytes = map.data();
  d.bindingMapSize = static_cast<uint32_t>(map.size());
  d.deferBuildCheck = true;
  return ctx.makeShaderModule(d);
}

TEST_CASE(
    "ore GL deletes what a context parked when the context is destroyed",
    "[ore][gl]")
{
  runHolding([](const Frame& f, ore::cmd::DeferredOreContext&, TextureView*) {
    std::vector<rcp<ShaderModule>> keep;
    std::unique_ptr<Context> other = makeOtherContext(f);
    StatusReads reads(Link::running);
    StatusReads::programs.clear();
    rcp<Pipeline> parked = makeUnlinkablePipeline(*other, keep, true);
    rcp<Pipeline> outlives = makeUnlinkablePipeline(*other, keep, true);
    StatusReads::shaders.clear();
    rcp<ShaderModule> parkedShader = makeDeferredShader(*other);
    rcp<ShaderModule> outlivesShader = makeDeferredShader(*other);
    REQUIRE(StatusReads::programs.size() == 2);
    REQUIRE(StatusReads::shaders.size() == 2);
    parked = nullptr;
    parkedShader = nullptr;
    REQUIRE(glIsProgram(StatusReads::programs[0]));
    REQUIRE(glIsShader(StatusReads::shaders[0]));
    other = nullptr;
    CHECK_FALSE(glIsProgram(StatusReads::programs[0]));
    CHECK_FALSE(glIsShader(StatusReads::shaders[0]));
    // Destroyed after their context, they delete at once.
    outlives = nullptr;
    outlivesShader = nullptr;
    CHECK_FALSE(glIsProgram(StatusReads::programs[1]));
    CHECK_FALSE(glIsShader(StatusReads::shaders[1]));
  });
}
#endif
#endif

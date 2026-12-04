/*
 * Copyright 2026 Rive
 */
#pragma once

#include "rive/renderer/cmd/deferred_render_factory.hpp"
#include "rive/renderer/cmd/deferred_replayer.hpp"
#include "deferred_test_sink.hpp"
#include "utils/no_op_factory.hpp"
#include "utils/no_op_renderer.hpp"
#include <catch.hpp>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

// What the splice tests share: a sink that says what was drawn and with
// which paint, and the replay of the frame a recorder holds.
namespace splice_test
{
using namespace rive;
using Target = rive::cmd::DeferredSegment::Target;

// A paint that knows its color and how many of its kind are alive.
class LogPaint : public RenderPaint
{
public:
  inline static int alive = 0;
  ColorInt value = 0xff000000;
  LogPaint() { alive++; }
  ~LogPaint() override { alive--; }
  void style(RenderPaintStyle) override {}
  void color(ColorInt c) override { value = c; }
  void thickness(float) override {}
  void join(StrokeJoin) override {}
  void cap(StrokeCap) override {}
  void blendMode(BlendMode) override {}
  void shader(rcp<RenderShader>) override {}
  void shaderTransform(const Mat2D&) override {}
  void invalidateStroke() override {}
};
class LogFactory : public NoOpFactory
{
public:
  rcp<RenderPaint> makeRenderPaint() override { return make_rcp<LogPaint>(); }
};

// The colors a frame drew with, in order, and whether its saves balanced.
class LogRenderer : public NoOpRenderer
{
public:
  std::vector<ColorInt> colors;
  int depth = 0;
  void save() override { depth++; }
  void restore() override { depth--; }
  void drawPath(RenderPath*, RenderPaint* paint) override
  {
    colors.push_back(static_cast<LogPaint*>(paint)->value);
  }
};

class LogSink : public cmd::DeferredFrameSink
{
public:
  LogFactory logFactory;
  LogRenderer renderer;
  Factory* factory() override { return &logFactory; }
  ore::Context* oreContext() override { return nullptr; }
  gpu::RenderContext* renderContext() override { return nullptr; }
  Renderer* beginScreenFrame(uint64_t) override
  {
    renderer.colors.clear();
    return &renderer;
  }
};

// Replays the frame a recorder holds and starts its next. Returns the
// frame's size in bytes.
inline size_t replay(
    cmd::DeferredFactory& recorder,
    cmd::DeferredReplayer& replayer,
    cmd::DeferredFrameSink& sink)
{
  cmd::DeferredFrame frame;
  recorder.commandBuffer().takeBytes(frame.commands, frame.blobs);
  frame.segments = {
      {Target::screen, 0, 0, static_cast<uint32_t>(frame.commands.size())}};
  replayer.replayFrame(frame, sink);
  recorder.resetFrame();
  return frame.commands.size() + frame.blobs.size();
}

// What a spliced stream frees dies at the head of the host's frame after.
inline void replayFreed(
    cmd::DeferredFactory& host,
    cmd::DeferredReplayer& replayer,
    cmd::DeferredFrameSink& sink)
{
  replay(host, replayer, sink);
  replay(host, replayer, sink);
}

constexpr float kFrame = 1.0f / 60.0f;
constexpr auto kPlenty = std::chrono::seconds(30);

inline std::vector<uint8_t> read(const char* path)
{
  FILE* file = fopen(path, "rb");
  REQUIRE(file != nullptr);
  fseek(file, 0, SEEK_END);
  std::vector<uint8_t> bytes(static_cast<size_t>(ftell(file)));
  fseek(file, 0, SEEK_SET);
  REQUIRE(fread(bytes.data(), 1, bytes.size(), file) == bytes.size());
  fclose(file);
  return bytes;
}

// Its load is the scene's own time, which no draw waits for.
template <typename Scene> void untilLoaded(const Scene& scene)
{
  auto began = std::chrono::steady_clock::now();
  while (scene.state() == Scene::State::loading)
  {
    REQUIRE(std::chrono::steady_clock::now() - began < kPlenty);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

// One host frame for an instance: its time, then its draw.
template <typename Scene>
void frame(
    Scene& scene,
    uint32_t instance,
    Renderer& renderer,
    std::chrono::microseconds patience = kPlenty)
{
  scene.advance(instance, kFrame);
  scene.draw(instance, renderer, patience);
}

// A frame's time for an instance, sent to the scene now.
template <typename Scene> void tick(Scene& scene, uint32_t instance)
{
  scene.advance(instance, kFrame);
  scene.flush();
}

inline std::vector<uint8_t> made(deferred_test::TestSink& sink)
{
  auto bytes = sink.serializingFactory.bytes();
  return std::vector<uint8_t>(bytes.begin(), bytes.end());
}

} // namespace splice_test

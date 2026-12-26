/*
 * Copyright 2026 Rive
 */

#include "rive/renderer/cmd/process_scene.hpp"

// A scene's child as a Worker with an instance of this module of its own,
// over the shared rings of src/wasm/web/rive_scene_pre.js.
#if defined(RIVE_PROCESS_SCENE) && defined(__EMSCRIPTEN__)
#include <emscripten/em_js.h>
#include <emscripten/emscripten.h>

// An end is 0 for this instance's host and a child's id otherwise.
// clang-format off
EM_JS(int, riveSceneStart,
      (const uint8_t* head, uint32_t headSize, const uint8_t* file, uint32_t fileSize), {
    return Module["riveScene"]?.start(head, headSize, file, fileSize) ?? 0;
});
EM_JS(void, riveSceneStop, (int child), { Module["riveScene"].stop(child); });
EM_JS(int, riveSceneRead, (int end, uint8_t* into, uint32_t room), {
    return Module["riveScene"].read(end, into, room);
});
EM_JS(int, riveSceneWrite, (int end, const uint8_t* from, uint32_t size, int wait), {
    return Module["riveScene"].write(end, from, size, wait);
});
EM_JS(void, riveSceneAwait, (int end, double ms), {
    Module["riveScene"].awaitReadable(end, ms);
});
// clang-format on

namespace rive::cmd
{
namespace
{
// Either end of the rings, as the interface its end is.
template <typename End> class OverRings : public End
{
public:
  explicit OverRings(int end) : m_end(end) {}

  ptrdiff_t read(uint8_t* into, size_t room) override
  {
    return riveSceneRead(m_end, into, static_cast<uint32_t>(room));
  }
  ptrdiff_t write(const uint8_t* from, size_t size) override
  {
    return riveSceneWrite(m_end, from, static_cast<uint32_t>(size), 0);
  }
  bool writeAll(const SceneLink::Bytes* parts, size_t count) override
  {
    for (size_t i = 0; i < count; i++)
    {
      if (riveSceneWrite(
              m_end,
              parts[i].data,
              static_cast<uint32_t>(parts[i].size),
              1) < 0)
      {
        return false;
      }
    }
    return true;
  }
  void awaitReadable(std::chrono::microseconds patience) override
  {
    riveSceneAwait(m_end, patience.count() / 1000.0);
  }

protected:
  int m_end;
};

class WorkerChild : public OverRings<SceneChild>
{
public:
  using OverRings::OverRings;
  ~WorkerChild() override { riveSceneStop(m_end); }
  // Its Worker was posted head and file as it was made.
  bool started() const override { return true; }
  int id() const override { return m_end; }
};
} // namespace

std::unique_ptr<SceneChild> SceneChild::start(
    std::vector<uint8_t> head,
    std::vector<uint8_t>& file,
    const std::vector<std::string>&)
{
  int child = riveSceneStart(
      head.data(),
      static_cast<uint32_t>(head.size()),
      file.data(),
      static_cast<uint32_t>(file.size()));
  if (child == 0)
  {
    return nullptr;
  }
  file = std::vector<uint8_t>();
  return std::make_unique<WorkerChild>(child);
}
} // namespace rive::cmd

// One step of a child's life, called by rive_scene_extern.js in its Worker
// each time the page says there is more to read: -1 while it lives, then its
// exit code.
extern "C" EMSCRIPTEN_KEEPALIVE int rive_scene_child_step()
{
  static rive::cmd::OverRings<rive::cmd::SceneLink> host(0);
  static rive::cmd::SceneChildRun run(host);
  return run.step() ? -1 : run.code();
}
#endif

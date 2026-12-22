/*
 * Copyright 2026 Rive
 *
 * A layout draws its background through a stand-in (DrawableProxy) placed
 * before its children, which opens the layout's own clip for them; the layout
 * closes it after them. The stand-in has to sit inside the clips the layout
 * sits in. With none of its own, every ancestor clip closed before it and
 * opened again after it: the background drew unclipped, and the layout's
 * restore() popped the ancestor clip instead of its own, so what drew next
 * was clipped to the layout's box rather than its own clip.
 */

#include <rive/artboard.hpp>
#include <rive/file.hpp>
#include <rive/layout_component.hpp>
#include <rive/shapes/clipping_shape.hpp>
#include <rive/shapes/paint/shape_paint.hpp>
#include <rive/shapes/shape.hpp>
#include <rive/shapes/shape_paint_path.hpp>
#include <utils/no_op_renderer.hpp>
#include "rive_file_reader.hpp"

#include <catch.hpp>
#include <unordered_map>
#include <vector>

using namespace rive;

namespace
{
// Tracks the clips through save/restore and keeps, for each paint, the clips
// in force when it last drew.
class ClipStackRecorder : public NoOpRenderer
{
public:
  std::unordered_map<RenderPaint*, std::vector<RenderPath*>> clipsAtDraw;

  size_t depth() const { return m_stack.size(); }

  void save() override { m_stack.push_back(m_stack.back()); }
  void restore() override
  {
    REQUIRE(m_stack.size() > 1);
    m_stack.pop_back();
  }
  void clipPath(RenderPath* path) override { m_stack.back().push_back(path); }
  void drawPath(RenderPath*, RenderPaint* paint) override
  {
    clipsAtDraw[paint] = m_stack.back();
  }

private:
  std::vector<std::vector<RenderPath*>> m_stack{1};
};

RenderPaint* paintOf(ShapePaintContainer* container)
{
  REQUIRE(container->shapePaints().size() == 1);
  return container->shapePaints()[0]->renderPaint();
}

RenderPath* clipPathOf(Artboard* artboard, const char* name)
{
  auto* clip = artboard->find<ClippingShape>(name);
  REQUIRE(clip != nullptr);
  REQUIRE(clip->path() != nullptr);
  return clip->path()->renderPath(clip);
}

struct ClipScene
{
  rcp<File> file;
  std::unique_ptr<ArtboardInstance> artboard;
  ClipStackRecorder renderer;

  explicit ClipScene(const char* name)
  {
    file = ReadRiveFile("assets/layout_proxy_clips.riv");
    artboard = file->artboardNamed(name);
    REQUIRE(artboard != nullptr);
    artboard->advance(0.0f);
    artboard->draw(&renderer);
  }

  RenderPaint* paint(const char* name)
  {
    auto* component = artboard->find(name);
    REQUIRE(component != nullptr);
    if (component->is<LayoutComponent>())
    {
      return paintOf(component->as<LayoutComponent>());
    }
    REQUIRE(component->is<Shape>());
    return paintOf(component->as<Shape>());
  }

  RenderPath* layoutClip(const char* name)
  {
    auto* layout = artboard->find<LayoutComponent>(name);
    REQUIRE(layout != nullptr);
    REQUIRE(layout->worldPath() != nullptr);
    return layout->worldPath()->renderPath(layout);
  }
};

using Clips = std::vector<RenderPath*>;
} // namespace

TEST_CASE(
    "a layout's background draws inside the clips its layout is in",
    "[layout][clipping]")
{
  ClipScene scene("Sibling");
  RenderPath* groupClip = clipPathOf(scene.artboard.get(), "Group Clip");
  RenderPath* panelClip = scene.layoutClip("Panel");

  // The group's clip opens first, around the whole layout.
  CHECK(
      scene.renderer.clipsAtDraw[scene.paint("Panel")] ==
      Clips{groupClip, panelClip});
  CHECK(
      scene.renderer.clipsAtDraw[scene.paint("Inside")] ==
      Clips{groupClip, panelClip});
  CHECK(scene.renderer.depth() == 1);
}

TEST_CASE(
    "what draws over a clipping layout keeps the clip they share",
    "[layout][clipping]")
{
  ClipScene scene("Sibling");
  RenderPath* groupClip = clipPathOf(scene.artboard.get(), "Group Clip");

  // The layout's restore closes its own clip, not the group's, so Above,
  // drawn after it in the same group, is clipped by the group and not by the
  // layout's box.
  CHECK(scene.renderer.clipsAtDraw[scene.paint("Above")] == Clips{groupClip});
}

TEST_CASE(
    "a layout that doesn't clip still draws its background inside its "
    "ancestors' clips",
    "[layout][clipping]")
{
  ClipScene scene("Unclipped");
  RenderPath* groupClip = clipPathOf(scene.artboard.get(), "Group Clip");

  CHECK(scene.renderer.clipsAtDraw[scene.paint("Panel")] == Clips{groupClip});
  CHECK(scene.renderer.clipsAtDraw[scene.paint("Inside")] == Clips{groupClip});
  CHECK(scene.renderer.clipsAtDraw[scene.paint("Above")] == Clips{groupClip});
  CHECK(scene.renderer.depth() == 1);
}

TEST_CASE(
    "a clipping shape on a layout clips its background, as it does a "
    "shape's paints",
    "[layout][clipping]")
{
  ClipScene scene("OwnClip");
  RenderPath* panelClip = clipPathOf(scene.artboard.get(), "Panel Clip");

  CHECK(scene.renderer.clipsAtDraw[scene.paint("Panel")] == Clips{panelClip});
  CHECK(scene.renderer.depth() == 1);
}

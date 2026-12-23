/*
 * Copyright 2026 Rive
 */

#include "gm.hpp"
#include "gmutils.hpp"

using namespace rivegm;

namespace rive::gpu
{
// Reuses a clip after drawing an opaque, unclipped path on top of it:
//
//     save(); clipPath(clip); drawA; restore();
//     opaque;                                   // Not clipped.
//     save(); clipPath(clip); drawB; restore(); // Reuses the clip.
//
// drawB (green) should fill the entire clip, including where it covers the
// opaque path (red). In depthStencil mode, the opaque path renders front to
// back, before the clip, so it must not occlude the clip update.
class ClipReuseOverOpaqueGM : public GM
{
public:
  ClipReuseOverOpaqueGM() : GM(660, 660) {}

  ColorInt clearColor() const override { return 0xff000000; }

  void onDraw(Renderer* renderer) override
  {
    // The opaque path covers part of the clip, all of it, and none of it.
    const AABB opaqueRects[] = {
        {110, 20, 200, 200},
        {10, 10, 210, 210},
        {190, 190, 210, 210},
    };
    enum class ClipType
    {
      fill,
      stroke,
      nested,
    };
    // One row per ClipType.
    for (ClipType clipType :
         {ClipType::fill, ClipType::stroke, ClipType::nested})
    {
      const bool strokeClip = clipType == ClipType::stroke;
      renderer->save();
      for (const AABB& opaqueRect : opaqueRects)
      {
        // Clips are only reused when they are the same RenderPath.
        Path clip = PathBuilder(FillRule::clockwise)
                        .addCircle(
                            110,
                            110,
                            strokeClip ? 60 : 80,
                            rivegm::PathDirection::cw)
                        .detach();
        // Not a rectangle, which would become a clipRect instead of a nested
        // clip.
        Path nestedClip = PathBuilder(FillRule::clockwise)
                              .addOval(
                                  {20, 60, 200, 160},
                                  rivegm::PathDirection::cw)
                              .detach();
        const auto applyClip = [&]() {
          if (strokeClip)
            renderer->clipStroke(clip, {.thickness = 40.0f});
          else
            renderer->clipPath(clip);
          if (clipType == ClipType::nested)
            renderer->clipPath(nestedClip);
        };

        renderer->save();
        applyClip();
        renderer->drawPath(
            PathBuilder::Rect({0, 0, 220, 220}),
            Paint(0x800000ff));
        renderer->restore();

        renderer->drawPath(PathBuilder::Rect(opaqueRect), Paint(0xffff0000));

        renderer->save();
        applyClip();
        renderer->drawPath(
            PathBuilder::Rect({0, 0, 220, 220}),
            Paint(0xff00ff00));
        renderer->restore();

        renderer->translate(220, 0);
      }
      renderer->restore();
      renderer->translate(0, 220);
    }
  }
};
GMREGISTER(clipreuseoveropaque, return new ClipReuseOverOpaqueGM)
} // namespace rive::gpu

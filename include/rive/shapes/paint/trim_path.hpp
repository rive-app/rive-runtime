#ifndef _RIVE_TRIM_PATH_HPP_
#define _RIVE_TRIM_PATH_HPP_
#include "rive/generated/shapes/paint/trim_path_base.hpp"
#include "rive/shapes/paint/shape_paint.hpp"
#include "rive/shapes/shape_paint_path.hpp"
#include "rive/shapes/paint/stroke_effect.hpp"
#include "rive/renderer.hpp"
#include "rive/math/raw_path.hpp"
#include "rive/math/contour_measure.hpp"

namespace rive
{
enum class TrimPathMode : uint8_t
{
  sequential = 1,
  synchronized = 2

};

class TrimEffectPath : public EffectPath
{
public:
  // The source changed, so the measured contours go with the result.
  void invalidateEffect() override;
  // Only the trim window changed: the result is stale, but the contours
  // still measure the same source.
  void invalidateTrim();
  std::vector<rcp<ContourMeasure>>& contours() { return m_contours; }
  ShapePaintPath* path() override { return &m_path; }

private:
  ShapePaintPath m_path;
  std::vector<rcp<ContourMeasure>> m_contours;
};

class TrimPath : public TrimPathBase, public StrokeEffect
{
public:
  StatusCode onAddedClean(CoreContext* context) override;
#ifdef WITH_RIVE_EDITOR
  void editorParentChanged(ContainerComponent* from, ContainerComponent* to)
      override;
#endif

  void updateEffect(
      PathProvider* pathProvider,
      const ShapePaintPath* source,
      const ShapePaint* shapePaint) override;
  EffectsContainer* parentPaint() override;

  void startChanged() override;
  void endChanged() override;
  void offsetChanged() override;
  void modeValueChanged() override;

  TrimPathMode mode() const { return (TrimPathMode)modeValue(); }

  StatusCode onAddedDirty(CoreContext* context) override;

protected:
  void trimPath(
      ShapePaintPath* destination,
      std::vector<rcp<ContourMeasure>>& contours,
      const RawPath* source,
      ShapePaintType shapePaintType);
  virtual EffectPath* createEffectPath() override;

private:
  // Start, end, offset and mode only choose which parts of the measured
  // contours to keep, so they keep the contours and invalidate the rest.
  void invalidateTrim();

  // Scratch for sequential trims, kept so an animated trim doesn't
  // allocate every frame.
  std::vector<int> m_segmentContours;
  std::vector<float> m_segmentLengths;

#ifdef TESTING
public:
  // How many times the source was measured into contours.
  int measureCount = 0;
#endif
};
} // namespace rive

#endif

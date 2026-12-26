#ifndef _RIVE_SCROLL_BAR_CONSTRAINT_HPP_
#define _RIVE_SCROLL_BAR_CONSTRAINT_HPP_
#include "rive/constraints/scrolling/scroll_constraint.hpp"
#include "rive/math/transform_components.hpp"
#include "rive/generated/constraints/scrolling/scroll_bar_constraint_base.hpp"
#include <stdio.h>
namespace rive
{
class DraggableProxy;
class TransformComponent;
class TransformComponents;

class ScrollBarConstraint : public ScrollBarConstraintBase
{
private:
  TransformComponents m_componentsA;
  TransformComponents m_componentsB;
  ScrollConstraint* m_scrollConstraint;

public:
  void constrain(TransformComponent* component) override;
  std::vector<DraggableProxy*> draggables() override;
  std::vector<ListenerGroupWithTargets*> listenerGroups() override;
  ScrollConstraint* scrollConstraint() { return m_scrollConstraint; }
  void scrollConstraint(ScrollConstraint* constraint)
  {
    m_scrollConstraint = constraint;
  }
  void buildDependencies() override;
  StatusCode onAddedDirty(CoreContext* context) override;
  /// Moves the thumb by delta, in the track's space.
  void dragThumb(Vec2D delta, float timeStamp);
  /// The move from one world position to another, in the track's space.
  Vec2D trackDelta(Vec2D from, Vec2D to);
  /// Moves the thumb so its leading edge is at worldPosition.
  void hitTrack(Vec2D worldPosition);
  /// Moves the thumb so its middle is at worldPosition, as a press on the
  /// track does.
  void centerThumbAt(Vec2D worldPosition);
  LayoutComponent* thumb() { return layoutOf(parent()); }
  LayoutComponent* track() { return layoutOf(parent()->parent()); }
#ifdef WITH_RIVE_EDITOR
  void setScrollConstraintForEditor(ScrollConstraint* constraint)
  {
    m_scrollConstraint = constraint;
  }
#endif
  float computedThumbWidth();
  float computedThumbHeight();
  /// The smallest an auto-sized thumb gets in a track of trackSize: its
  /// minThumbSize, never more than the track. Zero without Auto Size.
  float minAutoThumbSize(float trackSize);
  void minThumbSizeChanged() override { markConstraintDirty(); }
  bool validate(CoreContext* context) override;

private:
  static LayoutComponent* layoutOf(ContainerComponent* component)
  {
    return component != nullptr && component->is<LayoutComponent>()
               ? component->as<LayoutComponent>()
               : nullptr;
  }
  /// Moves the thumb so the point at anchor along its length (0 its leading
  /// edge, 1 its trailing edge) is at worldPosition, within the track.
  void placeThumb(Vec2D worldPosition, float anchor);
};
} // namespace rive

#endif
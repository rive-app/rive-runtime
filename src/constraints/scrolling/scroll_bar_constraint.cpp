#include "rive/constraints/draggable_constraint.hpp"
#include "rive/constraints/scrolling/scroll_bar_constraint.hpp"
#include "rive/constraints/scrolling/scroll_bar_constraint_proxy.hpp"
#include "rive/constraints/transform_constraint.hpp"
#include "rive/core_context.hpp"
#include "rive/layout_component.hpp"
#include "rive/transform_component.hpp"
#include "rive/math/mat2d.hpp"
#include <cmath>

using namespace rive;

float ScrollBarConstraint::minAutoThumbSize(float trackSize)
{
  return autoSize() ? math::clamp(minThumbSize(), 0.0f, trackSize) : 0.0f;
}

float ScrollBarConstraint::computedThumbWidth()
{
  if (autoSize() && m_scrollConstraint != nullptr)
  {
    auto innerWidth = track()->innerWidth();
    return std::fmax(
        innerWidth * m_scrollConstraint->visibleWidthRatio(),
        minAutoThumbSize(innerWidth));
  }
  return thumb()->layoutWidth();
}

float ScrollBarConstraint::computedThumbHeight()
{
  if (autoSize() && m_scrollConstraint != nullptr)
  {
    auto innerHeight = track()->innerHeight();
    return std::fmax(
        innerHeight * m_scrollConstraint->visibleHeightRatio(),
        minAutoThumbSize(innerHeight));
  }
  return thumb()->layoutHeight();
}

std::vector<DraggableProxy*> ScrollBarConstraint::draggables()
{
  std::vector<DraggableProxy*> items;
  if (m_scrollConstraint == nullptr)
  {
    return items;
  }
  ThumbDraggableProxy* thumbProxy = nullptr;
  if (parent()->is<LayoutComponent>())
  {
    thumbProxy = new ThumbDraggableProxy(
        this,
        parent()->as<LayoutComponent>()->proxy());
    items.push_back(thumbProxy);
  }
  if (parent()->parent() != nullptr &&
      parent()->parent()->is<LayoutComponent>())
  {
    auto trackProxy = new TrackDraggableProxy(
        this,
        parent()->parent()->as<LayoutComponent>()->proxy());
    if (thumbProxy != nullptr)
    {
      ThumbDraggableProxy::pair(thumbProxy, trackProxy);
    }
    items.push_back(trackProxy);
  }
  return items;
}

std::vector<ListenerGroupWithTargets*> ScrollBarConstraint::listenerGroups()
{
  auto groups = DraggableConstraint::listenerGroups();
  // Each proxy asks its group which pointers are down on it, so the thumb
  // and track can tell whether the other is held.
  for (auto groupWithTargets : groups)
  {
    auto group = static_cast<DraggableConstraintListenerGroup*>(
        groupWithTargets->group());
    static_cast<ThumbDraggableProxy*>(group->draggable())->listenerGroup(group);
  }
  return groups;
}

void ScrollBarConstraint::constrain(TransformComponent* component)
{
  if (m_scrollConstraint == nullptr || track() == nullptr || thumb() == nullptr)
  {
    return;
  }
  float thumbOffsetX = 0;
  float thumbOffsetY = 0;
  if (constrainsHorizontal())
  {
    auto innerWidth = track()->innerWidth();
    auto thumbWidth = computedThumbWidth();
    auto maxThumbOffset = innerWidth - thumbWidth;
    thumbOffsetX = (m_scrollConstraint->maxOffsetX() == 0)
                       ? 0
                       : m_scrollConstraint->clampedOffsetX() /
                             m_scrollConstraint->maxOffsetX() * maxThumbOffset;
    // Past either end, an auto-sized thumb squishes against it, down to its
    // minimum size, staying inside the track.
    if (thumbOffsetX < 0)
    {
      thumbWidth = std::fmax(
          thumbWidth + thumbOffsetX,
          minAutoThumbSize(innerWidth));
      thumbOffsetX = 0;
    }
    else if (thumbOffsetX > maxThumbOffset)
    {
      if (autoSize())
      {
        thumbWidth = std::fmax(
            thumbWidth - (thumbOffsetX - maxThumbOffset),
            minAutoThumbSize(innerWidth));
        thumbOffsetX = innerWidth - thumbWidth;
      }
      else
      {
        thumbOffsetX = maxThumbOffset;
      }
    }
    if (autoSize())
    {
      thumb()->forcedWidth(thumbWidth);
    }
  }
  if (constrainsVertical())
  {
    auto innerHeight = track()->innerHeight();
    auto thumbHeight = computedThumbHeight();
    auto maxThumbOffset = innerHeight - thumbHeight;
    thumbOffsetY = (m_scrollConstraint->maxOffsetY() == 0)
                       ? 0
                       : m_scrollConstraint->clampedOffsetY() /
                             m_scrollConstraint->maxOffsetY() * maxThumbOffset;
    if (thumbOffsetY < 0)
    {
      thumbHeight = std::fmax(
          thumbHeight + thumbOffsetY,
          minAutoThumbSize(innerHeight));
      thumbOffsetY = 0;
    }
    else if (thumbOffsetY > maxThumbOffset)
    {
      if (autoSize())
      {
        thumbHeight = std::fmax(
            thumbHeight - (thumbOffsetY - maxThumbOffset),
            minAutoThumbSize(innerHeight));
        thumbOffsetY = innerHeight - thumbHeight;
      }
      else
      {
        thumbOffsetY = maxThumbOffset;
      }
    }
    if (autoSize())
    {
      thumb()->forcedHeight(thumbHeight);
    }
  }
  // The thumb offset is in track units, so apply it in the track's frame
  // rather than the thumb's own — see Constraint::offsetInParentFrame.
  auto targetTransform = offsetInParentFrame(
      component,
      Mat2D::fromTranslate(thumbOffsetX, thumbOffsetY));
  TransformConstraint::constrainWorld(
      component,
      component->worldTransform(),
      m_componentsA,
      targetTransform,
      m_componentsB,
      strength());
}

void ScrollBarConstraint::buildDependencies()
{
  if (m_scrollConstraint != nullptr)
  {
    m_scrollConstraint->addDependent(this);
  }
  Super::buildDependencies();
  // draggables() hands the thumb and track proxies out as drag hit targets,
  // so they must be injected into the draw order even if they never paint or
  // clip. Stamp them here, before the artboard's one-time proxy injection.
  if (thumb() != nullptr)
  {
    thumb()->markInteractionTarget();
    if (track() != nullptr)
    {
      track()->markInteractionTarget();
    }
  }
}

StatusCode ScrollBarConstraint::onAddedDirty(CoreContext* context)
{
  StatusCode result = Super::onAddedDirty(context);
  if (result != StatusCode::Ok)
  {
    return result;
  }
  auto coreObject = context->resolve(scrollConstraintId());
  if (coreObject == nullptr || !coreObject->is<ScrollConstraint>())
  {
    return StatusCode::MissingObject;
  }
  m_scrollConstraint = static_cast<ScrollConstraint*>(coreObject);
  return StatusCode::Ok;
}

void ScrollBarConstraint::hitTrack(Vec2D worldPosition)
{
  placeThumb(worldPosition, 0.0f);
}

void ScrollBarConstraint::centerThumbAt(Vec2D worldPosition)
{
  placeThumb(worldPosition, 0.5f);
}

void ScrollBarConstraint::placeThumb(Vec2D worldPosition, float anchor)
{
  if (m_scrollConstraint == nullptr || track() == nullptr)
  {
    return;
  }
  Mat2D inverseWorld;
  if (!track()->worldTransform().invert(&inverseWorld))
  {
    return;
  }
  auto localPosition = inverseWorld * worldPosition;
  if (constrainsHorizontal())
  {
    localPosition.x -= track()->paddingLeft();
    auto innerWidth = track()->innerWidth();
    auto thumbWidth = computedThumbWidth();
    auto trackRange = innerWidth - thumbWidth;
    if (trackRange > 0)
    {
      auto maxOffsetX = m_scrollConstraint->maxOffsetX();
      m_scrollConstraint->scrollOffsetX(math::clamp(
          (localPosition.x - thumbWidth * anchor) / trackRange * maxOffsetX,
          maxOffsetX,
          0));
    }
  }
  if (constrainsVertical())
  {
    localPosition.y -= track()->paddingTop();
    auto innerHeight = track()->innerHeight();
    auto thumbHeight = computedThumbHeight();
    auto trackRange = innerHeight - thumbHeight;
    if (trackRange > 0)
    {
      auto maxOffsetY = m_scrollConstraint->maxOffsetY();
      m_scrollConstraint->scrollOffsetY(math::clamp(
          (localPosition.y - thumbHeight * anchor) / trackRange * maxOffsetY,
          maxOffsetY,
          0));
    }
  }
}

Vec2D ScrollBarConstraint::trackDelta(Vec2D from, Vec2D to)
{
  Mat2D inverseWorld;
  if (track() == nullptr || !track()->worldTransform().invert(&inverseWorld))
  {
    return Vec2D();
  }
  return inverseWorld * to - inverseWorld * from;
}

void ScrollBarConstraint::dragThumb(Vec2D delta, float timeStamp)
{
  if (m_scrollConstraint == nullptr || thumb() == nullptr || track() == nullptr)
  {
    return;
  }
  float prevOffsetX = m_scrollConstraint->offsetX();
  float prevOffsetY = m_scrollConstraint->offsetY();
  if (constrainsHorizontal())
  {
    auto innerWidth = track()->innerWidth();
    auto thumbWidth = computedThumbWidth();
    if (autoSize())
    {
      thumb()->forcedWidth(thumbWidth);
    }

    auto trackRange = innerWidth - thumbWidth;
    auto maxOffsetX = m_scrollConstraint->maxOffsetX();
    if (trackRange > 0 && maxOffsetX != 0)
    {
      auto thumbOffset = (m_scrollConstraint->offsetX() / maxOffsetX *
                          trackRange) +
                         delta.x;
      m_scrollConstraint->scrollOffsetX(
          math::clamp((thumbOffset / trackRange * maxOffsetX), maxOffsetX, 0));
    }
  }
  if (constrainsVertical())
  {
    auto innerHeight = track()->innerHeight();
    auto thumbHeight = computedThumbHeight();
    if (autoSize())
    {
      thumb()->forcedHeight(thumbHeight);
    }

    auto trackRange = innerHeight - thumbHeight;
    auto maxOffsetY = m_scrollConstraint->maxOffsetY();
    if (trackRange > 0 && maxOffsetY != 0)
    {
      auto thumbOffset = (m_scrollConstraint->offsetY() / maxOffsetY *
                          trackRange) +
                         delta.y;
      m_scrollConstraint->scrollOffsetY(
          math::clamp((thumbOffset / trackRange * maxOffsetY), maxOffsetY, 0));
    }
  }
  if (m_scrollConstraint->physics() != nullptr)
  {
    m_scrollConstraint->physics()->accumulate(
        Vec2D(
            m_scrollConstraint->offsetX() - prevOffsetX,
            m_scrollConstraint->offsetY() - prevOffsetY),
        timeStamp);
  }
}

bool ScrollBarConstraint::validate(CoreContext* context)
{
  if (!Super::validate(context))
  {
    return false;
  }
  auto coreObject = context->resolve(scrollConstraintId());
  return coreObject != nullptr && coreObject->is<ScrollConstraint>();
}
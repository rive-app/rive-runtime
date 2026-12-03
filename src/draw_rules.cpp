#include "rive/draw_rules.hpp"
#include "rive/artboard.hpp"
#include "rive/core_context.hpp"
#include "rive/draw_target.hpp"
#include <cmath>

using namespace rive;

StatusCode DrawRules::onAddedDirty(CoreContext* context)
{
  StatusCode result = Super::onAddedDirty(context);
  if (result != StatusCode::Ok)
  {
    return result;
  }
  auto coreObject = context->resolve(drawTargetId());
  if (coreObject != nullptr && coreObject->is<DrawTarget>())
  {
#ifdef WITH_RIVE_EDITOR
    setActiveTargetForEditor(static_cast<DrawTarget*>(coreObject));
#else
    m_ActiveTarget = static_cast<DrawTarget*>(coreObject);
#endif
  }

  return StatusCode::Ok;
}

StatusCode DrawRules::onAddedClean(CoreContext* context)
{
  return StatusCode::Ok;
}

void DrawRules::drawTargetIdChanged()
{
  auto coreObject = artboard()->resolve(drawTargetId());
  DrawTarget* t = (coreObject != nullptr && coreObject->is<DrawTarget>())
                      ? static_cast<DrawTarget*>(coreObject)
                      : nullptr;
#ifdef WITH_RIVE_EDITOR
  setActiveTargetForEditor(t);
#else
  m_ActiveTarget = t;
#endif
  artboard()->addDirt(ComponentDirt::DrawOrder);
}

void DrawRules::updateByIndex(float index)
{
  // Rejects NaN too. A value just below 0 rounds to -0, which passes as 0
  // (Normal), as in the editor. The rules are a subset of children(), so an
  // index past their count can never match.
  float rounded = std::round(index);
  if (!(rounded >= 0.0f) || rounded > (float)children().size() || !artboard())
  {
    return;
  }
  size_t target = (size_t)rounded;
  if (target == 0)
  {
    drawTargetId(kEmptyId);
    return;
  }
  size_t ruleIndex = 1;
  for (Component* child : children())
  {
    if (!child->is<DrawTarget>())
    {
      continue;
    }
    if (ruleIndex == target)
    {
      drawTargetId(artboard()->idOf(child));
      return;
    }
    ruleIndex++;
  }
}

DrawTarget* DrawRules::ruleNamed(const std::string& name) const
{
  if (name.empty())
  {
    return nullptr;
  }
  for (Component* child : children())
  {
    if (child->is<DrawTarget>() && child->name() == name)
    {
      return child->as<DrawTarget>();
    }
  }
  return nullptr;
}

bool DrawRules::namesRule(const std::string& name) const
{
  return ruleNamed(name) != nullptr;
}

void DrawRules::updateByName(const std::string& name)
{
  if (!artboard())
  {
    return;
  }
  DrawTarget* rule = ruleNamed(name);
  drawTargetId(rule != nullptr ? Id(artboard()->idOf(rule)) : Id(kEmptyId));
}

int DrawRules::getActiveIndex() const
{
  DrawTarget* active = activeTarget();
  if (active == nullptr)
  {
    return 0;
  }
  int ruleIndex = 1;
  for (Component* child : children())
  {
    if (!child->is<DrawTarget>())
    {
      continue;
    }
    if (child == active)
    {
      return ruleIndex;
    }
    ruleIndex++;
  }
  return 0;
}

const std::string& DrawRules::getActiveName() const
{
  static const std::string normalName;
  DrawTarget* active = activeTarget();
  return active != nullptr ? active->name() : normalName;
}

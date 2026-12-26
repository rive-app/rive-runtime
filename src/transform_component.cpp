#include "rive/transform_component.hpp"
#include "rive/artboard.hpp"
#include "rive/world_transform_component.hpp"
#include "rive/shapes/clipping_shape.hpp"
#include "rive/math/vec2d.hpp"
#include "rive/constraints/constraint.hpp"

using namespace rive;

StatusCode TransformComponent::onAddedClean(CoreContext* context)
{
  linkParentTransform();
  return StatusCode::Ok;
}

void TransformComponent::linkParentTransform()
{
  m_ParentTransformComponent = parent() != nullptr &&
                                       parent()->is<WorldTransformComponent>()
                                   ? parent()->as<WorldTransformComponent>()
                                   : nullptr;
}

bool TransformComponent::collapse(bool value)
{
  if (!Super::collapse(value))
  {
    return false;
  }
  for (auto d : dependents())
  {
    if (d->is<TransformComponent>())
    {
      auto dependent = d->as<TransformComponent>();
      dependent->markDirtyIfConstrained();
    }
  }
  return true;
}

// If the component has any constraints applied we mark it as dirty
// because one of its constraining targets has changed its collapse
// status.
void TransformComponent::markDirtyIfConstrained()
{
  if (!m_Constraints.empty())
  {
    addDirt(ComponentDirt::WorldTransform, true);
  }
}

void TransformComponent::buildDependencies()
{
  if (parent() != nullptr)
  {
    parent()->addDependent(this);
  }
}

void TransformComponent::markTransformDirty()
{
  if (!addDirt(ComponentDirt::Transform))
  {
    return;
  }
  markWorldTransformDirty();
}

void TransformComponent::updateTransform()
{
  m_Transform = Mat2D::fromRotation(rotation());
  m_Transform[4] = x();
  m_Transform[5] = y();
  m_Transform.scaleByValues(scaleX(), scaleY());
}

AABB TransformComponent::localBounds() const { return AABB(); }

void TransformComponent::composeWorldTransform()
{
  if (m_ParentTransformComponent != nullptr)
  {
    m_WorldTransform = m_ParentTransformComponent->m_WorldTransform *
                       m_Transform;
  }
  else
  {
    m_WorldTransform = m_Transform;
  }
}

void TransformComponent::updateWorldTransform()
{
  composeWorldTransform();
  updateConstraints();
}

void TransformComponent::updateConstraints()
{
  for (auto* constraint : m_Constraints)
  {
    constraint->constrain(this);
  }
}

void TransformComponent::update(ComponentDirt value)
{
  if (hasDirt(value, ComponentDirt::Transform))
  {
    updateTransform();
  }
  if (hasDirt(value, ComponentDirt::WorldTransform))
  {
    updateWorldTransform();
  }
  if (hasDirt(value, ComponentDirt::RenderOpacity))
  {
    m_RenderOpacity = opacity();
    if (m_ParentTransformComponent != nullptr)
    {
      m_RenderOpacity *= m_ParentTransformComponent->childOpacity();
    }
  }
  // Everything stays in pass 0 until a pass is set, and setting one
  // re-dirties what inherits it.
  if (hasDirt(value, ComponentDirt::DrawingPass) && drawing_pass::used())
  {
    updateDrawingPass();
  }
}

void TransformComponent::updateDrawingPass()
{
  int8_t pass = resolveDrawingPass(
      m_ParentTransformComponent != nullptr
          ? m_ParentTransformComponent->childDrawingPass()
          : 0);
  if (pass == m_resolvedDrawingPass)
  {
    return;
  }
  m_resolvedDrawingPass = pass;
  if (pass != 0)
  {
    drawing_pass::markUsed();
  }
  if (artboard() != nullptr)
  {
    artboard()->markDrawingPassesDirty();
  }
}

const Mat2D& TransformComponent::transform() const { return m_Transform; }

Mat2D& TransformComponent::mutableTransform() { return m_Transform; }

void TransformComponent::rotationChanged() { markTransformDirty(); }
void TransformComponent::scaleXChanged() { markTransformDirty(); }
void TransformComponent::scaleYChanged() { markTransformDirty(); }

void TransformComponent::addConstraint(Constraint* constraint)
{
  m_Constraints.push_back(constraint);
}

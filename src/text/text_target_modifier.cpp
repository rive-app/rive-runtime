#include "rive/core_context.hpp"
#include "rive/text/text.hpp"
#include "rive/text/text_modifier_group.hpp"
#include "rive/text/text_target_modifier.hpp"
#include "rive/transform_component.hpp"

using namespace rive;

StatusCode TextTargetModifier::onAddedDirty(CoreContext* context)
{
  StatusCode code = Super::onAddedDirty(context);
  if (code != StatusCode::Ok)
  {
    return code;
  }

  auto coreObject = context->resolve(targetId());
#ifdef WITH_RIVE_EDITOR
  // The runtime has validated its type.
  setTargetForEditor(
      coreObject != nullptr && coreObject->is<TransformComponent>()
          ? coreObject->as<TransformComponent>()
          : nullptr);
#else
  m_Target = static_cast<TransformComponent*>(coreObject);
#endif

  return StatusCode::Ok;
}

Text* TextTargetModifier::textComponent() const
{
  if (parent() != nullptr && parent()->is<TextModifierGroup>())
  {
    return parent()->as<TextModifierGroup>()->textComponent();
  }
  return nullptr;
}

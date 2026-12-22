#include "rive/animation/keyframe_callback.hpp"
#include "rive/animation/keyed_property.hpp"
#include "rive/generated/core_registry.hpp"
#include "rive/importers/import_stack.hpp"
#include "rive/importers/keyed_property_importer.hpp"

using namespace rive;

StatusCode KeyFrameCallback::import(ImportStack& importStack)
{
  // Any other property applies its keyframes as interpolating ones.
  auto importer = importStack.latest<KeyedPropertyImporter>(
      KeyedProperty::typeKey);
  if (importer != nullptr && importer->hasKeyedProperty() &&
      !CoreRegistry::isCallback(importer->keyedProperty()->propertyKey()))
  {
    return StatusCode::MissingObject;
  }
  return Super::import(importStack);
}

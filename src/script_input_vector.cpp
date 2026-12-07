#include "rive/importers/import_stack.hpp"
#include "rive/importers/scripted_object_importer.hpp"
#include "rive/script_input_vector.hpp"
#include "rive/custom_property_container.hpp"

using namespace rive;

ScriptInputVector::~ScriptInputVector()
{
  auto obj = scriptedObject();
  if (obj != nullptr)
  {
    obj->removeProperty(this);
  }
}

StatusCode ScriptInputVector::import(ImportStack& importStack)
{
  auto importer = ScriptInput::ownerImporter(importStack, this);
  if (importer == nullptr)
  {
    return StatusCode::MissingObject;
  }
  importer->addInput(this);

  auto obj = scriptedObject();
  if (obj && obj->component() != nullptr)
  {
    // An artboard child when its ScriptedObject is a Component (see
    // ScriptInputNumber::import).
    return Super::import(importStack);
  }
  return StatusCode::Ok;
}

StatusCode ScriptInputVector::onAddedClean(CoreContext* context)
{
  StatusCode code = Super::onAddedClean(context);
  if (code != StatusCode::Ok)
  {
    return code;
  }
  auto p = parent();
  if (p != nullptr)
  {
    auto scriptedObj = ScriptedObject::from(p);
    if (scriptedObj != nullptr)
    {
      scriptedObj->addProperty(this);
    }
  }
  return StatusCode::Ok;
}

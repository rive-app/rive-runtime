#include "rive/importers/backboard_importer.hpp"
#include "rive/importers/import_stack.hpp"
#include "rive/importers/scripted_object_importer.hpp"
#include "rive/scripted/scripted_drawable.hpp"
#include "rive/script_input_bytes.hpp"
#include "rive/custom_property_container.hpp"

using namespace rive;

ScriptInputBytes::~ScriptInputBytes()
{
  auto obj = scriptedObject();
  if (obj != nullptr)
  {
    obj->removeProperty(this);
  }
}

void ScriptInputBytes::decodePropertyValue(Span<const uint8_t> value)
{
  m_bytes = std::make_shared<const std::vector<uint8_t>>(
      value.begin(),
      value.end());
}

void ScriptInputBytes::copyPropertyValue(const ScriptInputBytesBase& object)
{
  m_bytes = object.as<ScriptInputBytes>()->m_bytes;
}

StatusCode ScriptInputBytes::import(ImportStack& importStack)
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
    // ScriptInputString::import).
    return Super::import(importStack);
  }
  return StatusCode::Ok;
}

StatusCode ScriptInputBytes::onAddedClean(CoreContext* context)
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

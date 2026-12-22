#include "rive/inputs/gamepad_input.hpp"
#include "rive/animation/listener_types/listener_input_type_gamepad.hpp"
#include "rive/generated/animation/listener_types/listener_input_type_gamepad_base.hpp"
#include "rive/generated/artboard_base.hpp"
#include "rive/importers/artboard_importer.hpp"
#include "rive/importers/listener_input_type_gamepad_importer.hpp"

using namespace rive;

StatusCode GamepadInput::import(ImportStack& importStack)
{
  auto* litImporter = importStack.latest<ListenerInputTypeGamepadImporter>(
      ListenerInputTypeGamepadBase::typeKey);
  // File::readObjects already put this in the artboard's object list (see
  // UserInput::claimsArtboardSlot), which owns it.
  auto artboardImporter = importStack.latest<ArtboardImporter>(
      ArtboardBase::typeKey);
  if (litImporter == nullptr || artboardImporter == nullptr)
  {
    return StatusCode::MissingObject;
  }
  litImporter->listenerInputTypeGamepad()->addGamepadInput(this);
  return Super::import(importStack);
}

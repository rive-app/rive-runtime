#include "rive/animation/state_machine_listener_single.hpp"
#include "rive/importers/import_stack.hpp"
#include "rive/importers/state_machine_importer.hpp"
#include "rive/generated/animation/state_machine_base.hpp"
#include "rive/artboard.hpp"
#include "rive/shapes/shape.hpp"
#include "rive/animation/state_machine_instance.hpp"
#include "rive/animation/listener_input_change.hpp"
#include "rive/animation/listener_types/listener_input_type.hpp"

using namespace rive;

StatusCode StateMachineListenerSingle::import(ImportStack& importStack)
{
  // Claimed last: were this discarded it would free the path under the data
  // bind that targets it.
  StatusCode code = Super::import(importStack);
  if (code == StatusCode::Ok)
  {
    importDataBindPath(importStack);
  }
  return code;
}

void StateMachineListenerSingle::decodeViewModelPathIds(
    Span<const uint8_t> value)
{
  decodeDataBindPath(value);
}

void StateMachineListenerSingle::copyViewModelPathIds(
    const StateMachineListenerSingleBase& object)
{
  copyDataBindPath(object.as<StateMachineListenerSingle>()->dataBindPath());
}

std::vector<uint32_t> StateMachineListenerSingle::viewModelPathIdsBuffer() const
{
  // No path is exported when the listener has none.
  auto path = dataBindPath();
  return path == nullptr ? std::vector<uint32_t>() : path->path();
}
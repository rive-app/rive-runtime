/*
 * Copyright 2026 Rive
 */

#include "rive/animation/any_state.hpp"
#include "rive/animation/entry_state.hpp"
#include "rive/animation/exit_state.hpp"
#include "rive/animation/state_machine.hpp"
#include "rive/animation/state_machine_instance.hpp"
#include "rive/animation/state_machine_layer.hpp"
#include "rive/animation/state_transition.hpp"
#include "rive/artboard.hpp"
#include "rive/core/vector_binary_writer.hpp"
#include "rive/file.hpp"
#include "rive/generated/animation/animation_base.hpp"
#include "rive/generated/animation/any_state_base.hpp"
#include "rive/generated/animation/entry_state_base.hpp"
#include "rive/generated/animation/exit_state_base.hpp"
#include "rive/generated/animation/state_machine_base.hpp"
#include "rive/generated/animation/state_machine_component_base.hpp"
#include "rive/generated/animation/state_machine_layer_base.hpp"
#include "rive/generated/animation/state_transition_base.hpp"
#include "rive/generated/artboard_base.hpp"
#include "rive/generated/backboard_base.hpp"
#include "rive/generated/component_base.hpp"
#include "rive/generated/layout_component_base.hpp"
#include "rive_file_reader.hpp"
#include <catch.hpp>
#include <string>
#include <vector>

using namespace rive;

// A transition whose interpolatorId resolves to nothing on its artboard
// (Sentry RIVE-CLI-1A and RIVE-CLI-8: RML built one that named an
// interpolator in another artboard) failed StateTransition::onAddedDirty
// with MissingObject. Its layer stopped there, before the entry state that
// comes last, and the machine skipped every later layer. The artboard loads
// past a missing object, so the instance's layers started with no state and
// the first advance dereferenced it (state_machine_instance.cpp, in
// StateMachineLayerInstance::advance).
//
// Layer "Broken": AnyState (its transition to the ExitState names
// interpolator 99, which doesn't exist), ExitState, EntryState. Layer
// "Later": AnyState, ExitState, EntryState.
static std::vector<uint8_t> unresolvedTransitionInterpolator()
{
  std::vector<uint8_t> bytes;
  VectorBinaryWriter writer(&bytes);
  writer.write((const uint8_t*)"RIVE", 4);
  writer.writeVarUint((uint32_t)File::majorVersion);
  writer.writeVarUint((uint32_t)File::minorVersion);
  writer.writeVarUint((uint32_t)0);
  // No table of contents: every key is one the runtime knows.
  writer.writeVarUint((uint32_t)0);
  auto record = [&](uint16_t typeKey) {
    writer.writeVarUint((uint32_t)typeKey);
  };
  auto uintProperty = [&](uint16_t key, uint32_t value) {
    writer.writeVarUint((uint32_t)key);
    writer.writeVarUint(value);
  };
  auto floatProperty = [&](uint16_t key, float value) {
    writer.writeVarUint((uint32_t)key);
    writer.writeFloat(value);
  };
  auto stringProperty = [&](uint16_t key, const std::string& value) {
    writer.writeVarUint((uint32_t)key);
    writer.write(value);
  };
  auto end = [&]() { writer.writeVarUint((uint32_t)0); };
  auto state = [&](uint16_t typeKey) {
    record(typeKey);
    end();
  };

  record(BackboardBase::typeKey);
  end();
  record(ArtboardBase::typeKey);
  stringProperty(ComponentBase::namePropertyKey, "Artboard");
  floatProperty(LayoutComponentBase::widthPropertyKey, 100);
  floatProperty(LayoutComponentBase::heightPropertyKey, 100);
  end();
  record(StateMachineBase::typeKey);
  stringProperty(AnimationBase::namePropertyKey, "Machine");
  end();

  record(StateMachineLayerBase::typeKey);
  stringProperty(StateMachineComponentBase::namePropertyKey, "Broken");
  end();
  state(AnyStateBase::typeKey);
  record(StateTransitionBase::typeKey);
  uintProperty(StateTransitionBase::stateToIdPropertyKey, 1);
  uintProperty(StateTransitionBase::interpolatorIdPropertyKey, 99);
  end();
  state(ExitStateBase::typeKey);
  state(EntryStateBase::typeKey);

  record(StateMachineLayerBase::typeKey);
  stringProperty(StateMachineComponentBase::namePropertyKey, "Later");
  end();
  state(AnyStateBase::typeKey);
  state(ExitStateBase::typeKey);
  state(EntryStateBase::typeKey);
  return bytes;
}

TEST_CASE(
    "a transition interpolator that doesn't resolve leaves every layer "
    "a state to start in",
    "[state_machine]")
{
  std::vector<uint8_t> bytes = unresolvedTransitionInterpolator();
  ImportResult result;
  auto file = File::import(bytes, &gNoOpFactory, &result);
  REQUIRE(result == ImportResult::success);
  REQUIRE(file != nullptr);

  auto artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);
  REQUIRE(artboard->stateMachineCount() == 1);
  const StateMachine* machine = artboard->stateMachine(0);
  REQUIRE(machine->layerCount() == 2);
  const StateMachineLayer* broken = machine->layer(0);
  const StateMachineLayer* later = machine->layer(1);

  // Both layers found their system states.
  CHECK(broken->entryState() != nullptr);
  CHECK(broken->anyState() != nullptr);
  CHECK(broken->exitState() != nullptr);
  CHECK(later->entryState() != nullptr);
  CHECK(later->anyState() != nullptr);
  CHECK(later->exitState() != nullptr);

  auto machineInstance = artboard->stateMachineAt(0);
  REQUIRE(machineInstance != nullptr);
  CHECK(machineInstance->layerState(0) != nullptr);
  CHECK(machineInstance->layerState(1) != nullptr);

  // The first advance used to crash here. The broken layer takes its any
  // state's transition, which has no condition.
  machineInstance->advanceAndApply(0.0f);
  CHECK(machineInstance->layerState(0) == broken->exitState());
  CHECK(machineInstance->layerState(1) == later->entryState());

  // That transition plays with no interpolator: it mixes linearly.
  REQUIRE(broken->anyState() != nullptr);
  REQUIRE(broken->anyState()->transitionCount() == 1);
  const StateTransition* transition = broken->anyState()->transition(0);
  CHECK(transition->stateTo() == broken->exitState());
  CHECK(transition->interpolator() == nullptr);
}

#ifndef _RIVE_NESTED_INPUT_HPP_
#define _RIVE_NESTED_INPUT_HPP_
#include "rive/animation/nested_state_machine.hpp"
#include "rive/animation/state_machine_input_instance.hpp"
#include "rive/generated/animation/nested_input_base.hpp"
#include <stdio.h>
namespace rive
{
class NestedInput : public NestedInputBase
{
public:
  StatusCode onAddedDirty(CoreContext* context) override
  {
    StatusCode result = Super::onAddedDirty(context);
    auto parent = this->parent();
    if (parent != nullptr && parent->is<NestedStateMachine>())
    {
      parent->as<NestedStateMachine>()->addNestedInput(this);
    }
    return result;
  }

#ifdef WITH_RIVE_EDITOR
  void editorParentChanged(ContainerComponent* from, ContainerComponent* to)
      override;
#endif

  virtual void applyValue() {}
  /// Back to how a fresh clone of [source] starts, with nothing held for a
  /// machine its host hasn't made (NestedArtboard::remount on a deferred
  /// host). [source] is null when it can't be found, which keeps the value.
  virtual void resetHeld(const NestedInput* source) {}

  SMIInput* input() const
  {
    auto parent = this->parent();
    if (parent != nullptr && parent->is<NestedStateMachine>())
    {
      StateMachineInstance* smInstance = parent->as<NestedStateMachine>()
                                             ->stateMachineInstance();
      if (smInstance == nullptr)
      {
        return nullptr;
      }
      auto inputInstance = smInstance->input(this->inputId());
      return inputInstance;
    }
    return nullptr;
  }

  const std::string name() const
  {
    auto smi = input();
    if (smi != nullptr)
    {
      return smi->name();
    }
    return std::string();
  }
};
} // namespace rive

#endif
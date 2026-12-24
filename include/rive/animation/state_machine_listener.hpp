#ifndef _RIVE_STATE_MACHINE_LISTENER_HPP_
#define _RIVE_STATE_MACHINE_LISTENER_HPP_
#include "rive/animation/listener_invocation.hpp"
#include "rive/generated/animation/state_machine_listener_base.hpp"
#include "rive/listener_flags.hpp"
#include "rive/listener_phase.hpp"
#include "rive/listener_type.hpp"
#include "rive/pointer_button.hpp"
#include "rive/span.hpp"
#include "rive/animation/listener_types/listener_input_type.hpp"

namespace rive
{
class Shape;
class StateMachineListenerImporter;
class ListenerAction;
class StateMachineInstance;
class StateMachineListener : public StateMachineListenerBase
{
  friend class StateMachineListenerImporter;

public:
  StateMachineListener();
  ~StateMachineListener() override;

  // ListenerType listenerType() const
  // {
  //     return (ListenerType)listenerTypeValue();
  // }
  virtual bool hasListener(ListenerType) const;
  virtual bool hasListener(ListenerType, PointerButton) const;
  // True if any pointer press listener type is bound to button.
  virtual bool listensToButton(PointerButton) const;
  bool hasListeners(Span<const ListenerType> listenerTypes) const;
  // True if any listener type hit-tests a pointer against the target.
  bool hasPointerListeners() const;
  ListenerPhase phase() const
  {
    return phaseValue() == (uint8_t)ListenerPhase::capture
               ? ListenerPhase::capture
               : ListenerPhase::normal;
  }
  bool isCapture() const { return phase() == ListenerPhase::capture; }
  bool stopsPropagation() const
  {
    return (listenerFlags() & (uint8_t)ListenerFlags::stopPropagation) != 0;
  }
  // A capture listener hears a locked pointer's moves as exits, so it
  // could not follow the drag it locked.
  bool locksPointer() const
  {
    return !isCapture() &&
           (listenerFlags() & (uint8_t)ListenerFlags::lockPointer) != 0;
  }
  bool locksUnadjusted() const
  {
    return (listenerFlags() & (uint8_t)ListenerFlags::unadjustedMovement) != 0;
  }
  // True if a press of button starts a gesture this listener follows: a
  // down, up, click or any drag type. A capture listener with one claims the
  // gesture from normal handling inside its target when it stops
  // propagation, and only observes it otherwise.
  bool claimsPress(PointerButton button) const;
  size_t actionCount() const
  {
#ifdef WITH_RIVE_EDITOR
    if (m_actions.empty())
    {
      return m_editorActions.size();
    }
#endif
    return m_actions.size();
  }
  size_t listenerInputTypeCount() const
  {
#ifdef WITH_RIVE_EDITOR
    if (m_listenerInputTypes.empty())
    {
      return m_editorListenerInputTypes.size();
    }
#endif
    return m_listenerInputTypes.size();
  }

  const ListenerAction* action(size_t index) const;
  const ListenerInputType* listenerInputType(size_t index) const;
  StatusCode import(ImportStack& importStack) override;
  // Stamps a targeted LayoutComponent as a listener hit target so the
  // artboard injects its proxy into the draw order (see
  // LayoutComponent::needsDrawableProxy).
  StatusCode onAddedClean(CoreContext* context) override;

  void performChanges(
      StateMachineInstance* stateMachineInstance,
      const ListenerInvocation& invocation) const;

#ifdef WITH_RIVE_EDITOR
  // Editor-only parallel non-owning lists. Coop hydrates
  // ListenerAction / ListenerInputType into `EditorFile::m_arena`;
  // these mirror the runtime owning unique_ptr lists. See
  // `StateMachineLayer::m_editorStates` for the pattern rationale.
  void addActionForEditor(ListenerAction* action);
  void addListenerInputTypeForEditor(ListenerInputType* inputType);
  void clearEditorActions();
  void clearEditorListenerInputTypes();
  size_t editorActionCount() const { return m_editorActions.size(); }
  size_t editorListenerInputTypeCount() const
  {
    return m_editorListenerInputTypes.size();
  }
#endif

#ifdef TESTING
  void replaceListenerInputTypeForTesting(
      size_t index,
      std::unique_ptr<ListenerInputType> inputType)
  {
    m_listenerInputTypes[index] = std::move(inputType);
  }
  void addListenerInputTypeForTesting(
      std::unique_ptr<ListenerInputType> inputType)
  {
    m_listenerInputTypes.push_back(std::move(inputType));
  }
  // Out of line: ListenerAction is incomplete here.
  void addActionForTesting(std::unique_ptr<ListenerAction> action);
#endif

private:
  void addAction(std::unique_ptr<ListenerAction>);
  void addListenerInputType(std::unique_ptr<ListenerInputType>);
  std::vector<std::unique_ptr<ListenerAction>> m_actions;
  std::vector<std::unique_ptr<ListenerInputType>> m_listenerInputTypes;
#ifdef WITH_RIVE_EDITOR
  std::vector<ListenerAction*> m_editorActions;
  std::vector<ListenerInputType*> m_editorListenerInputTypes;
#endif
};
} // namespace rive

#endif
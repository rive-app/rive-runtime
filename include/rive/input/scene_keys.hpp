#ifndef _RIVE_SCENE_KEYS_HPP_
#define _RIVE_SCENE_KEYS_HPP_

#include "rive/animation/state_machine_instance.hpp"
#include "rive/artboard.hpp"
#include "rive/focus_data.hpp"
#include "rive/generated/scripted/scripted_layout_base.hpp"

namespace rive
{
/// The focus a host gives the scene it plays from its start, so a scripted
/// layout hears keys and text: its first one's, null without one.
inline FocusData* scriptedLayoutFocus(ArtboardInstance& artboard)
{
  for (FocusData* focusData : artboard.objects<FocusData>())
  {
    // The generated base, which a build without scripting has too.
    auto parent = focusData->parent();
    if (parent != nullptr && parent->is<ScriptedLayoutBase>())
    {
      return focusData;
    }
  }
  return nullptr;
}

/// Gives the scene a host plays its keys. Tab moves focus when no listener
/// takes its first press, which decides the press through to its release.
class SceneKeys
{
public:
  bool key(
      StateMachineInstance& machine,
      Key key,
      KeyModifiers modifiers,
      bool pressed,
      bool repeat)
  {
    if (key != Key::tab)
    {
      return machine.keyInput(key, modifiers, pressed, repeat);
    }
    if (pressed && !repeat)
    {
      m_tabMovesFocus = !machine.keyInput(key, modifiers, pressed, repeat);
      if (!m_tabMovesFocus)
      {
        return true;
      }
    }
    if (!m_tabMovesFocus)
    {
      return machine.keyInput(key, modifiers, pressed, repeat);
    }
    if (!pressed)
    {
      m_tabMovesFocus = false;
    }
    else if ((modifiers & KeyModifiers::shift) != KeyModifiers::none)
    {
      machine.focusPrevious();
    }
    else
    {
      machine.focusNext();
    }
    // Taken even where focus had nowhere to go, so no listener hears half a
    // press.
    return true;
  }

private:
  bool m_tabMovesFocus = false;
};
} // namespace rive

#endif

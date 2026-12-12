#ifndef _RIVE_LISTENER_TYPE_HPP_
#define _RIVE_LISTENER_TYPE_HPP_
namespace rive
{
enum class ListenerType : int
{
  enter = 0,
  exit = 1,
  down = 2,
  up = 3,
  move = 4,
  event = 5,
  click = 6,
  componentProvided = 7,
  textInput = 8,
  dragStart = 9,
  dragEnd = 10,
  viewModel = 11,
  drag = 12,
  focus = 13,
  blur = 14,
  keyboard = 15,
  semanticAction = 16,
  gamepad = 17,
  // Runtime-only gesture termination. Authored listeners still receive exit.
  cancel = 18,
};
}
#endif

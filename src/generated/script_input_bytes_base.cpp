#include "rive/generated/script_input_bytes_base.hpp"
#include "rive/script_input_bytes.hpp"

using namespace rive;

Core* ScriptInputBytesBase::clone() const
{
  auto cloned = new ScriptInputBytes();
  cloned->copy(*this);
  return cloned;
}

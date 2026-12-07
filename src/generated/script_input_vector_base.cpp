#include "rive/generated/script_input_vector_base.hpp"
#include "rive/script_input_vector.hpp"

using namespace rive;

Core* ScriptInputVectorBase::clone() const
{
  auto cloned = new ScriptInputVector();
  cloned->copy(*this);
  return cloned;
}

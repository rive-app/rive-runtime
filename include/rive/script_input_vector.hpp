#ifndef _RIVE_SCRIPT_INPUT_VECTOR_HPP_
#define _RIVE_SCRIPT_INPUT_VECTOR_HPP_
#include "rive/generated/script_input_vector_base.hpp"
#include "rive/assets/script_asset.hpp"
#include "rive/scripted/scripted_object.hpp"
namespace rive
{
// A script's Vector input, or a record's Vector field shipped on its own
// (keyed or bound): x, y and z, each keyable, pushed to the script as one
// vector. A change marks it, and it pushes once before the script next runs
// (ScriptedObject::flushPendingInputs), however many of its components an
// animation set.
class ScriptInputVector : public ScriptInputVectorBase, public ScriptInput
{
protected:
  void xChanged() override { deferPush(); }
  void yChanged() override { deferPush(); }
  void zChanged() override { deferPush(); }

public:
  ~ScriptInputVector();
  void initScriptedValue() override
  {
    ScriptInput::initScriptedValue();
    m_pushPending = false;
    push();
  }
  /// Pushes the vector when a component changed since it last did.
  void flushPush()
  {
    if (m_pushPending)
    {
      m_pushPending = false;
      push();
    }
  }
  StatusCode onAddedClean(CoreContext* context) override;
  bool validateForScriptInit() override { return true; }
  StatusCode import(ImportStack& importStack) override;
  bool claimsArtboardSlot(ImportStack& importStack) const override
  {
    return ScriptInput::takesArtboardSlot(this);
  }

private:
  bool m_pushPending = false;

  void deferPush()
  {
    m_pushPending = true;
    auto obj = scriptedObject();
    if (obj != nullptr)
    {
      obj->vectorInputChanged();
    }
  }

  void push()
  {
    auto obj = scriptedObject();
    if (obj != nullptr)
    {
      obj->setVectorInput(name(), (float)x(), (float)y(), (float)z());
    }
  }
};
} // namespace rive

#endif

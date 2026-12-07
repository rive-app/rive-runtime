#ifndef _RIVE_SCRIPT_INPUT_BYTES_HPP_
#define _RIVE_SCRIPT_INPUT_BYTES_HPP_
#include "rive/generated/script_input_bytes_base.hpp"
#include "rive/assets/script_asset.hpp"
#include "rive/scripted/scripted_object.hpp"
#include <memory>
#include <vector>
namespace rive
{
/// A script's buffer input: bytes the file carries for a typed array field
/// (Uint8Array, Float32Array, Uint32Array, Int32Array), handed to the script
/// as it initializes. The bytes are read once and shared by every instance
/// of the artboard, as a mesh shares its index buffer.
class ScriptInputBytes : public ScriptInputBytesBase, public ScriptInput
{
public:
  ~ScriptInputBytes();
  void initScriptedValue() override
  {
    ScriptInput::initScriptedValue();
    auto obj = scriptedObject();
    if (obj)
    {
      obj->setBytesInput(name(), bytes());
    }
  }
  bool validateForScriptInit() override { return true; }
  StatusCode import(ImportStack& importStack) override;
  bool claimsArtboardSlot(ImportStack& importStack) const override
  {
    return ScriptInput::takesArtboardSlot(this);
  }
  StatusCode onAddedClean(CoreContext* context) override;

  void decodePropertyValue(Span<const uint8_t> value) override;
  void copyPropertyValue(const ScriptInputBytesBase& object) override;

  /// The bytes, empty when the file gave none.
  Span<const uint8_t> bytes() const
  {
    return m_bytes == nullptr
               ? Span<const uint8_t>()
               : Span<const uint8_t>(m_bytes->data(), m_bytes->size());
  }

private:
  std::shared_ptr<const std::vector<uint8_t>> m_bytes;
};
} // namespace rive

#endif

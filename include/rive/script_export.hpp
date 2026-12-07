#ifndef _RIVE_SCRIPT_EXPORT_HPP_
#define _RIVE_SCRIPT_EXPORT_HPP_
#include "rive/generated/script_export_base.hpp"
#include "rive/assets/script_asset.hpp"
#include "rive/scripted/scripted_object.hpp"
#include <memory>
#include <vector>
namespace rive
{
/// What a scripted object's script wrote with export() in the editor: bytes
/// in the script's own format, which its runtime code reads with
/// context.baked(). Read once and shared by every instance of the artboard,
/// as a buffer input's bytes are.
class ScriptExport : public ScriptExportBase, public ScriptInput
{
public:
  /// The name the script takes the bytes under (Protocol's baked slot).
  static constexpr const char* bakedInputName = "__riveBaked";

  ~ScriptExport();
  void initScriptedValue() override
  {
    ScriptInput::initScriptedValue();
    auto obj = scriptedObject();
    if (obj)
    {
      obj->setBytesInput(bakedInputName, bytes());
    }
  }
  bool validateForScriptInit() override { return true; }
  StatusCode import(ImportStack& importStack) override;
  bool claimsArtboardSlot(ImportStack& importStack) const override
  {
    return ScriptInput::takesArtboardSlot(this);
  }
  StatusCode onAddedClean(CoreContext* context) override;

  void decodeBytes(Span<const uint8_t> value) override;
  void copyBytes(const ScriptExportBase& object) override;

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

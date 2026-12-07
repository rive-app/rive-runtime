#ifndef _RIVE_SCRIPT_INPUT_BYTES_BASE_HPP_
#define _RIVE_SCRIPT_INPUT_BYTES_BASE_HPP_
#include "rive/core/field_types/core_bytes_type.hpp"
#include "rive/custom_property.hpp"
#include "rive/span.hpp"
namespace rive
{
class ScriptInputBytesBase : public CustomProperty
{
protected:
  typedef CustomProperty Super;

public:
  static const uint16_t typeKey = 195;

  uint16_t coreType() const override { return typeKey; }

  static const uint16_t propertyValuePropertyKey = 1135;

public:
  virtual void decodePropertyValue(Span<const uint8_t> value) = 0;
  virtual void copyPropertyValue(const ScriptInputBytesBase& object) = 0;

  Core* clone() const override;
  void copy(const ScriptInputBytesBase& object)
  {
    copyPropertyValue(object);
    CustomProperty::copy(object);
  }

  bool deserialize(uint16_t propertyKey, BinaryReader& reader) override
  {
    switch (propertyKey)
    {
      case propertyValuePropertyKey:
        decodePropertyValue(CoreBytesType::deserialize(reader));
        return true;
    }
    return CustomProperty::deserialize(propertyKey, reader);
  }

protected:
  virtual void propertyValueChanged() {}
#ifdef WITH_RIVE_EDITOR
#include "editor_native/generated/script_input_bytes_ext.inl"
#endif
};
} // namespace rive

#endif
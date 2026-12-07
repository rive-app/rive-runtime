#ifndef _RIVE_SCRIPT_EXPORT_BASE_HPP_
#define _RIVE_SCRIPT_EXPORT_BASE_HPP_
#include "rive/core/field_types/core_bytes_type.hpp"
#include "rive/custom_property.hpp"
#include "rive/span.hpp"
#ifdef WITH_RIVE_EDITOR
#include "editor_native/generated/editor_field_types.hpp"
#endif
namespace rive
{
class ScriptExportBase : public CustomProperty
{
protected:
  typedef CustomProperty Super;

public:
  static const uint16_t typeKey = 198;

  uint16_t coreType() const override { return typeKey; }

  static const uint16_t bytesPropertyKey = 1136;

public:
  virtual void decodeBytes(Span<const uint8_t> value) = 0;
  virtual void copyBytes(const ScriptExportBase& object) = 0;

  Core* clone() const override;
  void copy(const ScriptExportBase& object)
  {
    copyBytes(object);
    RIVE_EDITOR_COPY(object);
    CustomProperty::copy(object);
  }

  bool deserialize(uint16_t propertyKey, BinaryReader& reader) override
  {
    switch (propertyKey)
    {
      case bytesPropertyKey:
        decodeBytes(CoreBytesType::deserialize(reader));
        return true;
    }
    RIVE_EDITOR_DESERIALIZE(propertyKey, reader);
    return CustomProperty::deserialize(propertyKey, reader);
  }

protected:
#ifdef WITH_RIVE_EDITOR
#include "editor_native/generated/script_export_ext.inl"
#endif
};
} // namespace rive

#endif
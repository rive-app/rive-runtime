#include "rive/core/field_types/core_double_type.hpp"
#include "rive/core/binary_reader.hpp"
#include <cstdint>

using namespace rive;

float CoreDoubleType::deserialize(BinaryReader& reader)
{
  return reader.readFloat32();
}

#if defined(WITH_RIVE_TOOLS) || defined(WITH_RIVE_EDITOR)
float CoreDoubleType::deserializeRev(BinaryReader& reader)
{
  size_t length = reader.lengthInBytes();
  if (length == 4)
  {
    return reader.readFloat32();
  }
  else if (length == 8)
  {
    return (float)reader.readFloat64();
  }
  else if (length != 0 && length < 4)
  {
    // Early editors wrote some values as a signed varint of ten times the
    // value, in under four bytes. Dart's CoreDoubleType still reads them so
    // (core/lib/field_types/core_double_type.dart), and so must we, or a
    // file from then opens with scales, opacities and sizes of 0.
    uint64_t bits = 0;
    int shift = 0;
    uint8_t byte = 0;
    for (size_t i = 0; i < length; i++)
    {
      byte = reader.readByte();
      bits |= (uint64_t)(byte & 0x7F) << shift;
      shift += 7;
      if ((byte & 0x80) == 0)
      {
        break;
      }
    }
    if ((byte & 0x40) != 0)
    {
      bits |= ~(uint64_t)0 << shift;
    }
    return (float)((double)(int64_t)bits / 10.0);
  }
  return 0.0f;
}
#endif
/*
 * Copyright 2026 Rive
 */

#pragma once

#include "rive/renderer/ore/ore_binding_map.hpp"

#include <cstdint>
#include <string>

namespace rive::ore
{

// The cbuffer register a Direct3D backend fills with a draw's first vertex
// and first instance, for a vertex shader addHlslDrawBase rewrote.
constexpr uint32_t kHlslDrawBaseRegister = 12;
// They are the last two of its four words, so the words that end an indirect
// draw's arguments copy over all of it.
constexpr uint32_t kHlslDrawBaseWords = 4;
constexpr uint32_t kHlslDrawBaseFirstWord = 2;

// HLSL counts SV_VertexID and SV_InstanceID from 0 whatever a draw's first
// vertex and instance, where every other target counts from them. Rewrites a
// SPIRV-Cross vertex entry that reads either to add them, as SPIRV-Cross
// does with that option on. Done here, not in the bake, so files already
// exported gain it and no shipped runtime meets a cbuffer its root signature
// lacks. False, with `hlsl` as it was, for an entry that reads neither or
// whose registers, `map`, have a uniform buffer on ours.
inline bool addHlslDrawBase(std::string& hlsl, const BindingMap& map)
{
  for (size_t i = 0; i < map.size(); ++i)
  {
    const BindingMap::Entry& entry = map.at(i);
    if (entry.kind != ResourceKind::UniformBuffer)
      continue;
    for (uint16_t slot : entry.backendSlot)
    {
      if (slot == kHlslDrawBaseRegister)
        return false;
    }
  }
  struct Builtin
  {
    const char* read;
    const char* base;
  };
  static const Builtin kBuiltins[] = {
      {"gl_VertexIndex = int(stage_input.gl_VertexIndex)",
       " + SPIRV_Cross_BaseVertex"},
      {"gl_InstanceIndex = int(stage_input.gl_InstanceIndex)",
       " + SPIRV_Cross_BaseInstance"},
  };
  bool reads = false;
  for (const Builtin& builtin : kBuiltins)
  {
    const std::string read = std::string(builtin.read) + ";";
    const size_t at = hlsl.find(read);
    if (at == std::string::npos)
      continue;
    hlsl.insert(at + read.size() - 1, builtin.base);
    reads = true;
  }
  if (reads)
  {
    hlsl.insert(
        0,
        "cbuffer SPIRV_Cross_VertexInfo : register(b" +
            std::to_string(kHlslDrawBaseRegister) +
            ")\n{\n    int2 SPIRV_Cross_BeforeBase;\n"
            "    int SPIRV_Cross_BaseVertex;\n"
            "    int SPIRV_Cross_BaseInstance;\n};\n\n");
  }
  return reads;
}

} // namespace rive::ore

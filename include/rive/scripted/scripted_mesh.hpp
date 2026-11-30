#ifndef _RIVE_SCRIPTED_MESH_HPP_
#define _RIVE_SCRIPTED_MESH_HPP_
#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace rive
{
/// False, with why in `error` for the script's `call`, when the highest index
/// of a mesh's triangles names a vertex past its vertex or uv buffer.
inline bool scriptedMeshHoldsIndices(
    const char* call,
    uint32_t highestIndex,
    size_t vertexCount,
    size_t uvCount,
    char* error,
    size_t errorSize)
{
  const bool pastVertices = highestIndex >= vertexCount;
  if (!pastVertices && highestIndex < uvCount)
  {
    return true;
  }
  snprintf(
      error,
      errorSize,
      "%s: a triangle names vertex %u, and the %s buffer holds %zu",
      call,
      highestIndex,
      pastVertices ? "vertex" : "uv",
      pastVertices ? vertexCount : uvCount);
  return false;
}
} // namespace rive

#endif

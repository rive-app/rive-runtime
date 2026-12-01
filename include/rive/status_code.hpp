#ifndef _RIVE_STATUS_CODE_HPP_
#define _RIVE_STATUS_CODE_HPP_

#include "rive/rive_types.hpp"

namespace rive
{
enum class StatusCode : unsigned char
{
  Ok,
  MissingObject,
  InvalidObject,
  FailedInversion
};

/// Folds a child's onAddedDirty result into its container's [status], which
/// keeps the first failure, and returns whether the container goes on to its
/// next child. Only an invalid object fails a load (Artboard::initialize stops
/// on nothing else), so only that stops the container: one that stopped at a
/// missing object would leave the children after it unset in a file that
/// still loads.
inline bool keepLoading(StatusCode& status, StatusCode code)
{
  if (code == StatusCode::InvalidObject)
  {
    status = code;
    return false;
  }
  if (status == StatusCode::Ok)
  {
    status = code;
  }
  return true;
}
} // namespace rive
#endif

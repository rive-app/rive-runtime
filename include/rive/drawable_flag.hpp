#ifndef _RIVE_DRAWABLE_FLAGS_HPP_
#define _RIVE_DRAWABLE_FLAGS_HPP_

#include "rive/enums.hpp"

namespace rive
{
enum class DrawableFlag : unsigned short
{
  None = 0,

  /// Whether the component should be drawn
  Hidden = 1 << 0,

  /// Editor only
  Locked = 1 << 1,

  /// Editor only
  Disconnected = 1 << 2,

  /// Whether this Component lets hit events pass through to components behind
  /// it
  Opaque = 1 << 3,

  /// Whether the computed world bounds for a shape need to be recalculated
  /// Using Clean instead of dirty so it doesn't need to be initialized to 1
  WorldBoundsClean = 1 << 4,

  /// Whether an ArtboardComponentList participates in the layout above it
  /// even when a transparent container (group/Solo) sits in between. A list
  /// provides a layout node unconditionally, so a group between one and its
  /// layout is how older files ask for free-form items placed by x/y or a
  /// follow-path constraint. Unset (the default) keeps that behaviour.
  /// Bit index matches ComponentFlags.participatesInLayout, which is where
  /// the editor authors it.
  ParticipatesInLayout = 1 << 8,

  /// Opts any drawable into its host's selection context. Matches
  /// ComponentFlags.selectable; selection adapters determine supported types.
  Selectable = 1 << 10,

  /// Whether what a host hosts draws in the host's own drawing pass, its
  /// passes ordering it only within that slot and relative to it. Set on a
  /// nested artboard or list, or on an artboard wherever it's hosted.
  /// Matches ComponentFlags.scopesDrawingPasses, where the editor authors it.
  ScopesDrawingPasses = 1 << 12,
};
} // namespace rive
#endif

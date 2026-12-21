#ifndef _RIVE_WASM_ARTBOARD_WIRE_HPP_
#define _RIVE_WASM_ARTBOARD_WIRE_HPP_

#include <cstdint>

namespace rive
{

/// Enum codes for the rive_artboard_v1 and dynamic rive_data_v1 ops; both
/// sides of the seam compile against these values.
struct ArtboardWire
{
  static constexpr uint32_t pointerDown = 0;
  static constexpr uint32_t pointerMove = 1;
  static constexpr uint32_t pointerUp = 2;
  static constexpr uint32_t pointerExit = 3;
  static constexpr uint32_t pointerMoveRelative = 4;

  static constexpr uint32_t timeSeconds = 0;
  static constexpr uint32_t timeFrames = 1;
  static constexpr uint32_t timePercentage = 2;

  static constexpr uint32_t nodeX = 0;
  static constexpr uint32_t nodeY = 1;
  static constexpr uint32_t nodeRotation = 2;
  static constexpr uint32_t nodeScaleX = 3;
  static constexpr uint32_t nodeScaleY = 4;
  static constexpr uint32_t nodePosition = 5;
  static constexpr uint32_t nodeScale = 6;
};

/// Property kinds rive_data_v1.vmi_property reports for vm.name reads.
struct DataPropertyWire
{
  static constexpr uint32_t kindNone = 0;
  static constexpr uint32_t kindNumber = 1;
  static constexpr uint32_t kindBoolean = 2;
  static constexpr uint32_t kindString = 3;
  static constexpr uint32_t kindTrigger = 4;
  static constexpr uint32_t kindColor = 5;
  static constexpr uint32_t kindViewModel = 6;
  static constexpr uint32_t kindList = 7;
  static constexpr uint32_t kindEnum = 8;
  static constexpr uint32_t kindImage = 9;
  static constexpr uint32_t kindFont = 10;
  static constexpr uint32_t kindBlob = 11;
  static constexpr uint32_t kindSymbolListIndex = 12;
};

/// rive_file_v1.decode's statusOut[0] when it returns no file.
struct FileDecodeWire
{
  static constexpr uint32_t statusOk = 0;
  static constexpr uint32_t statusMalformed = 1;
  static constexpr uint32_t statusUnsupportedVersion = 2;
  /// The host has no factory to decode with.
  static constexpr uint32_t statusNoFactory = 3;
  /// The host was built without fetch() support.
  static constexpr uint32_t statusUnavailable = 4;
  /// The file was let go of before it had loaded on its lane.
  static constexpr uint32_t statusStopped = 5;
  /// The scripts already run as many files on lanes as their host allows.
  static constexpr uint32_t statusTooManyLanes = 6;
  /// The file's lane ended before the file had loaded on it.
  static constexpr uint32_t statusLaneEnded = 7;
};

/// rive_file_v1's isolation codes, mirrored by the std: where a decoded
/// file lives.
struct IsolationWire
{
  static constexpr uint32_t local = 0;
  static constexpr uint32_t threaded = 1;
  static constexpr uint32_t process = 2;
};

} // namespace rive

#endif

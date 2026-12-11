#ifndef _RIVE_EDITOR_API_VERSION_HPP_
#define _RIVE_EDITOR_API_VERSION_HPP_

namespace rive
{
/// The version of rive/editor and its host_* exports. A plugin's editor module
/// compiles in its own copy of them, so the CLI stamps this into the plugin's
/// contributions.json and the editor checks it. Bump it when either changes:
/// an older editor then refuses the plugin rather than ignore what it asks.
constexpr int kEditorApiVersion = 10;

/// The oldest version the editor still runs. Raise it only when a change
/// breaks plugins already built.
constexpr int kEditorApiMinimum = 1;
} // namespace rive

#endif

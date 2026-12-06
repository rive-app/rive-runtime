// What rive_scene_extern.js asks the harness for: its module's factory.
function riveSceneFactory() {
  // A file's Worker runs its processors with no hard limit, as --hard-blocks
  // 0 lets a page: a loaded machine would otherwise end them.
  return (options) =>
    Module(options).then((made) => {
      made["_harness_audio_hard_blocks"](0);
      return made;
    });
}
